package main

import (
	"bytes"
	"errors"
	"io"
	"os"
	"slices"
)

// What another program wrote into a file, on the disk: a power cut can't undo it any more.
func flush48(path string) error {
	f, err := os.OpenFile(path, os.O_RDWR, 0)
	if err != nil {
		return err
	}
	return errors.Join(f.Sync(), f.Close())
}

// An EBML element's head: what it is, how long its body is (-1: open) and where that starts.
func ebml48(r io.ReaderAt, at int64) (id uint32, size, body int64, err error) {
	var b [12]byte
	n, e := r.ReadAt(b[:], at)
	if n < 2 {
		return 0, 0, 0, errors.Join(io.ErrUnexpectedEOF, e)
	}
	width := func(c byte) int {
		for k := 1; k <= 8; k++ {
			if c&(0x80>>(k-1)) != 0 {
				return k
			}
		}
		return 0
	}
	k := width(b[0])
	if k == 0 || k > 4 || k >= n {
		return 0, 0, 0, errors.New("not an EBML element")
	}
	for _, c := range b[:k] {
		id = id<<8 | uint32(c)
	}
	m := width(b[k])
	if m == 0 || k+m > n {
		return 0, 0, 0, errors.New("not an EBML element")
	}
	size = int64(b[k] & (0xFF >> m))
	open := size == int64(0xFF>>m)
	for _, c := range b[k+1 : k+m] {
		size = size<<8 | int64(c)
		open = open && c == 0xFF
	}
	if open {
		size = -1
	}
	return id, size, at + int64(k+m), nil
}

// The attachments of an MKV - where the pointer is in every frame (src/pointer.h) - put at the end of another one that was made from it,
// picture for picture. They stand behind the pictures, where FFmpeg doesn't look for them, so it leaves them out.
func keepAttachments48(from, to string) error {
	const segment, attachments = 0x18538067, 0x1941A469
	in, err := os.Open(from)
	if err != nil {
		return err
	}
	defer in.Close()
	start := func(f *os.File) (at, size, body int64, err error) { // its segment
		_, n, b, err := ebml48(f, 0)
		if err != nil || n < 0 {
			return 0, 0, 0, errors.New("not a Matroska file")
		}
		id, size, body, err := ebml48(f, b+n)
		if err != nil || id != segment {
			return 0, 0, 0, errors.New("not a Matroska file")
		}
		return b + n, size, body, nil
	}
	_, size, at, err := start(in)
	if err != nil {
		return err
	}
	st, err := in.Stat()
	if err != nil {
		return err
	}
	end := st.Size()
	if size >= 0 {
		end = min(end, at+size)
	}
	var data []byte
	for at < end {
		id, n, body, err := ebml48(in, at)
		if err != nil || n < 0 || body+n > end {
			break
		}
		if id == attachments && body+n-at < 1<<30 {
			part := make([]byte, body+n-at)
			if _, err := in.ReadAt(part, at); err != nil {
				return err
			}
			data = append(data, part...)
		}
		at = body + n
	}
	if len(data) == 0 {
		return nil
	}
	out, err := os.OpenFile(to, os.O_RDWR, 0)
	if err != nil {
		return err
	}
	defer out.Close()
	at, size, body, err := start(out)
	if err != nil {
		return err
	}
	if st, err = out.Stat(); err != nil {
		return err
	}
	if body-at != 12 || size >= 0 && body+size != st.Size() { // (its length in eight bytes, as FFmpeg writes it)
		return errors.New("unexpected file layout")
	}
	if _, err = out.WriteAt(data, st.Size()); err != nil {
		out.Truncate(st.Size())
		return err
	}
	if size >= 0 {
		var b [8]byte
		b[0] = 1
		for i, n := 7, size+int64(len(data)); i > 0; i, n = i-1, n>>8 {
			b[i] = byte(n)
		}
		_, err = out.WriteAt(b[:], at+4)
	}
	return err
}

// The times (in seconds) of an MKV's keyframes, from its own list of them. Asking FFprobe meant reading the whole file: an hour's recording
// is tens of gigabytes. False: there's no list.
func mkvKeys48(r io.ReaderAt, size int64) ([]float64, bool) {
	const segment, seekHead, info, cues, cluster = 0x18538067, 0x114D9B74, 0x1549A966, 0x1C53BB6B, 0x1F43B675
	load := func(at, n int64) []byte {
		if n < 0 || n > 64<<20 || at+n > size {
			return nil
		}
		b := make([]byte, n)
		if _, err := r.ReadAt(b, at); err != nil && err != io.EOF {
			return nil
		}
		return b
	}
	each := func(b []byte, f func(id uint32, body []byte)) {
		for at := int64(0); at < int64(len(b)); {
			id, n, body, err := ebml48(bytes.NewReader(b), at)
			if err != nil || n < 0 || body+n > int64(len(b)) {
				return
			}
			f(id, b[body:body+n])
			at = body + n
		}
	}
	num := func(b []byte) (v uint64) {
		for _, c := range b {
			v = v<<8 | uint64(c)
		}
		return v
	}
	_, n, b, err := ebml48(r, 0)
	if err != nil || n < 0 {
		return nil, false
	}
	id, n, at, err := ebml48(r, b+n)
	if err != nil || id != segment {
		return nil, false
	}
	end, base, list, scale := size, at, int64(-1), 1e6
	if n >= 0 {
		end = min(end, at+n)
	}
	for at < end {
		id, n, body, err := ebml48(r, at)
		if err != nil || n < 0 {
			return nil, false
		}
		switch id {
		case seekHead:
			each(load(body, n), func(_ uint32, b []byte) {
				var what, where uint64
				each(b, func(id uint32, b []byte) {
					if id == 0x53AB {
						what = num(b)
					} else if id == 0x53AC {
						where = num(b)
					}
				})
				if what == cues && where < uint64(size) {
					list = base + int64(where)
				}
			})
		case info:
			each(load(body, n), func(id uint32, b []byte) {
				if id == 0x2AD7B1 && num(b) > 0 {
					scale = float64(num(b))
				}
			})
		case cues:
			var out []float64
			each(load(body, n), func(id uint32, b []byte) {
				each(b, func(id uint32, b []byte) {
					if id == 0xB3 {
						out = append(out, float64(num(b))*scale/1e9)
					}
				})
			})
			slices.Sort(out)
			return slices.Compact(out), len(out) > 0
		case cluster: // (the pictures: the list stands behind them)
			if list > at {
				at, list = list, -1
				continue
			}
		}
		at = body + n
	}
	return nil, false
}

package main

import (
	"errors"
	"io"
	"os"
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

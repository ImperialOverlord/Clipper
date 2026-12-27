// Package mediapack: ffmpeg.exe and ffprobe.exe in one LZMA stream. The two are nearly the same program, so side by side, a piece of
// each in turn, the second costs next to nothing: 33 MB for both instead of 78 as a zip.
//
//	8 bytes a file: its size (little-endian, 4 of them, up to a 0) - then the stream: lc 3, lp 0, pb 2, no end mark, a 32 MB window
package mediapack

import (
	"encoding/binary"
	"errors"
	"io"
)

const (
	Block  = 4 << 20  // of each file in turn
	Window = 32 << 20 // more than a block of every file
	Files  = 4
)

var errData = errors.New("mediapack: damaged")

// Calls turns the targets of x86 calls and jumps into places in the file (or back): the same function called from two places is then
// the same five bytes. b: the whole file.
func Calls(b []byte, pack bool) {
	n := int64(len(b))
	for i := 0; i+5 <= len(b); i++ {
		if b[i]&0xFE != 0xE8 {
			continue
		}
		at, x := int64(i), int64(int32(binary.LittleEndian.Uint32(b[i+1:])))
		if x >= -at && x < n {
			switch {
			case pack && x < n-at:
				x += at
			case pack:
				x -= n
			case x >= 0:
				x -= at
			default:
				x += n
			}
			binary.LittleEndian.PutUint32(b[i+1:], uint32(x))
		}
		i += 4
	}
}

// Sizes: of the files, and where the stream begins
func Sizes(r io.Reader) (size []int, total int, err error) {
	var h [8 * Files]byte
	if _, err = io.ReadFull(r, h[:]); err != nil {
		return
	}
	for i := 0; i < Files; i++ {
		n := binary.LittleEndian.Uint64(h[i*8:])
		if n == 0 {
			break
		}
		if n > 1<<30 {
			return nil, 0, errData
		}
		size, total = append(size, int(n)), total+int(n)
	}
	return
}

// Unpack reads what packff made. file is asked for the memory of each file (nil: not wanted) before the start.
func Unpack(r io.Reader, file func(i, size int) []byte) error {
	size, total, err := Sizes(r)
	if err != nil {
		return err
	}
	out := make([][]byte, len(size))
	for i, n := range size {
		out[i] = file(i, n)
	}
	d := decoder{r: r, in: make([]byte, 64<<10), win: make([]byte, Window)}
	i, at := 0, 0 // the file, and its block, that come next
	left := func() int {
		for {
			if n := min(Block, size[i]-at); n > 0 {
				return n
			}
			if i++; i == len(size) {
				i, at = 0, at+Block
			}
		}
	}
	need := left()
	err = d.decode(total, func(p []byte) {
		for len(p) > 0 {
			n := min(need, len(p))
			if out[i] != nil {
				copy(out[i][at+min(Block, size[i]-at)-need:], p[:n])
			}
			p, total = p[n:], total-n
			if need -= n; need == 0 && total > 0 {
				if i++; i == len(size) {
					i, at = 0, at+Block
				}
				need = left()
			}
		}
	})
	if err != nil {
		return err
	}
	for _, b := range out {
		if b != nil {
			Calls(b, false)
		}
	}
	return nil
}

// ---- LZMA

type decoder struct {
	r        io.Reader
	in       []byte
	pos, end int
	code     uint32
	rng      uint32
	bad      bool
	win      []byte

	literal            [8][0x300]uint16
	match, longRep0    [12][4]uint16
	rep, rep0, r1, r2  [12]uint16
	slot               [4][64]uint16
	special            [115]uint16
	align              [16]uint16
	lenChoice, repChoi [2]uint16
	lenLow, repLow     [4][8]uint16
	lenMid, repMid     [4][8]uint16
	lenHigh, repHigh   [256]uint16
}

func (d *decoder) next() byte {
	if d.pos == d.end {
		n, err := io.ReadAtLeast(d.r, d.in, 1)
		if err != nil {
			d.bad = true
			return 0
		}
		d.pos, d.end = 0, n
	}
	b := d.in[d.pos]
	d.pos++
	return b
}

func (d *decoder) bit(p *uint16) uint32 {
	if d.rng < 1<<24 {
		d.rng <<= 8
		d.code = d.code<<8 | uint32(d.next())
	}
	v := uint32(*p)
	bound := d.rng >> 11 * v
	if d.code < bound {
		d.rng = bound
		*p = uint16(v + (2048-v)>>5)
		return 0
	}
	d.rng -= bound
	d.code -= bound
	*p = uint16(v - v>>5)
	return 1
}

func (d *decoder) direct(n uint32) (r uint32) {
	for ; n > 0; n-- {
		if d.rng < 1<<24 {
			d.rng <<= 8
			d.code = d.code<<8 | uint32(d.next())
		}
		d.rng >>= 1
		r <<= 1
		if d.code >= d.rng {
			d.code -= d.rng
			r |= 1
		}
	}
	return
}

func (d *decoder) tree(p []uint16) uint32 {
	m := uint32(1)
	for m < uint32(len(p)) {
		m = m<<1 | d.bit(&p[m])
	}
	return m - uint32(len(p))
}

// lowest bit first; p[1] is its first
func (d *decoder) reverse(p []uint16, n uint32) (r uint32) {
	m := uint32(1)
	for i := uint32(0); i < n; i++ {
		b := d.bit(&p[m])
		m = m<<1 | b
		r |= b << i
	}
	return
}

func (d *decoder) length(choice *[2]uint16, low, mid *[4][8]uint16, high *[256]uint16, ps int) int {
	if d.bit(&choice[0]) == 0 {
		return 2 + int(d.tree(low[ps][:]))
	}
	if d.bit(&choice[1]) == 0 {
		return 10 + int(d.tree(mid[ps][:]))
	}
	return 18 + int(d.tree(high[:]))
}

func (d *decoder) decode(total int, put func([]byte)) error {
	half := func(l ...[]uint16) {
		for _, p := range l {
			for i := range p {
				p[i] = 1024
			}
		}
	}
	for i := range d.literal {
		half(d.literal[i][:])
	}
	for i := range d.match {
		half(d.match[i][:], d.longRep0[i][:])
	}
	for i := range d.slot {
		half(d.slot[i][:], d.lenLow[i][:], d.repLow[i][:], d.lenMid[i][:], d.repMid[i][:])
	}
	half(d.rep[:], d.rep0[:], d.r1[:], d.r2[:], d.special[:], d.align[:], d.lenChoice[:], d.repChoi[:], d.lenHigh[:], d.repHigh[:])
	d.rng = 0xFFFFFFFF
	if d.next() != 0 {
		return errData
	}
	for i := 0; i < 4; i++ {
		d.code = d.code<<8 | uint32(d.next())
	}
	win, state := d.win, 0
	var rep [4]int // distance - 1
	w := 0         // the place in the window; what's before it isn't given away yet
	prev := byte(0)
	for done := 0; done < total && !d.bad; {
		ps := done & 3
		if d.bit(&d.match[state][ps]) == 0 {
			p := &d.literal[prev>>5]
			m := uint32(1)
			if state >= 7 {
				k := w - rep[0] - 1
				if k < 0 {
					k += len(win)
				}
				mb := uint32(win[k])
				for m < 0x100 {
					mb <<= 1
					q := mb & 0x100
					b := d.bit(&p[0x100+q+m])
					m = m<<1 | b
					if q>>8 != b {
						break
					}
				}
			}
			for m < 0x100 {
				m = m<<1 | d.bit(&p[m])
			}
			prev = byte(m)
			win[w] = prev
			w++
			done++
			if w == len(win) {
				put(win)
				w = 0
			}
			switch {
			case state < 4:
				state = 0
			case state < 10:
				state -= 3
			default:
				state -= 6
			}
			continue
		}
		var n int
		if d.bit(&d.rep[state]) == 0 {
			n = d.length(&d.lenChoice, &d.lenLow, &d.lenMid, &d.lenHigh, ps)
			s := d.tree(d.slot[min(n-2, 3)][:])
			dist := s
			if s >= 4 {
				k := s>>1 - 1
				dist = (2 | s&1) << k
				if s < 14 {
					dist += d.reverse(d.special[dist-s:], k)
				} else {
					dist += d.direct(k-4) << 4
					dist += d.reverse(d.align[:], 4)
				}
			}
			rep = [4]int{int(dist), rep[0], rep[1], rep[2]}
			if state < 7 {
				state = 7
			} else {
				state = 10
			}
		} else {
			if d.bit(&d.rep0[state]) == 0 {
				if d.bit(&d.longRep0[state][ps]) == 0 {
					n = 1
					if state < 7 {
						state = 9
					} else {
						state = 11
					}
				}
			} else if d.bit(&d.r1[state]) == 0 {
				rep[0], rep[1] = rep[1], rep[0]
			} else if d.bit(&d.r2[state]) == 0 {
				rep[0], rep[1], rep[2] = rep[2], rep[0], rep[1]
			} else {
				rep[0], rep[1], rep[2], rep[3] = rep[3], rep[0], rep[1], rep[2]
			}
			if n == 0 {
				n = d.length(&d.repChoi, &d.repLow, &d.repMid, &d.repHigh, ps)
				if state < 7 {
					state = 8
				} else {
					state = 11
				}
			}
		}
		if rep[0] >= done || rep[0] >= len(win) || n > total-done {
			return errData
		}
		k := w - rep[0] - 1
		if k < 0 {
			k += len(win)
		}
		done += n
		if w+n < len(win) && k+n < len(win) {
			for ; n > 0; n-- {
				win[w] = win[k]
				w++
				k++
			}
			prev = win[w-1]
			continue
		}
		for ; n > 0; n-- {
			prev = win[k]
			win[w] = prev
			if k++; k == len(win) {
				k = 0
			}
			if w++; w == len(win) {
				put(win)
				w = 0
			}
		}
	}
	if d.bad {
		return errData
	}
	put(win[:w])
	return nil
}

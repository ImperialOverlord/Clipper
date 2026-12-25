package main

import (
	"encoding/binary"
	"errors"
	"math/bits"
)

// inflate48 undoes a zlib stream whose size is known, from memory to memory. (compress/flate reads its input a byte at a time through
// an interface and copies its window twice; pictures at up to 90 a second make that the browser overlay's main cost.)
// Tables: the low 10 bits of the input give symbol<<4 | length; longer codes go on, bit by bit, with the canonical counts.
type inflate48 struct {
	lit, dist huff48
	lens      [320]uint8
}

const huffBits48 = 10

type huff48 struct {
	fast  [1 << huffBits48]uint16
	count [16]uint16
	syms  [288]uint16
}

var errInflate48 = errors.New("damaged compressed data")

func (h *huff48) build(lens []uint8) bool {
	h.count = [16]uint16{}
	clear(h.fast[:])
	for _, l := range lens {
		h.count[l]++
	}
	h.count[0] = 0
	left := 1
	var offs, next [16]uint16
	code := 0
	for l := 1; l < 16; l++ {
		left = left<<1 - int(h.count[l])
		if left < 0 { // more codes than fit
			return false
		}
		offs[l] = offs[l-1] + h.count[l-1]
		code = (code + int(h.count[l-1])) << 1
		next[l] = uint16(code)
	}
	for s, l := range lens {
		if l == 0 {
			continue
		}
		h.syms[offs[l]] = uint16(s)
		offs[l]++
		c := next[l]
		next[l]++
		if l <= huffBits48 {
			for i := int(bits.Reverse16(c) >> (16 - l)); i < 1<<huffBits48; i += 1 << l {
				h.fast[i] = uint16(s)<<4 | uint16(l)
			}
		}
	}
	return true
}

// long: a code of more than 10 bits (0 length: none such)
func (h *huff48) long(b uint64) (sym int, n uint) {
	code, first, index := 0, 0, 0
	for l := uint(1); l < 16; l++ {
		code |= int(b & 1)
		b >>= 1
		c := int(h.count[l])
		if code-c < first {
			return int(h.syms[index+code-first]), l
		}
		index += c
		first = (first + c) << 1
		code <<= 1
	}
	return 0, 0
}

var (
	lenBase48  = [32]uint16{3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258}
	lenExtra48 = [32]uint8{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0}
	dstBase48  = [32]uint16{1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577}
	dstExtra48 = [32]uint8{0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13}
	lenOrder48 = [19]uint8{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15}
)

// run fills out exactly; in may be longer than the stream (the checksum follows it, compared here)
func (d *inflate48) run(in, out []byte) error {
	if len(in) < 6 || in[0]&15 != 8 || in[0]>>4 > 7 || in[1]&32 != 0 || (int(in[0])<<8|int(in[1]))%31 != 0 {
		return errInflate48
	}
	p, o := 2, 0
	var acc uint64
	var n uint // bits in acc
	over := 0  // zero bytes added past the end of in
	fill := func() {
		if p+8 <= len(in) {
			acc |= binary.LittleEndian.Uint64(in[p:]) << n
			k := (63 - n) >> 3
			p += int(k)
			n += k * 8
			acc &= 1<<n - 1
			return
		}
		for n <= 55 {
			if p < len(in) {
				acc |= uint64(in[p]) << n
				p++
			} else {
				over++
			}
			n += 8
		}
	}
	take := func(k uint) int {
		v := int(acc & (1<<k - 1))
		acc >>= k
		n -= k
		return v
	}
	for last := false; !last; {
		fill()
		if over > 8 {
			return errInflate48
		}
		last = take(1) == 1
		switch take(2) {
		case 0:
			take(n & 7)
			l := take(16)
			if take(16) != l^0xffff || over*8 > int(n) {
				return errInflate48
			}
			p -= int(n/8) - over // whole bytes read ahead: given back
			acc, n, over = 0, 0, 0
			if l > len(in)-p || l > len(out)-o {
				return errInflate48
			}
			copy(out[o:], in[p:p+l])
			p += l
			o += l
			continue
		case 1:
			for i := range 288 {
				d.lens[i] = [4]uint8{8, 9, 7, 8}[(btoi48(i >= 144))+btoi48(i >= 256)+btoi48(i >= 280)]
			}
			d.lit.build(d.lens[:288])
			for i := range 30 {
				d.lens[i] = 5
			}
			d.dist.build(d.lens[:30])
		case 2:
			nl, nd, nc := take(5)+257, take(5)+1, take(4)+4
			if nl > 286 || nd > 30 {
				return errInflate48
			}
			d.lens = [320]uint8{}
			for i := range nc {
				if n < 3 {
					fill()
				}
				d.lens[lenOrder48[i]] = uint8(take(3))
			}
			if !d.lit.build(d.lens[:19]) {
				return errInflate48
			}
			d.lens = [320]uint8{}
			for i := 0; i < nl+nd; {
				fill()
				e := d.lit.fast[acc&(1<<huffBits48-1)] // (at most 7 bits: always in the table)
				if e == 0 || over > 8 {
					return errInflate48
				}
				take(uint(e & 15))
				s := int(e >> 4)
				if s < 16 {
					d.lens[i] = uint8(s)
					i++
					continue
				}
				v, r := uint8(0), 0
				switch s {
				case 16:
					if i == 0 {
						return errInflate48
					}
					v, r = d.lens[i-1], 3+take(2)
				case 17:
					r = 3 + take(3)
				default:
					r = 11 + take(7)
				}
				if i+r > nl+nd {
					return errInflate48
				}
				for ; r > 0; r-- {
					d.lens[i] = v
					i++
				}
			}
			dl := d.lens[nl : nl+nd]
			if d.lens[256] == 0 || !d.dist.build(dl) || !d.lit.build(d.lens[:nl]) {
				return errInflate48
			}
		default:
			return errInflate48
		}
		for {
			// (at least 56 bits: a length code with its extra bits and a distance code with its take 48 at most)
			if n < 48 {
				if p+8 <= len(in) {
					acc |= binary.LittleEndian.Uint64(in[p:]) << n
					k := (63 - n) >> 3
					p += int(k)
					n += k * 8
					acc &= 1<<n - 1
				} else {
					fill()
					if over > 16 {
						return errInflate48
					}
				}
			}
			e := uint(d.lit.fast[acc&(1<<huffBits48-1)])
			s, l := int(e>>4), e&15
			if l == 0 {
				if s, l = d.lit.long(acc); l == 0 {
					return errInflate48
				}
			}
			acc >>= l
			n -= l
			if s < 256 {
				if o >= len(out) {
					return errInflate48
				}
				out[o] = uint8(s)
				o++
				continue
			}
			if s == 256 {
				break
			}
			if s -= 257; s > 28 {
				return errInflate48
			}
			x := uint(lenExtra48[s])
			length := int(lenBase48[s]) + int(acc&(1<<x-1))
			acc >>= x
			n -= x
			e = uint(d.dist.fast[acc&(1<<huffBits48-1)])
			s, l = int(e>>4), e&15
			if l == 0 {
				if s, l = d.dist.long(acc); l == 0 {
					return errInflate48
				}
			}
			acc >>= l
			n -= l
			x = uint(dstExtra48[s&31])
			dist := int(dstBase48[s&31]) + int(acc&(1<<x-1))
			acc >>= x
			n -= x
			if dist > o || length > len(out)-o {
				return errInflate48
			}
			if dist >= length {
				copy(out[o:o+length], out[o-dist:])
				o += length
			} else { // it repeats itself: each copy doubles what there is to copy
				end := o + length
				for from := o - dist; o < end; {
					o += copy(out[o:end], out[from:o])
				}
			}
		}
	}
	if over*8 > int(n) || o != len(out) {
		return errInflate48
	}
	p -= int(n/8) - over
	if len(in)-p < 4 || adler48(out) != binary.BigEndian.Uint32(in[p:]) {
		return errInflate48
	}
	return nil
}

func btoi48(b bool) int {
	if b {
		return 1
	}
	return 0
}

func adler48(p []byte) uint32 {
	a, b := uint32(1), uint32(0)
	for len(p) > 0 {
		q := p[:min(len(p), 5552)]
		p = p[len(q):]
		for len(q) >= 4 {
			a += uint32(q[0])
			b += a
			a += uint32(q[1])
			b += a
			a += uint32(q[2])
			b += a
			a += uint32(q[3])
			b += a
			q = q[4:]
		}
		for _, x := range q {
			a += uint32(x)
			b += a
		}
		a %= 65521
		b %= 65521
	}
	return b<<16 | a
}

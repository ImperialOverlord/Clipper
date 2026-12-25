package main

import "unsafe"

// Putting pictures together row by row: premultiplied BGRA pixels, two channels at a time in plain Go, four pixels at a time where the
// processor can (blit488_amd64.s). Both give the same bytes.

func px488(b []byte, off, n int) []uint32 {
	if n <= 0 {
		return nil
	}
	_ = b[off+4*n-1]
	return unsafe.Slice((*uint32)(unsafe.Pointer(&b[off])), n)
}

// wide: how many of n go through the four-at-a-time loops (0 on other processors)
func many488(n int) int {
	if wide488 == 0 {
		return 0
	}
	return n &^ (wide488 - 1)
}

func over1(d, s, ga uint32) uint32 {
	if s == 0 {
		return d
	}
	if ga < 256 { // the piece faded as a whole
		s = ((s&0x00FF00FF)*ga+0x00800080)>>8&0x00FF00FF | ((s>>8&0x00FF00FF)*ga+0x00800080)&0xFF00FF00
	}
	a := s >> 24
	if a == 0 {
		return d
	}
	if a == 255 {
		return s
	}
	inv := 256 - a - a>>7
	rb := ((d&0x00FF00FF)*inv+0x00800080)>>8&0x00FF00FF + s&0x00FF00FF
	ag := ((d>>8&0x00FF00FF)*inv+0x00800080)>>8&0x00FF00FF + s>>8&0x00FF00FF
	return sat488(rb) | sat488(ag)<<8
}

// sat488: two sums that may have gone past 255
func sat488(v uint32) uint32 {
	if v&0x01000100 != 0 {
		if v&0x0100 != 0 {
			v = v&^0x1FF | 0xFF
		}
		if v&0x01000000 != 0 {
			v = v&^0x1FF0000 | 0xFF0000
		}
	}
	return v
}

// overRow draws src over dst, faded by ga/256.
func overRow(dst, src []uint32, ga uint32) {
	n := min(len(dst), len(src))
	m := many488(n)
	if m > 0 {
		over4(&dst[0], &src[0], m, int(ga))
	}
	for i := m; i < n; i++ {
		dst[i] = over1(dst[i], src[i], ga)
	}
}

// dimRow: dst = src's colours * k/256
func dimRow(dst, src []uint32, k uint32) {
	n := min(len(dst), len(src))
	m := many488(n)
	if m > 0 {
		dim4(&dst[0], &src[0], m, int(k))
	}
	for i := m; i < n; i++ {
		v := src[i]
		dst[i] = (v&0x00FF00FF)*k>>8&0x00FF00FF | (v&0xFF00)*k>>8&0xFF00 | v&0xFF000000
	}
}

// mixRow: dst = a -> b by k/256
func mixRow(dst, a, b []uint32, k uint32) {
	n := min(len(dst), len(a), len(b))
	m := many488(n)
	if m > 0 {
		mix4(&dst[0], &a[0], &b[0], m, int(k))
	}
	for i := m; i < n; i++ {
		dst[i] = mix32(a[i], b[i], k)
	}
}

// scaleRow: each pixel between four, xs[i] and its right neighbour in the rows r0 and r1; wt holds 256-t and t for every column.
func scaleRow(dst, r0, r1 []uint32, xs []int32, wt [][8]uint16, ty int) {
	if len(xs) == 0 {
		return
	}
	scale1(&dst[:len(xs)][0], &r0[0], &r1[0], &xs[0], &wt[:len(xs)][0], len(xs), ty)
}
func scaleGo(dst []uint32, r0, r1 *uint32, xs []int32, wt [][8]uint16, ty int) {
	at := func(r *uint32, i int32) uint32 { return *(*uint32)(unsafe.Add(unsafe.Pointer(r), int(i)*4)) }
	for i, x := range xs {
		t := uint32(wt[i][4])
		dst[i] = mix32(mix32(at(r0, x), at(r0, x+1), t), mix32(at(r1, x), at(r1, x+1), t), uint32(ty))
	}
}

// zeroRun: how many zeros v starts with
func zeroRun(v []float32) int {
	n := 0
	if len(v) >= 8 {
		n = zeros4(&v[0], len(v))
	}
	for n < len(v) && v[n] == 0 {
		n++
	}
	return n
}

// paintRow: every pixel of dst -> the opaque colour col by ai/256
func paintRow(dst []uint32, col uint32, ai int) {
	n := len(dst)
	m := many488(n)
	if m > 0 {
		paint4(&dst[0], m, col, ai)
	}
	for i := m; i < n; i++ {
		dst[i] = paint1(dst[i], col, uint32(ai))
	}
}
func paint1(d, col, ai uint32) uint32 {
	if ai >= 255 {
		return col
	}
	rb := ((d&0x00FF00FF)*(256-ai) + (col&0x00FF00FF)*ai) >> 8 & 0x00FF00FF
	ag := ((d>>8&0x00FF00FF)*(256-ai) + (col>>8&0x00FF00FF)*ai) & 0xFF00FF00
	return rb | ag
}

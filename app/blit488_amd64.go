package main

// The same sums as over1, dim1, mix32, scaleRow's and paint1 in blit488.go, n pixels at once; all but scale1 take multiples of four.

//go:noescape
func over4(dst, src *uint32, n, ga int)

//go:noescape
func dim4(dst, src *uint32, n, k int)

//go:noescape
func mix4(dst, a, b *uint32, n, k int)

//go:noescape
func scale1(dst, r0, r1 *uint32, xs *int32, wt *[8]uint16, n, ty int)

//go:noescape
func paint4(dst *uint32, n int, col uint32, ai int)

//go:noescape
func zeros4(v *float32, n int) int

//go:noescape
func box1(dst, a, b *uint32, n int, s *boxState18)

//go:noescape
func cols4(dst *uint32, sum *uint64, l, r, next *uint32, n int, k *colState18)

const wide488 = 4

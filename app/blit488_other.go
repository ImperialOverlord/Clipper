//go:build !amd64

package main

import "unsafe"

func over4(dst, src *uint32, n, ga int)             {}
func dim4(dst, src *uint32, n, k int)               {}
func mix4(dst, a, b *uint32, n, k int)              {}
func paint4(dst *uint32, n int, col uint32, ai int) {}
func scale1(dst, r0, r1 *uint32, xs *int32, wt *[8]uint16, n, ty int) {
	scaleGo(unsafe.Slice(dst, n), r0, r1, unsafe.Slice(xs, n), unsafe.Slice(wt, n), ty)
}

func box1(dst, a, b *uint32, n int, s *boxState18)                             {}
func cols4(dst *uint32, sum *uint64, l, r, next *uint32, n int, k *colState18) {}
func zeros4(v *float32, n int) int                                             { return 0 }

const wide488 = 0

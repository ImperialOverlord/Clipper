package main

// gaussianSpan processes multiples of four RGB pixels with valid halos on both sides.
//
//go:noescape
func gaussianSpan(src, dst, weights *float32, stride, n, pixels int) bool

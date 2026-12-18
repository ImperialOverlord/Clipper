//go:build !amd64

package main

func gaussianSpan(src, dst, weights *float32, stride, n, pixels int) bool { return false }

//go:build !windows

package main

func gpuFrost(v []float32, w, h, n int, wt [13]float32) bool { return false }
func releaseGlassGPU()                                       {}

//go:build !windows

package main

func gpuWipe(out, a, b []byte, w, h int, s, nx, ny, sc, env, kk float64, dark bool, acc, core mCol) bool {
	return false
}
func gpuFrost(v []float32, w, h, n int, wt [13]float32) bool { return false }
func releaseGlassGPU()                                       {}

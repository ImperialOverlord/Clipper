//go:build !windows

package main

type screen488 struct{}

func (a *appUI) gpuScreen(string, rect) bool { return false }
func (a *appUI) screenTick()                 {}
func (a *appUI) screenWatch488(uint32)       {}
func (a *appUI) unloadPage488(int) {
	a.u.eng.releaseFrames()
	trimMemory488()
}

//go:build !windows

package main

type screen488 struct{}

func (a *appUI) catchUp488(f *Frame) *Frame { return f }
func (a *appUI) screenSeq488() uint32       { return 0 }
func (a *appUI) monitorRate488() int        { return 60000 }

func (a *appUI) gpuScreen(string, rect) bool { return false }
func (a *appUI) screenTick()                 {}
func (a *appUI) screenWatch488(uint32)       {}
func (a *appUI) unloadPage488(int) {
	a.u.eng.releaseFrames()
	trimMemory488()
}
func (e *Engine) ringSkip488() {}

func (a *appUI) fillSurfaces([]uint32, int, int) {}

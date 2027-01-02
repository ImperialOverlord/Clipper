//go:build !windows

package main

type watch482 struct {
	path  string
	clips bool
}
type binWatch struct{}
type clipsPlay488 struct{}

func (*appUI) clipsSolo(EdState) bool                           { return false }
func (*appUI) clipsView(*mCanvas, rect, EdState) bool           { return false }
func (*appUI) clipsPlaying() bool                               { return false }
func (*appUI) clipsPos() float64                                { return 0 }
func (*appUI) clipsZoom() float64                               { return 1 }
func (*appUI) clipsSync()                                       {}
func (*appUI) clipsLeave()                                      {}
func (*appUI) clipsToggle()                                     {}
func (*appUI) clipsStep(int)                                    {}
func (*appUI) clipsSeek(float64, float64, bool)                 {}
func (*appUI) clipsGrab()                                       {}
func (*appUI) clipsDrop(float64, float64)                       {}
func (*appUI) clipsSpeed(float64)                               {}
func (*appUI) clipsMuted() bool                                 { return false }
func (*appUI) clipsMute()                                       {}
func (*appUI) clipsStrip(*mCanvas, rect, string) (uint64, bool) { return 0, false }

type trimJob482 struct{}

func (*appUI) watchTick()               {}
func (*appUI) watchKey(event) bool      { return false }
func (*appUI) watchWheel(event) bool    { return false }
func (*appUI) watchDraw(*mCanvas, rect) {}
func (*appUI) closeWatch()              {}
func (a *appUI) openWatch(path string) {
	if path != "" {
		a.u.eng.Click(IDL_OPEN)
	}
}
func (*appUI) beginRename(string) {}

type sceneEditor struct{ anim bool }

func (*sceneEditor) toolbar(*appUI, *mCanvas, *rect, EdState)     {}
func (*sceneEditor) paint(*appUI, *mCanvas, string, rect, *Frame) {}

func liveLayersOn48() bool { return false }
func keepWeb48()           {}

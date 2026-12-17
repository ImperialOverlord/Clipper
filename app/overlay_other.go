//go:build !windows

package main

type watch482 struct{ path string }
type trimJob482 struct{}

func (*appUI) watchTick()               {}
func (*appUI) watchKey(event) bool      { return false }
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
func (*sceneEditor) desktop(_ *UI, _ rect, f *Frame) *Frame       { return f }
func (*sceneEditor) paint(*appUI, *mCanvas, string, rect, *Frame) {}

func liveLayersOn48() bool { return false }

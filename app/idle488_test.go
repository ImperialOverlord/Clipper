//go:build !windows

package main

import (
	"testing"
	"time"
)

// TestIdleQuiet: with nothing happening, the UI stops asking for frames (each page, buffer off)
func TestIdleQuiet(t *testing.T) {
	const w, h = 1600, 950
	e := newEngine(nil)
	sample(e)
	e.st.misc = Misc{} // buffer off, not recording, nothing blending
	for i := range e.st.q.Items {
		e.st.q.Items[i].St = 2
	}
	u := newUI(e, defaultSettings())
	u.fontR = loadFont("/tmp/fonts/regular.ttf")
	u.fontB = loadFont("/tmp/fonts/bold.ttf")
	if u.fontR == nil {
		t.Skip("no fonts")
	}
	u.s = 1
	c := newCanvas(w, h, make([]byte, w*h*4))
	for _, p := range []int{pageClips, pageLibrary, pageRecording, pageThemes, pageSettings} {
		u.ui.goPage(p)
		for i := 0; i < 400; i++ { // settle, warm-up included
			u.frame(c, .05)
		}
		busy, dirty := 0, 0
		ids := map[string]int{}
		for i := 0; i < 100; i++ {
			before := map[string]uint64{}
			for k, v := range u.prevItems {
				before[k] = v.h
			}
			d := u.frame(c, .05)
			for k, v := range u.prevItems {
				if before[k] != v.h {
					ids[k]++
				}
			}
			if u.busy {
				busy++
			}
			if len(d) > 0 {
				dirty++
			}
		}
		_ = time.Now
		t.Logf("page %d: busy %d/100, repainted %d/100 %v", p, busy, dirty, ids)
	}
}

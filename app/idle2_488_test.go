//go:build !windows

package main

import (
	"testing"
	"time"
)

// TestIdleCost: what an idle wake costs once everything has settled (warm-up must finish and stop)
func TestIdleCost(t *testing.T) {
	const w, h = 1600, 950
	e := newEngine(nil)
	sample(e)
	e.st.misc = Misc{}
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
	u.lastInput = time.Now().Add(-time.Hour)
	for i := 0; i < 600; i++ {
		u.frame(c, .25)
	}
	var total time.Duration
	for i := 0; i < 40; i++ {
		t0 := time.Now()
		u.frame(c, .25)
		total += time.Since(t0)
	}
	n := 0
	for k := range u.warm {
		_ = k
		n++
	}
	t.Logf("idle frame avg %v, warm entries %d, scratch kept %v", total/40, n, u.scratch != nil)
}

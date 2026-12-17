//go:build !windows

package main

import (
	"sort"
	"testing"
	"time"
)

// the screen view's picture is asked for at one size only - pages warmed up out of sight never change it (they made the
// preview flick between a too big and a too small picture)
func TestScreenWantStable488(t *testing.T) {
	const w, h = 1600, 950
	e := newEngine(nil)
	sample(e)
	u := newUI(e, defaultSettings())
	u.fontR = loadFont("/tmp/fonts/regular.ttf")
	u.fontB = loadFont("/tmp/fonts/bold.ttf")
	if u.fontR == nil {
		t.Skip("no fonts")
	}
	u.s = 1
	u.ui.capOn = true
	e.frameHook = nil // (the real request path)
	c := newCanvas(w, h, make([]byte, w*h*4))
	u.page = pageHome
	seen := map[uint64]int{}
	warmed := 0
	for i := 0; i < 400; i++ {
		u.lastInput = time.Now().Add(-time.Minute) // (idle: pages are warmed up in the background)
		u.frame(c, .016)
		if u.warm != nil {
			warmed = len(u.warm)
		}
		if v := e.want[2].Load(); v != 0 {
			seen[v]++
		}
	}
	t.Logf("sizes asked for: %d  (pages warmed: %d)", len(seen), warmed)
	if len(seen) > 1 {
		t.Fatalf("the live picture was asked for at %d sizes: %v", len(seen), seen)
	}
}

// the screen view at 60 fps through the window's own drawing (no swap chain): each new picture costs well under a frame
func TestScreenFrameCost488(t *testing.T) {
	const w, h = 1600, 950
	e := newEngine(nil)
	sample(e)
	u := newUI(e, defaultSettings())
	u.fontR = loadFont("/tmp/fonts/regular.ttf")
	u.fontB = loadFont("/tmp/fonts/bold.ttf")
	if u.fontR == nil {
		t.Skip("no fonts")
	}
	u.s = 1
	u.ui.capOn = true
	u.ui.askLive, u.dialog, u.set.SetupPending, u.set.InlineLive = false, nil, false, "no" // (only the screen view is measured)
	u.page = pageHome
	var seq uint32
	pics := map[int][]byte{}
	e.frameHook = func(slot, fw, fh int) *Frame { // (a new picture each frame, as the engine's: made outside the timing)
		if slot != 2 || fw < 8 || fh < 8 {
			return nil
		}
		seq++
		k := fw<<16 | fh
		if pics[k] == nil {
			pics[k] = make([]byte, fw*fh*4)
		}
		return &Frame{W: fw, H: fh, Seq: seq, Pix: pics[k]}
	}
	c := newCanvas(w, h, make([]byte, w*h*4))
	for i := 0; i < 30; i++ {
		u.frame(c, .016)
	}
	var ts []float64
	for i := 0; i < 120; i++ {
		u.lastInput = time.Now()
		t0 := time.Now()
		u.frame(c, .016)
		ts = append(ts, float64(time.Since(t0).Microseconds())/1000)
	}
	sort.Float64s(ts)
	t.Logf("frame with a new screen picture: p50 %.2f ms  p95 %.2f ms  max %.2f ms", ts[len(ts)/2], ts[len(ts)*95/100], ts[len(ts)-1])
	if ts[len(ts)*95/100] > 12 {
		t.Fatalf("too slow for 60 fps: p95 %.2f ms", ts[len(ts)*95/100])
	}
}

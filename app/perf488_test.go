//go:build !windows

package main

import (
	"sort"
	"testing"
	"time"
)

// TestMenuFrameCost times menu, dropdown and big-button frames (the release keeps every one well under a 60 Hz frame).
func TestMenuFrameCost(t *testing.T) {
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
	c := newCanvas(w, h, make([]byte, w*h*4))
	u.page = pageRecording
	for i := 0; i < 30; i++ {
		u.frame(c, .016)
	}
	run := func(name string, n int) {
		var ts []float64
		for i := 0; i < n; i++ {
			u.lastInput = time.Now() // (no idle warm-up inside the timing)
			t0 := time.Now()
			u.frame(c, .016)
			ts = append(ts, float64(time.Since(t0).Microseconds())/1000)
		}
		first := ts[0]
		sort.Float64s(ts)
		t.Logf("%-10s first %.2f", name, first)
		t.Logf("%-10s p50 %.2f ms  p95 %.2f ms  max %.2f ms", name, ts[len(ts)/2], ts[len(ts)*95/100], ts[len(ts)-1])
	}
	opts := make([]string, 24)
	for i := range opts {
		opts[i] = "Option number " + itoa(i)
	}
	u.mx, u.my = 400, 300
	u.openPopup(&popup{id: "perf", r: rect{380, 280, 260, 36}, opts: opts, sel: 3, speed: 2.2})
	run("dropdown", 90)
	u.closePopup()
	run("close", 40)
	u.openPopup(&popup{id: "ctx", at: mPt{X: 700, Y: 400}, opts: opts[:9], sel: -1, speed: 1})
	run("context", 90)
	u.closePopup()
	run("close2", 40)
}

// TestTabSpam times switching tabs on every frame (spam clicks), with the page animation interrupted each time.
func TestTabSpam(t *testing.T) {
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
	c := newCanvas(w, h, make([]byte, w*h*4))
	for i := 0; i < 20; i++ {
		u.frame(c, .016)
	}
	pages := []int{pageClips, pageLibrary, pageRecording, pageThemes, pageSettings, pageLive}
	for round := 0; round < 2; round++ {
		var ts []float64
		for i := 0; i < 36; i++ {
			u.lastInput = time.Now()
			t0 := time.Now()
			u.ui.goPage(pages[i%len(pages)])
			u.frame(c, .016)
			ts = append(ts, float64(time.Since(t0).Microseconds())/1000)
		}
		sort.Float64s(ts)
		t.Logf("round %d switch+frame p50 %.1f ms  p95 %.1f ms  max %.1f ms", round, ts[len(ts)/2], ts[len(ts)*95/100], ts[len(ts)-1])
	}
}

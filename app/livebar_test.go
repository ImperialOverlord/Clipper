package main

import (
	"math"
	"testing"
)

// The live view's bar: read as the engine says it, gliding, never emptying, stretches that meet become one
func TestLiveBar(t *testing.T) {
	for v, n := range map[string]int{"": 0, "0-0": 1, "0-1000*": 1, "0-253,500-748*": 2, "5": 0, "0-20,10-30": 0, "3-1": 0, "0-1001": 0, "a-b": 0, "0-5,": 0} {
		if o := madeRanges(v); len(o) != n {
			t.Fatal(v, o)
		}
	}
	var l liveBarCtl
	go_ := func(v string, n int) {
		for range n {
			was := append([]madeRange(nil), l.shown...)
			l.step(madeRanges(v), 1./60)
			for _, w := range was { // (what was filled stays filled)
				in := false
				for _, r := range l.shown {
					in = in || r.a <= w.a+.002 && r.b >= w.b-.002
				}
				if !in && w.b > w.a {
					t.Fatal(v, was, l.shown)
				}
			}
		}
	}
	end := func(i int, want float64) {
		t.Helper()
		if math.Abs(l.shown[i].b-want) > 1e-6 {
			t.Fatal(l.shown, want)
		}
	}
	go_("0-250*,500-740", 120)
	end(0, .25)
	end(1, .74)
	go_("0-500,500-900*", 120)
	go_("0-900*", 1) // met: nothing to fill twice
	end(0, .9)
	go_("0-1000*", 200)
	end(0, 1)
	l.step(madeRanges("0-0"), 1./60) // the export starts: from the beginning
	end(0, 0)
}

// ... and drawn: filled where it's made, empty between, the dot on the picture's stretch
func TestLiveBarDrawn(t *testing.T) {
	u, c, _ := qualityUI(t)
	st := u.eng.st
	u.page, u.set.Glass.InlineBar = pageLive, false
	st.q.Items = []QItem{{ID: 7, Path: `C:\clip.mkv`, St: 1, Blur: 1, Prog: .5, Made: "0-250,500-750*"}}
	for range 90 {
		u.full = true
		u.frame(c, 1./60)
	}
	shot(t, c, "livebar")
	var bar rect
	if m, ok := u.prevItems["scanbar"]; ok {
		bar = m.r
	}
	if bar.w < 200*u.s {
		t.Fatal("no bar ", bar)
	}
	lum := func(k float64) int {
		i := (int(bar.cy())*c.W + int(bar.x+1+k*(bar.w-2))) * 4
		return int(c.Pix[i]) + int(c.Pix[i+1]) + int(c.Pix[i+2])
	}
	if lum(.1) < lum(.4)+100 || lum(.6) < lum(.4)+100 || lum(.9) > lum(.4)+30 {
		t.Fatal(lum(.1), lum(.4), lum(.6), lum(.9))
	}
}

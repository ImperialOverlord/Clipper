package main

import (
	"math"
	"testing"
)

// the highlight draws the same way at every refresh rate, sets off at once and never overshoots
func TestRowGlow(t *testing.T) {
	run := func(hz float64) (o []float64) {
		g := rowGlow{moved: true}
		g.a = 1
		for i := 1; i <= int(hz/4); i++ {
			g.step(100, true, 1/hz, 1)
			if i%int(hz/60) == 0 {
				o = append(o, g.y)
			}
		}
		return
	}
	a := run(60)
	for _, hz := range []float64{120, 240, 360, 960} {
		for i, v := range run(hz) {
			if math.Abs(v-a[i]) > .01 {
				t.Fatal(hz, i, v, a[i])
			}
		}
	}
	if a[0] < 35 || a[5] < 95 || a[len(a)-1] != 100 && a[len(a)-1] < 99.9 {
		t.Fatal(a)
	}
	var g rowGlow
	if g.step(64, true, .05, 1); g.y != 64 || g.a <= 0 {
		t.Fatal("not where the pointer came in:", g)
	}
	for g.step(64, true, 1./360, 1) {
	}
	if g.step(96, true, .05, 1); g.y > 75 { // (after a sleep: the first step is a small one)
		t.Fatal("jumped:", g.y)
	}
	if g.step(128, true, .01, 0); g.y != 128 { // animations off
		t.Fatal(g)
	}
}

// in a real dropdown: one highlight, on its way between two rows, then on the pointer's
func TestMenuGlides(t *testing.T) {
	u, c := ui32(t)
	if u.fontR == nil {
		u.fontR = loadFont("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
		u.fontB = u.fontR
	}
	u.set.SetupPending, u.set.InlineLive = false, "no"
	u.openPopup(&popup{id: "x", r: rect{300, 200, 220, 34}, opts: []string{"a", "b", "c", "d", "e", "f"}, sel: 0})
	for i := 0; i < 60; i++ {
		u.frame(c, 1./60)
	}
	p := u.pop
	at := func(i float64) event { return event{k: evMove, x: p.box.cx(), y: p.box.y + 6*u.s + (i+.5)*32*u.s} }
	u.events = []event{at(0)}
	for i := 0; i < 20; i++ {
		u.frame(c, 1./360)
	}
	if p.glow.y != 0 {
		t.Fatal(p.glow)
	}
	u.events = []event{at(4)}
	last := 0.
	for i := 0; i < 60; i++ {
		u.frame(c, 1./360)
		if p.glow.y < last || p.glow.y > 4 || i == 0 && p.glow.y <= 0 {
			t.Fatal(i, p.glow, last)
		}
		last = p.glow.y
	}
	if last < 3.98 {
		t.Fatal("not there after a sixth of a second:", last)
	}
}

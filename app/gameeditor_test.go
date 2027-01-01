//go:build !windows

package main

import (
	"math"
	"testing"
)

// Library, Game folders…: the button that opens it goes on moving behind it until it's still, and only then is the page behind left alone;
// shut again it's drawn as it is, with nothing in one frame
func TestGameEditorButton18(t *testing.T) {
	u, c := testUI18(t, pageLibrary, 1300, 800)
	var b rect
	for _, h := range u.prevHits {
		if h.id == "lib:games" {
			b = h.r
		}
	}
	if b.w == 0 {
		t.Fatal("no button")
	}
	x, y := b.cx(), b.y+3
	at := func(f func(e event)) { f(event{x: x, y: y}) }
	at(func(e event) { e.k = evMove; u.events = append(u.events, e) })
	for i := 0; i < 60; i++ {
		u.frame(c, 1.0/120)
	}
	at(func(e event) {
		e.k = evDown
		u.events = append(u.events, e)
		e.k = evUp
		u.events = append(u.events, e)
	})
	shot := func() []byte {
		var out []byte
		for j := int(b.y); j < int(b.y+b.h); j++ {
			o := (j*c.W + int(b.x)) * 4
			out = append(out, c.Pix[o:o+int(b.w)*4]...)
		}
		return out
	}
	step := func(n int) (most, last float64, frozenAt int) {
		was := shot()
		frozenAt = -1
		for i := 0; i < n; i++ {
			u.frame(c, 1.0/120)
			now := shot()
			d := 0.
			for k := range now {
				d += math.Abs(float64(now[k]) - float64(was[k]))
			}
			d /= float64(len(now))
			if most = math.Max(most, d); d > .02 {
				last = float64(i) / 120
			}
			was = now
			if frozenAt < 0 && u.frozen.on(u) {
				frozenAt = i
			}
		}
		return
	}
	most, last, frozenAt := step(300)
	if !u.tools.libraryEditor || frozenAt < 0 {
		t.Fatal("the menu isn't up, or the page behind it is drawn for ever", u.tools.libraryEditor, frozenAt)
	}
	if last*120 < 12 || last*120 > float64(frozenAt)+1 {
		t.Fatalf("the button moved until %.2f s, left alone from %.2f s", last, float64(frozenAt)/120)
	}
	t.Logf("open: at most %.1f levels a frame, still after %.2f s, left alone from %.2f s", most, last, float64(frozenAt)/120)
	u.mx, u.my = 5, 795
	u.closeGameEditor()
	most, last, _ = step(200)
	t.Logf("shut: at most %.1f levels a frame, still after %.2f s", most, last)
	if most > 14 {
		t.Fatalf("a jump of %.1f levels in one frame", most)
	}
}

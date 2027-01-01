//go:build !windows

package main

import (
	"math"
	"slices"
	"testing"
)

func pageUI18(t *testing.T, page, w, h int) (*UI, *mCanvas, func(int)) {
	u, _ := ui32(t)
	sample(u.eng)
	u.set.SetupPending, u.set.InlineLive = false, "no"
	u.page = page
	u.eng.st.misc.Clip, u.eng.st.misc.Rec = 1, 0
	c := newCanvas(w, h, make([]byte, w*h*4))
	run := func(n int) {
		for range n {
			u.frame(c, 1./120)
		}
	}
	run(240)
	return u, c, run
}

func markOf(u *UI, id string) (rect, bool) {
	it, ok := u.prevItems[id]
	return it.r, ok
}

// Home: the panel begins and ends exactly where the screen view does, both inside the window, at any size
func TestHomeLinesUp18(t *testing.T) {
	for _, z := range [][2]int{{900, 600}, {1280, 720}, {1920, 1032}, {2560, 1400}, {3440, 1400}} {
		u, _, _ := pageUI18(t, pageHome, z[0], z[1])
		v, ok := markOf(u, "home:screen")
		p, ok2 := markOf(u, "home:panel")
		if !ok || !ok2 || v.y != p.y || math.Abs(v.y+v.h-p.y-p.h) > .01 || v.x+v.w >= p.x || p.x-v.x-v.w > 20*u.s || p.x+p.w > float64(z[0]) || p.y+p.h > float64(z[1]) {
			t.Error(z, "view", v, "panel", p)
		}
		if l := v.x - (float64(z[0]) - p.x - p.w); math.Abs(l) > 1.5 {
			t.Error(z, "not in the middle:", l)
		}
		if _, there := markOf(u, "listcard"); there {
			t.Error("the clips are on Home")
		}
	}
}

func TestSaveClipWhite18(t *testing.T) {
	u, c, run := pageUI18(t, pageHome, 1920, 1032)
	r, ok := hitOf(u, "home:clip")
	if !ok {
		t.Fatal("no button")
	}
	at := func(on int) []byte {
		k := u.eng.st.ctl[IDC_CLIP]
		k.E = on
		u.eng.st.ctl[IDC_CLIP] = k
		run(120)
		o := (int(r.y+r.h*.8)*c.W + int(r.x+r.w*.2)) * 4
		return slices.Clone(c.Pix[o : o+3])
	}
	if p := at(1); p[0] < 250 || p[1] < 250 || p[2] < 250 {
		t.Error("not white with the buffer on:", p)
	}
	if p := at(0); p[0] > 60 {
		t.Error("white with the buffer off:", p)
	}
}

// The strip's pill: it sets off in the frame after the click (the engine hasn't answered), its leading edge first, and ends on the card
func TestStripPill18(t *testing.T) {
	u, _, run := pageUI18(t, pageClips, 1920, 1032)
	q := &u.eng.st.q
	to := q.Items[len(q.Items)-1].ID
	if len(q.Sel) != 1 || q.Sel[0] == to {
		t.Fatal("picked:", q.Sel)
	}
	card, _ := hitOf(u, "q:"+itoa(to))
	was := u.ui.strip.at
	if was.w < 1 || card.x >= was.x {
		t.Fatal(was, card)
	}
	u.events = []event{{k: evDown, x: card.cx(), y: card.cy()}}
	run(1)
	u.events = []event{{k: evUp, x: card.cx(), y: card.cy()}}
	run(1)
	run(4)
	p := u.ui.strip.at
	if p.x >= was.x || p.w <= was.w || p.h >= was.h {
		t.Error("not on its way, stretched:", was, p)
	}
	last := p.x
	for range 60 {
		run(1)
		if p = u.ui.strip.at; p.x > last+.01 {
			t.Fatal("back:", last, p.x)
		}
		last = p.x
	}
	if math.Abs(p.x-card.x) > .6 || math.Abs(p.w-card.w) > .6 {
		t.Error("ends at", p, "not", card)
	}
	q.Sel = []int{to} // (the engine's answer changes nothing any more)
	run(1)
	if u.ui.strip.at != p {
		t.Error("moved by the answer")
	}
}

// The playhead is where the pointer is in every frame of a drag, and nothing but it and its time is drawn again
func TestPlayheadDrag18(t *testing.T) {
	u, c, run := pageUI18(t, pageClips, 1920, 1032)
	r, _ := hitOf(u, "timeline")
	u.events = []event{{k: evDown, x: r.x + 200, y: r.cy()}}
	run(2)
	dur := u.eng.st.ed.Dur
	for i := range 40 {
		x := r.x + 200 + float64(i)*7.3
		u.events = []event{{k: evMove, x: x, y: r.cy()}}
		area := 0.
		for _, d := range u.frame(c, 1./360) {
			area += d.w * d.h
		}
		if want := (x - r.x) / r.w * dur; math.Abs(u.ui.seekT-want) > 1e-6 {
			t.Fatal("at", u.ui.seekT, "not", want)
		}
		if h, _ := markOf(u, "timeline:head"); math.Abs(h.cx()-x) > 1e-6 {
			t.Fatal("drawn at", h.cx(), "not", x)
		}
		if i > 2 && area > r.w*r.h*.5 {
			t.Fatal("drawn again:", area, "of", r.w*r.h)
		}
	}
	u.events = []event{{k: evUp, x: r.x + 480, y: r.cy()}}
	run(1)
}

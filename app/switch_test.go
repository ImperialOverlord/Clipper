package main

import (
	"math"
	"testing"
)

func switchUI(t *testing.T) (*UI, *mCanvas, func(n int, ev ...event)) {
	u, c, _ := qualityUI(t)
	st := u.eng.st
	st.ctl[IDC_CHAIN] = Ctl{I: IDC_CHAIN, E: 1, C: "k", T: "Config chain", K: 1}
	st.ctl[IDC_CHAINLIST] = Ctl{I: IDC_CHAINLIST, E: 1, C: "e"}
	for _, id := range []int{IDC_TURBO, IDC_AV1, IDC_NOWDATE, IDC_DELORIG, IDE_K4, IDE_COPY, IDE_FTON} {
		st.ctl[id] = Ctl{I: id, E: 1, C: "k", T: "Switch", K: 1}
	}
	u.set.Folds = map[string]bool{"more": true, "file": true}
	run := func(n int, ev ...event) {
		for i := range n {
			if i == 0 && len(ev) > 0 {
				u.events = ev
			}
			u.full = true
			u.frame(c, 1./60)
			engineNow(u)
		}
	}
	run(90)
	return u, c, run
}

// A switch is flipped by the switch, never by its name
func TestSwitchOnlyItself(t *testing.T) {
	for _, id := range []int{IDC_AUTOCFG, IDC_AUTO, IDC_TURBO, IDC_CHAIN, IDC_AV1} {
		u, _, run := switchUI(t)
		if id == IDC_CHAIN || id == IDC_AV1 {
			u.scroll["insp"].target = u.scroll["insp"].max
			run(90)
		}
		key := "c" + itoa(id)
		name, _ := hitOf(u, key+"#name")
		sw, _ := hitOf(u, key)
		if math.Abs(sw.w-44*u.s) > .01 || math.Abs(sw.h-27*u.s) > .01 || name.w < 100*u.s {
			t.Fatal(id, sw, name)
		}
		on := func() int { return u.eng.st.ctl[id].K }
		was := on()
		for x := sw.x + sw.w + 1; x < name.x+name.w; x += 7 {
			run(2, event{k: evMove, x: x, y: sw.cy()}, event{k: evDown, x: x, y: sw.cy()})
			run(2, event{k: evUp, x: x, y: sw.cy()})
			if on() != was {
				t.Fatal(id, " flipped by its name at ", x)
			}
		}
		run(2, event{k: evMove, x: sw.cx(), y: sw.cy()}, event{k: evDown, x: sw.cx(), y: sw.cy()})
		run(2, event{k: evUp, x: sw.cx(), y: sw.cy()})
		if on() == was {
			t.Fatal(id, " doesn't flip")
		}
	}
}

// The glow of a pressed switch is whole: round to the panel's edge on the left, and above, whatever is there
func TestSwitchGlowWhole(t *testing.T) {
	for _, id := range []int{IDC_AUTOCFG, IDC_AUTO, IDC_TURBO, IDC_CHAIN, IDC_AV1, IDC_DELORIG} {
		u, c, run := switchUI(t)
		if id == IDC_CHAIN || id == IDC_AV1 || id == IDC_DELORIG {
			u.scroll["insp"].target = u.scroll["insp"].max - 60*u.s*b2f(id == IDC_CHAIN) // (room for the chain to fold without the page moving)
			run(90)
		}
		sw, _ := hitOf(u, "c"+itoa(id))
		if sw.w == 0 {
			t.Fatal("not there ", id)
		}
		run(2, event{k: evMove, x: sw.cx(), y: sw.cy()}, event{k: evDown, x: sw.cx(), y: sw.cy()}) // on: it goes to the left
		run(26, event{k: evUp, x: sw.cx(), y: sw.cy()})
		glow := append([]byte(nil), c.Pix...)
		shot(t, c, "glow-"+itoa(id))
		run(140)
		y1, _ := hitOf(u, "c"+itoa(id))
		if y1 != sw {
			t.Fatal(id, " moved ", sw, y1)
		}
		lit := func(dx, dy float64) int {
			i := (int(sw.cy()+dy*u.s)*c.W + int(sw.x+13.5*u.s+dx*u.s)) * 4
			return int(glow[i+1]) - int(c.Pix[i+1])
		}
		for _, p := range [][2]float64{{-26, 0}, {-29, 0}, {-31, 0}, {-29, -8}, {-20, -20}, {0, -22}, {0, -26}, {0, -30}, {8, -26}, {-24, 14}} {
			d := math.Hypot(p[0], p[1])
			want := int(float64(lit(-20, 0)) * (1 - d/35.7) / (1 - 20/35.7))
			if at := (int(sw.cy()+p[1]*u.s)*c.W + int(sw.x+13.5*u.s+p[0]*u.s)) * 4; c.Pix[at+1] > 100 {
				continue // (another switch, white already: nothing to see on it)
			}
			if v := lit(p[0], p[1]); v < want/2-1 || want > 3 && v < 2 {
				t.Fatal(id, " cut off at ", p, ": ", v, " of ", want)
			}
		}
	}
}

// Smart Blur Quality's bar, dots and knob: the whole accent colour, no dimmer than any switch
func TestQualityFullColour(t *testing.T) {
	u, c, run := switchUI(t)
	run(60)
	h, _ := hitOf(u, "c"+itoa(IDC_SBQUAL))
	a := accentOne()
	for _, k := range []float64{.2, .35, .5, .7, .85} {
		i := (int(h.y+14*u.s)*c.W + int(h.x+h.w*k)) * 4
		for n, v := range []float64{a.B, a.G, a.R} {
			if math.Abs(float64(c.Pix[i+n])-v) > 1.5 {
				t.Fatal(k, c.Pix[i:i+3], a)
			}
		}
	}
}

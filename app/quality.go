package main

// Smart Blur Quality: three round stops on one track, under Smart Blur on the Clips tab. The track is filled up to
// the chosen stop, whose dot is the big one; it springs to its stop. It folds away while Smart Blur is off. Drag it, click a stop, or use the arrow keys
// once it's been clicked (or reached with Tab).

import "math"

type qualityCtl struct {
	x, v  float64 // where the big dot is (0..2) and how fast it's moving (stops a second)
	seen  uint64  // the frame it was last drawn in (+1)
	focus bool    // the arrow keys move it, instead of stepping through the clip
}

var qualityNames = [3]string{"Fast", "Middle", "Perfect"}

// spring moves x towards to for dt seconds: the exact motion of a damped spring, so any refresh rate draws the same curve
func spring(x, v, to, w, z, dt float64) (float64, float64) {
	d, wd := x-to, w*math.Sqrt(1-z*z)
	e, sn, cs := math.Exp(-z*w*dt), math.Sin(wd*dt), math.Cos(wd*dt)
	b := (v + z*w*d) / wd
	return to + e*(d*cs+b*sn), e * (v*cs - (z*w*b+wd*d)*sn)
}

// quality: the chosen stop, and whether it can be changed (it's Smart Blur's)
func (a *appUI) quality() (q int, on bool) {
	k := a.ctl(IDC_SBQUAL)
	on = k.E != 0 && len(k.O) == 3 && a.ctl(IDC_AUTO).K == 1
	q = 2
	if len(k.O) == 3 {
		q = clampI(k.S, 0, 2)
	}
	return q, on
}

func (a *appUI) setQuality(q int) {
	q = clampI(q, 0, 2)
	if cur, on := a.quality(); !on || q == cur {
		return
	}
	a.u.eng.Set(IDC_SBQUAL, itoa(q))
	a.u.changed = true
}

// qualityKey: a key for the slider (true: used). Tab reaches it from the Clips tab, Tab or Esc leaves it
func (a *appUI) qualityKey(e event) bool {
	q, on := a.quality()
	if !on || a.qual.seen+3 < a.u.frameNo || e.mods != 0 {
		a.qual.focus = false
		return false
	}
	if e.vk == 0x09 {
		a.qual.focus = !a.qual.focus
		a.u.changed = true
		return true
	}
	if !a.qual.focus {
		return false
	}
	switch e.vk {
	case 0x25, 0x28: // left, down
		a.setQuality(q - 1)
	case 0x27, 0x26: // right, up
		a.setQuality(q + 1)
	case 0x24:
		a.setQuality(0)
	case 0x23:
		a.setQuality(2)
	case 0x1B:
		a.qual.focus = false
	default:
		return false
	}
	a.u.changed = true
	return true
}

func (a *appUI) qualitySlider(c *mCanvas, x, y, w float64) float64 {
	u, st := a.u, &a.qual
	s := u.s
	id := "c" + itoa(IDC_SBQUAL)
	r := rect{x, y, w, 62 * s}
	q, on := a.quality()
	pad := math.Max(13*s, u.tw(qualityNames[2], 12, true)/2+1*s) // (the end stops sit over the middle of their names)
	x0, x1, cy := r.x+pad, r.x+r.w-pad, r.y+30*s
	at := func(v float64) float64 { return x0 + (x1-x0)*v/2 }

	to, held := float64(q), on && u.pressed(id)
	if held {
		to = clampF((u.mx-x0)/math.Max(1, x1-x0)*2, 0, 2)
		if u.rec && u.ev != nil && (u.ev.k == evDown || u.ev.k == evDbl || u.ev.k == evMove) {
			if n := int(math.Round(to)); n != q {
				a.setQuality(n)
				q = n
			}
		}
	}
	if u.rec && u.ev != nil && (u.ev.k == evDown || u.ev.k == evDbl) {
		st.focus = on && u.act == id
	}
	if u.rec && !u.warming && st.seen != u.frameNo+1 {
		k := speedOf(u.set.Glass.Motion)
		if gone := st.seen+2 < u.frameNo+1; gone || k <= .001 { // (it never springs from where another page left it)
			st.x, st.v = to, 0
		} else {
			hz, damp := 21., .74
			if held {
				hz, damp = 55, .95 // (it stays under the pointer)
			}
			st.x, st.v = spring(st.x, st.v, to, hz/k, damp, clampF(u.dt, 0, .1))
		}
		if math.Abs(st.x-to) < .001 && math.Abs(st.v) < .02 {
			st.x, st.v = to, 0
		} else {
			u.busy = true
		}
		st.seen = u.frameNo + 1
	}
	hv := u.ease(id+"#h", b2f(on && (u.hovered(id) || st.focus)), 16)
	pr := u.ease(id+"#p", b2f(held), 24)
	en := u.ease(id+"#e", b2f(on), 10)
	u.mark(id, rect{r.x - 4*s, r.y, r.w + 8*s, r.h}, newH().f(st.x, hv, pr, en, r.w).b(st.focus).f(float64(q)).h)
	tip := a.tipOf(IDC_SBQUAL)
	u.addHit(id, rect{r.x, r.y + 16*s, r.w, r.h - 16*s}, on, tip)
	if c.NoDraw {
		return r.h
	}
	old := c.Alpha
	c.Alpha = old * (.45 + .55*en)
	defer func() { c.Alpha = old }()
	u.textAt(c, r.x+2*s, r.y+8*s, "Smart Blur Quality", 13, textC(), false)

	// one shape each for what's chosen and what's left of the track: see-through as the switches above, nothing shows through twice
	pos := clampF(st.x, -.06, 2.06) // (a little past the end stops, as springs do)
	kx, rad := at(pos), (9+1.1*hv+.9*pr)*s
	var on1, left [][]mPt
	bar := func(p [][]mPt, l, rr, th float64) [][]mPt {
		if rr-l < th {
			return p
		}
		return append(p, roundRect(l, cy-th/2, rr-l, th, th/2))
	}
	left = bar(left, kx+rad-1*s, x1, 3*s)
	on1 = append(bar(on1, x0-3.5*s, kx, 7*s), circlePoly(kx, cy, rad))
	for i := 0; i < 3; i++ {
		x := at(float64(i))
		if f := clampF((pos-float64(i))*4, 0, 1); f > 0 { // passed
			on1 = append(on1, circlePoly(x, cy, 3.5*(1+f)*s))
		}
		if f := clampF((x-kx-rad)/(6*s), 0, 1); f > 0 {
			left = append(left, circlePoly(x, cy, 5*f*s))
		}
	}
	lit := withA(accentOne(), .96*math.Max(.85, T.switchOn.A)) // (as the switches above it)
	if len(left) > 0 {
		c.fill(left, solid(mixC(T.base, withA(T.text, 1), .34)))
	}
	if g := .16*hv + .12*pr; g > .004 {
		c.fill([][]mPt{circlePoly(kx, cy, rad+4*s)}, solid(withA(lit, g)))
	}
	c.fill(on1, solid(lit))
	for i, n := range qualityNames {
		col := muted()
		if i == q {
			col = textC()
		}
		u.textC(c, rect{at(float64(i)) - 40*s, cy + 13*s, 80 * s, 16 * s}, n, 12, col, i == q)
	}
	return r.h
}

// qualityFold: the slider comes out under Smart Blur's switch and goes back in with it, the way More options does
func (a *appUI) qualityFold(c *mCanvas, x, y, w float64) float64 {
	u, s := a.u, a.u.s
	open := a.ctl(IDC_AUTO).K == 1
	if want := u.anim["c"+itoa(IDC_AUTO)+"#want"]; want != 0 { // (with the switch, which doesn't wait for the engine)
		open = want == 2
	}
	k := u.tween("quality:open", b2f(open && !u.blurOff()), 240, curveCubic)
	if k < .002 {
		return 8 * s
	}
	h := 74 * s * k
	u.mark("quality:rows", rect{x, y, w, h}, newH().f(k).h)
	oc, alpha := c.clip, c.Alpha
	c.setClip(math.Max(x-12*s, float64(oc[0])), math.Max(y, float64(oc[1])), math.Min(x+w+12*s, float64(oc[2])), math.Min(y+h, float64(oc[3])))
	c.Alpha *= k
	a.qualitySlider(c, x, y+4*s-(1-k)*20*s, w)
	c.clip, c.Alpha = oc, alpha
	return h + 8*s*(1-k)
}

package main

// The colour picker: a square for saturation and brightness, a hue strip, a round preview,
// the hex code and an eyedropper; the theme follows as you drag. It opens under the swatch it came from (200 ms,
// cubic-bezier(.2,.9,.3,1.15): fading in, 6 px down, from 96% size) and closes in 140 ms (ease-in, 4 px up, 97%).
// The eyedropper: the picker steps aside, a loupe by the pointer shows the colour under it, a click takes it,
// Escape (or a right click) cancels.

import (
	"math"
	"strings"
)

type colorPicker struct {
	owner      string
	anchor     rect
	H, S, V    float64
	set        func(hex string)
	t0         float64
	closing    bool
	ct0        float64
	dropping   bool
	dropT      float64 // when the eyedropper started or ended (the picker fades out / back)
	take       bool
	tx, ty     float64
	lastCommit float64
	pending    bool
	box        rect
	layer      []byte
}

func hsv2rgb(h, s, v float64) (float64, float64, float64) {
	f := func(n float64) float64 {
		k := math.Mod(n+h/60, 6)
		return (v - v*s*math.Max(0, math.Min(k, math.Min(4-k, 1)))) * 255
	}
	return f(5), f(3), f(1)
}
func rgb2hsv(r, g, b float64) (float64, float64, float64) {
	r, g, b = r/255, g/255, b/255
	mx, mn := math.Max(r, math.Max(g, b)), math.Min(r, math.Min(g, b))
	d := mx - mn
	h := 0.0
	if d > 0 {
		switch mx {
		case r:
			h = math.Mod((g-b)/d, 6)
		case g:
			h = (b-r)/d + 2
		default:
			h = (r-g)/d + 4
		}
	}
	s := 0.0
	if mx > 0 {
		s = d / mx
	}
	return math.Mod(h*60+360, 360), s, mx
}
func hexOf(r, g, b float64) string {
	const dg = "0123456789abcdef"
	o := []byte{'#'}
	for _, v := range []float64{r, g, b} {
		n := int(math.Round(clampF(v, 0, 255)))
		o = append(o, dg[n>>4], dg[n&15])
	}
	return string(o)
}

// cubicBezier: CSS cubic-bezier(x1, y1, x2, y2) at time t
func cubicBezier(x1, y1, x2, y2, t float64) float64 {
	t = clampF(t, 0, 1)
	bx := func(u float64) float64 { return 3*x1*u*(1-u)*(1-u) + 3*x2*u*u*(1-u) + u*u*u }
	by := func(u float64) float64 { return 3*y1*u*(1-u)*(1-u) + 3*y2*u*u*(1-u) + u*u*u }
	lo, hi := 0.0, 1.0
	for i := 0; i < 24; i++ {
		m := (lo + hi) / 2
		if bx(m) < t {
			lo = m
		} else {
			hi = m
		}
	}
	return by((lo + hi) / 2)
}

func (u *UI) openPicker(owner string, anchor rect, hex string, set func(string)) {
	if p := u.picker; p != nil && p.owner == owner && !p.closing {
		if u.t-p.t0 > .35 {
			u.closePicker()
		}
		return
	}
	c := hx(hex)
	h, s, v := rgb2hsv(c.R, c.G, c.B)
	u.picker = &colorPicker{owner: owner, anchor: anchor, H: h, S: s, V: v, set: set, t0: u.t, dropT: -1e9}
	u.closePopup()
	u.busy = true
}

func (u *UI) closePicker() {
	p := u.picker
	if p == nil || p.closing {
		return
	}
	if p.pending {
		p.set(hexOf(hsv2rgb(p.H, p.S, p.V)))
		p.pending = false
	}
	p.closing, p.ct0 = true, u.t
	u.busy = true
}

// pickerInput: a press while the picker is open (true: it was the picker's)
func (u *UI) pickerInput(e event, id string) bool {
	p := u.picker
	if p == nil || p.closing {
		return false
	}
	if p.dropping {
		p.dropping, p.dropT = false, u.t
		if e.btn == 0 {
			p.take, p.tx, p.ty = true, e.x, e.y
		}
		u.changed = true
		return true
	}
	if !strings.HasPrefix(id, "pk:") {
		owner := p.owner
		u.closePicker()
		u.changed = true
		return id == owner // the swatch it came from only closes it
	}
	return false
}

// pickerKey: Escape closes it (or ends the eyedropper)
func (u *UI) pickerKey(e event) bool {
	p := u.picker
	if p == nil || p.closing || e.vk != 0x1B {
		return false
	}
	if p.dropping {
		p.dropping, p.dropT = false, u.t
	} else {
		u.closePicker()
	}
	u.changed = true
	return true
}

func (u *UI) drawPicker(c *mCanvas) {
	p := u.picker
	if p == nil {
		return
	}
	s := u.s
	k := math.Max(speedOf(u.set.Glass.Motion), 1e-6)
	if speedOf(u.set.Glass.Motion) <= .001 {
		k = 1e-6
	}
	// its entrance, or its exit
	start := p.t0
	if p.closing {
		start = p.ct0
	}
	op, sc, dy, done := panelMotion(u.t-start, k, s, p.closing)
	if done && p.closing {
		if u.rec {
			u.picker = nil
			u.changed = true
		}
		return
	}
	// the eyedropper: the picker steps aside (160 ms) while it's in use
	dk := clampF((u.t-p.dropT)/(.16*k), 0, 1)
	if p.dropping {
		op *= 1 - dk
	} else {
		op *= dk
	}
	W, pad, gap := 236*s, 12*s, 10*s
	svH, hueH, rowH := 150*s, 14*s, 28*s
	H := pad*2 + svH + gap + hueH + gap + rowH
	x := clampF(p.anchor.x+p.anchor.w/2-W/2, 8*s, float64(u.W)-W-8*s)
	y := p.anchor.y + p.anchor.h + 8*s
	if y+H > float64(u.H)-8*s {
		y = math.Max(8*s, p.anchor.y-8*s-H)
	}
	box := rect{x, y, W, H}
	p.box = box
	sv := rect{x + pad, y + pad, W - 2*pad, svH}
	hue := rect{sv.x, sv.y + svH + gap, sv.w, hueH}
	row := rect{sv.x, hue.y + hueH + gap, sv.w, rowH}
	prev := rect{row.x, row.y, rowH, rowH}
	drop := rect{row.x + row.w - rowH, row.y, rowH, rowH}
	hexR := rect{prev.x + rowH + 8*s, row.y, row.w - 2*rowH - 16*s, rowH}
	live := !p.closing && !p.dropping && dk >= 1
	commit := func(final bool) {
		p.pending = true
		if final || u.t-p.lastCommit > .033 { // the theme follows the drag, at most once a frame
			p.set(hexOf(hsv2rgb(p.H, p.S, p.V)))
			p.lastCommit, p.pending = u.t, false
		}
	}
	if u.rec {
		if p.take { // the eyedropper's click: the colour under it
			p.take = false
			if b := u.back; b != nil {
				xi, yi := clampI(int(p.tx), 0, b.W-1), clampI(int(p.ty), 0, b.H-1)
				o := (yi*b.W + xi) * 4
				p.H, p.S, p.V = rgb2hsv(float64(b.Pix[o+2]), float64(b.Pix[o+1]), float64(b.Pix[o]))
				commit(true)
			}
		}
		if live && u.ev != nil {
			drag := u.ev.k == evDown || u.ev.k == evMove || u.ev.k == evDbl
			if u.pressed("pk:sv") && drag {
				p.S = clampF((u.mx-sv.x)/sv.w, 0, 1)
				p.V = clampF(1-(u.my-sv.y)/sv.h, 0, 1)
				commit(false)
			}
			if u.pressed("pk:hue") && drag {
				p.H = clampF((u.mx-hue.x)/hue.w, 0, 1) * 360
				commit(false)
			}
			if u.ev.k == evUp && p.pending {
				commit(true)
			}
		}
	}
	if live {
		u.addHit("pk:box", box, false, "")
		u.addHit("pk:sv", sv, true, "")
		u.addHit("pk:hue", hue, true, "")
		u.addHit("pk:drop", drop, true, "Pick a colour from the window")
		if u.clicked == "pk:drop" {
			p.dropping, p.dropT = true, u.t
		}
	}
	if p.dropping {
		u.addHit("pk:dropping", rect{0, 0, float64(u.W), float64(u.H)}, false, "")
	}
	r, g, b := hsv2rgb(p.H, p.S, p.V)
	hex := hexOf(r, g, b)
	atS, atV := u.slideTo("pk:s", p.owner, p.S, u.dragged("pk:sv")), u.slideTo("pk:v", p.owner, p.V, u.dragged("pk:sv")) // (where their marks are)
	atH := u.slideTo("pk:h", p.owner, p.H/360, u.dragged("pk:hue"))
	h := newH().f(op, dy, sc, p.H, p.S, p.V, atH, atS, atV, b2f(p.dropping))
	if p.dropping {
		h.f(u.mx, u.my)
	}
	u.markGlass("pk", rect{x - 20*s, y - 20*s, W + 40*s, H + 50*s}, h.h)
	if p.dropping {
		u.mark("pk:loupe", rect{u.mx, u.my, 200 * s, 60 * s}, newH().f(u.mx, u.my).h)
		u.busy = true
	}
	if !done || p.closing || dk < 1 {
		u.busy = true
	}
	if c.NoDraw {
		return
	}
	if op > .003 {
		m := 20 * s
		LW, LH := int(math.Ceil(W+2*m)), int(math.Ceil(H+2*m))
		if cap(p.layer) < LW*LH*4 {
			p.layer = make([]byte, LW*LH*4)
		}
		p.layer = p.layer[:LW*LH*4]
		clear(p.layer)
		ox, oy := math.Floor(x-m), math.Floor(y-m)
		lc := &mCanvas{W: LW, H: LH, Pix: p.layer, Alpha: 1, OX: int(ox), OY: int(oy)}
		lc.clip = [4]int{int(ox), int(oy), int(ox) + LW, int(oy) + LH}
		lc.base = lc.clip
		rad := 18 * s
		for _, l := range [][2]float64{{12, .10}, {8, .12}, {4, .14}} { // 0 18px 40px -12px rgba(0,0,0,.6)
			gr := l[0] * s
			lc.fill([][]mPt{roundRect(x-gr+12*s, y-gr+18*s, W+2*gr-24*s, H+2*gr-12*s, rad+gr)}, solid(withA(c8(0, 0, 0, 255), l[1]*u.shadowK())))
		}
		if gp := u.glassPieceFor(c, x, y, W, H, rad, u.floatTint()); gp != nil {
			u.blitPiece(lc, gp)
		}
		lc.fill([][]mPt{roundRect(x, y, W, H, rad)}, linear(mPt{x, y}, mPt{x, y + H*.44}, withA(c8(255, 255, 255, 255), .10*u.gv.hl), withA(c8(255, 255, 255, 255), 0)))
		// the square: white to the hue across, transparent to black down
		hr, hg, hb := hsv2rgb(clampF(atH, 0, 1)*360, 1, 1)
		lc.fill([][]mPt{roundRect(sv.x, sv.y, sv.w, sv.h, 12*s)}, fnPaint(func(px, py float64) mCol {
			fx, fy := clampF((px-sv.x)/sv.w, 0, 1), clampF((py-sv.y)/sv.h, 0, 1)
			v := 1 - fy
			return mCol{(255 + (hr-255)*fx) * v, (255 + (hg-255)*fx) * v, (255 + (hb-255)*fx) * v, 1}
		}))
		lc.outline(roundRect(sv.x+.5, sv.y+.5, sv.w-1, sv.h-1, 12*s), true, 1, false, solid(withA(c8(255, 255, 255, 255), .12)))
		dx, dyy := sv.x+atS*sv.w, sv.y+(1-atV)*sv.h
		lc.fill([][]mPt{circlePoly(dx, dyy+2*s, 9*s)}, solid(withA(c8(0, 0, 0, 255), .25)))
		lc.fill([][]mPt{circlePoly(dx, dyy, 10*s)}, solid(withA(c8(0, 0, 0, 255), .35)))
		lc.fill([][]mPt{circlePoly(dx, dyy, 9*s)}, solid(c8(255, 255, 255, 255)))
		lc.fill([][]mPt{circlePoly(dx, dyy, 7*s)}, solid(mCol{r, g, b, 1}))
		// the hue strip
		lc.fill([][]mPt{roundRect(hue.x, hue.y, hue.w, hue.h, hue.h/2)}, fnPaint(func(px, py float64) mCol {
			r, g, b := hsv2rgb(clampF((px-hue.x)/hue.w, 0, 1)*360, 1, 1)
			return mCol{r, g, b, 1}
		}))
		lc.outline(roundRect(hue.x+.5, hue.y+.5, hue.w-1, hue.h-1, hue.h/2), true, 1, false, solid(withA(c8(255, 255, 255, 255), .15)))
		kx := hue.x + atH*hue.w
		kx = clampF(kx, hue.x+8*s, hue.x+hue.w-8*s)
		lc.fill([][]mPt{circlePoly(kx, hue.y+hue.h/2+1*s, 8.5*s)}, solid(withA(c8(0, 0, 0, 255), .3)))
		lc.fill([][]mPt{circlePoly(kx, hue.y+hue.h/2, 8*s)}, solid(c8(255, 255, 255, 255)))
		// the preview, the hex code, the eyedropper
		lc.fill([][]mPt{circlePoly(prev.cx(), prev.cy(), rowH/2)}, solid(mCol{r, g, b, 1}))
		lc.outline(circlePoly(prev.cx(), prev.cy(), rowH/2-.5), true, 1, false, solid(withA(c8(255, 255, 255, 255), .2)))
		editing := u.edit != nil && u.edit.id == "pk:hex"
		if !editing || op < .999 {
			lc.fill([][]mPt{roundRect(hexR.x, hexR.y, hexR.w, hexR.h, hexR.h/2)}, solid(ink(20)))
			lc.outline(roundRect(hexR.x+.5, hexR.y+.5, hexR.w-1, hexR.h-1, hexR.h/2), true, 1, false, solid(ink(30)))
			u.textAt(lc, hexR.x+10*s, hexR.cy(), hex, 13, textC(), false)
		}
		dh := b2f(u.hovered("pk:drop"))
		lc.fill([][]mPt{circlePoly(drop.cx(), drop.cy(), rowH/2)}, solid(ink(20+26*dh)))
		lc.outline(circlePoly(drop.cx(), drop.cy(), rowH/2-.5), true, 1, false, solid(ink(30)))
		drawGlyph(lc, "dropper", drop.cx(), drop.cy(), 16*s, textC(), s)
		// laid over the window: its opacity, its rise and its scale (from the middle)
		q := glassPiece{int(ox), int(oy), LW, LH, p.layer}
		old := c.Alpha
		c.Alpha = old * op
		if math.Abs(sc-1) < .002 {
			q.y0 = int(oy + math.Round(dy))
			u.blitPiece(c, &q)
		} else {
			cx, cy := ox+float64(LW)/2, oy+float64(LH)/2+dy
			u.blitPieceScaled(c, &q, cx-float64(LW)*sc/2, cy-float64(LH)*sc/2, float64(LW)*sc, float64(LH)*sc)
		}
		c.Alpha = old
	}
	// the hex code is a real input once the picker has settled
	if live && done && op >= .999 {
		u.textBox(c, "pk:hex", hexR, hex, false, true, "", func(v string) {
			v = strings.TrimPrefix(strings.TrimSpace(v), "#")
			if len(v) == 3 {
				v = string([]byte{v[0], v[0], v[1], v[1], v[2], v[2]})
			}
			if len(v) == 6 {
				cc := hx("#" + v)
				p.H, p.S, p.V = rgb2hsv(cc.R, cc.G, cc.B)
				commit(true)
			}
		})
	} else if u.rec {
		u.addHit("pk:hex", hexR, false, "")
	}
	// the eyedropper's loupe: the colour under the pointer and its code, beside it
	if p.dropping && !c.NoDraw && u.back != nil {
		b := u.back
		xi, yi := clampI(int(u.mx), 0, b.W-1), clampI(int(u.my), 0, b.H-1)
		o := (yi*b.W + xi) * 4
		col := mCol{float64(b.Pix[o+2]), float64(b.Pix[o+1]), float64(b.Pix[o]), 1}
		code := strings.ToUpper(hexOf(col.R, col.G, col.B))
		lw := 26*s + 18*s + u.tw(code, 12, false) + 10*s
		lx := math.Min(float64(u.W)-lw-6*s, u.mx+16*s)
		ly := math.Min(float64(u.H)-42*s, u.my+18*s)
		c.fill([][]mPt{roundRect(lx, ly, lw, 36*s, 18*s)}, solid(withA(c8(20, 20, 22, 255), .72)))
		c.outline(roundRect(lx+.5, ly+.5, lw-1, 36*s-1, 18*s), true, 1, false, solid(withA(c8(255, 255, 255, 255), .14)))
		c.fill([][]mPt{circlePoly(lx+5*s+13*s, ly+18*s, 13*s)}, solid(col))
		c.outline(circlePoly(lx+5*s+13*s, ly+18*s, 12*s), true, 2*s, false, solid(withA(c8(255, 255, 255, 255), .85)))
		u.textAt(c, lx+5*s+26*s+8*s, ly+18*s, code, 12, c8(255, 255, 255, 255), false)
	}
}

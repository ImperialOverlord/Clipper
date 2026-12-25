package main

import "math"

// The rows of buttons under the clip list. Each row and each button has a place of its own that opens and shuts: the rest slides along
// with it. (The whole block used to take the new list of rows at once and only its height moved: every button jumped a row up or down
// and slid back.)

type actCell struct {
	id   int // the engine's button; 0: Copy link
	show bool
	lbl  string
	sty  int
	k    float64 // how far it's open
}
type actRow struct {
	key   string
	h, k  float64
	cells []actCell
}

func (a *appUI) clipActs(c *mCanvas, q QState) (rows []actRow, h float64) {
	u := a.u
	sel := len(q.Sel) > 0
	bt := a.ctl(IDC_BLEND)
	run := bt.T == "Cancel" // a blur running: Cancel (thrown away) | Keep progress (finished as far as it got)
	blend := bt.E != 0 || a.noBlur(IDC_BLEND)
	sty := stPrimary
	if run {
		sty = stGlass
	}
	rows = []actRow{
		{key: "blend", h: 34, cells: []actCell{{IDC_BLEND, run || blend, "", sty, 0}, {IDC_BLENDKEEP, run, "Keep progress", stPrimary, 0}}},
		{key: "share", h: 32, cells: []actCell{{IDC_COPYRES, sel, "Copy file", stGlass, 0}, {0, sel, "", stGlass, 0}}},
		{key: "open", h: 32, cells: []actCell{{IDC_OPEN, true, "", stGlass, 0}, {IDC_RESOLVE, sel, "To DaVinci", stGlass, 0}}},
		{key: "tidy", h: 30, cells: []actCell{{IDC_QREMOVE, sel, "Remove", stQuiet, 0}, {IDC_QCLEAR, a.ctl(IDC_QCLEAR).E != 0, "Clear done", stQuiet, 0}}},
	}
	settle := u.t-a.backAt < .3 // (just back from the tray: what changed meanwhile is simply there)
	to := func(key string, on bool) float64 {
		v := b2f(on)
		if settle && u.rec && !u.warming {
			u.tweens[key] = &tween{from: v, to: v, t0: -1e9, seen: u.frameNo}
		}
		return u.tween(key, v, 200, curveCubic)
	}
	for i := range rows {
		r := &rows[i]
		on := false
		for _, b := range r.cells {
			on = on || b.show
		}
		if r.k = to("acts:"+r.key, on); r.k < .002 && !on {
			continue
		}
		for j := range r.cells {
			b := &r.cells[j]
			key := "acts:" + r.key + itoa(j)
			show := b.show
			if tw := u.tweens[key]; !on && tw != nil { // (a row on its way out keeps the buttons it had)
				show = tw.to > .5
			}
			b.show, b.k = show, to(key, show)
		}
		h += r.k * (r.h + 7)
	}
	return rows, h
}

func (a *appUI) drawActs(c *mCanvas, rows []actRow, r rect) {
	u := a.u
	s := u.s
	hs := newH()
	for _, row := range rows {
		hs.f(row.k)
		for _, b := range row.cells {
			hs.f(b.k)
		}
	}
	u.mark("clips:acts", r, hs.h)
	oc, alpha := c.clip, c.Alpha
	clip := func(x0, y0, x1, y1 float64) {
		c.setClip(math.Max(x0, float64(oc[0])), math.Max(y0, float64(oc[1])), math.Min(x1, float64(oc[2])), math.Min(y1, float64(oc[3])))
	}
	y := r.y
	for _, row := range rows {
		if row.k < .002 {
			continue
		}
		n := 0.0
		for _, b := range row.cells {
			n += b2f(b.show)
		}
		slot := row.k * (row.h + 7) * s
		bw := (r.w - 16*s - 8*s*(n-1)) / math.Max(1, n) // (at once: glass is made for one size, a button growing had none)
		x := r.x + 8*s
		for _, b := range row.cells {
			if !b.show {
				continue
			}
			if row.k < .999 {
				clip(x-4*s, y-4*s, x+bw+4*s, y+slot)
			}
			c.Alpha = alpha * row.k * (.25 + .75*b.k)
			br := rect{x, y, bw, row.h * s}
			if b.id == 0 {
				u.linkButton(c, "share:clip", br, selectedClip(u.eng.st.Queue()))
			} else {
				a.cBtn(c, b.id, br, b.sty, b.lbl)
			}
			c.clip, c.Alpha = oc, alpha
			x += bw + 8*s
		}
		y += slot
	}
}

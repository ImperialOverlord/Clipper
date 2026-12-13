package main

// the page dock: every page in one fixed place; a soft pill slides to the open page and stretches a little as it
// travels (its leading edge goes first, 250 ms, the trailing one follows 60 ms later, 330 ms; both OutCubic, and the
// pill thins a little while it's stretched); labels turn white exactly where the pill covers them. Hovering
// lifts a label 1 px and tints it, pressing shrinks it; a page opens when the press is let go on it. Holding Ctrl
// shows each page's number. Settings is an icon of its own after a divider, its gear turning as you point at it.

import "math"

type navDock struct {
	page               int
	l, r               float64
	animT0             float64
	l0, r0, l1, r1     float64
	right, anim, ready bool
	ctrlT0             float64
	compact            bool
}

var navGlyphs = []string{"film", "live", "grid", "record", "palette", "gear"}

const (
	navLeadMs, navTrailMs, navTrailDelayMs = 250.0, 330.0, 60.0
)

func (a *appUI) navDock(c *mCanvas, r rect) rect {
	u := a.u
	s := u.s
	d := &a.nav
	H := 41 * s
	inL, inT, inR, inB := 4*s, 1*s, 4*s, 6*s
	pad, div, slotW, icon := 4*s, 13*s, 38*s, 16*s
	// the pages shown (Clipping only: no Live page, the Clips page is the simple Home)
	ids, names, glyphs, tips := a.navPages()
	curPos := 0
	for i, id := range ids {
		if id == u.page {
			curPos = i
		}
	}
	n := len(names)
	// the slots: every page but Settings with its label; then a divider and Settings' icon
	var slots []rect
	var divs []float64
	// too narrow for the labels between the title and the buttons on the right: icons only (each page's name
	// shows as its tooltip)
	rightMin := 614 * s // window buttons, the light, Record, Save clip and the Replay buffer switch
	compact := false
	for pass := 0; pass < 2; pass++ {
		tw := inL + pad
		for i, name := range names {
			if i == n-1 || compact {
				tw += slotW
			} else {
				tw += math.Ceil(12*s + icon + 7*s + u.tw(name, 12.5, true) + 13*s)
			}
		}
		tw += div + pad + inR
		if compact || 130*s+tw <= r.w-rightMin {
			break
		}
		compact = true
	}
	d.compact = compact
	tw := inL + pad
	ws := make([]float64, n)
	for i, name := range names {
		if i == n-1 || compact {
			ws[i] = slotW
		} else {
			ws[i] = math.Ceil(12*s + icon + 7*s + u.tw(name, 12.5, true) + 13*s)
		}
		tw += ws[i]
		if i == n-2 {
			tw += div
		}
	}
	tw += pad + inR
	x0 := (r.w - tw) / 2 // centred in the window, unless the buttons on the right need the room
	if right := r.w - rightMin; x0+tw > right {
		x0 = right - tw
	}
	x0 = math.Max(130*s, x0)
	dock := rect{x0, r.cy() - H/2 + 2*s, tw, H}
	y0 := dock.y + inT + pad
	sh := H - inT - inB - 2*pad
	x := dock.x + inL + pad
	for i := range names {
		slots = append(slots, rect{x, y0, ws[i], sh})
		x += ws[i]
		if i == n-2 {
			divs = append(divs, x+div/2)
			x += div
		}
	}
	// the pill's travel
	k := math.Max(speedOf(u.set.Glass.Motion), 1e-6)
	if !d.ready || speedOf(u.set.Glass.Motion) <= .001 {
		t := slots[curPos]
		d.page, d.l, d.r, d.anim, d.ready = curPos, t.x, t.x+t.w, false, true
	}
	now := u.t
	cur := func() (float64, float64) {
		if !d.anim {
			return d.l, d.r
		}
		el := (now - d.animT0) * 1000 / k
		lead := easeOutCubic(el / navLeadMs)
		trail := easeOutCubic((el - navTrailDelayMs) / navTrailMs)
		kl, kr := lead, trail
		if d.right {
			kl, kr = trail, lead
		}
		return d.l0 + (d.l1-d.l0)*kl, d.r0 + (d.r1-d.r0)*kr
	}
	if d.page != curPos && !u.warming {
		l, rr := cur()
		t := slots[curPos]
		d.right = t.x+t.w/2 > (l+rr)/2
		d.l0, d.r0, d.l1, d.r1, d.animT0, d.anim, d.page = l, rr, t.x, t.x+t.w, now, true, curPos
	}
	if d.anim && (now-d.animT0)*1000/k >= navTrailDelayMs+navTrailMs && !u.warming {
		d.anim, d.l, d.r = false, d.l1, d.r1
	}
	if d.anim {
		u.busy = true
	}
	l, rr := cur()
	if !d.anim {
		t := slots[curPos] // (the window may have been resized)
		l, rr = t.x, t.x+t.w
		d.l, d.r = l, rr
	}
	base := slots[curPos]
	stretch := math.Max(0, (rr-l)/math.Max(1, base.w)-1)
	squash := math.Min(3*s, 1.6*stretch*s)
	pill := rect{l, base.y + squash, math.Max(1, rr-l), base.h - 2*squash}
	// Ctrl held a moment: the page numbers
	hint := 0.0
	if u.ctrlHeld != nil && u.ctrlHeld() {
		if d.ctrlT0 == 0 {
			d.ctrlT0 = now
		}
		if now-d.ctrlT0 > .55 {
			hint = 1
		}
	} else {
		d.ctrlT0 = 0
	}
	hk := u.ease("nav#hint", hint, 14)
	if d.ctrlT0 != 0 {
		u.ambient = true
	}
	hh := newH().f(l, rr, dock.x, dock.w, hk)
	u.markGlass("tabs", rect{dock.x + inL, dock.y + inT, dock.w - inL - inR, dock.h - inT - inB}, hh.h)
	// hover, press and the click (on the release, as dock)
	type st struct{ hov, press float64 }
	sts := make([]st, n)
	for i, name := range names {
		id := "tab:" + name
		hit := rect{slots[i].x - 2*s, slots[i].y - pad, slots[i].w + 4*s, slots[i].h + 2*pad}
		u.addHit(id, hit, true, tips[i])
		sts[i].hov = u.ease(id+"#h", b2f(u.hovered(id)), 16)
		sts[i].press = u.ease(id+"#p", b2f(u.pressed(id) && u.hovered(id)), 32)
		u.mark(id, slots[i], newH().f(sts[i].hov, sts[i].press).b(i == curPos).h)
		if u.clicked == id {
			a.goPage(ids[i])
		}
	}
	if c.NoDraw {
		return dock
	}
	body := rect{dock.x + inL, dock.y + inT, dock.w - inL - inR, dock.h - inT - inB}
	u.drawGlass(c, body.x, body.y, body.w, body.h, body.h/2, withA(c8(255, 255, 255, 255), u.gv.fill*.8), 0, 0, 0, 0, 0)
	for i := range names { // the hover wash behind the other pages
		if h := sts[i].hov; h > .01 && i != curPos {
			sl := slots[i]
			c.fill([][]mPt{roundRect(sl.x, sl.y, sl.w, sl.h, sl.h/2)}, solid(ink(16*h)))
		}
	}
	for _, dx := range divs {
		c.fill([][]mPt{roundRect(dx-.5, base.cy()-8*s, 1, 16*s, 0)}, solid(ink(34)))
	}
	// the open page's pill: the accent's glass
	pr := pill.h / 2
	if accK < .999 {
		c.fill([][]mPt{roundRect(pill.x, pill.y, pill.w, pill.h, pr)}, solid(ink(34*(1-accK))))
	}
	for _, g := range [][2]float64{{3, .05}, {1.4, .08}} {
		gr := g[0] * s
		c.fill([][]mPt{roundRect(pill.x-gr*.5, pill.y+gr*.6, pill.w+gr, pill.h+gr, pr+gr*.5)}, solid(withA(T.shadow, clampF(g[1]*T.shadowK*accK, 0, 1))))
	}
	c.fill([][]mPt{roundRect(pill.x, pill.y, pill.w, pill.h, pr)}, linear(mPt{pill.x, 0}, mPt{pill.x + pill.w, 0}, accA(0, .92), accA(1, .92)))
	c.fill([][]mPt{roundRect(pill.x, pill.y, pill.w, pill.h, pr)}, linear(mPt{0, pill.y}, mPt{0, pill.y + pill.h*.62}, sheen(.36*.3*255), withA(c8(255, 255, 255, 255), 0)))
	c.outline(roundRect(pill.x+.5, pill.y+.5, pill.w-1, pill.h-1, pr), true, 1, false, linear(mPt{pill.x, pill.y}, mPt{pill.x + pill.w, pill.y + pill.h}, withA(c8(255, 255, 255, 255), .36*1.8*T.sheenK+.1), withA(c8(255, 255, 255, 255), .2)))
	if h := sts[curPos].hov; h > .01 {
		c.fill([][]mPt{roundRect(pill.x, pill.y, pill.w, pill.h, pr)}, solid(withA(c8(255, 255, 255, 255), 26./255*h)))
	}
	// the labels; then again in white, only where the pill is
	items := func(white bool) {
		for i := range names {
			sl := slots[i]
			hv, prs := sts[i].hov, sts[i].press
			var col mCol
			if white {
				col = onAcc(.92)
			} else {
				base := withA(T.text, clampF((178+62*hv)/255, 0, 1))
				if i == curPos {
					base = T.text
				}
				col = mixC(base, withA(u.accent, base.A), .85*hv)
			}
			sc := 1 - .06*prs
			lift := -1 * hv * s
			if i == n-1 { // Settings: its gear, turning a little as you point at it
				navRot = math.Pi / 4 * hv
				drawGlyph(c, "gear", sl.cx(), sl.cy()+lift, icon*sc, col, s)
				navRot = 0
				continue
			}
			if compact {
				drawGlyph(c, glyphs[i], sl.cx(), sl.cy()+lift, icon*sc, col, s)
				continue
			}
			ix := sl.x + 12*s + icon/2
			if sc != 1 {
				ix = sl.cx() + (ix-sl.cx())*sc
			}
			drawGlyph(c, glyphs[i], ix, sl.cy()+lift, icon*sc, col, s)
			lx := sl.x + 12*s + icon + 7*s
			if sc != 1 {
				lx = sl.cx() + (lx-sl.cx())*sc
			}
			u.textAt(c, lx, sl.cy()+lift, names[i], 12.5*sc, col, true)
		}
	}
	items(false)
	oc := c.clip
	c.setClip(math.Max(pill.x, float64(oc[0])), math.Max(pill.y, float64(oc[1])), math.Min(pill.x+pill.w, float64(oc[2])), math.Min(pill.y+pill.h, float64(oc[3])))
	if c.clip[2] > c.clip[0] && c.clip[3] > c.clip[1] {
		items(true)
	}
	c.clip = oc
	if hk > .01 { // Ctrl: each page's number
		old := c.Alpha
		c.Alpha = old * hk
		for i := range names {
			sl := slots[i]
			ix := sl.x + 12*s + icon/2
			if i == n-1 {
				ix = sl.cx()
			}
			cx, cy := ix+8.5*s, sl.cy()-7*s+3*s*(1-hk)
			c.fill([][]mPt{roundRect(cx-6.5*s, cy-6.5*s, 13*s, 13*s, 6.5*s)}, solid(T.brand))
			c.outline(roundRect(cx-6.5*s, cy-6.5*s, 13*s, 13*s, 6.5*s), true, 1.2*s, false, solid(c8(255, 255, 255, 230)))
			u.textC(c, rect{cx - 6.5*s, cy - 7*s, 13 * s, 13 * s}, itoa(i+1), 9.5, T.onAccent, true)
		}
		c.Alpha = old
	}
	return dock
}

var navRot float64 // the gear's turn (Settings, hovered)

// slideSeg: a small row of choices with the page dock's pill (navDock): it slides to the picked one with the same
// leading-edge-first stretch, the labels turn white only where it covers them, hover lifts and tints a label and a press
// shrinks it. Used for the switch pages under Blur and the config picker in the config window. enabled gates the hits;
// hash takes what the look depends on (u.mark outside the config window, the window's own hash inside it); glass: the
// dock's glass body behind it (outside the config window, which is glass itself). Returns the picked index or -1.
func (a *appUI) slideSeg(c *mCanvas, id string, r rect, opts []string, sel int, enabled, glass bool, hash func(...float64)) int {
	u := a.u
	s := u.s
	if a.segs == nil {
		a.segs = map[string]*navDock{}
	}
	d := a.segs[id]
	if d == nil {
		d = &navDock{}
		a.segs[id] = d
	}
	n := len(opts)
	pad := 3 * s
	cw := (r.w - 2*pad) / float64(n)
	slot := func(i int) rect { return rect{r.x + pad + float64(i)*cw, r.y + pad, cw, r.h - 2*pad} }
	k := math.Max(speedOf(u.set.Glass.Motion), 1e-6)
	if !d.ready || speedOf(u.set.Glass.Motion) <= .001 {
		t := slot(sel)
		d.page, d.l, d.r, d.anim, d.ready = sel, t.x, t.x+t.w, false, true
	}
	now := u.t
	cur := func() (float64, float64) {
		if !d.anim {
			return d.l, d.r
		}
		el := (now - d.animT0) * 1000 / k
		lead, trail := easeOutCubic(el/navLeadMs), easeOutCubic((el-navTrailDelayMs)/navTrailMs)
		kl, kr := lead, trail
		if d.right {
			kl, kr = trail, lead
		}
		return d.l0 + (d.l1-d.l0)*kl, d.r0 + (d.r1-d.r0)*kr
	}
	if d.page != sel && !u.warming {
		l, rr := cur()
		t := slot(sel)
		d.right = t.x+t.w/2 > (l+rr)/2
		d.l0, d.r0, d.l1, d.r1, d.animT0, d.anim, d.page = l, rr, t.x, t.x+t.w, now, true, sel
	}
	if d.anim && (now-d.animT0)*1000/k >= navTrailDelayMs+navTrailMs && !u.warming {
		d.anim, d.l, d.r = false, d.l1, d.r1
	}
	if d.anim {
		u.busy = true
	}
	l, rr := cur()
	if !d.anim {
		t := slot(sel)
		l, rr = t.x, t.x+t.w
		d.l, d.r = l, rr
	}
	base := slot(sel)
	stretch := math.Max(0, (rr-l)/math.Max(1, base.w)-1)
	squash := math.Min(2.5*s, 1.6*stretch*s)
	pill := rect{l, base.y + squash, math.Max(1, rr-l), base.h - 2*squash}
	picked := -1
	hov := make([]float64, n)
	prs := make([]float64, n)
	vals := []float64{l - r.x, rr - r.x, r.w, r.h} // (relative: the config window's layer is the same wherever it is)
	for i := range opts {
		cid := id + ":" + itoa(i)
		u.addHitIf(enabled, cid, slot(i), true, "")
		hov[i] = u.ease(cid+"#h", b2f(enabled && u.hovered(cid)), 16)
		prs[i] = u.ease(cid+"#p", b2f(enabled && u.pressed(cid) && u.hovered(cid)), 32)
		vals = append(vals, hov[i], prs[i])
		if enabled && u.clicked == cid && i != sel {
			picked = i
			u.changed = true
		}
	}
	hash(vals...)
	if c.NoDraw {
		return picked
	}
	if glass {
		u.drawGlass(c, r.x, r.y, r.w, r.h, r.h/2, withA(c8(255, 255, 255, 255), u.gv.fill*.8), 0, 0, 0, 0, 0)
	} else {
		c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, r.h/2)}, solid(ink(12)))
	}
	for i := range opts {
		if h := hov[i]; h > .01 && i != sel {
			sl := slot(i)
			c.fill([][]mPt{roundRect(sl.x, sl.y, sl.w, sl.h, sl.h/2)}, solid(ink(16*h)))
		}
	}
	pr := pill.h / 2
	if accK < .999 {
		c.fill([][]mPt{roundRect(pill.x, pill.y, pill.w, pill.h, pr)}, solid(ink(34*(1-accK))))
	}
	for _, g := range [][2]float64{{3, .05}, {1.4, .08}} {
		gr := g[0] * s
		c.fill([][]mPt{roundRect(pill.x-gr*.5, pill.y+gr*.6, pill.w+gr, pill.h+gr, pr+gr*.5)}, solid(withA(T.shadow, clampF(g[1]*T.shadowK*accK, 0, 1))))
	}
	c.fill([][]mPt{roundRect(pill.x, pill.y, pill.w, pill.h, pr)}, linear(mPt{pill.x, 0}, mPt{pill.x + pill.w, 0}, accA(0, .92), accA(1, .92)))
	c.fill([][]mPt{roundRect(pill.x, pill.y, pill.w, pill.h, pr)}, linear(mPt{0, pill.y}, mPt{0, pill.y + pill.h*.62}, sheen(.36*.3*255), withA(c8(255, 255, 255, 255), 0)))
	c.outline(roundRect(pill.x+.5, pill.y+.5, pill.w-1, pill.h-1, pr), true, 1, false, linear(mPt{pill.x, pill.y}, mPt{pill.x + pill.w, pill.y + pill.h}, withA(c8(255, 255, 255, 255), .36*1.8*T.sheenK+.1), withA(c8(255, 255, 255, 255), .2)))
	if h := hov[sel]; h > .01 {
		c.fill([][]mPt{roundRect(pill.x, pill.y, pill.w, pill.h, pr)}, solid(withA(c8(255, 255, 255, 255), 26./255*h)))
	}
	items := func(white bool) {
		for i, o := range opts {
			sl := slot(i)
			var col mCol
			if white {
				col = onAcc(.92)
			} else {
				b := T.text // (every tab label in the normal text colour - no dimmer unselected ones)
				col = mixC(b, withA(u.accent, b.A), .85*hov[i])
			}
			sc := 1 - .06*prs[i]
			lift := -1 * hov[i] * s
			u.textC(c, rect{sl.x, sl.y + lift, sl.w, sl.h}, o, 12.5*sc, col, true)
		}
	}
	items(false)
	oc := c.clip
	c.setClip(math.Max(pill.x, float64(oc[0])), math.Max(pill.y, float64(oc[1])), math.Min(pill.x+pill.w, float64(oc[2])), math.Min(pill.y+pill.h, float64(oc[3])))
	if c.clip[2] > c.clip[0] && c.clip[3] > c.clip[1] {
		items(true)
	}
	c.clip = oc
	return picked
}

// navPages: the dock's pages - every page, or with Clipping only (no blur at all) Home, Library, Recording, Themes, Settings
func (a *appUI) navPages() (ids []int, names, glyphs, tips []string) {
	order := []int{pageClips, pageLive, pageLibrary, pageRecording, pageThemes, pageSettings}
	if a.u.set.Noob {
		order = []int{pageRecording, pageClips, pageLive, pageLibrary, pageThemes, pageSettings}
	}
	for _, i := range order {
		if a.u.set.ClipOnly && (i == pageLive || (a.u.set.Noob && i == pageClips)) {
			continue
		}
		name := pageNames[i]
		if (a.u.set.Noob && i == pageRecording) || (a.u.set.ClipOnly && i == pageClips) {
			name = "Home"
		}
		tip := name + "   (Ctrl+" + itoa(len(ids)+1) + ")"
		ids, names, glyphs, tips = append(ids, i), append(names, name), append(glyphs, navGlyphs[i]), append(tips, tip)
	}
	return
}

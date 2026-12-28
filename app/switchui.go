package main

// Themes > Page switches: one of the animations at a time, each with a Preview that walks through a few pages and comes back to
// exactly this spot, their speed, and keeping them with a theme.

import "math"

type switchPreview struct {
	on    bool
	kind  string
	steps []int
	i     int
	wait  float64
	home  int
	at    mPt // where it was pressed (Ripple starts there)
	mouse *event
}

const previewHold = .3 // s each page is left standing

func (a *appUI) startPreview(kind string) {
	u := a.u
	if a.pv.on {
		return
	}
	u.closePopup()
	u.commitEdit()
	a.pv = switchPreview{on: true, kind: kind, home: u.page, at: mPt{u.mx, u.my}, mouse: &event{k: evMove, x: u.mx, y: u.my}}
	// one side, across to the other, and home again: every way they can go
	for _, p := range []int{pageRecording, pageSettings, u.page} {
		if n := len(a.pv.steps); n > 0 || p != u.page {
			a.pv.steps = append(a.pv.steps, p)
		}
	}
	u.hot, u.act, u.down = "", "", false
	u.mx, u.my = -1e4, -1e4
}

// endPreview: back on the page it was started from, at once
func (a *appUI) endPreview() {
	if a.pv.on {
		a.pv.on = false
		a.u.pfx = nil
		a.u.page = a.pv.home
		a.u.full = true
	}
}

// previewEvents: while a preview runs it has the window to itself: clicks, keys and the wheel go nowhere. Only the page shown changes;
// what's open, scrolled to and typed on the page it started from isn't touched, nor is anything saved or told to the engine
func (u *UI) previewEvents(evs []event) []event {
	a := u.ui
	v := &a.pv
	if !v.on {
		return evs
	}
	for i := range evs {
		if evs[i].k == evMove || evs[i].k == evLeave {
			e := evs[i]
			v.mouse = &e
		}
	}
	u.busy = true
	u.hot, u.act, u.down = "", "", false // (nothing is under the pointer: no glow, no tips)
	u.mx, u.my = -1e4, -1e4
	if u.pfx != nil {
		return nil
	}
	if v.wait -= math.Min(u.dt, .05); v.wait > 0 {
		return nil
	}
	if v.i >= len(v.steps) {
		v.on = false
		return []event{*v.mouse}
	}
	p := v.steps[v.i]
	v.i++
	v.wait = previewHold
	if v.i == len(v.steps) {
		v.wait = 0
	}
	u.startSwitch(SwitchSettings{v.kind, u.sw().Speed}, a.pageDir(p))
	if u.pfx != nil {
		u.pfx.ox, u.pfx.oy = v.at.X, v.at.Y
	}
	u.page = p
	u.full = true
	return nil
}

func (a *appUI) switchSettings(c *mCanvas, r rect) float64 {
	u, s := a.u, a.u.s
	sw := u.sw()
	changed := func() { u.save(); u.changed = true }
	var rows []tweakRow
	for _, k := range switchKinds {
		rows = append(rows, tweakRow{id: "psw:" + k.id, h: 54 * s, body: func(c *mCanvas, x, y, w float64) float64 {
			on := sw.Kind == k.id
			cy := y + 23*s
			id := "psw:" + k.id
			tr := rect{x + w - 46*s, cy - 15*s, 46 * s, 30 * s}
			pr := rect{tr.x - 104*s, cy - 15*s, 88 * s, 30 * s}
			u.mark(id+"#l", rect{x, y, pr.x - x - 8*s, 46 * s}, newH().b(on).s(k.name).h)
			if !c.NoDraw {
				u.textAt(c, x, cy-8*s, k.name, 13.5, textC(), on)
				u.textFit(c, x, cy+10*s, pr.x-x-12*s, k.tip, 11.5, muted(), false)
			}
			if u.btn(c, id+":pv", pr, "Preview", stGlass, true, "See it: a few pages go by and you're back here") {
				a.startPreview(k.id)
			}
			if u.toggle(c, id, tr, "", on, true, "") {
				if sw.Kind = k.id; on {
					sw.Kind = "none"
				}
				changed()
			}
			return 54 * s
		}})
	}
	rows = append(rows, tweakRow{id: "psw:all", h: 122 * s, body: func(c *mCanvas, x, y, w float64) float64 {
		cw := math.Min(w, 520*s)
		tip := "How fast pages change: 1.00× is normal, 2.00× twice as fast. The Animation speed under Liquid glass counts too."
		val := fmtF(sw.Speed, 2) + "×"
		y += 8 * s
		u.mark("psw:speed:l", rect{x, y, cw, 22 * s}, newH().s(val).f(cw).h)
		u.addHit("psw:speed:l", rect{x, y, cw, 22 * s}, false, tip)
		if !c.NoDraw {
			u.textAt(c, x, y+10*s, "Animation speed", 13, textC(), false)
			u.textAt(c, x+cw-u.tw(val, 12, true), y+10*s, val, 12, muted(), true)
		}
		// (1× is the slider's middle)
		pos := func(v float64) float64 {
			if v < 1 {
				return (v - switchSlow) / (1 - switchSlow) / 2
			}
			return .5 + (v-1)/(switchFast-1)/2
		}
		u.slider(c, "psw:speed", rect{x - 8*s, y + 22*s, cw + 16*s, 28 * s}, pos(sw.Speed), 0, 1, true, tip, func(v float64) {
			if v < .5 {
				v = switchSlow + v*2*(1-switchSlow)
			} else {
				v = 1 + (v-.5)*2*(switchFast-1)
			}
			if v = math.Round(v*20) / 20; math.Abs(v-1) < .04 {
				v = 1
			}
			sw.Speed = clampF(v, switchSlow, switchFast)
			changed()
		})
		y += 64 * s
		if u.btn(c, "psw:reset", rect{x, y, 180 * s, 34 * s}, "Reset page switches", stQuiet, true, "Back to the defaults") {
			*sw = defaultSwitch()
			changed()
		}
		name := u.themeName(u.set.Theme)
		if u.btn(c, "psw:savetheme", rect{x + 192*s, y, 180 * s, 34 * s}, "Save to theme", stPrimary, true,
			"Remember this page switch and its speed for "+name+" only. Themes you never save to all share one.") {
			u.saveSwitchToTheme()
		}
		if u.ownSwitch(u.set.Theme) {
			if u.btn(c, "psw:shared", rect{x + 384*s, y, 200 * s, 34 * s}, "Use shared switch", stQuiet, true,
				name+" goes back to the page switch every other theme shares") {
				u.useSharedSwitch()
				changed()
			}
			u.mark("psw:ownnote", rect{x + 596*s, y, w - 596*s, 34 * s}, newH().s(name).h)
			if !c.NoDraw {
				u.textFit(c, x+596*s, y+17*s, w-596*s, name+" has its own page switch", 12, muted(), false)
			}
		}
		return 122 * s
	}})
	return a.tweakSection(c, "switch", r.x, r.y, r.w, "film", "Page switches", "How one page gives way to the next", rows)
}

package main

// Home's recording rate: a small wheel in a button, turned or typed in, as the config window's are. What's picked only waits
// there; Apply comes up to the right of it while it isn't the rate in use, and goes when it is. Nothing else moves for it.

import (
	"math"
	"strconv"
	"strings"
)

const homeRateID = "home:fps"

type homeRateCtl struct {
	wh     cfgWheel
	saved  string  // the rate in use, as the wheel last knew it
	staged string  // the one picked
	sent   string  // applied just now: the rate in use as soon as the engine says so
	sentT  float64 //
}

var homeRates = &cfgDef{key: "fps", num: true, vals: []string{"24", "25", "30", "48", "50", "60", "72", "75", "90", "100", "120", "144", "160", "165", "180", "200", "240", "280", "300", "360", "390", "480", "500", "540"}}

func validRate(v string) (string, bool) {
	n, err := strconv.Atoi(strings.TrimSpace(v))
	return strconv.Itoa(n), err == nil && n >= 1 && n <= 1000
}

// rateNow: the rate in use (what was just applied counts), and the one picked or being typed
func (a *appUI) rateNow() (saved, picked string, ok bool) {
	u, st := a.u, &a.rate
	saved = a.ctl(IDC_FPS).T
	if st.sent != "" {
		if saved == st.sent || u.t-st.sentT > 2 {
			st.sent = ""
		} else {
			saved = st.sent
		}
	}
	if saved != st.saved { // (changed elsewhere: whatever waited here is gone)
		st.saved, st.staged, st.wh.ready = saved, saved, false
	}
	picked = st.staged
	if u.edit != nil && u.edit.id == homeRateID {
		return saved, string(u.edit.text), func() bool { _, ok := validRate(string(u.edit.text)); return ok }()
	}
	return saved, picked, true
}

// rateDirty: something else than the rate in use is picked (0..1, as Apply comes and goes)
func (a *appUI) rateDirty() float64 {
	saved, picked, ok := a.rateNow()
	v, _ := validRate(picked)
	return a.u.tween("home:apply", b2f(ok && v != saved && saved != ""), 260, curveCubic)
}

// homeRate: r is the button's place; the wheel's rows above and below it show faintly around it
func (a *appUI) homeRate(c *mCanvas, r rect) {
	u, s, st := a.u, a.u.s, &a.rate
	a.rateNow()
	id, on := homeRateID, a.ctl(IDC_FPS).E != 0
	stage := func(v string) {
		if n, ok := validRate(v); ok {
			st.staged, st.wh.ready = n, false
		} else {
			u.say("Choose 1 to 1000 FPS")
		}
		u.changed = true
	}
	typing := u.edit != nil && u.edit.id == id
	wh := &st.wh
	wh.rowH = 31.5
	if !wh.ready && !wh.drag {
		vals, at := homeRates.valsWith(st.staged)
		wh.vals, wh.pos = vals, float64(at)
		wh.target, wh.vel, wh.idx, wh.n, wh.ready = wh.pos, 0, at, len(vals), true
	}
	hv := u.ease(id+"#h", b2f(on && u.hovered(id)), 14)
	edge := u.tween(id+"#edge", b2f(typing), 260, curveCubic) // (its outline while it's typed in: in and out as Apply comes and goes)
	drum := rect{r.x, r.cy() - 38*s, r.w, 76 * s}
	live := on && u.dialog == nil && !typing
	if !c.NoDraw {
		u.paintGlass(c, r.x, r.y, r.w, r.h, r.h/2, mixC(surface(18), surface(30), hv), .22, .10)
		if edge > .002 {
			c.outline(roundRect(r.x+.5, r.y+.5, r.w-1, r.h-1, (r.h-1)/2), true, 1, false, solid(withA(u.accent, .9*edge)))
		}
	}
	if typing { // the same button, rows and letters: only the number in the middle is typed now
		u.mark(id+":rows", drum, newH().f(wh.pos, hv, r.w, edge).h)
		if u.rec {
			wh.drag, wh.pos, wh.target, wh.vel = false, math.Round(wh.pos), math.Round(wh.pos), 0
		}
		oc := c.clip
		for _, y := range [][2]float64{{drum.y, r.y}, {r.y + r.h, drum.y + drum.h}} {
			c.setClip(float64(oc[0]), math.Max(y[0], float64(oc[1])), float64(oc[2]), math.Min(y[1], float64(oc[3])))
			u.wheelDraw(c, wh, id, "", func(v string) string { return v + " FPS" }, wh.vals, drum, drum.h, false, 0, func(int) {})
		}
		c.clip = oc
		u.boxSuffix = " FPS"
		u.textBox(c, id, r, st.staged, true, on, "", stage)
		u.boxSuffix = ""
		return
	}
	old := c.Alpha
	if !on {
		c.Alpha *= .45
	}
	u.wheelDraw(c, wh, id, "Recording frame rate. Scroll or drag to turn it, click to type one. Apply uses it.", func(v string) string { return v + " FPS" }, wh.vals, drum, drum.h, live, 0, func(i int) {
		st.staged = wh.vals[i]
		u.changed = true
	})
	c.Alpha = old
	if u.rec && live && u.clicked == id && wh.moved < 4*s && math.Abs(wh.downY-r.cy()) < 17*s && !wh.drag { // pressed in the middle: typed
		n := len([]rune(st.staged))
		u.edit = &textEdit{id: id, text: []rune(st.staged), caret: n, numeric: true, commit: stage}
		u.changed = true
	}
	u.mark(id, drum, newH().f(wh.pos, hv, r.w, b2f(on), edge).s(st.staged).h)
}

// homeApply: the button beside it, always at the same place and size: it only fades in and out
func (a *appUI) homeApply(c *mCanvas, r rect) {
	u, st, k := a.u, &a.rate, a.rateDirty()
	u.mark("home:apply:off", r, newH().f(k).h)
	if !c.NoDraw && k < .98 { // (nothing to apply: its place, dim)
		c.outline(roundRect(r.x+.5, r.y+.5, r.w-1, r.h-1, (r.h-1)/2), true, 1, false, solid(ink(22*(1-k))))
		u.textC(c, r, "Apply", 13, withA(muted(), muted().A*.5*(1-k)), true)
	}
	if k < .02 {
		return
	}
	old := c.Alpha
	c.Alpha = old * k
	_, picked, ok := a.rateNow() // (a press commits what's being typed first)
	if u.btn(c, "home:apply", r, "Apply", stPrimary, k > .5, "Use this recording frame rate") {
		if u.edit != nil && u.edit.id == homeRateID {
			u.commitEdit()
			_, picked, ok = a.rateNow()
		}
		if n, good := validRate(picked); ok && good {
			st.staged, st.saved, st.sent, st.sentT = n, n, n, u.t
			st.wh.ready = false
			u.eng.Set(IDC_FPS, n)
			u.changed = true
		}
	}
	c.Alpha = old
}

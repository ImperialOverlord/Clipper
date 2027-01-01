package main

import (
	"math"
	"strings"
)

// The row over "Blur now": the queue's own button while clips wait in it, and while a blur runs Cancel (thrown away) and Keep progress (finished
// as far as it got). It opens when there's something for it and shuts after: the buttons under it never move.

// queueRowK: how far it's open
func (a *appUI) queueRowK() float64 {
	u := a.u
	k := a.ctl(IDC_BLEND)
	on := b2f(k.T == "Cancel" || k.E != 0)
	if u.t-a.backAt < .3 && u.rec && !u.warming { // (just back from the tray: what changed meanwhile is simply there)
		u.tweens["acts:blend"] = &tween{from: on, to: on, t0: -1e9, seen: u.frameNo}
	}
	return u.tween("acts:blend", on, 200, curveCubic)
}

func (a *appUI) queueRow(c *mCanvas, r rect, open float64) {
	u, s := a.u, a.u.s
	k := a.ctl(IDC_BLEND)
	run := k.T == "Cancel"
	two := u.tween("acts:two", b2f(run), 200, curveCubic)
	u.mark("clips:acts", rect{r.x - 4*s, r.y - 4*s, r.w + 8*s, r.h + 8*s}, newH().f(open, two).h)
	if open < .002 {
		return
	}
	oc, oa := c.clip, c.Alpha
	if open < .999 {
		c.setClip(float64(oc[0]), math.Max(r.y-4*s, float64(oc[1])), float64(oc[2]), math.Min(r.y+42*s*open, float64(oc[3])))
	}
	c.Alpha = oa * open
	label, bw := strings.Replace(amp(k.T), "Blend", "Blur", 1), r.w
	if run {
		label, bw = "Cancel", (r.w-8*s)/2
	}
	a.cBtn(c, IDC_BLEND, rect{r.x, r.y, bw, r.h}, stGlass, label)
	if run {
		c.Alpha = oa * open * (.25 + .75*two)
		a.cBtn(c, IDC_BLENDKEEP, rect{r.x + bw + 8*s, r.y, bw, r.h}, stPrimary, "Keep progress")
	}
	c.clip, c.Alpha = oc, oa
}

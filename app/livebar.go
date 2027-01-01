package main

// The bar under the live view is the clip from end to end, filled where its frames are made, so the picture above it is always the
// end of what's filled. With Turbo several stretches fill at once: a dot marks the one the picture is from.

import (
	"math"
	"strconv"
	"strings"
)

type madeRange struct {
	a, b float64 // 0..1 of the clip
	pic  bool    // the picture is its newest frame
}

type liveBarCtl struct {
	item  int
	frame uint64
	shown []madeRange
}

// madeRanges: "0-253*,500-748", in thousandths; none if it isn't that
func madeRanges(v string) (o []madeRange) {
	for _, f := range strings.Split(v, ",") {
		r := madeRange{pic: strings.HasSuffix(f, "*")}
		a, b, ok := strings.Cut(strings.TrimSuffix(f, "*"), "-")
		x, e1 := strconv.Atoi(a)
		y, e2 := strconv.Atoi(b)
		if !ok || e1 != nil || e2 != nil || x < 0 || y < x || y > 1000 || len(o) > 0 && float64(x)/1000 < o[len(o)-1].b {
			return nil
		}
		r.a, r.b = float64(x)/1000, float64(y)/1000
		o = append(o, r)
	}
	return o
}

// step: every end glides to where the engine last said it is; nothing that was filled ever empties, unless it starts over
func (l *liveBarCtl) step(to []madeRange, dt float64) (moving bool) {
	whole := func(v []madeRange) (t float64) {
		for _, r := range v {
			t += r.b - r.a
		}
		return
	}
	if whole(to) < whole(l.shown)-.02 {
		l.shown = nil
	}
	now := make([]madeRange, len(to))
	for i, r := range to {
		x := r.a
		for _, was := range l.shown { // (stretches that met are one)
			if was.a <= x+.0015 && was.b > x {
				x = was.b
			}
		}
		x = math.Min(x, r.b)
		if x += (r.b - x) * (1 - math.Exp(-dt*7)); r.b-x < .0004 {
			x = r.b
		}
		moving = moving || x < r.b
		now[i] = madeRange{r.a, x, r.pic}
	}
	l.shown = now
	return moving
}

func (a *appUI) liveBar(c *mCanvas, r rect, it QItem, p float64, run bool) {
	u, s, l := a.u, a.u.s, &a.lbar
	to := madeRanges(it.Made)
	if !run || to == nil {
		l.shown = nil
		a.scanBar(c, r, it.ID, p, run)
		return
	}
	if u.rec && l.frame != u.frameNo {
		if l.item != it.ID {
			l.item, l.shown = it.ID, nil
		}
		l.frame = u.frameNo
		l.step(to, math.Min(.1, u.dt))
		delete(a.progs, "scanbar")
		u.ambient, u.calm = true, true // (the light in it keeps moving, as in every bar at work)
	}
	h := newH().f(u.t)
	for _, m := range l.shown {
		h = h.f(m.a, m.b, b2f(m.pic))
	}
	u.mark("scanbar", r, h.h)
	track := rect{r.x + 1, r.cy() - 4*s, r.w - 2, 8 * s}
	if c.NoDraw || track.w <= 0 {
		return
	}
	u.progressTrack(c, track, 0, false)
	for i := 0; i < len(l.shown); i++ {
		m := l.shown[i]
		for i+1 < len(l.shown) && l.shown[i+1].a <= m.b+.0015 { // (side by side: one piece)
			i++
			m.b, m.pic = l.shown[i].b, l.shown[i].pic
		}
		if m.b <= m.a {
			continue
		}
		f := rect{track.x + track.w*m.a, track.y, math.Max(track.h, track.w*(m.b-m.a)), track.h}
		u.progressFill(c, track, f, u.t)
		if m.pic && len(l.shown) > 1 {
			d := 12 * s
			c.fill([][]mPt{roundRect(math.Min(f.x+f.w, track.x+track.w)-d*.7, track.cy()-d/2, d, d, d/2)}, solid(textC()))
		}
	}
}

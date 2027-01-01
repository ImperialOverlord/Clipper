package main

import "math"

// rowGlow: the highlight of a menu: one pill that glides to the row under the pointer. It sets off in the same frame the pointer gets
// there and covers the way by the same curve at every refresh rate
type rowGlow struct {
	y, a  float64
	v     float64 // how fast it goes (y a second), for its blur
	moved bool
}

const glowRate = 32 // (95% there after 0.09 s)

// step: one frame of dt seconds towards the row at y (on: a row is pointed at); true while it still moves
func (g *rowGlow) step(y float64, on bool, dt, k float64) bool {
	to := b2f(on)
	if !g.moved { // (setting off: the time the window slept before isn't part of the way)
		dt = math.Min(dt, 1./120)
	}
	if on && g.a < .02 { // it comes up where the pointer is
		g.y = y
	}
	was := g.y
	defer func() {
		if dt > 0 { // (the same moment drawn again: as fast as it was)
			g.v = (g.y - was) / dt
		}
	}()
	if k <= .001 {
		if g.a = to; on {
			g.y = y
		}
		g.moved = false
		return false
	}
	if on {
		g.y = y + (g.y-y)*math.Exp(-glowRate/k*dt)
	}
	g.a = to + (g.a-to)*math.Exp(-(18+30*to)/k*dt)
	if math.Abs(g.a-to) < .004 {
		g.a = to
	}
	if on && math.Abs(g.y-y) < .002 {
		g.y = y
	}
	g.moved = g.a != to || on && g.y != y
	return g.moved
}

// listGlow: the same highlight in a scrolled list, in the list's own coordinates (it scrolls with it). When rows open or shut it moves along
// with the row it's on
type listGlow struct {
	rowGlow
	at    int
	atY   float64
	alpha float64 // as drawn: it melts into a row that's lit already (open, or selected)
}

// glide: one frame of it, over n rows: row(i) is its box, lit(i) how lit it is already (0..1) and that light's box
func (u *UI) glide(g *listGlow, list string, n int, row func(i int) rect, on int, lit func(i int) (float64, rect)) {
	if !u.rec {
		return
	}
	if key := "glow:" + list; u.animF[key] != u.frameNo {
		u.animF[key] = u.frameNo
		if g.a > 0 && g.at < n {
			g.y += row(g.at).y - g.atY
		}
		y := g.y
		if on >= 0 {
			g.at, y = on, row(on).y
		}
		if g.step(y, on >= 0, math.Min(.05, u.dt), speedOf(u.set.Glass.Motion)) {
			u.busy = true
		}
	}
	if g.at >= n {
		g.a, g.alpha = 0, 0
		return
	}
	g.atY = row(g.at).y
	k, h := 0., row(g.at).h
	for i := 0; i < n && g.a > 0; i++ {
		if l, r := lit(i); l > 0 {
			k += l * clampF((math.Min(g.y+h, r.y+r.h)-math.Max(g.y, r.y))/h, 0, 1)
		}
	}
	g.alpha = g.a * (1 - math.Min(1, k))
}

// rowAt: the row the pointer is on; over the gaps between rows the nearest one, so the highlight doesn't blink on the way
func (u *UI) rowAt(list string, n int, row func(i int) rect) int {
	if n == 0 || u.down || u.hot != "scroll:"+list {
		return -1
	}
	a, b := row(0), row(n-1)
	if u.mx < a.x || u.mx >= a.x+a.w || u.my < a.y || u.my >= b.y+b.h {
		return -1
	}
	best, d := -1, math.Inf(1)
	for i := 0; i < n; i++ {
		r := row(i)
		if v := math.Max(r.y-u.my, u.my-r.y-r.h); v < d {
			best, d = i, v
		}
	}
	return best
}

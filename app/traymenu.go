package main

import "math"

type trayItem struct {
	label string
	on    bool // enabled
	act   func()
	sep   bool // a line above it
}

// drawTrayMenu: the tray's glass menu over the desktop picture shot, into bits (premultiplied). base keeps its glass, which stays the same
// while it's open: a frame of the highlight is a copy and the labels
func drawTrayMenu(u *UI, shot, bits []byte, W, H int, bd float64, items []trayItem, glow rowGlow, base *[]byte, intro, click *clickFx, clickRow int, rowRect func(int) rect) {
	s := u.s
	x, y, w, hh := bd, bd, float64(W)-2*bd, float64(H)-2*bd
	back := newCanvas(W, H, shot)
	lc := newCanvas(W, H, bits)
	body := roundRect(x, y, w, hh, 16*s)
	if base != nil && len(*base) == len(bits) {
		copy(bits, *base)
	} else {
		for _, g := range [][2]float64{{8, .025}, {6, .035}, {4, .05}, {2, .07}} {
			gr := g[0] * s
			lc.fill([][]mPt{roundRect(x-gr, y-gr+6*s, w+2*gr, hh+2*gr, 16*s+gr)}, solid(withA(T.shadow, clampF(g[1]*T.shadowK*1.6, 0, 1))))
		}
		pc, rv, gs, dy0 := u.paintClip, u.revealing, u.gsq, u.glassDY
		u.paintClip, u.revealing, u.gsq, u.glassDY = [4]int{0, 0, W, H}, 0, rect{}, 0
		gp := u.glassPieceFor(back, x, y, w, hh, 16*s, u.floatTint())
		u.paintClip, u.revealing, u.gsq, u.glassDY = pc, rv, gs, dy0
		if gp != nil {
			u.blitPiece(lc, gp)
		} else {
			lc.fill([][]mPt{body}, solid(tc(34, 40, 68, 240)))
		}
		lc.fill([][]mPt{body}, linear(mPt{x, y}, mPt{x, y + hh*.44}, withA(c8(255, 255, 255, 255), .10*u.gv.hl), withA(c8(255, 255, 255, 255), 0)))
		lc.outline(body, true, math.Max(1, s), false, solid(withA(c8(255, 255, 255, 255), .10)))
		for i, it := range items {
			if rr := rowRect(i); it.sep {
				lc.fill([][]mPt{roundRect(rr.x+10*s, rr.y-5*s, rr.w-20*s, math.Max(1, s), 0)}, solid(ink(16)))
			}
		}
		if base != nil {
			*base = append((*base)[:0], bits...)
		}
	}
	if glow.a > .004 && len(items) > 0 {
		rr := rowRect(0)
		lc.fill([][]mPt{roundRect(rr.x+4*s, glow.y, rr.w-8*s, rr.h, 10*s)}, solid(ink(34*glow.a)))
	}
	if len(intro.rs) > 0 {
		intro.paint(u, lc, [][]mPt{body}, rect{x, y, w, hh}, accFx())
	}
	if len(click.rs) > 0 && clickRow >= 0 {
		rr := rowRect(clickRow)
		cr := rect{rr.x + 4*s, rr.y, rr.w - 8*s, rr.h}
		click.paint(u, lc, [][]mPt{roundRect(cr.x, cr.y, cr.w, cr.h, 10*s)}, cr, accFx())
	}
	for i, it := range items {
		rr := rowRect(i)
		col := textC()
		if !it.on {
			col = withA(col, .4)
		}
		u.textFit(lc, rr.x+16*s, rr.cy(), rr.w-26*s, it.label, 13, col, i == 0)
	}
}

package main

import "math"

// The top bar's buttons (the Replay buffer switch, Save clip, Record) are others on Home than on the rest: going from one to the other they
// are part of the page switch, whichever it is, and leave and come in with the page. The tabs and the window's buttons stay where they are.

// headParts: what was last painted there
type headParts struct {
	two    bool    // with Save clip and Record
	x0, x1 float64 // from the tabs to the recording light
}

// withHead: the switch that begins takes the buttons along (they change, or are still under way from the last one)
func (u *UI) withHead() {
	p := u.pfx
	h := u.head
	if p.headWas == h.two && !p.headOn || h.x1-h.x0 < 40*u.s {
		p.headOn = false
		return
	}
	p.headOn, p.head = true, h
	p.pieces = append([]piece{{rect{h.x0, 0, h.x1 - h.x0, float64(p.top)}, 0}}, p.pieces...)
	p.pageTop, p.top = p.top, 0
}

// headOnly: of a page's layer, nothing in the top bar but the buttons
func (u *UI) headOnly(l *swLayer) {
	p := u.pfx
	if !p.headOn {
		return
	}
	a, b := clampI(int(p.head.x0+9*u.s), 0, u.W), clampI(int(p.head.x1), 0, u.W)
	for y := 0; y < p.pageTop; y++ {
		row := l.px[y*u.W : (y+1)*u.W]
		clear(row[:a])
		clear(row[b:])
		if l.x0[y], l.x1[y] = max(l.x0[y], int32(a)), min(l.x1[y], int32(b)); l.x1[y] <= l.x0[y] {
			l.x0[y], l.x1[y] = 0, 0
		}
	}
}

// keepHead: the rest of the top bar over what the switch drew there, which fades out towards it on both sides
func (u *UI) keepHead(out, page []uint32) {
	p := u.pfx
	if !p.headOn {
		return
	}
	W, soft := u.W, math.Max(1, 11*u.s)
	a, b := clampI(int(p.head.x0), 0, W), clampI(int(math.Ceil(p.head.x1)), 0, W)
	for y := 0; y < p.pageTop; y++ {
		o, n := out[y*W:(y+1)*W], page[y*W:(y+1)*W]
		copy(o[:a], n[:a])
		copy(o[b:], n[b:])
		for i := 0; i < int(math.Ceil(soft)) && a+i < b-1-i; i++ {
			k := ga256(smooth5((float64(i) + .5) / soft))
			o[a+i] = mix32(n[a+i], o[a+i], k)
			o[b-1-i] = mix32(n[b-1-i], o[b-1-i], k)
		}
	}
}

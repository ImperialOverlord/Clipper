package main

// A list whose rows are dragged into order: the held row follows the pointer and the others slide out of its way at the
// display's rate (the audio tracks, the configs in a row).

import "math"

type dragRows struct {
	key      func(j int) string
	hash     func(j int) uint64                         // what row j looks like
	draw     func(rr rect, j int, hv, lift float64)     // the row itself
	controls func(rr rect, j int, id string, held bool) // what's on it (over the row)
	moved    func(from, to int, order []string)         // dropped at another place; order: the keys as they are now
}

// dragList draws n rows from r down (r: the first one), gap apart
func (a *appUI) dragList(c *mCanvas, d *trackDrag, pre string, r rect, gap float64, n int, tip string, l dragRows) {
	u, s := a.u, a.u.s
	top, rowH := r.y, r.h
	if d.from >= n {
		d.from, d.on = -1, false
	}
	to := -1
	if u.rec && u.ev != nil && d.from >= 0 && u.down {
		if !d.on && math.Abs(u.my-d.startY) > 4*s {
			d.on = true
		}
	}
	if d.from >= 0 && d.on {
		d.y = clampF(u.my-d.grab, top-rowH*.3, top+float64(n-1)*(rowH+gap)+rowH*.3)
		to = clampI(int(math.Round((d.y-top)/(rowH+gap))), 0, n-1)
		u.busy = true
	}
	if u.rec && d.from >= 0 && !u.down { // dropped
		if d.on && to >= 0 && to != d.from {
			var order []string
			for j := 0; j < n; j++ {
				if j != d.from {
					order = append(order, l.key(j))
				}
			}
			order = append(order[:to], append([]string{l.key(d.from)}, order[to:]...)...)
			l.moved(d.from, to, order)
		}
		d.from, d.on = -1, false
		u.changed = true
	}
	// where each row sits (the held one excluded; the rest make room at its place)
	slot := func(j int) int {
		if d.from < 0 || !d.on {
			return j
		}
		p := j
		if j > d.from {
			p--
		}
		if p >= to {
			p++
		}
		return p
	}
	for j := 0; j < n; j++ {
		id := pre + l.key(j)
		ty := float64(slot(j)) * (rowH + gap)
		ry := top + u.ease(id+"#y", ty, 24) // eased inside the list (scrolling moves the list, not the rows in it)
		held := d.from == j && d.on
		if held {
			ry = d.y
			u.anim[id+"#y"] = d.y - top
		}
		lift := u.ease(id+"#lift", b2f(held), 20)
		rr := rect{r.x, ry, r.w, rowH}
		hv := u.ease(id+"#h", b2f(u.hovered(id) || held), 18)
		u.mark(id, rect{rr.x - 12*s, rr.y - 12*s, rr.w + 24*s, rr.h + 24*s}, newH().f(ry, hv, lift, float64(j), rr.w).f(float64(l.hash(j)>>12)).h)
		u.addHit(id, rr, true, tip)
		if u.rec && u.ev != nil && u.ev.k == evDown && u.act == id {
			d.from, d.on, d.grab, d.startY = j, false, u.my-ry, u.my
		}
		if !c.NoDraw && !held {
			l.draw(rr, j, hv, lift)
		}
		l.controls(rr, j, id, held)
	}
	// the held row on top of everything, lifted
	if d.from >= 0 && d.on && !c.NoDraw {
		l.draw(rect{r.x, d.y, r.w, rowH}, d.from, 1, u.ease(pre+l.key(d.from)+"#lift", 1, 20))
	}
}

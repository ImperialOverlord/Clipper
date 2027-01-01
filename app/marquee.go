package main

import (
	"math"
	"strings"
)

// Keep the anchor in content space, so scrolling doesn't shift the first row.
type marquee struct {
	on, moved, blank, add bool
	sideways              bool // the list goes to the right (strip18.go): off is how far along it is
	x, y                  float64
	base, selected        map[int]bool
	key                   string
	box                   rect
}

func (m *marquee) selectItems(u *UI, list, prefix, cmd string, area rect, off float64, sel map[int]bool, count int, item func(int) (int, rect)) {
	ox, oy := 0., off
	if m.sideways {
		ox, oy = off, 0
	}
	if u.rec {
		if u.ev != nil && u.ev.k == evDown && u.ev.btn == 0 {
			blank := u.act == "scroll:"+list
			*m = marquee{sideways: m.sideways}
			if count > 0 && area.has(u.mx, u.my) && (blank || strings.HasPrefix(u.act, prefix)) {
				*m = marquee{on: true, sideways: m.sideways, x: u.mx - ox, y: u.my - oy, blank: blank, key: "-", add: u.ctrlHeld != nil && u.ctrlHeld()}
				if m.add {
					m.base = map[int]bool{}
					for k, v := range sel {
						m.base[k] = v
					}
				}
			}
		}
		if !m.on {
			return
		}
		release := !u.down
		if release {
			m.on = false
			u.changed = true
		}
		dx, dy := u.mx-ox-m.x, u.my-oy-m.y
		if math.Max(math.Abs(dx), math.Abs(dy)) > 4*u.s {
			m.moved = true
		}
		if !m.moved {
			if release && m.blank && !m.add {
				u.eng.Send(cmd)
			}
			return
		}
		if release {
			u.clicked = ""
		}
		x0, y0 := math.Min(m.x+ox, u.mx), math.Min(m.y+oy, u.my)
		b := rect{x0, y0, math.Max(1, math.Abs(dx)), math.Max(1, math.Abs(dy))}
		m.box = b
		if sc := u.scroll[list]; sc != nil && !release {
			at, lo, hi := u.my, area.y, area.y+area.h
			if m.sideways {
				at, lo, hi = u.mx, area.x, area.x+area.w
			}
			edge := math.Min(24*u.s, (hi-lo)/4)
			speed := math.Max(0, at-hi+edge) - math.Max(0, lo+edge-at)
			next := clampF(sc.target+clampF(speed, -edge, edge)*22*u.dt, 0, sc.max)
			if next != sc.target {
				sc.target = next
				u.busy = true
			}
		}
		args := []string{cmd}
		m.selected = map[int]bool{}
		for i := 0; i < count; i++ {
			id, r := item(i)
			if m.base[id] || r.x <= b.x+b.w && r.x+r.w >= b.x && r.y <= b.y+b.h && r.y+r.h >= b.y {
				args = append(args, itoa(id))
				m.selected[id] = true
			}
		}
		if k := strings.Join(args, ","); k != m.key {
			m.key = k
			u.eng.Send(args...)
		}
	}
	if m.on && m.moved {
		clear(sel)
		for id := range m.selected {
			sel[id] = true
		}
	}
}
func (m *marquee) draw(u *UI, c *mCanvas, id string, area rect) {
	if !m.on || !m.moved {
		return
	}
	b, s := m.box, u.s
	u.mark(id+":mq", area, newH().f(b.x, b.y, b.w, b.h).h)
	if c.NoDraw {
		return
	}
	b.w = math.Max(2*s, b.w)
	b.h = math.Max(2*s, b.h)
	x, y := math.Max(b.x, area.x), math.Max(b.y, area.y)
	w, h := math.Min(b.x+b.w, area.x+area.w)-x, math.Min(b.y+b.h, area.y+area.h)-y
	if w > 0 && h > 0 {
		rrFill(c, x, y, w, h, math.Min(5*s, math.Min(w, h)/2), withA(u.accent, .16), nil, 0)
		if w > 2*s && h > 2*s {
			c.outline(roundRect(x+.5*s, y+.5*s, w-s, h-s, math.Min(5*s, math.Min(w, h)/3)), true, 1.2*s, false, solid(withA(u.accent, .75)))
		}
	}
}

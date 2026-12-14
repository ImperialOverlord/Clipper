package main

import "testing"

func TestMenuScrollbar40(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageSettings
	u.set.ShowSave = true
	u.frame(c, .016)
	for _, id := range []string{"cue0", "cue1", "cue2", "alerts:position"} {
		press36(t, u, c, id)
		u.frame(c, .4)
		p := u.pop
		if p == nil || p.id != id {
			t.Fatal(id)
		}
		var rail rect
		for _, h := range u.prevHits {
			if h.id == "pop:scroll" {
				rail = h.r
			}
		}
		if len(p.opts) <= 10 {
			if rail.w != 0 {
				t.Fatal("unneeded scrollbar", id)
			}
		} else {
			if rail.w == 0 || rail.x+rail.w > p.box.x+p.box.w {
				t.Fatal("missing or outside", id)
			}
			page := u.scroll["settings"]
			before := page.target
			send := func(k evKind, y float64) {
				u.events = []event{{k: k, x: rail.cx(), y: y}}
				u.frame(c, .016)
				if p.fire >= 0 || page.target != before {
					t.Fatal("scroll affected selection or page", id)
				}
			}
			top, end := rail.y+2, rail.y+rail.h-2
			send(evDown, top)
			send(evMove, end+30)
			send(evUp, end+30)
			if p.scroll != float64(len(p.opts)-10) {
				t.Fatal("bottom", id, p.scroll)
			}
			point32(t, u, "pop:"+itoa(len(p.opts)-1), evDown)
			send(evDown, top)
			send(evUp, top)
			if p.scroll != 0 {
				t.Fatal("track click", id)
			}
		}
		u.closePopup()
		u.frame(c, .4)
	}
}

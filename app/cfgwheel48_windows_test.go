package main

import "testing"

// the wheel over the open config turns its settings and scrolls its list; the clip behind it keeps its zoom, wherever the pointer is
func TestConfigWheelOverClip(t *testing.T) {
	u, c := ui32(t)
	u.set.SetupPending, u.set.InlineLive = false, "no"
	u.page = pageClips
	a := u.ui
	run := func(n int) {
		for i := 0; i < n; i++ {
			u.frame(c, 1./60)
		}
	}
	run(6)
	v := &a.watch
	hold := func() { v.path, v.clips, v.view = `C:\clip.mkv`, true, rect{0, 0, 1440, 960} }
	hold()
	zoom := func() float64 { return v.zoom.level() }
	if !a.watchWheel(event{k: evWheel, x: 700, y: 480, d: 1}) {
		t.Fatal("no zoom without the config")
	}
	v.zoom = zoom488{}
	a.openConfig()
	run(60)
	row := func(pre string) (h hit) {
		for _, h := range u.prevHits {
			if len(h.id) > len(pre) && h.id[:len(pre)] == pre {
				return h
			}
		}
		t.Fatal("no", pre)
		return
	}
	at := row("cfgr:")
	u.events = []event{{k: evMove, x: at.r.cx(), y: at.r.cy()}, {k: evDown, x: at.r.cx(), y: at.r.cy()}, {k: evUp, x: at.r.cx(), y: at.r.cy()}}
	run(60)
	hold()
	at = row("cfgw:")
	sel := at.id[5:]
	was := a.cfg.wheels[sel].target
	u.events = []event{{k: evWheel, x: at.r.cx(), y: at.r.cy(), d: -1}}
	run(1)
	if a.cfg.wheels[sel].target == was {
		t.Error("the setting didn't turn")
	}
	list := row("scroll:cfg")
	sc := u.scroll[list.id[7:]]
	old := sc.target
	for _, p := range []mPt{{list.r.x + 6, list.r.y + list.r.h - 6}, {5, 500}, {1430, 950}} {
		hold()
		u.events = []event{{k: evWheel, x: p.X, y: p.Y, d: -1}}
		run(1)
	}
	if sc.max > 0 && sc.target == old {
		t.Error("the list didn't scroll")
	}
	if zoom() != 1 {
		t.Error("the clip behind it zoomed:", zoom())
	}
}

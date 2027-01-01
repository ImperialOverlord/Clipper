//go:build !windows

package main

import (
	"strings"
	"testing"
)

func TestConfigWheel18(t *testing.T) {
	u, c := gamesUI488(t, 0)
	u.page = pageClips
	for i := 0; i < 20; i++ {
		u.frame(c, .016)
	}
	id := "c" + itoa(IDC_CFGSEL)
	var at rect
	for _, h := range u.prevHits {
		if h.id == id {
			at = h.r
		}
	}
	if at.w == 0 {
		t.Fatal("no config picker on the Clips page")
	}
	cfg := func() int { return u.ui.ctl(IDC_CFGSEL).S }
	turn := func(x, y, d float64) {
		u.handle(event{k: evWheel, x: x, y: y, d: d})
		u.frame(c, .016)
	}
	drainAll488(u.eng)
	x, y := at.x+at.w/2, at.y+at.h/2
	for i, s := range []struct {
		d    float64
		want int
	}{{1, 0}, {-1, 1}, {-1, 2}, {-1, 2}, {1, 1}, {-.25, 1}, {-.25, 1}, {-.25, 1}, {-.25, 2}, {-.5, 2}, {.5, 2}, {.5, 1}, {2, 0}} {
		if turn(x, y, s.d); cfg() != s.want {
			t.Fatalf("step %d (%v): config %d, not %d", i, s.d, cfg()+1, s.want+1)
		}
	}
	if u.pop != nil {
		t.Fatal("a menu opened")
	}
	cmds := strings.Join(drainAll488(u.eng), "")
	if n := strings.Count(cmds, "set\t"+itoa(IDC_CFGSEL)+"\t"); n != 6 {
		t.Fatal(n, cmds)
	}
	for _, w := range []string{"seek", "zoom", "queue"} {
		if strings.Contains(cmds, w) {
			t.Fatal(cmds)
		}
	}
	// beside it: the page's
	was := cfg()
	turn(at.x-30, at.y-200, -3)
	if cfg() != was {
		t.Fatal("turned from outside")
	}
}

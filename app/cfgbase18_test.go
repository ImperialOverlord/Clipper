//go:build !windows

package main

import "testing"

// A wheel that turns and a list that's scrolled in the config window are painted on what's kept of the page behind it: what shows is the same
// to the pixel as all of it painted afresh, also when the page changes meanwhile
func TestConfigOnBase18(t *testing.T) {
	u, c := testUI18(t, pageClips, 1300, 860)
	a := u.ui
	a.openConfig()
	for i := 0; i < 120; i++ {
		u.frame(c, .01)
	}
	a.cfg.sel = cfgDefs[1].key
	for i := 0; i < 120; i++ {
		u.frame(c, .01)
	}
	if !a.cfg.baseOK {
		t.Fatal("nothing kept")
	}
	wh, sc := a.cfg.wheels[a.cfg.sel], u.scroll["cfglist"]
	kept := 0
	check := func(what string) {
		t.Helper()
		was := append([]byte(nil), u.back.Pix...)
		u.full = true
		u.frame(c, 0)
		r := a.cfg.box() // (the light beside Record, near its shadow, breathes)
		for y := int(r.y); y < int(r.y+r.h); y++ {
			for x := int(r.x) * 4; x < int(r.x+r.w)*4; x++ {
				if was[y*c.W*4+x] != u.back.Pix[y*c.W*4+x] {
					t.Fatalf("%s: %d,%d isn't as it is painted afresh: %d, %d", what, x/4, y, was[y*c.W*4+x], u.back.Pix[y*c.W*4+x])
				}
			}
		}
	}
	for i := 0; i < 90; i++ {
		switch i {
		case 2, 7, 12:
			wh.turn(u, -1)
		case 40:
			sc.target = sc.max
		case 60: // the page behind it changes
			u.eng.st.mu.Lock()
			for j := range u.eng.st.q.Items {
				u.eng.st.q.Items[j].Note = "Something else"
			}
			u.eng.st.mu.Unlock()
		}
		if u.frame(c, 1.0/240); a.cfg.baseOK {
			kept++
		}
		if i%9 == 4 {
			check(itoa(i))
		}
	}
	if kept < 80 {
		t.Fatal("not kept: ", kept)
	}
}

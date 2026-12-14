package main

import (
	"bytes"
	"testing"
)

func TestWheelOwnership39(t *testing.T) {
	for _, setup := range []bool{false, true} {
		u, c := fixture36(t)
		u.set.ShowSave = true
		u.page = pageSettings
		key := "settings"
		if setup {
			u.setup = 8
			key = "setup8"
		}
		u.frame(c, .016)
		sc := u.scroll[key]
		if sc == nil {
			t.Fatal(key)
		}
		for _, id := range []string{"cue0", "cue1", "cue2", "alerts:position"} {
			if sc.max > 0 {
				sc.target = 20
				sc.v = 20
			}
			press36(t, u, c, id)
			p := u.pop
			if p == nil || p.id != id {
				t.Fatal("open", key, id)
			}
			pos := sc.pos
			wheel := func(x, y, d float64) {
				u.events = []event{{k: evWheel, x: x, y: y, d: d}}
				u.frame(c, .016)
				if sc.target != pos || sc.pos != pos || sc.v != 0 {
					t.Fatalf("%s %s page moved from %v to %+v", key, id, pos, sc)
				}
			}
			wheel(p.box.cx(), p.box.cy(), -1)
			if p.scroll != float64(min(3, max(0, len(p.opts)-10))) {
				t.Fatal("menu scroll", id, p.scroll)
			}
			wheel(p.box.cx(), p.box.cy(), -100)
			wheel(p.box.cx(), p.box.cy(), -1)
			wheel(p.box.cx(), p.box.cy(), 100)
			wheel(p.r.cx(), p.r.cy(), 1)
			if p.scroll != 0 {
				t.Fatal("top", p.scroll)
			}
			u.closePopup()
			u.frame(c, .4)
		}
		if !setup {
			u.events = []event{{k: evWheel, x: 650, y: 320, d: -1}}
			u.frame(c, .016)
			if sc.target <= sc.pos {
				t.Fatal("page stuck after closing")
			}
		}
	}
}

func TestFeedbackGlass39(t *testing.T) {
	u, c := fixture36(t)
	u.set.Theme = "liquid_blue"
	u.set.ShowSave = true
	u.applyTheme()
	u.frame(c, .016)
	u.paintClip = c.clip
	render := func(value byte, y float64) [4][]byte {
		for i := 0; i < len(c.Pix); i += 4 {
			c.Pix[i], c.Pix[i+1], c.Pix[i+2], c.Pix[i+3] = value, value, value, 255
		}
		u.glassDY = 220 - y
		u.feedbackControls(c, 200, y, 660)
		var pixels [4][]byte
		for i, g := range u.feedbackGlass {
			if g.piece == nil {
				t.Fatal("missing field", i)
			}
			pixels[i] = bytes.Clone(g.piece.px)
		}
		return pixels
	}
	a, b, d := render(20, 220), render(220, 220), render(20, 200)
	for i := range a {
		if bytes.Equal(a[i], b[i]) || !bytes.Equal(a[i], d[i]) {
			t.Fatal("stale field", i)
		}
	}
}
func TestLiveMenu39(t *testing.T) {
	u, c := fixture36(t)
	u.set.Theme = "liquid_blue"
	u.applyTheme()
	u.frame(c, .016)
	for _, opts := range [][]string{instruments[0], instruments[1], positions} {
		p := &popup{opts: opts, r: rect{340, 230, 260, 34}, speed: 2.2}
		u.openPopup(p)
		u.paintClip = c.clip
		render := func(value byte) []byte {
			for i := 0; i < len(c.Pix); i += 4 {
				c.Pix[i], c.Pix[i+1], c.Pix[i+2], c.Pix[i+3] = value, value, value, 255
			}
			u.drawPopup(c)
			return bytes.Clone(p.surface)
		}
		for _, dt := range []float64{.04, .30, 1.2, .04} {
			if dt == .04 && u.t-p.t0 > 1 {
				u.closePopup()
			}
			u.t += dt
			a, b := render(20), render(220)
			if len(a) == 0 || bytes.Equal(a, b) || !bytes.Equal(a, render(20)) {
				t.Fatalf("stale glass at %v, closing=%v", u.t-p.t0, p.closing)
			}
		}
	}
}

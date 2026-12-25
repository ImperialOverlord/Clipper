package main

import "testing"

// Settings: every card has its controls at any width, Simple setup sits under the groups at the right, and what moved to
// Recording is found by a search.
func TestSettings488(t *testing.T) {
	for _, W := range []int{1900, 1000} {
		u, _ := fixture36(t)
		c := newCanvas(W, 1000, make([]byte, W*1000*4))
		u.page = pageSettings
		frames := func(n int) {
			for i := 0; i < n; i++ {
				u.frame(c, .1)
			}
		}
		frames(20)
		hit := func(id string) (rect, bool) {
			for _, h := range u.hits {
				if h.id == id {
					return h.r, true
				}
			}
			return rect{}, false
		}
		shot488(c, "settings_"+itoa(W))
		g, ok := hit("set:guide")
		if !ok || g.cx() < float64(W)/2 {
			t.Fatal("Simple setup isn't at the top right", g)
		}
		for _, id := range []string{"set:auto", "set:tray", "set:legacy", "set:update", "cue0", "alerts:on", "set:showhome", "set:num", "keys:bind"} { // (each on the page, wherever it's scrolled to)
			found := false
			for _, at := range []float64{0, 1e5} {
				u.scrollTo("settings", at)
				u.full = true
				frames(12)
				if r, ok := hit(id); ok && r.x >= 0 && r.x+r.w <= float64(W) {
					found = true
				}
			}
			if !found {
				t.Fatal("Settings is missing ", id)
			}
		}
		u.scrollTo("settings", 0)
		frames(12)
		for q, id := range map[string]string{"blurred": "rec:found:folders", "mix": "rec:found:audio", "simple": "set:guide", "tray": "set:tray"} {
			u.tools.query = q
			u.full = true
			frames(6)
			if _, ok := hit(id); !ok {
				t.Fatal("a search for", q, "doesn't find", id)
			}
		}
		u.tools.query = ""
		for _, id := range []string{"audio", "folders"} {
			u.page = pageRecording
			for _, k := range []string{"capture", "encode", "audio", "keys", "folders", "games"} {
				u.ui.sec(k).open, u.ui.sec(k).el = k == id, map[bool]float64{true: 99999}[k == id]
			}
			u.full = true
			frames(25)
			u.scrollTo("rec", 100000)
			frames(10)
			shot488(c, "rec_"+id+"_"+itoa(W))
			if _, ok := hit(map[string]string{"audio": "audio:mix", "folders": "output:custom"}[id]); !ok {
				t.Error("Recording is missing what moved to", id)
			}
		}
	}
}

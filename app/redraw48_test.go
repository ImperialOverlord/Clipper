//go:build !windows

package main

import (
	"math/rand"
	"testing"
)

// Only what changed is drawn again. Whatever is done on whatever page, that has to look the same as drawing everything: a control that
// paints outside the part being redrawn, or forgets to say that it moved, leaves pieces behind that nothing ever cleans up.
func TestRedraw48(t *testing.T) {
	u, c := gamesUI488(t, 4)
	r := rand.New(rand.NewSource(5))
	u.set.Glass.Motion = 0
	u.eng.st.mu.Lock() // (nothing that moves by itself: the recording light, a progress bar)
	u.eng.st.misc.Rec = 0
	for i := range u.eng.st.q.Items {
		if u.eng.st.q.Items[i].St == 1 {
			u.eng.st.q.Items[i].St = 5
		}
	}
	u.eng.st.mu.Unlock()
	same := func(what string) {
		t.Helper()
		for i := 0; i < 30; i++ { // (settled)
			u.ev = nil
			u.frame(c, .05)
		}
		done := func() { // glass over a frame's time is drawn in the next ones, and it has to come to an end however slow the PC
			for i := 0; len(u.redo) > 0; i++ {
				if i == 60 {
					t.Fatal(what, ": never finished drawing")
				}
				u.frame(c, 0)
			}
		}
		done()
		part := append([]byte(nil), c.Pix...)
		u.full = true
		u.frame(c, 0)
		done()
		bad, x0, y0, x1, y1 := 0, c.W, c.H, 0, 0
		for i := 0; i < len(part); i += 4 {
			for k := 0; k < 3; k++ {
				if d := int(part[i+k]) - int(c.Pix[i+k]); d > 16 || d < -16 {
					x, y := i/4%c.W, i/4/c.W
					bad++
					x0, y0, x1, y1 = min(x0, x), min(y0, y), max(x1, x), max(y1, y)
					break
				}
			}
		}
		if bad > 8 { // (an edge that settled a hundredth of a pixel elsewhere)
			t.Errorf("%s: %d pixels differ from a full drawing, in %d,%d - %d,%d", what, bad, x0, y0, x1, y1)
		}
	}
	at := func(x, y float64, k evKind) { // a pointer event
		u.events = append(u.events, event{k: k, x: x, y: y})
		u.frame(c, .016)
	}
	for _, p := range []int{pageHome, pageClips, pageLive, pageLibrary, pageRecording, pageThemes, pageSettings} {
		u.ui.goPage(p)
		for i := 0; i < 20; i++ {
			u.frame(c, .05)
		}
		same("page " + pageNames[p%len(pageNames)])
		for _, id := range []string{"capture", "audio", "keys", "folders", "games", "glass"} {
			for _, h := range u.hits {
				if h.id == "sec:"+id && r.Intn(3) > 0 {
					at(h.r.cx(), h.r.cy(), evMove)
					at(h.r.cx(), h.r.cy(), evDown)
					at(h.r.cx(), h.r.cy(), evUp)
					break
				}
			}
			for i := 0; i < 12; i++ {
				u.frame(c, .05)
			}
		}
		same("folders on page " + pageNames[p%len(pageNames)])
		for i := 0; i < 25 && len(u.hits) > 0; i++ { // the pointer over things, and a wheel now and then
			h := u.hits[r.Intn(len(u.hits))]
			at(h.r.x+h.r.w*r.Float64(), h.r.y+h.r.h*r.Float64(), evMove)
			if r.Intn(3) == 0 {
				u.events = append(u.events, event{k: evWheel, x: h.r.cx(), y: h.r.cy(), d: float64(r.Intn(3) - 1)})
				u.frame(c, .016)
			}
		}
		same("the pointer over page " + pageNames[p%len(pageNames)])
	}
	u.ui.goPage(pageClips)
	u.eng.st.mu.Lock()
	u.eng.st.q.Sel = nil // nothing picked: fewer buttons under the list
	u.eng.st.mu.Unlock()
	u.changed = true
	same("nothing picked")
	u.set.Folds = map[string]bool{"more": true, "file": true}
	u.changed = true
	same("the lesser export options")
	u.ui.openConfig()
	same("the config window")
	u.ui.closeConfig()
	same("the config window shut")
	u.openSetup()
	for i := 1; i <= 8; i++ {
		u.setup = i
		u.changed = true
		same("Simple setup, page " + itoa(i))
	}
}

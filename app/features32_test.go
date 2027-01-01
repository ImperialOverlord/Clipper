package main

import (
	"strings"
	"testing"
	"time"
)

func ui32(t *testing.T) (*UI, *mCanvas) {
	t.Setenv("APPDATA", t.TempDir())
	e := newEngine(nil)
	e.st.up = true
	u := newUI(e, defaultSettings())
	u.fontR = loadFont("C:/Windows/Fonts/segoeui.ttf")
	u.fontB = u.fontR
	c := newCanvas(1440, 960, make([]byte, 1440*960*4))
	for i := 1; i <= 12; i++ {
		e.st.q.Items = append(e.st.q.Items, QItem{ID: i, Path: "clip.mp4"})
		p := "clip.mp4" // (each a file of its own)
		if i > 1 {
			p = "clip" + itoa(i) + ".mp4"
		}
		e.st.lib.Items = append(e.st.lib.Items, LibItem{X: i, P: p})
	}
	return u, c
}
func point32(t *testing.T, u *UI, id string, k evKind) event {
	for _, h := range u.prevHits {
		if h.id == id {
			return event{k: k, x: h.r.x + h.r.w/2, y: h.r.y + h.r.h/2}
		}
	}
	t.Fatal("hit missing", id)
	return event{}
}
func TestMarquee32(t *testing.T) {
	u, c := ui32(t)
	for _, tc := range []struct {
		page                 int
		start, end, expected string
		ctrl                 bool
	}{
		{pageClips, "q:10", "q:12", "qsel 10 11 12", false}, // (newest first)
		{pageClips, "q:12", "q:11", "qsel 8 11 12", true},
		{pageLibrary, "lib:8", "lib:1", "lsel 1 2 3 6 7 8", false},
	} {
		u.page = tc.page
		u.ctrlHeld = func() bool { return tc.ctrl }
		u.eng.st.q.Sel = []int{8}
		u.frame(c, .016)
		start, end := point32(t, u, tc.start, evDown), point32(t, u, tc.end, evMove)
		u.events = []event{start, end}
		u.frame(c, .016)
		end.k = evUp
		u.events = []event{end}
		u.frame(c, .016)
		got := ""
		for len(u.eng.out) > 0 {
			cmd := <-u.eng.out
			if strings.Contains(cmd, "sel\t") {
				got = strings.Join(strings.Fields(cmd), " ")
			}
		}
		if got != tc.expected {
			t.Fatalf("%q expected %q", got, tc.expected)
		}
	}
}
func TestSelection33(t *testing.T) {
	u, c := ui32(t)
	u.frame(c, .016)
	press := point32(t, u, "q:12", evDown)
	move := point32(t, u, "q:10", evMove)
	move.y += 18
	u.events = []event{press, move}
	u.frame(c, .016)
	if b := u.ui.strip.sel.box; b.h != 18 || b.y != press.y {
		t.Fatal("marquee forced to the cards' height", b)
	}
	move.k = evUp
	u.events = []event{move}
	u.frame(c, .016)
	u.page = pageLibrary
	u.eng.st.lib.Items[1].Sel = 1
	for i := 0; i < 40; i++ {
		u.frame(c, .016)
	}
	var card rect
	for _, h := range u.prevHits {
		if h.id == "lib:2" {
			card = h.r
		}
	}
	if card.w == 0 {
		t.Fatal("missing card")
	}
	x, y := int(card.x-2), int(card.cy())
	offset := (y*c.W + x) * 4
	pixel := func() string { return string(c.Pix[offset : offset+4]) }
	on := pixel()
	blank := event{k: evDown, x: card.x - 7, y: card.cy()}
	up := blank
	up.k = evUp
	u.events = []event{blank, up}
	u.frame(c, .016)
	u.eng.st.lib.Items[1].Sel = 0
	for i := 0; i < 45; i++ {
		u.frame(c, .016)
	}
	off := pixel()
	u.full = true
	u.frame(c, .016)
	if on == off || off != pixel() {
		t.Fatalf("glow %x after %x repainted %x", on, off, pixel())
	}
}
func TestProgress33(t *testing.T) {
	u, c := ui32(t)
	v := &u.eng.links
	v.current = "clip.mp4"
	v.percent = 48
	u.eng.st.q.Items[0].Out = v.current
	u.eng.st.q.Items[0].St = 2
	u.eng.st.q.Sel = []int{1}
	u.eng.st.ed.ID = 1
	u.eng.st.lib.Items[0].Sel = 1
	ids := []string{"share:clip", "share:auto", "share:library"}
	for _, origin := range ids {
		v.origin = origin
		v.automatic = origin == "share:auto"
		v.serial++
		u.page = pageClips
		if origin == "share:library" {
			u.page = pageLibrary
		}
		u.frame(c, .016)
		for _, id := range ids {
			if _, ok := u.prevItems[id+":progress"]; ok != (id == origin) {
				t.Fatal("wrong indicator", origin, id, ok)
			}
		}
	}
}
func TestEdit33(t *testing.T) {
	u, c := ui32(t)
	e := &u.eng.st.ed
	e.ID = 1
	e.A = 1
	e.Suggested = "clip (blur).mkv"
	e.CustomName = "first"
	u.set.Folds = map[string]bool{"file": true}
	u.frame(c, .016)
	press := point32(t, u, "filename:1", evDown)
	release := press
	release.k = evUp
	u.events = []event{press, release, {k: evKey, vk: 'A', mods: 1}}
	u.frame(c, .016)
	if u.edit == nil {
		t.Fatal("field not focused")
	}
	if l, h := u.edit.bounds(); l != 0 || h != 5 {
		t.Fatal(l, h)
	}
	u.events = []event{{k: evChar, r: 'Ω'}, {k: evChar, r: 'X'}, {k: evKey, vk: 37, mods: 2}, {k: evKey, vk: 8}, {k: evKey, vk: 13}}
	u.frame(c, .016)
	for len(u.eng.out) > 0 {
		if strings.TrimSpace(<-u.eng.out) == "filename\t1\t=Ω" {
			return
		}
	}
	t.Fatal("missing filename command")
}
func TestLiveChoice32(t *testing.T) {
	u, c := ui32(t)
	u.eng.st.q.Items[0].St = 1
	u.eng.st.q.Items[0].Blur = 1
	u.frame(c, .016)
	if !u.ui.askLive {
		t.Fatal("missing prompt")
	}
	press := point32(t, u, "live:yes", evDown)
	release := press
	release.k = evUp
	u.events = []event{press, release}
	u.frame(c, .016)
	if u.ui.askLive || !u.ui.inlineLive() || u.ui.lastLiveMs != u.set.LiveMs {
		t.Fatal("not live")
	}
	u.eng.st.q.Items[0].St = 2
	u.frame(c, .016)
	if u.ui.inlineLive() || u.ui.lastLiveMs != -1 {
		t.Fatal("did not stop")
	}
	for _, choice := range []string{"yes", "no"} {
		if choice == "no" {
			u.chooseLive(choice)
		}
		for end := time.Now().Add(time.Second); time.Now().Before(end) && loadSettings().InlineLive != choice; {
			time.Sleep(time.Millisecond)
		}
		v := newUI(u.eng, loadSettings())
		v.page = pageClips // (1.48 opens on Home; the choice is about the Clips page)
		u.eng.st.q.Items[0].St = 1
		v.fontR, v.fontB = u.fontR, u.fontB
		v.frame(c, .016)
		if v.ui.askLive || v.ui.inlineLive() != (choice == "yes") {
			t.Fatal("choice lost", choice)
		}
	}
}

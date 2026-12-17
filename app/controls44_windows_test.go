package main

import (
	"strings"
	"testing"
)

func TestMovingGlass44(t *testing.T) {
	u, _ := fixture36(t)
	u.W, u.H, u.s = 320, 200, 1
	w := &cfgWin{underOK: true, moving: true, frGlass: &glassPiece{}, under: make([]byte, u.W*u.H*4)}
	u.ui.cfg = w
	c := newCanvas(u.W, u.H, make([]byte, len(w.under)))
	for i := 0; i < len(w.under); i += 4 {
		w.under[i] = byte((i / 4 % u.W) * 3)
		w.under[i+3] = 255
	}
	for _, width := range []int{166, 183, 219} {
		b := rect{20, 20, float64(width), 151}
		read := func(k float64) (int, int) {
			u.gv.lensK = k
			u.ui.cfgFrost(c, b, b, 1)
			i := (90*u.W + 20 + width - 3) * 4
			return int(c.Pix[i]), int(c.Pix[i-60*4])
		}
		plain, mid := read(0)
		bent, center := read(1)
		if plain == bent || mid != center {
			t.Fatal(width, plain, bent, mid, center)
		}
	}
}

func TestControls44(t *testing.T) {
	u, c := fixture36(t)
	u.eng.st.ctl[IDC_TRACKS] = Ctl{I: IDC_TRACKS, E: 1, O: []string{"Track 1: Speakers"}}
	u.page = pageClips
	u.set.ClipOnly = true
	u.frame(c, .016)
	u.frame(c, .5)
	exportPanel(t, c, "home44")
	for _, h := range u.prevHits {
		if h.id == "footer" {
			t.Fatal("unexpected footer")
		}
	}
	press36(t, u, c, "rtm:Speakers#1")
	var got string
	for len(u.eng.out) > 0 {
		got += <-u.eng.out
	}
	if !strings.Contains(got, cmdLine("trkmono", "0", "1")) {
		t.Fatal(got)
	}
	// 1.48.8: the mixer moved to Recording → Audio tracks; a Settings search leads there
	u.page = pageSettings
	u.tools.query = "mixer"
	u.frame(c, .016)
	u.frame(c, .5)
	press36(t, u, c, "rec:found:audio")
	u.tools.query = ""
	for i := 0; i < 4; i++ {
		u.frame(c, .5)
	}
	u.scrollTo("rec", 100000)
	u.frame(c, .5)
	u.frame(c, .5)
	press36(t, u, c, "vol:Speakers#1:slider")
	u.page = pageSettings
	if u.gainFor("Speakers#1") != 150 {
		t.Fatal(u.set.Gains)
	}
	exportPanel(t, c, "mixer44")
	u.tools.query = "bottom"
	u.frame(c, .5)
	press36(t, u, c, "set:status")
	if !u.set.ShowStatus {
		t.Fatal("status")
	}
	u.frame(c, .016)
	point32(t, u, "footer", evDown)
	u.saveForUpdate()
}

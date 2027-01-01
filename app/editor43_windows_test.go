package main

import (
	"slices"
	"strings"
	"testing"
	"time"
)

func TestSequenceAndMixer43(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageClips
	u.frame(c, .016)
	press36(t, u, c, "cut:show")
	a := u.ui
	if !a.cuts.expanded {
		t.Fatal("sequence hidden")
	}
	a.cuts.order = []int{1, 2}
	args := a.cuts.args(a.cuts.order)
	if !slices.Equal(args, []string{"ed43", "render", "1", "2"}) {
		t.Fatal(args)
	}
	a.rememberClip(EdState{})
	a.cuts.order[0], a.cuts.order[1] = 2, 1
	a.restoreEdit(false)
	if !slices.Equal(a.cuts.args(a.cuts.order), args) {
		t.Fatal("undo")
	}
	a.restoreEdit(true)
	if !slices.Equal(a.cuts.args(a.cuts.order), []string{"ed43", "render", "2", "1"}) {
		t.Fatal("redo")
	}
}
func TestLiveFooter45(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageLive
	u.s = 1
	u.W, u.H = c.W, c.H
	u.bg = make([]byte, len(c.Pix))
	u.back = newCanvas(c.W, c.H, make([]byte, len(c.Pix)))
	probe := ((c.H-18)*c.W + c.W/2) * 4
	u.back.Pix[probe] = 219
	for _, tc := range []struct {
		global, live bool
		want         byte
	}{{false, true, 0}, {true, false, 0}, {true, true, 219}} {
		u.set.ShowStatus, u.set.LiveStatus = tc.global, tc.live
		u.pfx = &pageIntro{t0: -1}
		u.pieces = []piece{{rect{16, 64, float64(c.W - 32), float64(c.H - 76)}, 0}}
		u.composePage(c, nil)
		if c.Pix[probe] != tc.want {
			t.Fatal(tc, c.Pix[probe])
		}
	}
}
func TestTrackLevels45(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageClips
	u.eng.st.ed = EdState{A: 1, ID: 1, Path: "clip.mp4", N: 10, Dur: 1, FPS: 60, R: 30, Tr: []Track{
		{N: 2, Name: "Speakers", Gain: 50, Dc: 1}, {N: 3, Name: "Microphone", Gain: 100, Dc: 1}, {N: 4, Name: "Game", Gain: 140, Dc: 1}, {N: 5, Name: "Voice", Gain: 100, Dc: 1}, {N: 6, Name: "Music", Gain: 100, Dc: 1}, {N: 7, Name: "Browser", Gain: 100, Dc: 1}}}
	u.frame(c, .016)
	u.frame(c, .5)
	exportPanel(t, c, "clips45")
	sc := u.scroll["insp"]
	sc.target = sc.max
	u.frame(c, .5)
	u.frame(c, .5)
	if point32(t, u, "cut:show", evDown).x < float64(c.W)*.7 {
		t.Fatal("sequence outside the panel")
	}
	sc.target = 0
	u.frame(c, .5)
	u.frame(c, .5)
	press36(t, u, c, "level:1:2")
	u.ui.restoreEdit(false)
	var got string
	for len(u.eng.out) > 0 {
		got += <-u.eng.out
	}
	if !strings.Contains(got, cmdLine("ed43", "gain", "1", "2", "100")) || !strings.Contains(got, cmdLine("ed43", "state", "1", "0", "0", "2:50", "4:140")) {
		t.Fatal(got)
	}
	sc.target = sc.max
	u.frame(c, .5)
	u.frame(c, .5)
	press36(t, u, c, "cut:show")
	for range 30 {
		u.frame(c, .05)
	}
	point32(t, u, "cut:add", evDown)
}
func TestRate43(t *testing.T) {
	var r renderRate
	it := QItem{ID: 1, St: 1}
	now := time.Now()
	if r.estimate(it, now) != "" {
		t.Fatal("initial")
	}
	it.Prog = .2
	if r.estimate(it, now.Add(2*time.Second)) == "" {
		t.Fatal("missing")
	}
	if r.estimate(it, now.Add(10*time.Second)) != "" {
		t.Fatal("stalled")
	}
	it.Prog = .05
	if r.estimate(it, now.Add(12*time.Second)) != "" {
		t.Fatal("reset")
	}
}

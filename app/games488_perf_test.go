//go:build !windows

package main

import (
	"os"
	"runtime/pprof"
	"sort"
	"testing"
	"time"
)

func gamesUI488(t testing.TB, n int) (*UI, *mCanvas) {
	const w, h = 1480, 940
	e := newEngine(nil)
	sample(e)
	set := defaultSettings()
	set.SortGames = true
	set.InlineLive, set.SetupPending = "no", false
	u := newUI(e, set)
	u.fontR = loadFont("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
	u.fontB = loadFont("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf")
	if u.fontR == nil {
		t.Skip("no fonts")
	}
	u.s = 1
	u.set.Profiles = []gameProfile{{Folder: "Desktop"}}
	for i := 0; i < n; i++ {
		u.set.Profiles = append(u.set.Profiles, gameProfile{Match: `G:\SteamLibrary\steamapps\common\Game ` + itoa(i), Folder: "Game number " + itoa(i), Tree: true, FPS: i % 3 * 60, Also: []string{`D:\SteamLibrary\steamapps\common\Game ` + itoa(i) + `\`}})
	}
	u.tools.scanned = true
	c := newCanvas(w, h, make([]byte, w*h*4))
	u.page = pageRecording
	for i := 0; i < 30; i++ {
		u.frame(c, .016)
	}
	return u, c
}
func timing488(t testing.TB, name string, n int, f func(i int)) (p50, worst float64) {
	if os.Getenv("PROF") == name {
		o, _ := os.Create("/tmp/g.prof")
		pprof.StartCPUProfile(o)
		defer pprof.StopCPUProfile()
	}
	var ts []float64
	for i := 0; i < n; i++ {
		t0 := time.Now()
		f(i)
		ts = append(ts, float64(time.Since(t0).Microseconds())/1000)
	}
	first := ts[0]
	if os.Getenv("SPIKES") != "" {
		for i, v := range ts {
			if v > 5 {
				t.Logf("   %s frame %d: %.2f", name, i, v)
			}
		}
	}
	sort.Float64s(ts)
	t.Logf("%-14s first %6.2f  p50 %6.2f  p95 %6.2f  max %6.2f ms", name, first, ts[len(ts)/2], ts[len(ts)*95/100], ts[len(ts)-1])
	return ts[len(ts)/2], ts[len(ts)-1]
}

// The Games folder and the game folders menu, with 60 games
func TestGamesFrameCost488(t *testing.T) {
	u, c := gamesUI488(t, 60)
	frame := func(int) { u.lastInput = time.Now(); u.frame(c, .007) }
	timing488(t, "page shut", 20, func(int) { u.scrollTo("rec", 100); frame(0); u.scrollTo("rec", 0) })
	for _, h := range u.prevHits {
		if h.id == "sec:games" {
			u.events = []event{{k: evDown, x: h.r.cx(), y: h.r.cy()}, {k: evUp, x: h.r.cx(), y: h.r.cy()}}
		}
	}
	st := u.ui.sec("games")
	if len(u.events) == 0 {
		st.open, st.anim, st.el = true, false, 99999
	}
	timing488(t, "opening", 120, frame)
	u.mx, u.my = 700, 500
	timing488(t, "scrolling", 300, func(i int) {
		if i%6 == 0 {
			d := -1.0
			if i/100%2 == 1 {
				d = 1
			}
			u.events = append(u.events, event{k: evWheel, x: 700, y: 500, d: d})
		}
		frame(i)
	})
	t.Log("scrolled to", u.scroll["rec"].pos, "of", u.scroll["rec"].max)
	timing488(t, "menu first", 1, func(i int) { u.openGameEditor(); frame(i) })
	timing488(t, "menu opens", 70, frame)
	u.tools.advanced = true
	u.full = true
	timing488(t, "menu longer", 5, frame)
	timing488(t, "menu scrolls", 60, func(i int) {
		if i%6 == 0 {
			u.scrollTo("game:scroll", float64(i%12)*40)
		}
		frame(i)
	})
	t.Log("menu scrolled to", u.scroll["game:scroll"].pos, "of", u.scroll["game:scroll"].max)
}

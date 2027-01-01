package main

import (
	"bytes"
	"image"
	"image/png"
	"math"
	"os"
	"sort"
	"testing"
	"time"
)

// the config window's list and the queue: one highlight that glides between the rows, never blinks at the gaps (the section names), stays on
// its row while another opens or shuts, scrolls along, and goes when the pointer does
func TestConfigListGlides(t *testing.T) {
	u, c := ui32(t)
	if u.fontR == nil {
		u.fontR = loadFont("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
		u.fontB = u.fontR
	}
	u.set.SetupPending, u.set.InlineLive, u.page = false, "no", pageClips
	var ts []float64
	run := func(n int) {
		for i := 0; i < n; i++ {
			t0 := time.Now()
			u.frame(c, 1./360)
			ts = append(ts, time.Since(t0).Seconds()*1000)
		}
	}
	run(200)
	u.full = true // (all of it once more: on a busy machine the first pictures are made the quick way, a shade off)
	run(1)
	u.ui.openConfig()
	run(400)
	w := u.ui.cfg
	row := func(i int) rect {
		for _, h := range u.prevHits {
			if h.id == "cfgr:"+cfgDefs[i].key {
				return h.r
			}
		}
		t.Fatal("no row", i)
		return rect{}
	}
	top := func() float64 { return w.listR.y - u.scroll["cfglist"].pos }
	off := func(i int) float64 { return top() + w.glow.y - 2*u.s - row(i).y }
	move := func(x, y float64) { u.events = append(u.events, event{k: evMove, x: x, y: y}) }
	same := func(at string) { // only the way it went was repainted: the picture is the one a full repaint gives
		had := bytes.Clone(c.Pix)
		u.full = true
		u.frame(c, 0)
		n := 0
		for i := range had {
			if d := int(had[i]) - int(c.Pix[i]); d > 1 || d < -1 {
				n++
			}
		}
		if n > 0 {
			t.Error(at, "leaves", n, "wrong bytes behind")
		}
	}
	a, last := row(0), 5
	x := a.x + a.w*.4
	move(x, a.cy())
	run(80)
	if off(0) != 0 || w.glow.alpha != 1 {
		t.Fatal("first row:", w.glow)
	}
	ts = ts[:0]
	for y := a.cy(); y < row(last).cy(); y += 3 { // down over the rows, the gaps and the section names
		was := w.glow.y
		move(x, y)
		run(1)
		if w.glow.alpha != 1 || w.glow.y < was {
			t.Fatal("at", y, was, w.glow)
		}
	}
	same("down")
	glidePic48(c, "glideA")
	move(x, a.cy()) // and all the way back: on its way, not there at once
	run(8)
	if v := off(0); v < 20 || v > row(last).y-a.y-20 {
		t.Fatal("jumped:", v)
	}
	same("up")
	glidePic48(c, "glideB")
	run(120)
	sort.Float64s(ts)
	t.Logf("a gliding frame: %.2f ms (middle), %.2f (95%%)", ts[len(ts)/2], ts[len(ts)*95/100])
	// a click opens the first row: its own light takes over
	press := func(r rect) {
		u.events = append(u.events, event{k: evMove, x: x, y: r.cy()}, event{k: evDown, x: x, y: r.cy()}, event{k: evUp, x: x, y: r.cy()})
	}
	press(row(0))
	run(300)
	if w.sel != cfgDefs[0].key || w.glow.alpha > .01 || w.glow.a != 1 {
		t.Fatal("open:", w.sel, w.glow)
	}
	same("open")
	glidePic48(c, "glideC")
	move(x, row(1).cy())
	run(150)
	press(row(1)) // the row above shuts: the highlight stays with its row all the way up
	for i := 0; i < 200; i++ {
		run(1)
		if v := off(1); math.Abs(v) > .5 {
			t.Fatal("left its row:", i, v)
		}
	}
	u.events = append(u.events, event{k: evLeave})
	run(200)
	if w.glow.a != 0 || w.glow.alpha != 0 {
		t.Fatal("still lit:", w.glow)
	}
	same("gone")
}

func glidePic48(c *mCanvas, name string) {
	d := os.Getenv("SHOTS")
	if d == "" {
		return
	}
	m := image.NewRGBA(image.Rect(0, 0, c.W, c.H))
	for i := 0; i < len(c.Pix); i += 4 {
		m.Pix[i], m.Pix[i+1], m.Pix[i+2], m.Pix[i+3] = c.Pix[i+2], c.Pix[i+1], c.Pix[i], 255
	}
	if f, e := os.Create(d + "/" + name + ".png"); e == nil {
		png.Encode(f, m)
		f.Close()
	}
}

func TestQueueGlides(t *testing.T) {
	u, c := ui32(t)
	if u.fontR == nil {
		u.fontR = loadFont("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
		u.fontB = u.fontR
	}
	u.set.SetupPending, u.set.InlineLive, u.page = false, "no", pageClips
	run := func(n int) {
		for i := 0; i < n; i++ {
			u.frame(c, 1./360)
		}
	}
	run(400)
	u.full = true // (all of it once more: on a busy machine the first pictures are made the quick way, a shade off)
	run(1)
	row := func(id string) rect {
		for _, h := range u.prevHits {
			if h.id == id {
				return h.r
			}
		}
		t.Fatal("no", id)
		return rect{}
	}
	g := &u.ui.strip.glow
	a, b := row("q:12"), row("q:9") // (newest first, along the top)
	u.events = []event{{k: evMove, x: a.cx(), y: a.cy()}}
	run(80)
	if g.y != 0 || g.alpha != 1 {
		t.Fatal(*g)
	}
	u.events = []event{{k: evMove, x: b.cx(), y: b.cy()}}
	run(8)
	if g.y < 20 || g.y > b.x-a.x-20 || g.alpha != 1 {
		t.Fatal("jumped:", *g)
	}
	glidePic48(c, "queue")
	had := bytes.Clone(c.Pix)
	u.full = true
	u.frame(c, 0)
	for i := range had {
		if d := int(had[i]) - int(c.Pix[i]); d > 1 || d < -1 {
			t.Fatal("wrong pixels left behind at", i/4%c.W, i/4/c.W)
		}
	}
	run(150)
	if math.Abs(g.y-(b.x-a.x)) > .01 {
		t.Fatal(*g, b.x-a.x)
	}
	u.eng.st.q.Items = u.eng.st.q.Items[:2] // the row it was on is gone
	run(60)
}

func TestStatusLineOffByDefault(t *testing.T) {
	if s := defaultSettings(); s.ShowStatus || s.LiveStatus {
		t.Fatal("the status line at the bottom is on")
	}
}

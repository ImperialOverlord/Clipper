package main

import (
	"bytes"
	"runtime"
	"testing"
	"time"
)

func TestScroll42(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageSettings
	u.noBudget++ // compare finished glass, independent of machine speed
	u.frame(c, .016)
	u.events = []event{{k: evWheel, x: 650, y: 320, d: -1}}
	start := time.Now()
	for i := 0; i < 80; i++ {
		u.frame(c, 1.0/360)
	}
	t.Log(time.Since(start)/80, u.scroll["settings"].pos, len(glassCache))
	heap := func() uint64 {
		runtime.GC()
		var m runtime.MemStats
		runtime.ReadMemStats(&m)
		return m.HeapAlloc >> 20
	}
	check := func() {
		prev := bytes.Clone(c.Pix)
		u.full = true
		u.frame(c, 0)
		if !bytes.Equal(prev, c.Pix) {
			n := 0
			var first, last int
			for i := range prev {
				if prev[i] != c.Pix[i] {
					if n == 0 {
						first = i
					}
					last = i
					n++
				}
			}
			t.Errorf("%d different bytes at %d,%d through %d,%d", n, first/4%c.W, first/4/c.W, last/4%c.W, last/4/c.W)
		}
	}
	check()
	u.events = []event{{k: evWheel, x: 650, y: 320, d: 1}}
	for i := 0; i < 30; i++ {
		u.frame(c, 1.0/360)
	}
	check()
	for i := 0; i < 48; i++ {
		sc := u.scroll["settings"]
		sc.target = sc.max
		if i >= 24 {
			sc.target = 0
		}
		u.frame(c, 1.0/90)
		if i%3 == 0 {
			check()
		}
	}
	before := heap()
	u.releaseDrawing()
	after := heap()
	t.Log("MiB", before, after)
	if u.back != nil || u.bg != nil || u.win != nil || len(layerCache) > 0 {
		t.Fatal("retained surfaces")
	}
	u.frame(c, .016)
	if u.back == nil || len(u.bg) == 0 {
		t.Fatal("restore")
	}

	u.set.Theme = "liquid_blue"
	u.applyTheme()
	u.frame(c, .016)
	if u.flatRows {
		t.Fatal("gradient classified as flat")
	}
	u.scroll["settings"].target = 250
	u.frame(c, .016)
	check()
	runtime.KeepAlive(u)
	runtime.KeepAlive(c)
}
func TestMinimizeBitmap42(t *testing.T) {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	w := win{}
	for i := 0; i < 3; i++ {
		w.dc, w.bmp, w.old, w.bits = newDIB(1440, 960)
		if w.bits == nil {
			t.Fatal("bitmap creation")
		}
		w.cv = newCanvas(1440, 960, w.bits)
		w.releaseBitmap()
		if w.bits != nil || w.cv != nil || w.bmp != 0 || w.dc != 0 {
			t.Fatal("bitmap retained")
		}
	}
}
func TestControls42(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageSettings
	u.frame(c, .016)
	var plays int
	u.previewEffect = func(kind int, demo bool) {
		if kind == 1 && demo {
			plays++
		}
	}
	u.set.Sounds[0] = 0
	press36(t, u, c, "cue0:prev")
	if u.set.Sounds[0] != len(instruments[0])-1 || plays != 1 {
		t.Fatal("prev")
	}
	press36(t, u, c, "cue0:next")
	if u.set.Sounds[0] != 0 || plays != 1 {
		t.Fatal("next")
	}
	press36(t, u, c, "audio:mix")
	if err := u.saveForUpdate(); err != nil || !loadSettings().MixClips {
		t.Fatal("mix persistence", err)
	}
	if !u.set.MixClips {
		t.Fatal("settings mix")
	}
	u.setup = 6
	u.frame(c, .016)
	press36(t, u, c, "guide:mix")
	if u.set.MixClips {
		t.Fatal("setup mix")
	}
	if err := u.saveForUpdate(); err != nil || loadSettings().MixClips {
		t.Fatal("setup persistence", err)
	}
	var a saveAlerts
	now := time.Now()
	if !a.allowSound(1, false, now) {
		t.Fatal("first")
	}
	for i := 1; i < 40; i++ {
		if a.allowSound(1, false, now.Add(time.Duration(i)*100*time.Millisecond)) {
			t.Fatal("spam")
		}
	}
	if !a.allowSound(1, true, now) || !a.allowSound(2, false, now) || !a.allowSound(1, false, now.Add(5*time.Second)) {
		t.Fatal("blocked")
	}
}

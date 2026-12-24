package main

import (
	"sync/atomic"
	"testing"
	"time"
	"unsafe"
)

// The preview's dropdown, and the pictures the engine leaves in shared memory.
func TestPreview488(t *testing.T) {
	for _, W := range []int{1900, 1000} {
		u, _ := fixture36(t)
		c := newCanvas(W, 800, make([]byte, W*800*4))
		for _, page := range []int{pageHome, pageClips} {
			u.page = page
			u.ui.capOn, u.set.ClipOnly, u.set.PreviewFPS = true, false, 0
			frames := func(n int) {
				for i := 0; i < n; i++ {
					u.frame(c, .016)
					u.t += .016
				}
			}
			frames(20)
			hit := func(id string) rect {
				for _, h := range u.hits {
					if h.id == id {
						return h.r
					}
				}
				t.Fatal("no", id, "at", W)
				return rect{}
			}
			if d, l := hit("pvrate"), hit("scene:list"); d.y != l.y || d.x < l.x+l.w {
				t.Fatal("not beside Layers:", d, l)
			}
			pick := func(i int) {
				u.events = append(u.events, point32(t, u, "pvrate", evDown), point32(t, u, "pvrate", evUp))
				frames(30)
				if u.pop == nil {
					t.Fatal("no menu")
				}
				if i < 0 {
					i += len(u.pop.opts)
					shot488(c, "preview_menu_"+itoa(page)+"_"+itoa(W))
				}
				u.pop.pick(i)
				u.closePopup()
				frames(40)
			}
			pick(2)
			if u.set.PreviewFPS != 60 {
				t.Fatal("not 60:", u.set.PreviewFPS)
			}
			pick(-1) // Custom…
			if u.edit == nil || u.edit.id != "pvfps" {
				t.Fatal("nothing to type in")
			}
			u.edit.text = []rune("75")
			u.commitEdit()
			frames(5)
			if u.set.PreviewFPS != 75 || u.ui.pvTyping {
				t.Fatal("not 75:", u.set.PreviewFPS)
			}
			shot488(c, "preview_"+itoa(page)+"_"+itoa(W))
			pick(0)
			if u.set.PreviewFPS != 0 {
				t.Fatal("not the monitor's")
			}
		}
	}
}

func fakeRing488(t *testing.T, e *Engine) func(n int32, w, h int, t int64) {
	p, _, _ := kernel32.NewProc("VirtualAlloc").Call(0, viewHead488+8*viewPic488, 0x2000, 4)
	for i := uintptr(0); i < 9; i++ {
		at := p
		if i > 0 {
			at += viewHead488 + (i-1)*viewPic488
		}
		kernel32.NewProc("VirtualAlloc").Call(at, 4096, 0x1000, 4)
	}
	e.plat.ring = *(*unsafe.Pointer)(unsafe.Pointer(&p))
	t.Cleanup(func() { e.plat.ring = nil; kernel32.NewProc("VirtualFree").Call(p, 0, 0x8000) })
	return func(n int32, w, h int, at int64) {
		ring := (*viewRing488)(e.plat.ring)
		i := int(n % 5)
		b := &ring.b[i]
		px := unsafe.Add(e.plat.ring, viewHead488+i*viewPic488)
		kernel32.NewProc("VirtualAlloc").Call(uintptr(px), uintptr(w*h*4), 0x1000, 4)
		atomic.AddInt32(&b.seq, 1)
		for k, q := 0, unsafe.Slice((*uint32)(px), w*h); k < len(q); k++ {
			q[k] = uint32(n)
		}
		b.n, b.w, b.h, b.t, b.done = n, int32(w), int32(h), at, at+500
		atomic.AddInt32(&b.seq, 1)
		atomic.StoreInt32(&ring.n, n)
	}
}

func TestRing488(t *testing.T) {
	u, _ := fixture36(t)
	e := u.eng
	fill := fakeRing488(t, e)
	ring := (*viewRing488)(e.plat.ring)
	put := func(n int32) { fill(n, 16, 8, int64(n)*1000) }
	for n := int32(1); n <= 12; n++ {
		put(n)
	}
	shots, w, h := e.ringShots488(nil)
	if len(shots) != 5 || shots[0].n != 8 || shots[4].n != 12 || w != 16 || h != 8 {
		t.Fatal(shots, w, h)
	}
	if f := e.ringFrame488(11); f == nil || f.Pix[0] != 11 || e.ringFrame488(3) != nil {
		t.Fatal("not the picture asked for")
	}
	if e.ringUse488(12, func(unsafe.Pointer, int, int, func() bool) { ring.b[12%5].seq += 2 }) {
		t.Fatal("a picture written over while it was read was taken")
	}
	if e.ringSkip488(); e.ringNewest488() != 0 {
		t.Fatal("a picture from before")
	}
	put(13)
	if shots, _, _ = e.ringShots488(shots); len(shots) != 1 || e.ringNewest488() != 13 {
		t.Fatal(shots)
	}
	mon, _, _ := pMonitorFromWindow.Call(0, 1)
	if hz := monitorHz488(mon); hz < 20 || hz > 1000 {
		t.Fatal("refresh rate", hz)
	}
}

// The preview's thread on a real window: every picture is put up, in order, evenly, and only inside its own window.
func TestPresent488(t *testing.T) {
	u, _ := fixture36(t)
	e := u.eng
	put := fakeRing488(t, e)
	parent := bareWindow488(0, 0x92000000, 0, 400, 300)
	hw := bareWindow488(0, 0x50000000, parent, 200, 100)
	if parent == 0 || hw == 0 {
		t.Skip("no windows here")
	}
	defer pDestroyWindow.Call(parent)
	p := &present488{e: e, hwnd: hw, way: byGDI488}
	p.gen.Add(1)
	p.on.Store(true)
	go p.run()
	dc, _, _ := pGetDC.Call(parent)
	defer pReleaseDC.Call(parent, dc)
	pixel := func(x, y uintptr) int {
		v, _, _ := gdi32.NewProc("GetPixel").Call(dc, x, y)
		return int(v>>16&0xff | v&0xff00 | v&0xff<<16)
	}
	last, seen, from := 0, 0, now488()
	for n := int32(1); now488()-from < 3; n++ {
		put(n, 200, 100, qpcNow488())
		for next := from + float64(n)/60; now488() < next; time.Sleep(time.Millisecond) {
			if v := pixel(100, 50); v != last && v < 1<<20 {
				if v < last {
					t.Fatal("went back from", last, "to", v)
				}
				last = v
				seen++
			}
		}
	}
	if p.failed.Load() || p.ready.Load() != 1 || p.size.Load() != 200<<32|100 || seen < 100 {
		t.Fatal("only", seen, "of 180 were shown", p.failed.Load(), p.ready.Load(), p.size.Load())
	}
	t.Log(seen, "of 180 seen")
	p.quit.Store(true)
	for i := 0; i < 100 && !p.done.Load(); i++ {
		time.Sleep(10 * time.Millisecond)
	}
	if !p.done.Load() {
		t.Fatal("it never ends")
	}
}

// Which way it's drawn: the first is kept when it costs the desktop nothing, else the best of all, and it's remembered.
func TestPreviewWays488(t *testing.T) {
	u, _ := fixture36(t)
	u.eng.wake = func() {}
	for _, c := range []struct {
		scores [ways488]int32
		want   int
	}{{[ways488]int32{990, 0}, 0}, {[ways488]int32{400, 980}, 1}, {[ways488]int32{700, 720}, 0}, {[ways488]int32{700, 300}, 0}, {[ways488]int32{300, 700}, 1}} {
		g := &u.ui.scr
		*g = screen488{wayFor: "360/60"}
		u.set.PreviewWays = nil
		for i := 0; i < 5 && !g.settled; i++ {
			g.p = &present488{way: g.way}
			g.p.score.Store(c.scores[g.way])
			g.visible = true
			u.ui.tryWays488()
		}
		if !g.settled || g.way != c.want || u.set.PreviewWays["360/60"] != c.want {
			t.Fatal(c, "chose", g.way, g.settled, u.set.PreviewWays)
		}
		g.p = nil
	}
}

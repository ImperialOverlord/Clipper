package main

import (
	"encoding/binary"
	"testing"
	"time"
)

func TestMenu38(t *testing.T) {
	u, c := fixture36(t)
	u.frame(c, .016)
	u.openPopup(&popup{id: "test", opts: instruments[0], r: rect{450, 150, 300, 34}, sel: 1, speed: 2.2})
	u.frame(c, .016)
	start := time.Now()
	for i := 0; i < 60; i++ {
		u.frame(c, 1./144)
	}
	t.Log("menu frame", time.Since(start)/60)
	if u.pop == nil {
		t.Fatal("premature close")
	}
}
func TestMenuReplay38(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageClips
	u.set.ClipOnly = true
	u.ui.capOn = true
	u.eng.st.misc.Clip = 1
	f := &Frame{W: 640, H: 360, SW: 1920, SH: 1080, Pix: make([]byte, 640*360*4)}
	u.eng.frames[2] = f
	u.frame(c, .016)
	for _, hz := range []int{60, 144, 240, 360} {
		u.openPopup(&popup{id: "test", opts: instruments[0], r: rect{450, 150, 300, 34}, sel: 1, speed: 2.2})
		dt := 1. / float64(hz)
		start := time.Now()
		frames := hz / 4
		for i := 0; i < frames; i++ {
			f.Seq = uint32(1 + i*60/hz)
			u.frame(c, dt)
		}
		if u.popOpacity(u.pop) < .999 || len(u.pop.surface) == 0 {
			t.Fatal("opening", hz)
		}
		t.Log(hz, "Hz, simulated 60 fps preview, avg", time.Since(start)/time.Duration(frames))
		u.closePopup()
		for i := 0; i < frames; i++ {
			u.frame(c, dt)
		}
		if u.pop != nil {
			t.Fatal("closing", hz)
		}
	}
}
func TestGuideBar38(t *testing.T) {
	u, c := fixture36(t)
	u.set.Glass.Motion = 0
	u.frame(c, .016)
	u.openSetup()
	u.frame(c, .016)
	first := u.guideBar.l
	press36(t, u, c, "guide:next")
	if u.setup != 2 || !u.guideBar.anim || !u.guideBar.right || u.pfx != nil {
		t.Fatal("next")
	}
	u.frame(c, .1)
	press36(t, u, c, "guide:back")
	if u.setup != 1 || !u.guideBar.anim || u.guideBar.right {
		t.Fatal("back")
	}
	u.frame(c, .5)
	if u.guideBar.anim || u.guideBar.l != first {
		t.Fatal("settling")
	}
	u.set.Glass.Motion = -1
	press36(t, u, c, "guide:next")
	if u.guideBar.anim || u.guideBar.l <= first {
		t.Fatal("instant")
	}
}
func TestHeader38(t *testing.T) {
	u, _ := fixture36(t)
	u.page = pageClips
	for _, width := range []int{884, 900, 980, 1080, 1300, 1440} {
		c := newCanvas(width, 660, make([]byte, width*660*4))
		u.frame(c, .016)
		buf := point32(t, u, "hdr:buf", evDown)
		for _, id := range []string{"tab:Settings", "hdr:clip", "hdr:rec"} {
			b := point32(t, u, id, evDown)
			if (id == "tab:Settings" && b.x+44 > buf.x) || (id != "tab:Settings" && b.x-68 < buf.x) {
				t.Fatal(width, id, buf.x, b.x)
			}
		}
		if u.hitAt(buf.x, buf.y).id != "hdr:buf" {
			t.Fatal("blocked", width)
		}
		u.frame(c, .7)
		u.hot = "tab:Settings"
		u.frame(c, .02)
		if u.anim["nav#gear"] != 0 {
			t.Fatal("gear turned on hover")
		}
		u.page = pageSettings
		u.frame(c, .15)
		prev := u.anim["nav#gear"]
		u.page = pageClips
		u.frame(c, .10)
		if prev <= 0 || u.anim["nav#gear"] >= prev {
			t.Fatal("gear didn't unwind")
		}
	}
}
func TestPanels38(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageLive
	u.set.Glass.Zoom = true
	u.set.Glass.Motion = 0
	*u.sw() = SwitchSettings{"rise", 1} // (the switch this is about; the default is another)
	u.frame(c, .016)
	for _, page := range []int{pageClips, pageLibrary} {
		u.ui.goPage(page)
		u.frame(c, .016)
		u.frame(c, .08)
		p := u.pfx
		if p == nil || p.panel == nil {
			t.Fatal("missing panel", page)
		}
		b := p.panel
		x, y := b.x0+15, b.y0+1
		off := (y*c.W + x) * 4
		if on := p.cover[y]; len(on) < 2 || x < int(on[0]) || x >= int(on[1]) {
			t.Fatal("no test row", page)
		}
		kr := uint32(easeOutCubic(80/cascadeCardMs) * 256)
		expected := mix32(binary.LittleEndian.Uint32(u.bg[off:]), binary.LittleEndian.Uint32(b.px[(b.w+15)*4:]), kr)
		got := binary.LittleEndian.Uint32(c.Pix[off:])
		if got != expected {
			t.Fatalf("page %d top strip %08x want %08x", page, got, expected)
		}
		u.frame(c, 2)
	}
}

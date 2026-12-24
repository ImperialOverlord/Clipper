package main

import (
	"image"
	"image/png"
	"os"
	"path/filepath"
	"testing"
	"unsafe"
)

func shot488(c *mCanvas, name string) {
	if dir := os.Getenv("CLIPPER_SHOT"); dir != "" {
		img := image.NewRGBA(image.Rect(0, 0, c.W, c.H))
		for i := 0; i < c.W*c.H; i++ {
			img.Pix[4*i], img.Pix[4*i+1], img.Pix[4*i+2], img.Pix[4*i+3] = c.Pix[4*i+2], c.Pix[4*i+1], c.Pix[4*i], 255
		}
		f, _ := os.Create(filepath.Join(dir, name+".png"))
		png.Encode(f, img)
		f.Close()
	}
}

// How live a blur shows on the Clips page: off there and back on there, beside Layers, never over the picture.
func TestLiveRate488(t *testing.T) {
	for _, W := range []int{1900, 1000} {
		u, _ := fixture36(t)
		c := newCanvas(W, 800, make([]byte, W*800*4))
		u.page = pageClips
		u.set.ClipOnly, u.set.InlineLive, u.set.LiveMs = false, "yes", 0
		u.eng.st.q.Items[0].St, u.eng.st.q.Items[0].Blur = 1, 1
		pic := make([]byte, 640*360*4)
		for i := range pic {
			pic[i] = byte(90 + i/2560%3*50)
		}
		frames := func(n int) {
			for i := 0; i < n; i++ {
				u.frame(c, .016)
				u.t += .016
			}
		}
		u.eng.frames[2] = &Frame{W: 640, H: 360, SW: 1280, SH: 720, Pix: pic}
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
		if d, l := hit("liverate:clips"), hit("scene:list"); d.y != l.y || d.h != l.h || d.x < l.x+l.w {
			t.Fatal("not beside Layers:", d, l)
		}
		shot488(c, "live_on_"+itoa(W))
		pick := func(i int) {
			u.events = append(u.events, point32(t, u, "liverate:clips", evDown), point32(t, u, "liverate:clips", evUp))
			frames(30)
			if u.pop == nil || len(u.pop.opts) != 4 {
				t.Fatal("no menu")
			}
			if i == 0 {
				shot488(c, "live_menu_"+itoa(W))
			}
			u.pop.pick(i)
			u.closePopup()
			frames(40)
		}
		pick(0)
		if u.ui.inlineLive() || u.set.LiveMs != 0 || u.ui.lastLiveMs != -1 {
			t.Fatal("still on")
		}
		shot488(c, "live_off_"+itoa(W))
		pick(2)
		if !u.ui.inlineLive() || u.set.LiveMs != 500 || u.ui.lastLiveMs != 500 {
			t.Fatal("not back on")
		}
		u.set.LiveMs = -1 // (turned off on the Live page: on again from here too)
		pick(3)
		if !u.ui.inlineLive() || u.set.LiveMs != 0 {
			t.Fatal("not back on after the Live page's off")
		}
		u.page = pageLive
		frames(20)
		if d := hit("liverate"); d.w == 0 {
			t.Fatal("no rate on Live")
		}
		shot488(c, "live_page_"+itoa(W))
	}
}

// The video's own window goes only once the window's picture lies under it, though the window never draws under children.
func TestLeave488(t *testing.T) {
	inst, _, _ := pGetModuleHandleW.Call(0)
	parent, _, _ := pCreateWindowExW.Call(0, uintptr(unsafe.Pointer(u16("STATIC"))), 0, 0x92000000, 0, 0, 200, 200, 0, 0, inst, 0)
	child, _, _ := pCreateWindowExW.Call(0, uintptr(unsafe.Pointer(u16("STATIC"))), 0, 0x50000004, 50, 50, 100, 100, parent, 0, inst, 0)
	if parent == 0 || child == 0 {
		t.Skip("no windows here")
	}
	defer pDestroyWindow.Call(parent)
	old := theWin
	defer func() { theWin = old }()
	w := &win{hwnd: parent}
	w.dc, w.bmp, w.old, w.bits = newDIB(200, 200)
	w.bw, w.bh = 200, 200
	for i := range w.bits {
		w.bits[i] = 0x55
	}
	theWin = w
	g := &display483{hwnd: child, visible: true, area: rect{50, 50, 100, 100}}
	pixel := func() uintptr {
		dc, _, _ := pGetDCEx.Call(parent, 0, 2)
		defer pReleaseDC.Call(parent, dc)
		v, _, _ := gdi32.NewProc("GetPixel").Call(dc, 100, 100)
		return v & 0xffffff
	}
	if pixel() == 0x555555 {
		t.Skip("nothing to see here")
	}
	g.leave()
	if on, _, _ := user32.NewProc("IsWindowVisible").Call(child); on == 0 || g.visible || !g.leaving {
		t.Fatal("gone before the page was there")
	}
	g.leaveNow()
	if on, _, _ := user32.NewProc("IsWindowVisible").Call(child); on != 0 || g.leaving {
		t.Fatal("still there")
	}
	if p := pixel(); p != 0x555555 {
		t.Fatalf("what showed under it: %06x", p)
	}
}

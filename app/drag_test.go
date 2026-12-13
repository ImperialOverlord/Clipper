package main

import (
	"bytes"
	"crypto/sha256"
	"testing"
)

func dragFixture(t testing.TB) (*UI, *mCanvas, float64, float64) {
	t.Helper()
	t.Setenv("APPDATA", t.TempDir())
	e := newEngine(nil)
	e.st.up = true
	u := newUI(e, defaultSettings())
	u.page = pageClips
	u.fontR = loadFont("C:/Windows/Fonts/segoeui.ttf")
	u.fontB = u.fontR
	c := newCanvas(1440, 960, make([]byte, 1440*960*4))
	for i := 0; i < 20; i++ {
		u.frame(c, .016)
	}
	u.ui.openConfig()
	for i := 0; i < 60; i++ {
		u.frame(c, .016)
	}
	w := u.ui.cfg
	b := w.box()
	x, y := b.x+b.w-130, b.y+20
	u.events = append(u.events, event{k: evMove, x: x, y: y}, event{k: evDown, x: x, y: y})
	u.frame(c, .016)
	if w.grabbing != "cfg:hdr" {
		t.Fatal(w.grabbing, b)
	}
	return u, c, x, y
}
func BenchmarkConfigDrag(b *testing.B) {
	u, c, x, y := dragFixture(b)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		u.events = append(u.events, event{k: evMove, x: x + float64(i%130), y: y + float64(i%33)})
		u.frame(c, 1./360)
	}
}
func TestConfigDrag(t *testing.T) {
	u, c, x, y := dragFixture(t)
	front := bytes.Clone(c.Pix)
	h := sha256.New()
	partial := false
	for _, dx := range []int{1, 2, 4, 4, 111, 470, -800, -799, 300, 0} {
		u.events = append(u.events, event{k: evMove, x: x + float64(dx), y: y + float64(dx/7)})
		dirty := u.frame(c, 1./360)
		for _, r := range dirty {
			if r.w < float64(c.W) {
				partial = true
			}
			for j := int(r.y); j < int(r.y+r.h); j++ {
				o := (j*c.W + int(r.x)) * 4
				copy(front[o:o+int(r.w)*4], c.Pix[o:o+int(r.w)*4])
			}
		}
		if !bytes.Equal(front, c.Pix) {
			t.Fatal("incomplete update", dx)
		}
		h.Write(c.Pix)
	}
	if !partial {
		t.Fatal("drag sent only full frames")
	}
	t.Logf("pixels %x", h.Sum(nil))
	u.events = append(u.events, event{k: evUp, x: x, y: y})
	u.frame(c, 1./360)
	if u.ui.cfg.grabbing != "" {
		t.Fatal("drag stayed captured")
	}
}

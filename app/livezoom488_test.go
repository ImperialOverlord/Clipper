package main

import (
	"image"
	"image/color"
	"image/png"
	"math"
	"os"
	"testing"
)

// The wheel over a running blur's live picture zooms into the spot under the pointer, on the Live page and on Clips, at every live rate
func TestLiveZoom488(t *testing.T) {
	for _, page := range []int{pageLive, pageClips} {
		for _, ms := range []int{1000, 500, 0} {
			u, c := ui32(t)
			a := u.ui
			u.set.InlineLive, u.set.LiveMs, u.set.ClipOnly, u.setup, u.dialog = "yes", ms, false, 0, nil
			u.eng.st.q.Items[0].St, u.eng.st.q.Items[0].Blur, u.eng.st.q.Items[0].Prog = 1, 1, .4
			u.eng.st.ed = EdState{A: 1, Path: "clip.mp4", Dur: 10, FPS: 60}
			mk := func(seq uint32, w, h int) *Frame {
				f := &Frame{Seq: seq, W: w, H: h, Pix: make([]byte, w*h*4)}
				for y := 0; y < h; y++ {
					for x := 0; x < w; x++ {
						i := (y*w + x) * 4
						f.Pix[i], f.Pix[i+1], f.Pix[i+2], f.Pix[i+3] = byte(255*x/w), byte(255*y/h), byte(((x*40/w)+(y*22/h))%2*200), 255
					}
				}
				return f
			}
			seq := uint32(1)
			askW := 0
			u.eng.frameHook = func(slot, w, h int) *Frame {
				if slot != 2 || w < 8 || h < 8 {
					return nil
				}
				askW = w
				k := math.Min(float64(w)/1920, float64(h)/1080)
				return mk(seq, int(1920*k), int(1080*k))
			}
			u.page = page
			for i := 0; i < 40; i++ {
				seq++
				u.frame(c, .016)
			}
			b, w0 := a.liveBase, askW
			if b.w < 100 {
				t.Fatal("no live picture", page, ms, b)
			}
			px, py := b.x+b.w*.7, b.y+b.h*.4
			u.events = append(u.events, event{k: evWheel, x: px, y: py, d: 4})
			for i := 0; i < 60; i++ { // (no new picture meanwhile: the rate of 1 s)
				u.frame(c, .016)
			}
			z := &a.liveZoom
			if z.level() < 2.3 || math.Abs(z.x+.7/z.level()-.7) > .01 || math.Abs(z.y+.4/z.level()-.4) > .01 {
				t.Error("zoom", page, ms, z.level(), z.x, z.y)
			}
			if askW <= w0 {
				t.Error("not sharper", askW, w0)
			}
			x0 := z.x
			u.events = append(u.events, event{k: evDown, x: px, y: py})
			u.frame(c, .016)
			for i := 1; i <= 5; i++ {
				u.events = append(u.events, event{k: evMove, x: px - float64(i)*12, y: py})
				u.frame(c, .016)
			}
			u.events = append(u.events, event{k: evUp, x: px - 60, y: py})
			u.frame(c, .016)
			if z.x <= x0 {
				t.Error("drag", page, ms, x0, z.x)
			}
			if d := os.Getenv("LIVE_SHOT"); d != "" && ms == 0 {
				m := image.NewNRGBA(image.Rect(0, 0, c.W, c.H))
				for y := 0; y < c.H; y++ {
					for x := 0; x < c.W; x++ {
						i := (y*c.W + x) * 4
						m.Set(x, y, color.NRGBA{c.Pix[i+2], c.Pix[i+1], c.Pix[i], 255})
					}
				}
				f, _ := os.Create(d + "/live" + itoa(page) + ".png")
				png.Encode(f, m)
				f.Close()
			}
			u.events = append(u.events, event{k: evWheel, x: px, y: py, d: -20})
			for i := 0; i < 60; i++ {
				u.frame(c, .016)
			}
			if z.level() != 1 {
				t.Error("back out", z.level())
			}
			u.eng.st.q.Items[0].St = 2 // done: nothing left to zoom
			u.frame(c, .016)
			if page == pageLive && a.liveWheel(event{k: evWheel, x: px, y: py, d: 1}) {
				t.Error("zooms with nothing shown")
			}
		}
	}
}

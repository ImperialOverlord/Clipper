package main

import (
	"image"
	"image/png"
	"math"
	"os"
	"testing"
)

func qualityUI(t *testing.T) (*UI, *mCanvas, func() rect) {
	u, c := ui32(t)
	if u.fontR == nil {
		u.fontR = loadFont("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
		u.fontB = u.fontR
	}
	u.set.SetupPending, u.set.InlineLive = false, "no"
	st := u.eng.st
	st.ctl[IDC_AUTO] = Ctl{I: IDC_AUTO, E: 1, C: "k", T: "Smart Blur", K: 1}
	st.ctl[IDC_AUTOCFG] = Ctl{I: IDC_AUTOCFG, E: 1, C: "k", T: "Auto config", K: 1}
	st.ctl[IDC_CFGSEL] = Ctl{I: IDC_CFGSEL, E: 1, C: "c", O: []string{"Config 1", "Config 2", "Config 3"}}
	st.ctl[IDC_SBQUAL] = Ctl{I: IDC_SBQUAL, E: 1, C: "c", S: 2, O: []string{"Fast", "Middle", "Perfect"}}
	st.ed = EdState{A: 1, ID: 1, Path: `C:\clip.mkv`, Dur: 5, R: 60, N: 300}
	u.page = pageClips
	return u, c, func() rect {
		for i := 0; i < 6; i++ {
			u.full = true
			u.frame(c, .05)
		}
		for _, h := range u.hits {
			if h.id == "c"+itoa(IDC_SBQUAL) {
				return h.r
			}
		}
		t.Fatal("no slider")
		return rect{}
	}
}

// Three stops: a click, a drag and the keys all pick one, at once; off with Smart Blur
func TestSmartBlurQuality(t *testing.T) {
	u, c, find := qualityUI(t)
	a := u.ui
	send := func(ev ...event) {
		u.events = ev
		u.frame(c, 1./60)
	}
	is := func(what string, want int) {
		t.Helper()
		if q, _ := a.quality(); q != want {
			t.Fatalf("%s: %d, not %d", what, q, want)
		}
	}
	r := find()
	is("default", 2)
	at := func(i float64) event { return event{x: r.x + 26*u.s + (r.w-52*u.s)*i/2, y: r.y + 14*u.s} }
	ev := func(k evKind, i float64) event { e := at(i); e.k = k; return e }
	for _, i := range []float64{0, 1, 2, .3, 1.4, 1.7} { // clicks: the nearest stop, wherever the track was hit
		send(ev(evMove, i), ev(evDown, i), ev(evUp, i))
		is("click", int(math.Round(i)))
		for n := 0; n < 120; n++ {
			u.frame(c, 1./60)
		}
		if math.Abs(a.qual.x-math.Round(i)) > .001 || a.qual.v != 0 {
			t.Fatal("not settled on its stop:", a.qual.x)
		}
	}
	send(ev(evMove, 2), ev(evDown, 2))
	send(ev(evMove, .9))
	is("drag", 1) // (already while it's held)
	send(ev(evMove, .2))
	is("drag on", 0)
	send(event{k: evMove, x: r.x - 500, y: r.y + 400})
	is("dragged out of the window's corner", 0)
	send(event{k: evUp, x: r.x - 500, y: r.y + 400})
	is("let go", 0)
	key := func(vk uintptr) { send(event{k: evKey, vk: vk}) }
	key(0x25)
	is("left at the end", 0)
	key(0x27)
	is("right", 1)
	key(0x23)
	is("End", 2)
	key(0x24)
	is("Home", 0)
	key(0x1B)
	key(0x27)
	is("an arrow after Esc belongs to the clip", 0)
	key(0x09)
	key(0x26)
	is("Tab, up", 1)
	send(event{k: evDown, x: 5, y: 500}, event{k: evUp, x: 5, y: 500}) // a press anywhere else takes the arrows back
	key(0x27)
	is("an arrow for the clip", 1)

	// Smart Blur off: it folds away bit by bit and can't be reached; on: it comes back. Export moves along
	st := u.eng.st
	slider := func() (h float64) {
		for _, h := range u.hits {
			if h.id == "c"+itoa(IDC_SBQUAL) {
				return h.r.h
			}
		}
		return 0
	}
	fold := func(on int) {
		t.Helper()
		k := st.ctl[IDC_AUTO]
		k.K = on
		st.ctl[IDC_AUTO] = k
		v, steps := u.tween("quality:open", b2f(on == 0), 240, curveCubic), 0
		for i := 0; i < 40; i++ {
			u.full = true
			u.frame(c, 1./60)
			n := u.tweens["quality:open"]
			w := n.from + (n.to-n.from)*easeCurve(n.curve, (u.t-n.t0)/math.Max(n.dur, 1e-6))
			if w != v && w > 0 && w < 1 {
				steps++
			}
			v = w
		}
		if steps < 8 {
			t.Fatal("no way between:", steps)
		}
	}
	find()
	full := slider()
	fold(0)
	if slider() != 0 {
		t.Fatal("still there with Smart Blur off")
	}
	key(0x09)
	key(0x25)
	is("Smart Blur off", 1)
	fold(1)
	if slider() != full {
		t.Fatal("not all back:", slider(), full)
	}
	st.misc.NoBlur = 1
	for i := 0; i < 40; i++ {
		u.frame(c, 1./60)
	}
	if slider() != full {
		t.Fatal("not there with an AMD or Intel GPU")
	}
}

// the dot's spring draws the same curve at every refresh rate
func TestQualitySpringRate(t *testing.T) {
	run := func(hz float64) (o []float64) {
		x, v := 0., 0.
		for i := 0; i < int(hz/2+.5); i++ {
			x, v = spring(x, v, 2, 21, .74, 1/hz)
			if n := i + 1; n%int(hz/30) == 0 {
				o = append(o, x)
			}
		}
		return
	}
	a := run(30)
	for _, hz := range []float64{60, 120, 240, 360, 990} {
		for i, v := range run(hz) {
			if math.Abs(v-a[i]) > 1e-9 {
				t.Fatal(hz, i, v, a[i])
			}
		}
	}
	if m := a[len(a)-1]; math.Abs(m-2) > .01 {
		t.Fatal("not there after half a second:", m)
	}
	for _, v := range a {
		if v > 2.12 {
			t.Fatal("jumps past its stop:", v)
		}
	}
}

// SHOTS=dir: the inspector in every theme, wide and narrow
func TestQualityShots(t *testing.T) {
	dir := os.Getenv("SHOTS")
	if dir == "" {
		t.Skip()
	}
	u, _, _ := qualityUI(t)
	for _, k := range themeOrder {
		u.set.Theme = k
		u.applyTheme()
		for q := 0; q < 3; q++ {
			x := u.eng.st.ctl[IDC_SBQUAL]
			x.S = q
			u.eng.st.ctl[IDC_SBQUAL] = x
			for _, w := range []int{1920, 1000} {
				if w == 1000 && q != 1 {
					continue
				}
				c := newCanvas(w, 900, make([]byte, w*900*4))
				for i := 0; i < 12; i++ {
					u.full = true
					u.frame(c, .05)
				}
				for _, h := range u.hits {
					if h.id == "c"+itoa(IDC_SBQUAL) {
						r := image.Rect(int(h.r.x)-20, int(h.r.y)-110, int(h.r.x+h.r.w)+20, int(h.r.y+h.r.h)+30).Intersect(image.Rect(0, 0, c.W, c.H))
						img := image.NewRGBA(image.Rect(0, 0, r.Dx(), r.Dy()))
						for y := r.Min.Y; y < r.Max.Y; y++ {
							for px := r.Min.X; px < r.Max.X; px++ {
								o, p := 4*(y*c.W+px), img.PixOffset(px-r.Min.X, y-r.Min.Y)
								img.Pix[p], img.Pix[p+1], img.Pix[p+2], img.Pix[p+3] = c.Pix[o+2], c.Pix[o+1], c.Pix[o], 255
							}
						}
						f, _ := os.Create(dir + "/" + k + "-" + itoa(q) + "-" + itoa(w) + ".png")
						png.Encode(f, img)
						f.Close()
					}
				}
			}
		}
	}
}

//go:build !windows

package main

import (
	"math"
	"math/rand"
	"strings"
	"testing"
)

// boxCols: every pixel the mean of the w round it, at any width, whatever rows the cores take
func TestBoxCols18(t *testing.T) {
	const W, H = 61, 200
	r := rand.New(rand.NewSource(3))
	src := make([]uint32, W*H)
	for i := range src {
		src[i] = r.Uint32()
	}
	for _, w := range []float64{1.3, 2, 7.5, 33.2, 90} {
		dst := make([]uint32, W*H)
		boxCols(dst, src, W, 3, 10, 58, 190, w)
		for y := 10; y < 190; y++ {
			for x := 3; x < 58; x += 7 {
				for ch := 0; ch < 32; ch += 8 {
					sum := 0.
					for k := int(math.Floor(float64(y) + .5 - w/2)); k <= int(math.Ceil(float64(y)+.5+w/2)); k++ {
						part := math.Min(float64(k)+1, float64(y)+.5+w/2) - math.Max(float64(k), float64(y)+.5-w/2)
						if part > 0 {
							sum += part * float64(src[clampI(k, 10, 189)*W+x]>>ch&255)
						}
					}
					if got := float64(dst[y*W+x] >> ch & 255); math.Abs(got-sum/w) > 2 {
						t.Fatalf("w %g at %d,%d channel %d: %g, want %.1f", w, x, y, ch/8, got, sum/w)
					}
				}
			}
		}
		if dst[5*W+20] != 0 || dst[100*W] != 0 {
			t.Fatal("outside its part")
		}
	}
}

// boxRow: the mean of the w it covers, at any place and width, and nothing where there's nothing
func TestBoxRow18(t *testing.T) {
	r := rand.New(rand.NewSource(4))
	for n := 0; n < 300; n++ {
		src := make([]uint32, 20+r.Intn(400))
		for i := range src {
			if i/16%3 != 0 {
				src[i] = r.Uint32()
			}
		}
		w, at := 1.01+r.Float64()*120, r.Float64()*80-40
		dst := make([]uint32, 30+r.Intn(400))
		boxRow(dst, src, at, w)
		for x := range dst {
			a := float64(x) + at + .5 - w/2
			for ch := 0; ch < 32; ch += 8 {
				sum := 0.
				for k := int(math.Floor(a)); k <= int(math.Ceil(a+w)); k++ {
					if part := math.Min(float64(k)+1, a+w) - math.Max(float64(k), a); part > 0 && k >= 0 && k < len(src) {
						sum += part * float64(src[k]>>ch&255)
					}
				}
				if got := float64(dst[x] >> ch & 255); math.Abs(got-sum/w) > 2 {
					t.Fatalf("w %g at %g, %d of %d from %d, channel %d: %g, want %.1f", w, at, x, len(dst), len(src), ch/8, got, sum/w)
				}
			}
		}
	}
}

func BenchmarkBoxRow18(b *testing.B) {
	src, dst := make([]uint32, 1920), make([]uint32, 1900)
	for i := range src {
		src[i] = uint32(i) * 77777
	}
	for i := 0; i < b.N; i++ {
		boxRow(dst, src, 3.3, 44)
	}
}

// The window's clock: even steps of a refresh however the pictures' starts waver, a skipped refresh counted, and never away from the real time
func TestEvenClock18(t *testing.T) {
	r := rand.New(rand.NewSource(8))
	for _, hz := range []float64{60, 143.9, 360} {
		for _, real := range []float64{hz, hz * 1.0002, hz * .9998} {
			var e evenClock18
			p, now, was, sum, odd, skipped := 1/hz, 0., 0., 0., 0, 0
			for i := 1; i < 20000; i++ {
				now += 1 / real
				if i%997 == 0 {
					now += 1 / real
					skipped++
				}
				begun := now + (r.Float64()-.5)*.5/real
				d := e.step(begun-was, p)
				was, sum = begun, sum+d
				if math.Abs(d-p) > 1e-9 {
					odd++
				}
			}
			if odd > skipped+2 || math.Abs(sum-was)/was > .0005 {
				t.Fatalf("%g Hz (really %g): %d uneven steps for %d skipped, %.4f s of %.4f", hz, real, odd, skipped, sum, was)
			}
		}
	}
	var e evenClock18
	if d := e.step(.2, 0); d != .2 {
		t.Fatal(d)
	}
}

// a scrolled list is never blurred: what's shown is the page, sharp, all the way
func TestScrollMotion18(t *testing.T) {
	for _, p := range []struct {
		page int
		id   string
	}{{pageSettings, "settings"}, {pageLibrary, "lib"}} {
		u, c := testUI18(t, p.page, 1300, 500)
		sc := u.scroll[p.id]
		if sc == nil || sc.max <= 0 {
			t.Fatal("nothing to scroll")
		}
		sc.target = sc.max
		moved := 0
		for i := 0; i < 400; i++ {
			was := sc.pos
			u.frame(c, 1.0/360)
			if sc.pos != was {
				moved++
			}
			if len(u.movers) > 0 || len(u.smeared) > 0 {
				t.Fatal("blurred while it's scrolled")
			}
			for i := range c.Pix {
				if i&3 != 3 && c.Pix[i] != u.back.Pix[i] {
					t.Fatalf("not the page at %d,%d", i/4%u.W, i/4/u.W)
				}
			}
		}
		if moved < 10 || sc.pos != sc.max {
			t.Fatal("it didn't get there: ", moved, sc.pos, sc.max)
		}
	}
}

// what makes way for a folder that opens is blurred along its way, and is exactly the page again once it's still
func TestMotionRest18(t *testing.T) {
	u, c := testUI18(t, pageThemes, 1300, 900)
	id := ""
	for _, h := range u.prevHits {
		if strings.HasPrefix(h.id, "sec:") {
			id = h.id
			u.events = append(u.events, event{k: evDown, x: h.r.x + 40, y: h.r.y + 8}, event{k: evUp, x: h.r.x + 40, y: h.r.y + 8})
			break
		}
	}
	if id == "" {
		t.Fatal("no folder")
	}
	most := 0.
	for i := 0; i < 500; i++ {
		u.frame(c, 1.0/360)
		for _, m := range u.movers {
			most = math.Max(most, math.Abs(m.vy)*shutter18)
		}
	}
	if most < 2 {
		t.Fatalf("not blurred on its way: %.1f px", most)
	}
	if len(u.movers) > 0 || len(u.smeared) > 0 {
		t.Fatal("still blurred at rest")
	}
	for i := range c.Pix {
		if i&3 != 3 && c.Pix[i] != u.back.Pix[i] {
			t.Fatalf("not the page again at %d,%d", i/4%u.W, i/4/u.W)
		}
	}
}

func testUI18(t testing.TB, page, w, h int) (*UI, *mCanvas) {
	set := defaultSettings()
	set.SetupPending = false
	set.InlineLive = "no"
	e := newEngine(nil)
	sample(e)
	u := newUI(e, set)
	u.fontR = loadFont("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
	u.fontB = u.fontR
	u.page, u.W, u.H = page, w, h
	c := newCanvas(w, h, make([]byte, w*h*4))
	u.full = true
	for i := 0; i < 60; i++ {
		u.frame(c, .02)
	}
	return u, c
}

func BenchmarkBoxCols18(b *testing.B) {
	src, dst := make([]uint32, 1920*1080), make([]uint32, 1920*1080)
	for i := range src {
		src[i] = uint32(i) * 2654435761
	}
	for i := 0; i < b.N; i++ {
		boxCols(dst, src, 1920, 160, 60, 1760, 1060, 24)
	}
}

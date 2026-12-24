package main

import (
	"math"
	"math/rand"
	"testing"
)

// The CPU's picture of a playing clip is the GPU's, pixel for pixel: a menu opening over the video changes nothing in it.
func TestPartNV12(t *testing.T) {
	const sw, sh = 64, 36
	px := make([]byte, sw*sh*3/2)
	rand.New(rand.NewSource(1)).Read(px)
	at := func(p []byte, w, h, step, ch int, x, y float64) float64 { // a clamped bilinear sample, as a GPU's
		x, y = x*float64(w)-.5, y*float64(h)-.5
		fx, fy := math.Floor(x), math.Floor(y)
		g := func(i, j float64) float64 {
			return float64(p[(clampI(int(j), 0, h-1)*w+clampI(int(i), 0, w-1))*step+ch]) / 255
		}
		tx, ty := x-fx, y-fy
		return (g(fx, fy)*(1-tx)+g(fx+1, fy)*tx)*(1-ty) + (g(fx, fy+1)*(1-tx)+g(fx+1, fy+1)*tx)*ty
	}
	for _, q := range []rect{{0, 0, 1, 1}, {.1, .2, .5, .5}} {
		for _, size := range [][2]int{{64, 36}, {151, 83}, {40, 23}} {
			dw, dh := size[0], size[1]
			got := partNV12(px, sw, sh, q, dw, dh)
			for i := 0; i < dw*dh; i++ {
				x, y := q.x+q.w*(float64(i%dw)+.5)/float64(dw), q.y+q.h*(float64(i/dw)+.5)/float64(dh)
				Y := (at(px, sw, sh, 1, 0, x, y) - 16./255) * 255 / 219
				U := (at(px[sw*sh:], sw/2, sh/2, 2, 0, x, y) - 128./255) * 255 / 224
				V := (at(px[sw*sh:], sw/2, sh/2, 2, 1, x, y) - 128./255) * 255 / 224
				for ch, w := range []float64{Y + 1.8556*U, Y - .187324*U - .468124*V, Y + 1.5748*V} {
					if w = math.Max(0, math.Min(1, w)) * 255; math.Abs(w-float64(got[i*4+ch])) > 2.5 {
						t.Fatalf("%v %v pixel %d channel %d: %d, the GPU's %.1f", q, size, i, ch, got[i*4+ch], w)
					}
				}
			}
		}
	}
}

func BenchmarkPartNV12(b *testing.B) {
	px := make([]byte, 1920*1080*3/2)
	for i := 0; i < b.N; i++ {
		partNV12(px, 1920, 1080, rect{0, 0, 1, 1}, 1280, 720)
	}
}

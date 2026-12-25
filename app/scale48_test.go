package main

import (
	"math"
	"testing"
)

// what a picture's pixels should be: sampled and converted in floating point
func refNV12(px []byte, sw, sh, dw, dh int) []float64 {
	at := func(p []byte, stride, w, h, step, off int, u, v float64) float64 {
		x, y := math.Floor(u), math.Floor(v)
		g := func(i, j float64) float64 {
			return float64(p[clampI(int(j), 0, h-1)*stride+clampI(int(i), 0, w-1)*step+off])
		}
		a, b := u-x, v-y
		return (g(x, y)*(1-a)+g(x+1, y)*a)*(1-b) + (g(x, y+1)*(1-a)+g(x+1, y+1)*a)*b
	}
	out := make([]float64, 0, dw*dh*3)
	for y := 0; y < dh; y++ {
		for x := 0; x < dw; x++ {
			u, v := (float64(x)+.5)/float64(dw), (float64(y)+.5)/float64(dh)
			Y := (at(px, sw, sw, sh, 1, 0, u*float64(sw)-.5, v*float64(sh)-.5) - 16) * 255 / 219
			U := (at(px[sw*sh:], sw, sw/2, sh/2, 2, 0, u*float64(sw/2)-.5, v*float64(sh/2)-.5) - 128) * 255 / 224
			V := (at(px[sw*sh:], sw, sw/2, sh/2, 2, 1, u*float64(sw/2)-.5, v*float64(sh/2)-.5) - 128) * 255 / 224
			for _, c := range [3]float64{Y + 1.8556*U, Y - .187324*U - .468124*V, Y + 1.5748*V} {
				out = append(out, math.Max(0, math.Min(255, c)))
			}
		}
	}
	return out
}

func TestScaleNV12Colours48(t *testing.T) {
	const sw, sh = 640, 360
	px := make([]byte, sw*sh*3/2)
	for y := 0; y < sh; y++ {
		for x := 0; x < sw; x++ {
			px[y*sw+x] = byte(110 + 60*math.Sin(float64(x)*.05)*math.Cos(float64(y)*.04))
		}
	}
	for y := 0; y < sh/2; y++ {
		for x := 0; x < sw/2; x++ { // coloured shapes with sharp edges
			u, v := 128, 128
			if (x/9+y/7)%3 == 0 {
				u, v = 190, 90
			} else if (x/5+y/11)%4 == 1 {
				u, v = 84, 200
			}
			px[sw*sh+y*sw+2*x], px[sw*sh+y*sw+2*x+1] = byte(u), byte(v)
		}
	}
	f := scaleNV12(px, sw, sh, 960, 540, 1)
	ref, e := refNV12(px, sw, sh, f.W, f.H), 0.
	for i := range ref {
		d := float64(f.Pix[i/3*4+i%3]) - ref[i]
		e += d * d
	}
	db := 10 * math.Log10(255*255/(e/float64(len(ref))))
	t.Logf("%.1f dB", db)
	if db < 48 {
		t.Fatal("colours off")
	}
	// every brightness with every pair of colour values: clamped, never wrapped round
	one := make([]byte, 6)
	for y := 0; y < 256; y += 5 {
		for u := 0; u < 256; u += 5 {
			for v := 0; v < 256; v += 5 {
				one[0], one[1], one[2], one[3], one[4], one[5] = byte(y), byte(y), byte(y), byte(y), byte(u), byte(v)
				p, r := partNV12(one, 2, 2, rect{0, 0, 1, 1}, 1, 1), refNV12(one, 2, 2, 1, 1)
				for k := range r {
					if math.Abs(float64(p[k])-r[k]) > 1.01 {
						t.Fatal(y, u, v, "gives", p[:3], "not", r)
					}
				}
			}
		}
	}
}

func BenchmarkScaleNV12(b *testing.B) {
	px := make([]byte, 1920*1080*3/2)
	for i := range px {
		px[i] = byte(i * 7)
	}
	for i := 0; i < b.N; i++ {
		scaleNV12(px, 1920, 1080, 1280, 720, 1)
	}
}

func psnr48(a, b []float64) float64 {
	e := 0.
	for i := range a {
		e += (a[i] - b[i]) * (a[i] - b[i])
	}
	return 10 * math.Log10(255*255/math.Max(1e-6, e/float64(len(a))))
}

// a 1440p picture of thin lines in a small view: against every pixel counted
func TestPreviewShrink48(t *testing.T) {
	const sw, sh = 2560, 1440
	px := make([]byte, sw*sh*3/2)
	for i := range px {
		px[i] = 128
	}
	for y := 0; y < sh; y++ {
		for x := 0; x < sw; x++ {
			px[y*sw+x] = 40
			if (x+y*2)%9 == 0 || y%11 == 3 {
				px[y*sw+x] = 220
			}
		}
	}
	for _, w := range []int{500, 640, 853} {
		f := scaleNV12(px, sw, sh, w, 2000, 1)
		one := partNV12(px, sw, sh, rect{0, 0, 1, 1}, f.W, f.H) // (as it was: one sample)
		var ref, now, was []float64
		for y := 2; y < f.H-2; y++ {
			for x := 2; x < f.W-2; x++ {
				s, n := 0., 0.
				for j := y * sh / f.H; j < (y+1)*sh/f.H; j++ {
					for i := x * sw / f.W; i < (x+1)*sw/f.W; i++ {
						s, n = s+float64(px[j*sw+i]), n+1
					}
				}
				ref = append(ref, (s/n-16)*255/219)
				now, was = append(now, float64(f.Pix[(y*f.W+x)*4+1])), append(was, float64(one[(y*f.W+x)*4+1]))
			}
		}
		a, b := psnr48(was, ref), psnr48(now, ref)
		t.Logf("%d wide: one sample %.1f dB, now %.1f dB", w, a, b)
		if f.SW != sw || f.SH != sh || b < a+4 {
			t.Fatal("not better")
		}
	}
}

func TestShrink48(t *testing.T) {
	const w, h, tw, th = 300, 200, 130, 77
	src := make([]byte, w*h*4)
	for i := 0; i < w*h; i++ { // white on see-through black
		if x, y := i%w, i/w; (x-150)*(x-150)+(y-100)*(y-100) < 80*80 || x%7 == 0 {
			copy(src[i*4:], []byte{255, 255, 255, 255})
		}
	}
	dst := make([]byte, tw*th*4)
	shrink48(dst, tw, th, src, w, h)
	a, b := 0., 0.
	for i := 0; i < len(dst); i += 4 {
		if dst[i+3] > 0 && dst[i] != 255 {
			t.Fatal("an edge took on the see-through parts' black", dst[i:i+4])
		}
		b += float64(dst[i+3])
	}
	for i := 3; i < len(src); i += 4 {
		a += float64(src[i])
	}
	if a, b = a/(w*h), b/(tw*th); math.Abs(a-b) > .6 {
		t.Fatal("coverage changed", a, b)
	}
	shrink48(src, w, h, append([]byte(nil), src...), w, h)
}

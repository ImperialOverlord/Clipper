//go:build !windows

package main

import (
	"math"
	"testing"
)

// The theme switch: a circle from where it was picked, the same all over the window - the top bar too. In front of it every pixel is still the old
// theme's, behind it the new one's, and the light round it is what its formula says, pixel by pixel
func TestThemeWipe18(t *testing.T) {
	for _, pick := range [][2]float64{{900, 430}, {12, 700}, {640.5, 20}} {
		u, c := testUI18(t, pageThemes, 1100, 760)
		old := append([]byte(nil), c.Pix...)
		u.mx, u.my = pick[0], pick[1]
		u.startWipe("blush_glass")
		if w := u.wipe; w == nil || w.x != pick[0] || w.y != pick[1] {
			t.Fatal("not from where it was picked")
		}
		grown, bar := 0., 0
		for i := 0; i < 400 && u.wipe != nil; i++ {
			u.frame(c, 1.0/240)
			w := u.wipe
			if w == nil {
				break
			}
			tt := (u.t - w.t0) / wipeSec
			e := 4 * tt * tt * tt
			if tt >= .5 {
				e = 1 - math.Pow(2-2*tt, 3)/2
			}
			r := e * (math.Hypot(math.Max(w.x, 1100-w.x), math.Max(w.y, 760-w.y)) + 40)
			if r < grown {
				t.Fatal("it went back")
			}
			grown = r
			if i%9 != 5 {
				continue
			}
			env, wide := math.Pow(1-tt, .7), 26+r*.05
			for y := 0; y < 760; y += 3 {
				for x := i % 5; x < 1100; x += 5 {
					q := math.Hypot(float64(x)+.5-w.x, float64(y)+.5-w.y) - r
					a, g := smoothStep(-1.5, 1.5, q), wipeLight18(math.Abs(q), wide, 1, env)
					g *= a + (1-a)*g
					o := (y*1100 + x) * 4
					for ch, l := range []float64{w.glow.B, w.glow.G, w.glow.R} {
						want := float64(old[o+ch])*a + float64(u.back.Pix[o+ch])*(1-a)
						want += (l - want) * g
						if got := float64(c.Pix[o+ch]); math.Abs(got-want) > 3.6 {
							t.Fatalf("at %.2f, %d,%d (%.1f from the edge) channel %d: %g, want %.1f", tt, x, y, q, ch, got, want)
						}
					}
					if y < 60 && q > 1.5 && g < .002 && old[o] != u.back.Pix[o] {
						bar++ // (the top bar where the circle hasn't come yet: the old theme's)
					}
				}
			}
		}
		if u.wipe != nil || bar < 100 {
			t.Fatal("never done, or the top bar was never the old theme's: ", u.wipe != nil, bar)
		}
		for i := range c.Pix {
			if i&3 != 3 && c.Pix[i] != u.back.Pix[i] {
				t.Fatal("not the page at the end")
			}
		}
	}
}

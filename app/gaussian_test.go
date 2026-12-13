package main

import (
	"math"
	"slices"
	"testing"
)

func TestGaussianMatchesScalar(t *testing.T) {
	for _, shape := range [][2]int{{1, 1}, {2, 9}, {7, 3}, {21, 25}, {69, 65}, {129, 102}} {
		w, h := shape[0], shape[1]
		for _, sigma := range []float64{.35, 1.36, 2.91, 4} {
			n := min(13, int(math.Ceil(3*sigma))+1)
			weights := make([]float64, n)
			total := 0.
			for i := range weights {
				weights[i] = math.Exp(-float64(i*i) / (2 * sigma * sigma))
				if i == 0 {
					total = weights[i]
				} else {
					total += 2 * weights[i]
				}
			}
			got := make([]float32, w*h*3)
			for i := range got {
				got[i] = float32((i*137+i*i)%251) / 3
			}
			want := slices.Clone(got)
			for _, vertical := range []bool{false, true} {
				src := slices.Clone(want)
				for y := 0; y < h; y++ {
					for x := 0; x < w; x++ {
						for c := 0; c < 3; c++ {
							o := 3*(w*y+x) + c
							v := src[o] * float32(weights[0]/total)
							for k := 1; k < n; k++ {
								for _, d := range []int{-k, k} {
									xx, yy := clampI(x+d, 0, w-1), y
									if vertical {
										xx, yy = x, clampI(y+d, 0, h-1)
									}
									v += src[(yy*w+xx)*3+c] * float32(weights[k]/total)
								}
							}
							want[o] = v
						}
					}
				}
			}
			gauss13once(got, w, h, sigma)
			if !slices.Equal(got, want) {
				t.Fatalf("Gaussian mismatch for %dx%d, sigma %g", w, h, sigma)
			}
		}
	}
}

package main

import (
	"math"
	"testing"
)

// layers and fades round to the nearest (cut off, every layer and every step of a fade made the picture a little darker)
func TestBlendRounding48(t *testing.T) {
	sum, worst, n := 0., 0., 0.
	for k := uint32(0); k <= 256; k += 3 {
		for a := uint32(0); a < 256; a += 5 {
			for b := uint32(0); b < 256; b += 7 {
				m := mix32(a*0x01010101, b*0x01010101, k)
				if m != m&255*0x01010101 {
					t.Fatal("channels differ", a, b, k)
				}
				e := float64(m&255) - (float64(a*(256-k))+float64(b*k))/256
				sum, worst, n = sum+e, math.Max(worst, math.Abs(e)), n+1
			}
		}
	}
	if worst > .5 || math.Abs(sum/n) > .01 {
		t.Fatal("off by up to", worst, "on average", sum/n)
	}
	for a := uint32(0); a < 256; a++ {
		if mix32(a, a, 77) != a {
			t.Fatal("a colour mixed with itself changed")
		}
	}
}

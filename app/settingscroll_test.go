//go:build !windows

package main

import "testing"

// Scrolling the Settings page moves the rows already drawn instead of drawing them again: in every window size, each step of it has to
// look like the page drawn afresh, from one side to the other
func TestSettingsScroll(t *testing.T) {
	for n, size := range [][2]int{{640, 560}, {900, 600}, {900, 788}, {1400, 700}, {2200, 700}, {1350, 900}, {900, 600}} {
		u, _, _ := qualityUI(t)
		if n == 5 { // (Windows' own scale, 150%)
			u.s = 1.5
		} else if n == 6 { // (a backdrop that is not the same all the way down: always drawn)
			u.set.Theme = "white"
			u.applyTheme()
		}
		c := newCanvas(size[0], size[1], make([]byte, size[0]*size[1]*4))
		u.page = pageSettings
		for range 60 {
			u.frame(c, 1./60)
		}
		sc := u.scroll["settings"]
		if u.flatRows == (n == 6) || sc.max < 40 && size[1] <= 600 {
			t.Fatal("nothing to scroll: ", size, u.flatRows, sc.max)
		}
		settle := func() { // glass over a frame's time is drawn in the next ones, and it has to come to an end however slow the PC
			for i := 0; len(u.redo) > 0; i++ {
				if i == 60 {
					t.Fatal("never finished drawing: ", size)
				}
				u.frame(c, 0)
			}
		}
		moved := 0
		for i, to := range []float64{30, 90, 400, 60, 0, 250, 13} {
			sc.target = clampF(to, 0, sc.max)
			for range 9 {
				u.frame(c, 1./60)
				if u.shifted {
					moved++
				}
			}
			settle()
			part := append([]byte(nil), c.Pix...)
			u.full = true
			u.frame(c, 0)
			settle()
			bad, x0, x1 := 0, c.W, 0
			for i := 0; i < len(part); i += 4 {
				for k := range 3 {
					if d := int(part[i+k]) - int(c.Pix[i+k]); d > 16 || d < -16 {
						bad++
						x0, x1 = min(x0, i/4%c.W), max(x1, i/4%c.W)
						break
					}
				}
			}
			if bad > 8 {
				t.Fatalf("%v, scroll %d: %d pixels are left over, x %d to %d", size, i, bad, x0, x1)
			}
		}
		if n != 6 && sc.max > 40 && moved < 20 {
			t.Fatal("the rows weren't moved: ", size, moved)
		}
	}
}

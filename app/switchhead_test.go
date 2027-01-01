package main

import (
	"os"
	"testing"
)

// Between Home and the rest the buttons in the top bar go with the page, in every switch; the tabs and the window's buttons don't. Between two
// other pages nothing up there moves
func TestSwitchHead(t *testing.T) {
	for _, k := range switchKinds {
		for _, way := range [][2]int{{pageHome, pageLibrary}, {pageThemes, pageHome}, {pageLibrary, pageRecording}} {
			u, c, step := switchFixture(t, 1400, 800, way[0])
			*u.sw() = SwitchSettings{k.id, 1}
			cross := way[0] == pageHome || way[1] == pageHome
			h := int(60 * u.s)
			old := append([]byte(nil), c.Pix[:h*c.W*4]...)
			u.ui.goPage(way[1])
			step(1, 1./60)
			if u.pfx == nil || u.pfx.headOn != cross {
				t.Fatal(k.id, way, " the buttons aren't part of it")
			}
			x0, x1 := int(u.head.x0), int(u.head.x1)
			far := func(a, b []byte, in bool) (n int) { // pixels that differ, among the buttons or beside them
				for i := 0; i < h*c.W; i++ {
					if x := i % c.W; (x >= x0 && x < x1) == in {
						if _, f := pixDiff(a[i*4:i*4+4], b[i*4:i*4+4]); f > 0 {
							n++
						}
					}
				}
				return
			}
			if n := far(old, c.Pix, true); k.id != "rise" && n > 60 {
				t.Fatal(k.id, way, " doesn't begin with the buttons as they were: ", n)
			}
			both := false // at some moment neither the old nor the new
			for _, at := range []float64{.2, .35, .5, .65, .8} {
				if k.id == "rise" {
					step(2, 1./60)
				} else {
					u.pfx.el = u.pfx.total * at
					step(1, .0001)
				}
				n, o := far(c.Pix, u.back.Pix, true), far(c.Pix, old, true)
				both = both || n > 200 && o > 200
				if !cross && n > 0 {
					t.Fatal(k.id, way, " moves: ", n)
				}
			}
			if cross && !both {
				t.Fatal(k.id, way, " the buttons just change")
			}
			step(300, 1./60)
			if w, _ := pixDiff(c.Pix, u.back.Pix); u.pfx != nil || w != 0 {
				t.Fatal(k.id, way, " isn't the page at the end: ", w)
			}
		}
	}
}

// ...and turned round halfway, they go on from where they are
func TestSwitchHeadTurned(t *testing.T) {
	for _, k := range switchKinds[1:] {
		u, c, step := switchFixture(t, 1400, 800, pageHome)
		*u.sw() = SwitchSettings{k.id, 1}
		for _, p := range []int{pageClips, pageRecording, pageHome, pageThemes} {
			u.ui.goPage(p)
			step(1, 1./60)
			was := append([]byte(nil), c.Pix...)
			step(1, .00002)
			if _, n := pixDiff(was, c.Pix); n > len(was)/32 {
				t.Fatal(k.id, p, " jumped: ", n)
			}
			step(9, 1./60)
		}
		step(200, 1./60)
		if w, _ := pixDiff(c.Pix, u.back.Pix); u.pfx != nil || w != 0 {
			t.Fatal(k.id, w)
		}
	}
}

// SWITCHPICS=dir: the top bar through each switch
func TestSwitchHeadPics(t *testing.T) {
	dir := os.Getenv("SWITCHPICS")
	if dir == "" {
		t.Skip()
	}
	for _, k := range switchKinds {
		u, c, step := switchFixture(t, 1400, 800, pageHome)
		*u.sw() = SwitchSettings{k.id, 1}
		u.ui.goPage(pageLibrary)
		step(1, .0001)
		const n, h = 10, 130
		sheet := make([]byte, c.W*h*n*4)
		for i := range n {
			if u.pfx == nil {
				break
			}
			if k.id == "rise" {
				u.pfx.t0 = u.t - u.pfx.total*float64(i)/n/1000
			} else {
				u.pfx.el = u.pfx.total * float64(i) / n
			}
			step(1, .0001)
			copy(sheet[i*h*c.W*4:], c.Pix[:h*c.W*4])
		}
		pngOut(dir+"/h_"+k.id+".png", sheet, c.W, h*n)
	}
}

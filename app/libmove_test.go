package main

import (
	"encoding/json"
	"math"
	"os"
	"slices"
	"strings"
	"testing"
	"time"
)

// newList: the engine looked through the folders again and found these
func newList(t *testing.T, u *UI, items []LibItem) {
	t.Helper()
	items = slices.Clone(items)
	for i := range items {
		items[i].X, items[i].Sel = i, 0
	}
	b, err := json.Marshal(map[string]any{"lib": LibState{A: 1, Gen: u.eng.st.Lib().Gen + 1, Items: items}})
	if err != nil {
		t.Fatal(err)
	}
	u.eng.st.apply(b)
	u.changed = true
}

func sentViewports(u *UI) (out []string) {
	for {
		select {
		case l := <-u.eng.out:
			if strings.HasPrefix(l, "viewport") {
				out = append(out, strings.TrimSpace(l))
			}
		default:
			return
		}
	}
}

// A clip goes: no picture is loaded again, every card slides to its new place without a jump, and it all ends as a page drawn afresh
func TestLibraryDelete(t *testing.T) {
	for _, hz := range []float64{60, 360} {
		u, c, step := switchFixture(t, 1000, 760, pageLibrary)
		a := u.ui
		sentViewports(u)
		step(3, 1/hz)
		list := slices.Clone(u.eng.st.Lib().Items)
		thumb := map[string]*Thumb{}
		for _, it := range list {
			if th := u.eng.st.Thumb(it.X); th != nil {
				thumb[it.P] = th
			}
		}
		was := append([]byte(nil), c.Pix...)
		left := slices.Delete(slices.Clone(list), 5, 6)
		newList(t, u, left)
		u.frame(c, 1/hz)
		if w, n := pixDiff(was, c.Pix); n > 60*c.W*4/25 { // (the count of clips at the top, and a card's edge on another part of a pixel)
			t.Fatal("it jumped: ", w, n)
		}
		vp := sentViewports(u)
		if len(vp) != 1 {
			t.Fatal(vp)
		}
		for _, f := range strings.Split(vp[0], "\t")[2:] {
			if f[0] != '+' {
				t.Fatal("a picture that's here is asked for: ", vp[0])
			}
		}
		if len(a.libMv.slots) < 5 || len(a.libMv.ghosts) != 1 {
			t.Fatal(len(a.libMv.slots), len(a.libMv.ghosts))
		}
		last := map[string]float64{}
		n, far := 0, 0.
		for ; len(a.libMv.slots)+len(a.libMv.ghosts) > 0; n++ {
			for p, s := range a.libMv.slots {
				if o, ok := last[p]; ok {
					if d := o - s.p; d < -1e-9 {
						t.Fatal(p, " went back")
					} else {
						far = math.Max(far, d*hz)
					}
				}
				last[p] = s.p
			}
			for _, it := range left {
				if thumb[it.P] != u.eng.st.Thumb(slices.IndexFunc(left, func(o LibItem) bool { return o.P == it.P })) {
					t.Fatal("lost the picture of ", it.P)
				}
			}
			u.frame(c, 1/hz)
			if n > int(2*hz) {
				t.Fatal("never settles")
			}
		}
		if s := float64(n) / hz; s < .3 || s > 1.2 || far > 8 {
			t.Fatal("it took ", s, " s, places a second ", far)
		}
		for range 90 {
			u.frame(c, 1/hz)
		}
		if w, _ := pixDiff(c.Pix, u.back.Pix); w != 0 {
			t.Fatal(w)
		}
		moved := append([]byte(nil), c.Pix...)
		u.full = true
		clear(layerCache)
		u.frame(c, 1/hz)
		if w, n := pixDiff(moved, c.Pix); w > 1 {
			t.Fatal("not the page it should be: ", w, n)
		}
	}
}

// Again and again before the last has landed, one saved meanwhile, a whole row at once, and near the end of the list
func TestLibraryDeleteOften(t *testing.T) {
	u, c, step := switchFixture(t, 1000, 760, pageLibrary)
	a := u.ui
	list := slices.Clone(u.eng.st.Lib().Items)
	for i := range 6 {
		if i == 3 {
			list = append([]LibItem{{P: `D:\Clips\Fresh.mkv`, Z: 77, M: 2e9}}, list...)
		} else if i == 4 {
			list = slices.Delete(list, 1, 5)
		} else {
			list = slices.Delete(list, i, i+1)
		}
		speed := map[string][2]float64{}
		for p, s := range a.libMv.slots {
			speed[p] = [2]float64{s.p, s.v}
		}
		newList(t, u, list)
		u.frame(c, 1./120)
		for p, was := range speed {
			if s := a.libMv.slots[p]; s != nil && s.in == 1 && (s.p != was[0] || s.v != was[1]) {
				t.Fatal(i, p, " jumped: ", was, s.p, s.v)
			}
		}
		step(9, 1./120)
	}
	step(300, 1./120)
	if len(a.libMv.slots)+len(a.libMv.ghosts) != 0 || a.libMv.h != 0 {
		t.Fatal("still under way")
	}
	// scrolled to the end: the page gets shorter under it, smoothly
	sc := u.scroll["lib"]
	for len(list) < 41 {
		it := list[len(list)%7]
		it.P += "x" + itoa(len(list))
		it.M -= int64(len(list)) * 1000
		list = append(list, it)
	}
	newList(t, u, list)
	step(200, 1./120)
	sc.target = sc.max
	step(200, 1./120)
	pos := sc.pos
	list = slices.Delete(list, 38, 41)
	newList(t, u, list)
	for i := range 200 {
		u.frame(c, 1./120)
		if d := pos - sc.pos; d > 26 || d < 0 {
			t.Fatal("the page jumped by ", d, " at ", i)
		}
		pos = sc.pos
	}
	if pos != sc.max {
		t.Fatal(pos, sc.max)
	}
	// Motion off: at once
	u.set.Glass.Motion = -1
	newList(t, u, list[1:])
	u.frame(c, 1./120)
	if len(a.libMv.slots)+len(a.libMv.ghosts) != 0 {
		t.Fatal("it moves")
	}
}

// What's sent for a clip that isn't here yet, and a renamed one's picture
func TestLibraryPicturesKept(t *testing.T) {
	u, c, _ := switchFixture(t, 1000, 760, pageLibrary)
	list := slices.Clone(u.eng.st.Lib().Items)
	th := u.eng.st.Thumb(2)
	list[2].P = `D:\Clips\Renamed.mkv`
	list = append([]LibItem{{P: `D:\Clips\Fresh.mkv`, Z: 77, M: 2e9}}, list...)
	sentViewports(u)
	newList(t, u, list)
	u.frame(c, 1./60)
	if u.eng.st.Thumb(3) != th {
		t.Fatal("the renamed clip's picture is gone")
	}
	vp := sentViewports(u)
	for end := time.Now().Add(5 * time.Second); len(vp) == 0 || !slices.Contains(strings.Split(vp[len(vp)-1], "\t"), "0"); { // (looked for on the disk first: then the engine makes it)
		if time.Now().After(end) {
			t.Fatal("never asked for: ", vp)
		}
		u.frame(c, 1./60)
		vp = append(vp, sentViewports(u)...)
		time.Sleep(time.Millisecond)
	}
	f := strings.Split(vp[len(vp)-1], "\t")
	if f[1] != itoa(u.eng.st.Lib().Gen) || !slices.Contains(f, "0") || slices.Contains(f, "+0") || !slices.Contains(f, "+3") {
		t.Fatal(vp)
	}
}

// LIBPICS=dir: a look at one going
func TestLibraryPics(t *testing.T) {
	dir := os.Getenv("LIBPICS")
	if dir == "" {
		t.Skip()
	}
	u, c, step := switchFixture(t, 1000, 760, pageLibrary)
	u.set.PlainCards = false
	step(5, 1./60)
	newList(t, u, slices.Delete(slices.Clone(u.eng.st.Lib().Items), 5, 6))
	W, H := c.W*3, c.H*3
	sheet := make([]byte, W*H*4)
	step(1, 1./360)
	for i := range 9 {
		step(18, 1./360)
		for y := range c.H {
			copy(sheet[((i/3*c.H+y)*W+i%3*c.W)*4:], c.Pix[y*c.W*4:(y+1)*c.W*4])
		}
	}
	pngOut(dir+"/lib.png", sheet, W, H)
}

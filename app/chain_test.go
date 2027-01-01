package main

import (
	"image"
	"image/png"
	"math"
	"os"
	"slices"
	"strconv"
	"strings"
	"testing"
)

func hitOf(u *UI, id string) (rect, bool) {
	for i := len(u.hits) - 1; i >= 0; i-- {
		if u.hits[i].id == id {
			return u.hits[i].r, true
		}
	}
	return rect{}, false
}

// engineNow: what the engine does with the settings sent to it
func engineNow(u *UI) {
	st := u.eng.st
	for {
		select {
		case l := <-u.eng.out:
			f := strings.Split(strings.TrimRight(l, "\r\n"), "\t")
			if len(f) == 3 && f[0] == "set" {
				id, _ := strconv.Atoi(f[1])
				k := st.ctl[id]
				if k.T = f[2]; k.C == "k" {
					k.T, k.K = st.ctl[id].T, atoi(f[2])
				}
				st.mu.Lock()
				st.ctl[id] = k
				delete(st.pend, id)
				st.mu.Unlock()
				u.changed = true
			}
		default:
			return
		}
	}
}

func shot(t *testing.T, c *mCanvas, name string) {
	dir := os.Getenv("SHOTS")
	if dir == "" {
		return
	}
	img := image.NewRGBA(image.Rect(0, 0, c.W, c.H))
	for i := 0; i < c.W*c.H; i++ {
		img.Pix[4*i], img.Pix[4*i+1], img.Pix[4*i+2], img.Pix[4*i+3] = c.Pix[4*i+2], c.Pix[4*i+1], c.Pix[4*i], 255
	}
	f, _ := os.Create(dir + "/" + name + ".png")
	png.Encode(f, img)
	f.Close()
}

// More options comes into view whole, smoothly; the chain's configs come out under its switch and are dragged into order
func TestConfigChain(t *testing.T) {
	u, c, find := qualityUI(t)
	c = newCanvas(1440, 720, make([]byte, 1440*720*4)) // (a low window: the panel is taller than its place)
	a, st := u.ui, u.eng.st
	st.ctl[IDC_CHAIN] = Ctl{I: IDC_CHAIN, E: 1, C: "k", T: "Config chain"}
	st.ctl[IDC_CHAINLIST] = Ctl{I: IDC_CHAINLIST, E: 1, C: "e"}
	st.ctl[IDC_TURBO] = Ctl{I: IDC_TURBO, E: 1, C: "k", T: "Turbo"}
	for _, id := range []int{IDC_AV1, IDC_NOWDATE, IDC_DELORIG, IDE_K4, IDE_COPY, IDE_FTON} {
		st.ctl[id] = Ctl{I: id, E: 1, C: "k", T: "Switch"}
	}
	find()
	run := func(n int, each func()) {
		for i := 0; i < n; i++ {
			u.frame(c, 1./60)
			engineNow(u)
			if each != nil {
				each()
			}
		}
	}
	press := func(id string) {
		t.Helper()
		r, ok := hitOf(u, id)
		if !ok {
			t.Fatal("not there: ", id)
		}
		x, y := r.cx(), r.cy()
		u.events = []event{{k: evMove, x: x, y: y}, {k: evDown, x: x, y: y}}
		u.frame(c, 1./60)
		u.events = []event{{k: evUp, x: x, y: y}}
		u.frame(c, 1./60)
		engineNow(u)
	}
	sc := u.scroll["insp"]
	bring := func(id string) { // scrolled to, as one would
		sc.target = sc.max
		run(60, nil)
	}
	bring("export:more")
	shot(t, c, "more-shut")
	was, max := sc.pos, sc.max
	press("export:more")
	steps, last := 0, sc.pos
	run(90, func() {
		if d := sc.pos - last; d != 0 {
			steps++
			if math.Abs(d) > 120*u.s {
				t.Fatal("jumped ", d)
			}
		}
		last = sc.pos
	})
	if !a.foldOpen("more") || sc.max <= max || sc.pos <= was || steps < 8 {
		t.Fatal("didn't scroll to the options: ", a.foldOpen("more"), was, sc.pos, max, sc.max, steps)
	}
	view := a.inspView
	all := []string{"export:more", "c" + itoa(IDC_CHAIN), "c" + itoa(IDC_AV1), "c" + itoa(IDC_NOWDATE), "c" + itoa(IDC_DELORIG), "export:sequence"}
	seen := func(ids []string) {
		t.Helper()
		for _, id := range ids {
			r, ok := hitOf(u, id)
			if !ok || r.y < view.y || r.y+r.h > view.y+view.h+1 || r.h < 25*u.s {
				t.Fatal("not in view: ", id, r, view)
			}
		}
	}
	seen(all)
	shot(t, c, "more-open")
	if _, ok := hitOf(u, "chain:1"); ok {
		t.Fatal("configs there with the chain off")
	}
	press("c" + itoa(IDC_CHAIN))
	run(90, nil)
	seen(append([]string{"chain:add"}, all...))
	if _, ok := hitOf(u, "chain:1"); ok {
		t.Fatal("a config nobody picked")
	}
	shot(t, c, "chain-0")
	order := func(want string) {
		t.Helper()
		if v := st.ctl[IDC_CHAINLIST].T; v != want {
			t.Fatal("order ", v, " not ", want)
		}
	}
	drag := func(from, to string) {
		t.Helper()
		f, _ := hitOf(u, "chain:"+from)
		g, _ := hitOf(u, "chain:"+to)
		x := f.x + 80*u.s
		u.events = []event{{k: evMove, x: x, y: f.cy()}, {k: evDown, x: x, y: f.cy()}}
		u.frame(c, 1./60)
		for i := 1; i <= 12; i++ {
			u.events = []event{{k: evMove, x: x, y: f.cy() + (g.cy()-f.cy())*float64(i)/12}}
			u.frame(c, 1./60)
			if i == 7 {
				shot(t, c, "chain-drag")
			}
		}
		u.events = []event{{k: evUp, x: x, y: g.cy()}}
		u.frame(c, 1./60)
		run(40, nil)
	}
	// add: the + lists what isn't in it yet, named as in the list of configs above, and only a pick adds one
	add := func(want string, names ...string) {
		t.Helper()
		run(60, nil)
		was := st.ctl[IDC_CHAINLIST].T
		press("chain:add")
		run(90, nil)
		order(was)
		if !u.popOpen("chain:add") || !slices.Equal(u.pop.opts, names) {
			t.Fatal("list: ", u.pop, names)
		}
		press("pop:" + itoa(slices.Index(names, want)))
		run(90, nil)
		if u.pop != nil {
			t.Fatal("still open")
		}
	}
	press("chain:add") // opened and shut again: nothing added
	run(30, nil)
	shot(t, c, "chain-list")
	press("chain:add")
	run(90, nil)
	order("")
	if u.pop != nil {
		t.Fatal("not shut by its own button")
	}
	u.set.Favorites = [3]bool{true, false, false}
	add("Config 2", "★ Config 1", "Config 2", "Config 3")
	order("2")
	add("★ Config 1", "★ Config 1", "Config 3")
	order("21")
	add("Config 3", "Config 3")
	order("213")
	if _, ok := hitOf(u, "chain:add"); ok {
		t.Fatal("a + with all three in it")
	}
	run(60, nil)
	shot(t, c, "chain-3")
	drag("2", "1")
	order("123")
	drag("1", "3")
	order("231")
	drag("1", "2")
	order("123")
	drag("2", "1")
	order("213")
	press("chainx:1")
	order("23")
	run(60, nil)
	press("chainx:2") // (of two as well: the other one is left)
	order("3")
	run(60, nil)
	press("chainx:3") // and the last one: empty again
	order("")
	add("Config 3", "★ Config 1", "Config 2", "Config 3")
	add("★ Config 1", "★ Config 1", "Config 2")
	add("Config 2", "Config 2")
	order("312")
	for _, k := range []string{"3", "1", "2"} {
		if _, ok := hitOf(u, "chainx:"+k); !ok {
			t.Fatal("no x on ", k)
		}
	}
	press("chainx:1")
	run(60, nil)
	press("export:more") // shut: it all goes, and the page is as it was
	run(90, nil)
	if _, ok := hitOf(u, "chain:2"); ok || math.Abs(sc.max-max) > 1 {
		t.Fatal("not shut ", sc.max, max)
	}
	for v, want := range map[string]string{"": "", "3": "3", "33": "3", "132": "132", "x2;1": "21", "4": ""} {
		if o := chainOrder(v); o == nil || func() string {
			s := ""
			for _, x := range o {
				s += x
			}
			return s
		}() != want {
			t.Fatal(v, o, want)
		}
	}
}

// Home's buttons stay where they are, and as big as they are, while the rate is turned or typed and Apply comes and goes; it
// comes up to the right of the wheel, inside the page, at any width
func TestHomeStaysPut(t *testing.T) {
	for _, full := range []bool{false, true} {
		for _, w := range []int{900, 1000, 1280, 1920, 2560} {
			u, c, _ := qualityUI(t)
			c = newCanvas(w, 760, make([]byte, w*760*4))
			st := u.eng.st
			st.ctl[IDC_FPS] = Ctl{I: IDC_FPS, E: 1, C: "e", T: "360", N: 1}
			u.page, u.set.HomeFull = pageHome, full
			ids := []string{"home:clip", "home:rec", homeRateID, "c" + itoa(IDC_LEN)}
			at := func() (o []rect) {
				for _, id := range ids {
					h, _ := hitOf(u, id)
					o = append(o, h)
				}
				return
			}
			step := func(n int, each func()) {
				for range n {
					u.full = true
					u.frame(c, 1./60)
					engineNow(u)
					if each != nil {
						each()
					}
				}
			}
			step(60, nil)
			was := at()
			if was[0].w < 60*u.s || was[1].w != was[0].w || was[2].w < 90*u.s || full && was[3].w < 60*u.s {
				t.Fatal(full, w, " start ", was)
			}
			var first rect
			same := func() {
				t.Helper()
				if o := at(); !slices.Equal(o, was) {
					t.Fatal(full, w, " moved: ", was, o)
				}
				if a, ok := hitOf(u, "home:apply"); ok {
					if first.w == 0 {
						first = a
					}
					wh := was[2]
					if a != first || a.x < wh.x+wh.w || a.x > wh.x+wh.w+16*u.s || a.x+a.w > float64(w) || math.Abs(a.cy()-wh.cy()) > 1 || a.w < 60*u.s {
						t.Fatal(full, w, " Apply ", a, first, wh)
					}
				}
			}
			r := was[2]
			for _, d := range []float64{1, 1, 1, -1, -1, -1, -1, 3} {
				u.events = []event{{k: evMove, x: r.cx(), y: r.cy()}, {k: evWheel, x: r.cx(), y: r.cy(), d: d}}
				step(25, same)
			}
			if first.w == 0 {
				t.Fatal(full, w, " no Apply")
			}
			u.events = []event{{k: evDown, x: r.cx(), y: r.cy()}}
			step(1, nil)
			u.events = []event{{k: evUp, x: r.cx(), y: r.cy()}}
			step(1, nil)
			u.events = []event{{k: evChar, r: '1'}}
			ids = ids[:2] // (typed in, the wheel is a box: no taller than the button)
			was = was[:2]
			step(20, func() {
				if o := at(); !slices.Equal(o, was) {
					t.Fatal(full, w, " moved while typed: ", was, o)
				}
			})
		}
	}
}

// The outline round the rate fades in when it's clicked to be typed in, and out again after
func TestHomeRateOutlineFades(t *testing.T) {
	for _, full := range []bool{false, true} {
		u, c, _ := qualityUI(t)
		u.eng.st.ctl[IDC_FPS] = Ctl{I: IDC_FPS, E: 1, C: "e", T: "360", N: 1}
		u.page, u.set.HomeFull = pageHome, full
		var r rect
		lum := func() int { // the button's top edge (drawn only where the frame says something changed)
			u.frame(c, 1./60)
			engineNow(u)
			top, half := 0, 22*u.s
			for y := int(r.cy()-half) - 1; y <= int(r.cy()-half)+1; y++ {
				top = max(top, int(c.Pix[(y*c.W+int(r.cx()))*4+1]))
			}
			return top
		}
		for range 60 {
			u.frame(c, 1./60)
			engineNow(u)
		}
		r, _ = hitOf(u, homeRateID)
		u.events = []event{{k: evMove, x: r.cx(), y: r.cy()}}
		for range 60 {
			lum()
		}
		rest := lum()
		fade := func(up bool) (end int) {
			t.Helper()
			var v []int
			for range 40 {
				v = append(v, lum())
			}
			end = v[len(v)-1]
			mid := 0
			for i, x := range v {
				if x > rest+20 && x < 200 {
					mid++
				}
				if i > 0 && (up && x < v[i-1]-2 || !up && x > v[i-1]+2) {
					t.Fatal(full, up, " back and forth: ", v)
				}
			}
			if mid < 5 {
				t.Fatal(full, up, " at once: ", v)
			}
			return end
		}
		u.events = []event{{k: evDown, x: r.cx(), y: r.cy()}}
		lum()
		u.events = []event{{k: evUp, x: r.cx(), y: r.cy()}}
		if on := fade(true); on < 200 || u.edit == nil {
			t.Fatal(full, " no outline ", on)
		}
		u.events = []event{{k: evKey, vk: 13}}
		if off := fade(false); off > rest+3 || u.edit != nil {
			t.Fatal(full, " still there ", off, rest)
		}
	}
}

// Clicked to be typed in, the rate looks as it did as a wheel: same letters, same place, same rows round it
func TestHomeRateSameTyped(t *testing.T) {
	for _, full := range []bool{false, true} {
		u, c, _ := qualityUI(t)
		st := u.eng.st
		st.ctl[IDC_FPS] = Ctl{I: IDC_FPS, E: 1, C: "e", T: "360", N: 1}
		u.page, u.set.HomeFull = pageHome, full
		step := func(n int) {
			for range n {
				u.full = true
				u.frame(c, 1./60)
				engineNow(u)
			}
		}
		step(60)
		r, _ := hitOf(u, homeRateID)
		u.events = []event{{k: evMove, x: r.cx(), y: r.cy()}}
		step(60)
		ink := func() (o []bool) { // the letters, without the button's edge
			for y := int(r.y) + 2; y < int(r.y+r.h)-2; y++ {
				if d := math.Abs(float64(y) - r.cy()); d > 13 && d < 24 {
					continue
				}
				for x := int(r.x) + 14; x < int(r.x+r.w)-14; x++ {
					o = append(o, c.Pix[(y*c.W+x)*4+1] > 60)
				}
			}
			return
		}
		was := ink()
		u.events = []event{{k: evDown, x: r.cx(), y: r.cy()}}
		step(1)
		u.events = []event{{k: evUp, x: r.cx(), y: r.cy()}}
		step(2)
		if u.edit == nil {
			t.Fatal("not typing")
		}
		u.edit.blink, u.edit.anchor = .62, u.edit.caret // (the caret is out, nothing marked)
		step(8)
		shot(t, c, map[bool]string{false: "typed", true: "typedfull"}[full])
		n, all := 0, 0
		for i, v := range ink() {
			if v != was[i] {
				n++
			}
			if was[i] {
				all++
			}
		}
		if all < 200 || n > all/20 {
			t.Fatal(full, " differs: ", n, " of ", all)
		}
	}
}

// Home's rate: turning or typing only picks; Apply comes out while it isn't the one in use, and saves it
func TestHomeRate(t *testing.T) {
	u, c, _ := qualityUI(t)
	st := u.eng.st
	st.ctl[IDC_FPS] = Ctl{I: IDC_FPS, E: 1, C: "e", T: "360", N: 1}
	u.page = pageHome
	run := func(n int) {
		for i := 0; i < n; i++ {
			u.frame(c, 1./60)
			engineNow(u)
		}
	}
	for _, full := range []bool{false, true} {
		u.set.HomeFull = full
		st.ctl[IDC_FPS] = Ctl{I: IDC_FPS, E: 1, C: "e", T: "360", N: 1}
		u.full = true
		run(60)
		r, ok := hitOf(u, homeRateID)
		if !ok {
			t.Fatal("no wheel")
		}
		apply := func(want bool) {
			t.Helper()
			run(60)
			if _, ok := hitOf(u, "home:apply"); ok != want {
				t.Fatal("Apply there: ", ok)
			}
		}
		is := func(want string) {
			t.Helper()
			if v := st.ctl[IDC_FPS].T; v != want {
				t.Fatal("rate in use ", v, " not ", want)
			}
		}
		wheel := func(d float64) {
			u.events = []event{{k: evMove, x: r.cx(), y: r.cy()}, {k: evWheel, x: r.cx(), y: r.cy(), d: d}}
			run(1)
		}
		click := func(id string) {
			t.Helper()
			h, ok := hitOf(u, id)
			if !ok {
				t.Fatal("not there: ", id)
			}
			u.events = []event{{k: evMove, x: h.cx(), y: h.cy()}, {k: evDown, x: h.cx(), y: h.cy()}}
			run(1)
			u.events = []event{{k: evUp, x: h.cx(), y: h.cy()}}
			run(1)
		}
		name := map[bool]string{false: "home", true: "homefull"}[full]
		shot(t, c, name)
		apply(false)
		wheel(1)
		run(6)
		shot(t, c, name+"-turning")
		is("360") // only picked
		apply(true)
		shot(t, c, name+"-apply")
		wheel(-1) // back: nothing to apply
		is("360")
		apply(false)
		r, _ = hitOf(u, homeRateID)
		wheel(1)
		apply(true)
		is("360")
		click("home:apply")
		is("300")
		apply(false)
		// typed
		typed := func(v string) {
			r, _ = hitOf(u, homeRateID)
			click(homeRateID)
			run(2)
			if u.edit == nil {
				t.Fatal("not typing")
			}
			for range 6 {
				u.events = append(u.events, event{k: evKey, vk: 8})
			}
			for _, ch := range v {
				u.events = append(u.events, event{k: evChar, r: ch})
			}
			run(2)
		}
		typed("217")
		is("300")
		apply(true) // (already while it's typed)
		shot(t, c, name+"-typing")
		click("home:apply")
		is("217")
		apply(false)
		if u.edit != nil {
			t.Fatal("still typing")
		}
		typed("60")
		u.events = []event{{k: evKey, vk: 13}}
		run(1)
		is("217")
		apply(true)
		typed("217")
		u.events = []event{{k: evKey, vk: 13}}
		run(1)
		apply(false)
		typed("99999")
		apply(false)
		u.events = []event{{k: evKey, vk: 13}}
		run(1)
		is("217")
		apply(false)
		st.ctl[IDC_FPS] = Ctl{I: IDC_FPS, E: 1, C: "e", T: "144", N: 1} // changed on Recording
		run(2)
		if u.ui.rate.staged != "144" {
			t.Fatal("not followed")
		}
		apply(false)
	}
}

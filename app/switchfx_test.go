package main

import (
	"encoding/json"
	"fmt"
	"image"
	"image/png"
	"math"
	"math/rand"
	"os"
	"testing"
	"time"
)

func switchFixture(t *testing.T, w, h int, page int) (*UI, *mCanvas, func(n int, dt float64)) {
	u, _, _ := qualityUI(t)
	c := newCanvas(w, h, make([]byte, w*h*4))
	st := u.eng.st
	st.lib.Items = nil
	for i := 0; i < 14; i++ {
		st.lib.Items = append(st.lib.Items, LibItem{X: i, P: fmt.Sprintf(`D:\Clips\Recording_%02d.mkv`, i), Z: 1 << 28, M: 1.7e9 + int64(i), D: 12})
		st.thumbs[i] = pic43(320, 180, i)
	}
	u.page = page
	step := func(n int, dt float64) {
		for range n {
			u.frame(c, dt)
			engineNow(u)
		}
	}
	step(40, 1./60)
	return u, c, step
}

func pixDiff(a, b []byte) (worst int, far int) {
	for i := range a {
		if i%4 == 3 {
			continue
		}
		d := int(a[i]) - int(b[i])
		if d < 0 {
			d = -d
		}
		worst = max(worst, d)
		if d > 4 {
			far++
		}
	}
	return
}

// Every page switch begins at the old page and ends at the new one with nothing popping, and leaves the page itself, bit for bit
func TestSwitchEnds(t *testing.T) {
	for _, theme := range []string{"amoled_dark", "liquid_blue", "minimal_light"} {
		for _, k := range switchKinds {
			if k.id == "rise" {
				continue
			}
			for _, way := range [][2]int{{pageThemes, pageLibrary}, {pageLibrary, pageRecording}, {pageHome, pageRecording}} {
				u, c, step := switchFixture(t, 1000, 700, way[0])
				u.set.Theme = theme
				u.applyTheme()
				step(20, 1./60)
				*u.sw() = SwitchSettings{k.id, 1}
				old := append([]byte(nil), c.Pix...)
				u.ui.goPage(way[1])
				step(1, 1./60)
				top, bt := u.pfx.top, u.pfx.bt*c.W*4
				if u.pfx.headOn { // (the top bar: TestSwitchHead)
					top = u.pfx.pageTop
				}
				top *= c.W * 4
				if w, n := pixDiff(old[top:bt], c.Pix[top:bt]); n > 400 {
					t.Fatal(theme, k.id, " doesn't begin at the old page: ", w, n)
				}
				step(1, .00002)
				if w, n := pixDiff(old[top:bt], c.Pix[top:bt]); w > 90 || n > (bt-top)/8 {
					t.Fatal(theme, k.id, " jumps at the start: ", w, n)
				}
				u.pfx.el = u.pfx.total - .3
				step(1, .0001)
				if u.pfx == nil {
					t.Fatal("over already")
				}
				late := append([]byte(nil), c.Pix...)
				step(1, .01)
				if u.pfx != nil {
					t.Fatal(k.id, " doesn't end")
				}
				if w, n := pixDiff(late[top:bt], c.Pix[top:bt]); w > 24 || n > 300 {
					t.Fatal(theme, k.id, " pops at the end: ", w, n)
				}
				if w, _ := pixDiff(c.Pix, u.back.Pix); w != 0 {
					t.Fatal(k.id, " isn't the page: ", w)
				}
			}
		}
	}
}

// Nothing in a switch moves in jumps: however the frames fall, the picture at a moment is the same, and a hitch doesn't skip any of it
func TestSwitchSteady(t *testing.T) {
	for _, k := range switchKinds {
		if k.id == "rise" {
			continue
		}
		var pics [][]byte
		for _, hz := range []float64{60, 360} {
			u, c, step := switchFixture(t, 900, 700, pageThemes)
			*u.sw() = SwitchSettings{k.id, 1}
			u.ui.goPage(pageRecording)
			step(1, .2) // (a slow first frame costs nothing)
			step(int(hz/5), 1/hz)
			if math.Abs(u.pfx.el-200) > .01 {
				t.Fatal(k.id, u.pfx.el)
			}
			pics = append(pics, append([]byte(nil), c.Pix[u.pfx.top*c.W*4:u.pfx.bt*c.W*4]...))
			el := u.pfx.el
			step(1, .05)
			if u.pfx.el-el > 34.01 {
				t.Fatal("a hitch skips: ", u.pfx.el-el)
			}
		}
		if w, n := pixDiff(pics[0], pics[1]); n > 200 {
			t.Fatal(k.id, " differs by the refresh rate: ", w, n)
		}
	}
}

// SWITCHPICS=dir: each switch, six moments of it
func TestSwitchPics(t *testing.T) {
	dir := os.Getenv("SWITCHPICS")
	if dir == "" {
		t.Skip()
	}
	for _, k := range switchKinds {
		u, c, step := switchFixture(t, 1100, 788, pageThemes)
		*u.sw() = SwitchSettings{k.id, 1}
		u.mx, u.my = 420, 420
		u.ui.goPage(pageLibrary)
		step(1, .0001)
		const n = 6
		W, H := c.W*3, c.H*2
		sheet := make([]byte, W*H*4)
		for i := range n {
			if u.pfx == nil {
				break
			}
			if k.id == "rise" {
				u.pfx.t0 = u.t - u.pfx.total*float64(i+1)/(n+1)/1000
			} else {
				u.pfx.el = u.pfx.total * []float64{.1, .22, .34, .46, .6, .78}[i]
			}
			step(1, .0001)
			for y := range c.H {
				copy(sheet[((i/3*c.H+y)*W+i%3*c.W)*4:], c.Pix[y*c.W*4:(y+1)*c.W*4])
			}
		}
		pngOut(dir+"/"+k.id+".png", sheet, W, H)
	}
}

// SWITCHTIME=1: ms a frame, at the sizes a window is likely to have
func TestSwitchTime(t *testing.T) {
	if os.Getenv("SWITCHTIME") == "" {
		t.Skip()
	}
	for _, size := range [][2]int{{900, 788}, {1920, 1080}} {
		for _, k := range switchKinds {
			u, _, step := switchFixture(t, size[0], size[1], pageThemes)
			*u.sw() = SwitchSettings{k.id, 1}
			u.mx, u.my = 400, 400
			u.ui.goPage(pageLibrary)
			t0 := time.Now()
			step(1, 1./360)
			first := time.Since(t0)
			var worst, sum time.Duration
			n := 0
			for u.pfx != nil && n < 1000 {
				t1 := time.Now()
				step(1, 1./360)
				d := time.Since(t1)
				sum += d
				worst = max(worst, d)
				n++
			}
			fmt.Printf("%dx%d %-7s first %5.1f ms, then %3d frames of %.2f ms (worst %.2f)\n", size[0], size[1], k.id, first.Seconds()*1e3, n, sum.Seconds()*1e3/float64(n), worst.Seconds()*1e3)
		}
	}
}

func pic43(w, h, seed int) *Thumb {
	px := make([]byte, w*h*4)
	for i := range w * h {
		x, y := i%w, i/w
		px[4*i], px[4*i+1], px[4*i+2], px[4*i+3] = byte(60+x*150/w+seed*13), byte(40+y*170/h+seed*31), byte(120+(x+y+seed*40)%130), 255
	}
	return &Thumb{W: w, H: h, Pix: px}
}

// A preview goes round a few pages with the window to itself, and comes back to the very same picture, scroll and open folders
func TestSwitchPreview(t *testing.T) {
	for _, k := range switchKinds {
		u, c, step := switchFixture(t, 1000, 700, pageThemes)
		a := u.ui
		click := func(id string) {
			t.Helper()
			r, ok := hitOf(u, id)
			if !ok {
				t.Fatal("no ", id)
			}
			u.events = []event{{k: evMove, x: r.cx(), y: r.cy()}, {k: evDown, x: r.cx(), y: r.cy()}}
			step(1, 1./60)
			u.events = []event{{k: evUp, x: r.cx(), y: r.cy()}}
			step(1, 1./60)
		}
		click("sec:switch")
		step(90, 1./60)
		sc := u.scroll["themes"]
		r, ok := hitOf(u, "psw:"+k.id+":pv")
		if !ok { // further down
			sc.target = sc.max
			step(90, 1./60)
			r, _ = hitOf(u, "psw:"+k.id+":pv")
		}
		sc.target = clampF(sc.pos+r.cy()-400, 0, sc.max)
		step(90, 1./60)
		r, _ = hitOf(u, "psw:"+k.id+":pv")
		at := event{k: evMove, x: r.cx(), y: r.cy()}
		u.events = []event{at}
		step(90, 1./60)
		was, pos, set := append([]byte(nil), c.Pix...), sc.pos, *u.sw()
		for len(u.eng.out) > 0 {
			<-u.eng.out
		}
		click("psw:" + k.id + ":pv")
		if !a.pv.on || a.pv.kind != k.id {
			t.Fatal("no preview of ", k.id)
		}
		seen, pages, n := map[int]bool{}, 0, 0
		for last := u.page; a.pv.on; n++ {
			if n > 2000 {
				t.Fatal("never ends")
			}
			if u.page != last {
				last = u.page
				pages++
				seen[last] = true
			}
			// everything one could do meanwhile
			x, y := float64(n*37%1000), float64(n*53%700)
			u.events = []event{{k: evMove, x: x, y: y}, {k: evDown, x: x, y: y}, {k: evUp, x: x, y: y}, {k: evWheel, x: x, y: y, d: -3},
				{k: evKey, vk: uintptr('1' + n%6), mods: 1}, {k: evKey, vk: 0x1B}, {k: evChar, r: 'a'}, at}
			step(1, 1./60)
			if !u.busy {
				t.Fatal("it fell asleep")
			}
			if a.pv.on && (u.tipID != "" || u.hot != "") {
				t.Fatal("something is under the pointer: ", u.tipID, u.hot)
			}
		}
		if pages != 3 || len(seen) != 3 || u.page != pageThemes || u.set.Page == pageRecording {
			t.Fatal(k.id, pages, seen, u.page)
		}
		step(90, 1./60)
		hd := 60 * c.W * 4 // (the mark on the open tab slides back from the other side: its edge lands within a tenth of a pixel)
		if w, far := pixDiff(was[hd:], c.Pix[hd:]); w != 0 || sc.pos != pos || !a.secs["switch"].open {
			t.Fatal(k.id, " not where it was: ", w, far, sc.pos, pos)
		}
		if w, _ := pixDiff(was[:hd], c.Pix[:hd]); w > 14 {
			t.Fatal(k.id, " the header isn't as it was: ", w)
		}
		if *u.sw() != set {
			t.Fatal("a preview changed the choice")
		}
	}
}

// One at a time; pressed again it's off. Speed, Reset, Save to theme and back to the shared one, through a restart
func TestSwitchChoice(t *testing.T) {
	u, _, step := switchFixture(t, 1100, 1400, pageThemes)
	press := func(id string) {
		t.Helper()
		r, ok := hitOf(u, id)
		if !ok {
			t.Fatal("no ", id)
		}
		u.events = []event{{k: evMove, x: r.cx(), y: r.cy()}, {k: evDown, x: r.cx(), y: r.cy()}, {k: evUp, x: r.cx(), y: r.cy()}}
		step(3, 1./60)
	}
	press("sec:switch")
	step(90, 1./60)
	u.scroll["themes"].target = u.scroll["themes"].max
	step(90, 1./60)
	if *u.sw() != defaultSwitch() {
		t.Fatal(*u.sw())
	}
	for _, k := range switchKinds[1:] {
		press("psw:" + k.id)
		if u.sw().Kind != k.id {
			t.Fatal(k.id, u.sw().Kind)
		}
	}
	press("psw:blend")
	if u.sw().Kind != "none" {
		t.Fatal("not off")
	}
	u.ui.goPage(pageClips)
	if u.pfx != nil {
		t.Fatal("off, and still one")
	}
	u.ui.goPage(pageThemes)
	press("sec:switch")
	step(90, 1./60)
	u.scroll["themes"].target = u.scroll["themes"].max
	step(90, 1./60)
	press("psw:silk")
	r, _ := hitOf(u, "psw:speed")
	u.events = []event{{k: evDown, x: r.x + r.w*.75, y: r.cy()}, {k: evUp, x: r.x + r.w*.75, y: r.cy()}}
	step(3, 1./60)
	if v := u.sw().Speed; v < 1.8 || v > 2.2 {
		t.Fatal("speed ", v)
	}
	mine := *u.sw()
	home := u.set.Theme
	press("psw:savetheme")
	step(60, 1./60)
	u.switchTheme("liquid_blue")
	step(80, 1./60)
	press("psw:whip")
	u.switchTheme(home)
	step(80, 1./60)
	if *u.sw() != mine {
		t.Fatal("the theme forgot its own: ", *u.sw())
	}
	saveSettings(u.set)
	s2 := loadSettings()
	if s2.PageSwitch == nil || *s2.PageSwitch != mine || s2.ThemeSwitch[home] != mine || s2.SharedSwitch == nil || s2.SharedSwitch.Kind != "whip" {
		t.Fatal(s2.PageSwitch, s2.ThemeSwitch, s2.SharedSwitch)
	}
	press("psw:shared")
	if u.sw().Kind != "whip" || u.ownSwitch(home) {
		t.Fatal(*u.sw())
	}
	press("psw:reset")
	if *u.sw() != defaultSwitch() {
		t.Fatal(*u.sw())
	}
	// Upgrading from any older version, "Page intros" on or off, lands on the new default
	for _, zoom := range []bool{true, false} {
		old := defaultSettings()
		old.PageSwitch = nil
		old.Glass.Zoom = zoom
		u.set = old
		if *u.sw() != defaultSwitch() || u.sw().Kind != "whip" {
			t.Fatal("upgrade didn't put on the default: ", *u.sw())
		}
	}
	// ...and from the first 1.71, whose default was Rise; one picked there stays, and so does Rise picked from now on
	for was, want := range map[SwitchSettings]SwitchSettings{{"rise", 1}: defaultSwitch(), {"silk", 1}: {"silk", 1}, {"rise", 2}: {"rise", 2}, {"none", 1}: {"none", 1}} {
		old := defaultSettings()
		old.PageSwitch, old.SharedSwitch = &was, &SwitchSettings{"rise", 1}
		u.set = old
		if *u.sw() != want || *u.set.SharedSwitch != defaultSwitch() {
			t.Fatal(was, " became ", *u.sw(), *u.set.SharedSwitch)
		}
		*u.sw() = SwitchSettings{"rise", 1}
		b, _ := json.Marshal(u.set)
		again := defaultSettings()
		if err := json.Unmarshal(b, &again); err != nil {
			t.Fatal(err)
		}
		if u.set = again; *u.sw() != (SwitchSettings{"rise", 1}) {
			t.Fatal("Rise doesn't stay picked")
		}
	}
}

// Another tab while one is still under way carries on from what's on screen
func TestSwitchInterrupted(t *testing.T) {
	for _, k := range switchKinds[1:] {
		u, c, step := switchFixture(t, 900, 700, pageThemes)
		*u.sw() = SwitchSettings{k.id, 1}
		for i, p := range []int{pageLibrary, pageRecording, pageSettings, pageClips} {
			u.ui.goPage(p)
			step(1, 1./60)
			step(9, 1./60)
			if i == 3 {
				break
			}
			top, bt := u.pfx.top*c.W*4, u.pfx.bt*c.W*4
			was := append([]byte(nil), c.Pix[top:bt]...)
			u.ui.goPage(pageThemes)
			step(1, 1./60)
			if w, n := pixDiff(was, c.Pix[top:bt]); n > 600 {
				t.Fatal(k.id, " jumped: ", w, n)
			}
			step(9, 1./60)
		}
		step(120, 1./60)
		if w, _ := pixDiff(c.Pix, u.back.Pix); u.pfx != nil || w != 0 {
			t.Fatal(k.id, w)
		}
	}
}

func pngOut(name string, pix []byte, w, h int) {
	im := image.NewRGBA(image.Rect(0, 0, w, h))
	for i := 0; i < len(pix); i += 4 {
		im.Pix[i], im.Pix[i+1], im.Pix[i+2], im.Pix[i+3] = pix[i+2], pix[i+1], pix[i], 255
	}
	if f, err := os.Create(name); err == nil {
		png.Encode(f, im)
		f.Close()
	}
}

// slideIn against the sum it stands for, wherever it falls
func TestSlideIn(t *testing.T) {
	r := rand.New(rand.NewSource(5))
	for n := range 4000 {
		l := swLayer{px: make([]uint32, 1+r.Intn(60))}
		for i := range l.px {
			l.px[i] = 0xFF000000 | uint32(r.Intn(1<<24))
			if r.Intn(4) == 0 {
				l.px[i] = 0
			}
		}
		W := 1 + r.Intn(80)
		d, tmp := make([]uint32, W), make([]uint32, W)
		x, dx, blur := r.Intn(140)-70, r.Float64()*8-4, []float64{0, 0, 1.5 + r.Float64()*20}[n%3]
		if n%5 == 0 {
			dx = math.Round(dx)
		}
		l.slideIn(d, x, dx, blur, 256, tmp)
		w := math.Max(1, blur)
		for i := range d {
			for sh := 0; sh < 32; sh += 8 {
				sum := 0.
				for k, p := range l.px { // what of [i-w/2, i+w/2] pixel k covers
					at := float64(x+k) + dx
					sum += float64(p>>sh&255) * math.Max(0, math.Min(at+.5, float64(i)+w/2)-math.Max(at-.5, float64(i)-w/2)) / w
				}
				if got := float64(d[i] >> sh & 255); math.Abs(got-sum) > 4 {
					t.Fatal(n, " x ", x, dx, blur, " at ", i, sh, ": ", got, sum)
				}
			}
		}
	}
}

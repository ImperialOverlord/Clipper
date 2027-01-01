//go:build !windows

package main

// Off Windows: renders each page with sample state to PNG files (a check of the layout and the look; the real
// app needs Windows and Clipper's engine).

import (
	"encoding/json"
	"fmt"
	"image"
	"image/png"
	"math"
	"os"
	"runtime"
	"runtime/pprof"
	"strconv"
	"strings"
	"time"
)

func main() {
	w, h := 1600, 1000
	if len(os.Args) > 2 {
		fmt.Sscan(os.Args[1], &w)
		fmt.Sscan(os.Args[2], &h)
	}
	themeArg := os.Getenv("THEME")
	set := defaultSettings()
	if themeArg != "" {
		set.Theme = themeArg
	}
	if v := os.Getenv("WALL"); v != "" {
		set.Glass.Wallpaper = v
	}
	if v := os.Getenv("BLUR"); v != "" {
		set.Glass.GlassBlur, _ = strconv.ParseFloat(v, 64)
	}
	if v := os.Getenv("ACCENT"); v != "" {
		set.Glass.AccentAuto, set.Glass.AccentCustom = false, v
	}
	e := newEngine(nil)
	sample(e)
	u := newUI(e, set)
	u.fontR = loadFont("/tmp/fonts/regular.ttf")
	u.fontB = loadFont("/tmp/fonts/bold.ttf")
	if u.fontB == nil {
		u.fontB = u.fontR
	}
	u.s = 1
	if v := os.Getenv("SCALE"); v != "" {
		fmt.Sscan(v, &u.s)
	}
	pages := []int{pageClips, pageLive, pageLibrary, pageRecording, pageThemes, pageSettings}
	if v := os.Getenv("PAGES"); v != "" {
		pages = nil
		for _, f := range strings.Split(v, ",") {
			var p int
			fmt.Sscan(f, &p)
			pages = append(pages, p)
		}
	}
	if os.Getenv("TRAY") != "" { // the tray's menu over a desktop picture, mid-entrance and settled
		u.frame(newCanvas(w, h, make([]byte, w*h*4)), .016)
		s := u.s
		items := []trayItem{{label: "Open Clipper", on: true}, {label: "Save replay", on: true, sep: true}, {label: "Stop recording", on: true}, {label: "Turn replay buffer off", on: true}, {label: "Exit", on: true, sep: true}}
		bd := math.Ceil(18 * s)
		rowH := 34 * s
		W := int(240*s + 2*bd)
		H := int(12*s+5*rowH+18*s) + int(2*bd)
		rowRect := func(i int) rect {
			y := bd + 6*s
			for j := 0; j < i; j++ {
				y += rowH
				if items[j+1].sep {
					y += 9 * s
				}
			}
			return rect{bd + 6*s, y, float64(W) - 2*bd - 12*s, rowH}
		}
		shot := make([]byte, W*H*4)
		for y := 0; y < H; y++ {
			for x := 0; x < W; x++ {
				o := (y*W + x) * 4
				shot[o], shot[o+1], shot[o+2], shot[o+3] = byte(120+x/3), byte(60+y/2), byte(30+(x*y)%90), 255
				if (x/24+y/24)%2 == 0 {
					shot[o+1] = 200
				}
			}
		}
		var intro, click clickFx
		intro.dur, click.dur = 1.1, .95
		u.t = 0
		intro.trigger(bd+30, float64(H)-bd-20, 0)
		for i, t := range []float64{.2, 1.5} {
			u.t = t
			bits := make([]byte, W*H*4)
			t0 := time.Now()
			drawTrayMenu(u, shot, bits, W, H, bd, items, rowGlow{y: rowRect(2).y, a: 1}, nil, &intro, &click, -1, rowRect)
			fmt.Println("tray frame", time.Since(t0))
			out := make([]byte, W*H*4)
			for p := 0; p < W*H*4; p += 4 {
				a := 255 - int(bits[p+3])
				for c := 0; c < 3; c++ {
					out[p+c] = byte(int(bits[p+c]) + int(shot[p+c])*a/255)
				}
				out[p+3] = 255
			}
			savePNG(fmt.Sprintf("/tmp/shots/tray_%d.png", i), out, W, H)
		}
		return
	}
	if os.Getenv("FX") != "" {
		pix := make([]byte, w*h*4)
		c := newCanvas(w, h, pix)
		for i := 0; i < 40; i++ {
			u.frame(c, 0.016)
		}
		u.lastInput = time.Now().Add(-5 * time.Second)
		for i := 0; i < 200; i++ { // idle: the other pages warm up
			u.frame(c, 0.016)
		}
		if os.Getenv("INTRO") != "" {
			u.startIntro(float64(w)*.3, float64(h)*.4)
			for i := 0; i < 50; i++ {
				t := time.Now()
				u.frame(c, 0.016)
				if i%10 == 3 {
					fmt.Printf("intro %d: %.1f ms\n", i, time.Since(t).Seconds()*1000)
					savePNG(fmt.Sprintf("/tmp/shots/intro_%02d.png", i), pix, w, h)
				}
			}
		}
		pg := pageRecording
		if os.Getenv("FXPAGE") != "" {
			pg, _ = strconv.Atoi(os.Getenv("FXPAGE"))
		}
		u.ui.goPage(pg)
		var tt time.Duration
		for i := 0; i < 16; i++ {
			t := time.Now()
			u.frame(c, 0.016)
			tt += time.Since(t)
			fmt.Printf("%.1f ", time.Since(t).Seconds()*1000)
			if i == 5 || i == 12 {
				savePNG(fmt.Sprintf("/tmp/shots/fx_page%d.png", i), pix, w, h)
			}
		}
		fmt.Println("page transition frame avg", tt/16)
		for i := 0; i < 30; i++ {
			u.frame(c, 0.016)
		}
		u.startWipe("minimal_light")
		if os.Getenv("PROF") != "" {
			pf, _ := os.Create("/tmp/cpu2.prof")
			pprof.StartCPUProfile(pf)
			u.frame(c, 0.016)
			pprof.StopCPUProfile()
			pf.Close()
		}
		tt = 0
		for i := 0; i < 48; i++ {
			t := time.Now()
			u.frame(c, 0.016)
			tt += time.Since(t)
			fmt.Printf("%.1f ", time.Since(t).Seconds()*1000)
			if i == 22 {
				savePNG("/tmp/shots/fx_wipe.png", pix, w, h)
			}
		}
		fmt.Println("wipe frame avg", tt/48)
		return
	}
	if os.Getenv("RESIZE") != "" {
		pix := make([]byte, w*h*4)
		for i := 0; i < 30; i++ {
			u.frame(newCanvas(w, h, pix), 0.016)
		}
		u.resizing = true
		if os.Getenv("PROF") != "" {
			pf, _ := os.Create("/tmp/cpu3.prof")
			pprof.StartCPUProfile(pf)
			defer func() { pprof.StopCPUProfile(); pf.Close() }()
		}
		var tt time.Duration
		for i := 0; i < 20; i++ {
			ww, hh := w-i*12, h-i*7
			c := newCanvas(ww, hh, make([]byte, ww*hh*4))
			t := time.Now()
			u.frame(c, 0.016)
			tt += time.Since(t)
		}
		fmt.Println("live resize frame avg", tt/20)
		return
	}
	if os.Getenv("CLICK") != "" { // press a switch and a button, keep the frames
		pix := make([]byte, w*h*4)
		c := newCanvas(w, h, pix)
		u.page = pageRecording
		for i := 0; i < 30; i++ {
			u.frame(c, 0.016)
		}
		press := func(id string) {
			for _, hh := range u.prevHits {
				if hh.id == id {
					x, y := hh.r.x+hh.r.w*.3, hh.r.y+hh.r.h*.7
					u.events = append(u.events, event{k: evMove, x: x, y: y}, event{k: evDown, x: x, y: y})
					return
				}
			}
			fmt.Println("no hit", id)
		}
		press("c" + itoa(IDC_DISK))
		press("hdr:clip")
		for i := 0; i < 40; i++ {
			u.frame(c, 0.016)
			if i == 2 {
				u.events = append(u.events, event{k: evUp, x: u.mx, y: u.my})
			}
			if i == 4 || i == 12 || i == 25 {
				savePNG(fmt.Sprintf("/tmp/shots/click_%02d.png", i), pix, w, h)
			}
		}
		return
	}
	if os.Getenv("PLAY") != "" { // a clip playing: a new frame every frame
		pix := make([]byte, w*h*4)
		c := newCanvas(w, h, pix)
		u.page = pageClips
		for i := 0; i < 30; i++ {
			u.frame(c, 0.003)
		}
		hook := e.frameHook
		seq := uint32(100)
		e.frameHook = func(slot, ww, hh int) *Frame {
			f := hook(slot, ww, hh)
			if slot == 0 && f != nil {
				g := *f
				g.Seq = seq
				return &g
			}
			return f
		}
		e.st.mu.Lock()
		e.st.ed.Play = 1
		e.st.mu.Unlock()
		if os.Getenv("PROF") != "" {
			pf, _ := os.Create("/tmp/cpu5.prof")
			pprof.StartCPUProfile(pf)
			defer func() { pprof.StopCPUProfile(); pf.Close() }()
		}
		var tt, mx time.Duration
		for i := 0; i < 120; i++ {
			seq++
			t := time.Now()
			u.frame(c, 0.0028)
			d := time.Since(t)
			tt += d
			mx = max(mx, d)
		}
		fmt.Println("playing frame avg", tt/120, "max", mx)
		return
	}
	if os.Getenv("FOLD") != "" { // fold a folder on Recording and time it
		pix := make([]byte, w*h*4)
		c := newCanvas(w, h, pix)
		u.page = pageRecording
		for i := 0; i < 40; i++ {
			u.frame(c, 0.016)
		}
		if os.Getenv("PROF") != "" {
			pf, _ := os.Create("/tmp/cpu4.prof")
			pprof.StartCPUProfile(pf)
			defer func() { pprof.StopCPUProfile(); pf.Close() }()
		}
		for round := 0; round < 2; round++ {
			for _, hh := range u.prevHits {
				if hh.id == "sec:capture" {
					x, y := hh.r.x+40, hh.r.y+20
					u.events = append(u.events, event{k: evMove, x: x, y: y}, event{k: evDown, x: x, y: y}, event{k: evUp, x: x, y: y})
				}
			}
			var tt, mx time.Duration
			quick := 0
			for i := 0; i < 24; i++ {
				t := time.Now()
				u.frame(c, 0.016)
				d := time.Since(t)
				fmt.Printf("%.1f ", d.Seconds()*1000)
				tt += d
				mx = max(mx, d)
				if len(u.redo) > 0 {
					quick++
				}
				if round == 1 && i == 8 {
					savePNG("/tmp/shots/fold.png", pix, w, h)
				}
			}
			fmt.Println("fold frames avg", tt/24, "max", mx, "stand-ins", quick)
		}
		return
	}
	if os.Getenv("HITS") != "" { // what's under the folder heads
		pix := make([]byte, w*h*4)
		c := newCanvas(w, h, pix)
		for _, pg := range []int{pageRecording, pageThemes, pageSettings} {
			u.page = pg
			for i := 0; i < 10; i++ {
				u.frame(c, 0.016)
			}
			for _, hh := range u.prevHits {
				if strings.HasPrefix(hh.id, "sec:") {
					if pg == pageThemes && hh.id == "sec:glass" {
						x, y := hh.r.x+hh.r.w*.5, hh.r.cy()
						u.events = append(u.events, event{k: evMove, x: x, y: y}, event{k: evDown, x: x, y: y}, event{k: evUp, x: x, y: y})
						u.frame(c, 0.016)
						fmt.Println("glass folder open after a click in the middle:", u.ui.secs["glass"].open)
						for k := 0; k < 4; k++ {
							for i := 0; i < 80; i++ {
								u.frame(c, 0.016)
							}
							var hr rect
							for _, q := range u.prevHits {
								if q.id == "sec:glass" {
									hr = q.r
								}
							}
							x, y := hr.x+hr.w*.5, hr.cy()
							t := u.hitAt(x, y)
							u.events = append(u.events, event{k: evMove, x: x, y: y}, event{k: evDown, x: x, y: y}, event{k: evUp, x: x, y: y})
							u.frame(c, 0.016)
							fmt.Println(" again:", u.ui.secs["glass"].open, "hit", t.id, hr)
						}
					}
					for _, fx := range []float64{.1, .3, .5, .7, .9} {
						x, y := hh.r.x+hh.r.w*fx, hh.r.cy()
						if t := u.hitAt(x, y); t == nil || t.id != hh.id {
							id := "<nil>"
							if t != nil {
								id = t.id
							}
							fmt.Println(pg, hh.id, fx, "covered by", id)
						}
					}
				}
			}
		}
		return
	}
	if os.Getenv("DDTEST") != "" { // dropdowns after the config window opened and shut
		pix := make([]byte, w*h*4)
		u.win = newCanvas(w, h, pix)
		c := u.win
		u.page = pageClips
		run := func(n int) {
			for i := 0; i < n; i++ {
				u.frame(c, 0.016)
			}
		}
		click := func(id string) {
			for _, hh := range u.prevHits {
				if hh.id == id {
					x, y := hh.r.cx(), hh.r.cy()
					u.events = append(u.events, event{k: evMove, x: x, y: y}, event{k: evDown, x: x, y: y}, event{k: evUp, x: x, y: y})
					run(1)
					return
				}
			}
			fmt.Println("no hit", id)
		}
		run(20)
		dd := "c" + itoa(IDC_OUTPRESET)
		click(dd)
		run(20)
		fmt.Println("before: pop", u.pop != nil)
		u.closePopup()
		run(30)
		mean := func() int {
			t := 0
			for i := 0; i < len(u.win.Pix); i += 4 {
				t += int(u.win.Pix[i+1])
			}
			return t / (len(u.win.Pix) / 4)
		}
		fmt.Println("brightness before", mean())
		u.ui.openConfig()
		run(40)
		u.ui.closeConfig()
		run(40)
		fmt.Println("config open", u.ui.cfg.open, "pop", u.pop != nil, "brightness after", mean())
		u.ui.goPage(pageThemes)
		run(60)
		u.ui.goPage(pageClips)
		run(60)
		fmt.Println("after a page change and back", mean())
		click(dd)
		run(20)
		fmt.Println("after: pop", u.pop != nil)
		if u.pop != nil {
			fmt.Println("pop box", u.pop.box, "closing", u.pop.closing)
		}
		savePNG("/tmp/shots/dd.png", u.win.Pix, w, h)
		return
	}
	if os.Getenv("PROGTEST") != "" { // a run reported 4 times a second, in uneven steps: the bar per frame
		u.rec = true
		p := 0.0
		last := 0.0
		for f := 0; f < 60*8; f++ {
			u.frameNo++
			u.dt = 1.0 / 60
			u.t += u.dt
			if f%15 == 0 {
				p = math.Min(1, p+0.025+0.02*math.Sin(float64(f)))
			}
			x, on := u.ui.smoothProg("t", p, p < 1)
			if f%10 == 0 || x < last {
				fmt.Printf("t %.2f rep %.3f bar %.4f d %.4f on %v\n", u.t, p, x, x-last, on)
			}
			last = x
		}
		return
	}
	if os.Getenv("CFG") != "" {
		cfgShots(u, w, h)
		return
	}
	if os.Getenv("SCROLL") != "" {
		pix := make([]byte, w*h*4)
		c := newCanvas(w, h, pix)
		u.page = pageRecording
		sid := "rec"
		if os.Getenv("SCROLL") == "themes" {
			u.page, sid = pageThemes, "themes"
			u.ui.secs["glass"] = &tsec{open: true, el: 1e9}
		}
		for i := 0; i < 30; i++ {
			u.frame(c, 0.016)
		}
		if os.Getenv("POPUP") != "" {
			u.openPopup(&popup{id: "x", r: rect{float64(w)/2 - 100, 300, 300, 34}, opts: []string{"Off", "Every 1 second", "Every 0.5 seconds", "Every newest frame", "a", "b", "c"}, sel: 1, speed: 2.2})
			for i := 0; i < 30; i++ {
				u.frame(c, 0.016)
			}
		}
		if os.Getenv("PROF") != "" {
			pf, _ := os.Create("/tmp/cpu7.prof")
			pprof.StartCPUProfile(pf)
			defer func() { pprof.StopCPUProfile(); pf.Close() }()
		}
		quick := 0
		debugLayers = os.Getenv("DBGL") != ""
		var tt time.Duration
		for i := 0; i < 60; i++ {
			if sc := u.scroll[sid]; sc != nil {
				sc.target = math.Min(sc.max, float64(i)*25)
			}
			t := time.Now()
			u.frame(c, 0.016)
			tt += time.Since(t)
			if len(u.redo) > 0 {
				quick++
			}
		}
		fmt.Println("scroll frame avg", tt/60, "frames with stand-in glass:", quick, "cache", len(glassCache))
		return
	}
	if os.Getenv("REFL") != "" {
		reflTest(u, w, h)
		return
	}
	if os.Getenv("CUSTOM") != "" {
		u.set.Glass.Wallpaper = "/tmp/wall.jpg"
		u.newCustomTheme()
		u.wipe = nil
	}
	if os.Getenv("CLIPONLY") != "" {
		u.set.ClipOnly = true
		u.ui.capOn = os.Getenv("CAPON") != ""
	}
	for _, p := range pages {
		u.page = p
		u.anim["page#t"] = 1
		delete(u.tweens, "tab#pos")
		u.ui.preview = os.Getenv("PREVIEW") != ""
		if os.Getenv("PICK") != "" && p == pageThemes {
			u.openPicker("sw:acc", rect{float64(w)/2 - 14, 300, 28, 28}, "#6f9cff", func(string) {})
		}
		if os.Getenv("POPUP") != "" && p == pageSettings {
			u.openPopup(&popup{id: "liverate", r: rect{float64(w)/2 - 100, 140, 300, 34}, opts: []string{"Off", "Every 1 second", "Every 0.5 seconds", "Every newest frame"}, sel: 1, speed: 2.2})
			u.mx, u.my = float64(w)/2, 160
		}
		if os.Getenv("SECT") != "" && p == pageRecording {
			id := os.Getenv("SECT")
			if len(id) < 3 {
				id = "encode"
			}
			st := u.ui.sec(id)
			st.open, st.opening, st.anim, st.el = true, false, false, 99999
		}
		pix := make([]byte, w*h*4)
		c := newCanvas(w, h, pix)
		u.full = true
		t0 := time.Now()
		nf := 3
		if os.Getenv("POPUP") != "" || os.Getenv("PICK") != "" || os.Getenv("SETTLE") != "" {
			nf = 30
		}
		for i := 0; i < nf; i++ { // a few frames so cards measure themselves
			if os.Getenv("LASTFULL") != "" && i == nf-1 {
				u.full = true
			}
			u.frame(c, 0.016)
		}
		el := time.Since(t0)
		if u.pop != nil {
			fmt.Println("pop op", u.popOpacity(u.pop), "box", u.pop.box, "closing", u.pop.closing, "fire", u.pop.fire)
			t0 := time.Now()
			pf, _ := os.Create("/tmp/cpu6.prof")
			pprof.StartCPUProfile(pf)
			for i := 0; i < 40; i++ {
				u.glassPieceFor(c, u.pop.box.x, u.pop.box.y, u.pop.box.w, u.pop.box.h, 16, u.floatTint())
			}
			pprof.StopCPUProfile()
			pf.Close()
			fmt.Println("float glass", time.Since(t0)/40, u.pop.box)
			if gp := u.glassPieceFor(c, u.pop.box.x, u.pop.box.y, u.pop.box.w, u.pop.box.h, 16, u.floatTint()); gp != nil {
				out := make([]byte, gp.w*gp.h*4)
				copy(out, gp.px)
				for i := 0; i < len(out); i += 4 {
					out[i+3] = 255
				}
				savePNG("/tmp/shots/gp.png", out, gp.w, gp.h)
			}
		}
		// a hover frame, to time a partial repaint
		u.events = append(u.events, event{k: evMove, x: float64(w) - 300, y: 30})
		t1 := time.Now()
		d := u.frame(c, 0.016)
		el2 := time.Since(t1)
		t2 := time.Now()
		for i := 0; i < 20; i++ {
			u.frame(c, 0.016) // idle frames (the light breathes)
		}
		fmt.Printf("  idle frame avg %v\n", time.Since(t2)/20)
		debugDirty = true
		d2 := u.frame(c, 0.016)
		debugDirty = false
		fmt.Printf("  idle dirty: %v\n", d2)
		t3 := time.Now()
		for i := 0; i < 20; i++ {
			u.layout(c)
		}
		fmt.Printf("  layout only avg %v\n", time.Since(t3)/20)
		for i := 0; i < 60; i++ {
			u.frame(c, 0.016)
		}
		u.full = true
		if os.Getenv("PROF") != "" {
			pf, _ := os.Create("/tmp/cpu.prof")
			pprof.StartCPUProfile(pf)
			for i := 0; i < 30; i++ {
				u.full = true
				u.frame(c, 0.016)
			}
			pprof.StopCPUProfile()
			pf.Close()
		}
		t4 := time.Now()
		u.frame(c, 0.016)
		fmt.Printf("  full repaint (glass cached) %v\n", time.Since(t4))
		u.resizing = true
		u.staticGen++
		u.full = true
		t5 := time.Now()
		u.frame(c, 0.016)
		fmt.Printf("  resize frame %v\n", time.Since(t5))
		u.resizing = false
		n := 0
		for len(u.redo) > 0 || n == 0 {
			u.frame(c, 0.016)
			n++
			if n > 200 {
				break
			}
		}
		fmt.Printf("  glass back to full quality after %d frames (redo %d)\n", n, len(u.redo))
		var tot time.Duration
		mx := 0.0
		for i := 0; i < 30; i++ {
			u.events = append(u.events, event{k: evMove, x: float64(w) - 300 + mx, y: 30})
			mx += 2
			t := time.Now()
			u.frame(c, 0.016)
			tot += time.Since(t)
		}
		fmt.Printf("  steady hover frames avg %v\n", tot/30)
		u.events = append(u.events, event{k: evMove, x: 50, y: 30})
		for i := 0; i < 40; i++ {
			u.frame(c, 0.016)
		}
		img := image.NewRGBA(image.Rect(0, 0, w, h))
		for i := 0; i < w*h; i++ {
			img.Pix[i*4], img.Pix[i*4+1], img.Pix[i*4+2], img.Pix[i*4+3] = pix[i*4+2], pix[i*4+1], pix[i*4], 255
		}
		name := fmt.Sprintf("/tmp/shots/%s_%d.png", set.Theme, p)
		f, _ := os.Create(name)
		png.Encode(f, img)
		f.Close()
		fmt.Printf("%s: 3 full frames %v, hover frame %v (%d rects)\n", name, el, el2, len(d))
	}
}

func sample(e *Engine) {
	st := e.st
	st.up = true
	ctl := func(id int, c, t string, extra ...any) {
		k := Ctl{I: id, C: c, T: t, E: 1, V: 1}
		for i := 0; i+1 < len(extra); i += 2 {
			switch extra[i] {
			case "k":
				k.K = extra[i+1].(int)
			case "s":
				k.S = extra[i+1].(int)
			case "o":
				k.O = extra[i+1].([]string)
			case "p":
				k.P = extra[i+1].(int)
			case "n":
				k.N = extra[i+1].(int)
			}
		}
		st.ctl[id] = k
	}
	ctl(IDC_BLEND, "b", "Blend queue (2)")
	ctl(IDC_OPEN, "b", "Show in folder")
	ctl(IDC_CLIP, "b", "Save clip now")
	ctl(IDC_CFGSEL, "c", "", "s", 0, "o", []string{"Config 1: 180 fps, 50% shutter", "Config 2", "Config 3"})
	ctl(IDC_AUTO, "k", "Smart Blur (best quality, slow)", "k", 0)
	ctl(IDC_CHAIN, "k", "Config chain", "k", map[bool]int{true: 1}[os.Getenv("CHAIN") != ""])
	ctl(IDC_CHAINLIST, "e", map[bool]string{true: os.Getenv("CHAIN"), false: ""}[os.Getenv("CHAIN") != ""])
	ctl(IDC_TURBO, "k", "Turbo", "k", 0)
	ctl(IDC_SBQUAL, "c", "", "s", 2, "o", []string{"Fast", "Middle", "Perfect"})
	ctl(IDC_DYNBLUR, "k", "Dynamic config", "k", 1)
	ctl(IDC_NOWDATE, "k", "Date exports now", "k", 1)
	ctl(IDC_CAMAUTO, "c", "", "s", 2, "o", []string{"Off", "On", "Auto"})
	ctl(IDC_NOBLOCKS, "c", "", "s", 0, "o", []string{"Auto", "On", "Off"})
	ctl(IDC_DRAGLOCK, "k", "Drag lock", "k", 1)
	ctl(IDC_EVENTIME, "k", "Even frame timing", "k", 1)
	ctl(IDC_HUDSHARP, "k", "Sharp HUD", "k", 1)
	ctl(IDC_LINLIGHT, "k", "Blend as light", "k", 0)
	ctl(IDC_HQ, "k", "FPS game (camera turns)", "k", 1)
	ctl(IDC_AV1, "k", "AV1 (smaller files)", "k", 0)
	ctl(IDC_PATHDBG, "k", "Pixel debug view", "k", 0)
	ctl(IDC_OUTPRESET, "c", "", "s", map[bool]int{true: 5, false: 0}[os.Getenv("CUSTSEL") != ""], "o", []string{"Original quality", "Discord (10 MB)", "Discord Nitro Basic (50 MB)", "Discord server boost (100 MB)", "Discord Nitro (500 MB)", "Custom size"})
	ctl(IDC_CUSTOMMB, "e", "25")
	ctl(IDC_BLENDKEEP, "b", "Keep progress")
	ctl(IDE_FTON, "k", "File type:", "k", 1)
	ctl(IDE_FTYPE, "c", "", "s", 0, "o", []string{"MP4", "MOV", "MKV", "WebM (AV1)", "AV1 (.mp4)"})
	ctl(IDE_K4, "k", "Export at 4K", "k", 0)
	ctl(IDE_COPY, "k", "Copy when done", "k", 1)
	ctl(IDC_DELORIG, "k", "Delete original after export", "k", 0)
	ctl(IDE_QUEUE, "b", "Add to queue (A)")
	ctl(IDE_BLUR, "b", "Blur now")
	ctl(IDE_TRIMONLY, "b", "Export without blur")
	ctl(IDE_PREVIEW, "b", "Preview blur (P)")
	for _, id := range []int{IDE_PREV, IDE_NEXT, IDE_PLAY, IDE_QUARTER, IDE_IN, IDE_OUT, IDE_CLEAR, IDC_ADDFILES, IDC_COPYRES, IDC_QREMOVE, IDC_QCLEAR, IDC_RESOLVE, IDC_BLURCFG, IDC_AUTOCFG,
		IDL_REFRESH, IDL_CLEARWAVS, IDL_OPEN, IDL_ADD, IDL_COPY, IDL_SHOW, IDL_DELETE, IDL_RESOLVE, IDC_BROWSE, IDC_WATCHBR, IDC_ADD, IDC_REM, IDC_APPLY} {
		ctl(id, "b", "x")
	}
	ctl(IDC_EXPLORER, "b", "Add \"Frame blend with Clipper\" to Explorer")
	ctl(IDL_SEARCH, "e", "")
	ctl(IDL_INFO, "s", "84 clips, 23.4 GB")
	ctl(IDC_MON, "c", "", "s", 0, "o", []string{"Display 1: 2560x1440 @ 360 Hz (main)", "Display 2: 1920x1080 @ 60 Hz"})
	ctl(IDC_CAPMETHOD, "c", "", "s", 1, "o", []string{"Desktop Duplication", "Windows Graphics Capture"})
	ctl(IDC_CODEC, "c", "", "s", 0, "o", []string{"HEVC", "H.264", "AV1"})
	ctl(IDC_RES, "c", "", "s", 0, "o", []string{"Native", "1920x1080", "1280x720"})
	ctl(IDC_FPS, "e", "360", "n", 1)
	ctl(IDC_RC, "c", "", "s", 0, "o", []string{"Quality (small files)", "CBR (fixed size)"})
	ctl(IDC_CQ, "e", "18", "n", 1)
	st.ctl[IDC_BR] = Ctl{I: IDC_BR, C: "e", T: "80", E: 1, V: 0}
	ctl(IDC_PRESET, "c", "", "s", 1, "o", []string{"P1 (fastest)", "P2", "P3", "P4"})
	ctl(IDC_LEN, "e", "30", "n", 1)
	ctl(IDC_CURSOR, "k", "Show mouse cursor", "k", 1)
	ctl(IDC_DISK, "k", "Temp-file buffer", "k", 0)
	ctl(IDC_HK, "h", "", "p", 0x77)
	ctl(IDC_RECKEY, "h", "", "p", 0x278)
	ctl(IDC_RESKEY, "h", "", "p", 0)
	ctl(IDC_DIR, "e", `D:\Clips`)
	ctl(IDC_WATCH, "k", "Auto-blur new clips in this folder:", "k", 0)
	ctl(IDC_WATCHDIR, "e", `D:\Clips\Incoming`)
	ctl(IDC_AFMT, "c", "", "s", 0, "o", []string{"FLAC (lossless)", "PCM"})
	ctl(IDC_TRACKS, "l", "", "s", 0, "o", []string{"Track 1: [Output] Speakers (Realtek)   -  48000 Hz stereo, saving 48 kHz stereo", "Track 2: [Input] Microphone (Shure MV7)  [mono]   -  48000 Hz MONO, saving 48 kHz stereo", "Track 3: [Output] Discord (VB-Cable)   -  not connected (recording silence)"})
	ctl(IDC_DEVS, "c", "", "s", 0, "o", []string{"[Output] Default output", "[Output] Speakers (Realtek)", "[Input] Default microphone", "[Input] Microphone (Shure MV7)"})
	ctl(IDC_TRKMONO, "k", "Record the selected track as mono", "k", 0)
	ctl(IDC_HWINFO, "s", "GPU: NVIDIA GeForce RTX 4070 (NVENC HEVC, AV1). CPU: AMD Ryzen 7 7800X3D.")
	ctl(IDC_RECSTATE, "s", "Replay buffer on: 30 s at 360 fps")
	st.tips[IDC_HQ] = "Better motion for camera turns in first-person games."
	st.misc = Misc{Rec: 1, Clip: 1, Status: "Saved Recording_2026-12-10_00-12-44.mkv (30.0 s, 360 fps, 10802 frames)."}
	st.q = QState{Sel: []int{2}, Items: []QItem{
		{ID: 1, Path: `D:\Clips\Recording_2026-12-09_22-10-03.mkv`, St: 2, Note: "Blurred: 60 fps, 31.2 MB", Out: "x"},
		{ID: 2, Path: `D:\Clips\Recording_2026-12-10_00-12-44.mkv`, St: 1, Prog: 0.42, Note: "Blending 42% (1.8x real time)"},
		{ID: 3, Path: `D:\Clips\R6 ace clutch.mkv`, St: 0},
		{ID: 4, Path: `D:\Clips\minecraft flick.mkv`, St: 5},
	}}
	tr := []Track{{N: 2, Name: "Speakers (Realtek)", Dc: 1}, {N: 3, Name: "Microphone (Shure MV7)", M: 1, Dc: 1}}
	st.ed = EdState{A: 1, ID: 2, Path: `D:\Clips\Recording_2026-12-10_00-12-44.mkv`, Dur: 30, R: 60, FPS: 360, Pos: 760, N: 1800, In: 4.5, Out: 22.25, Tr: tr, PV0: 12, PV1: 14.5}
	if os.Getenv("EDOPEN") != "" { // the moment a clip opens: nothing has arrived yet
		st.ed = EdState{A: 1, ID: 2, Path: `D:\Clips\x.mkv`, Load: 1, WL: 1}
		if os.Getenv("EDOPEN") == "2" {
			st.ed = EdState{A: 1, ID: 2, Path: `D:\Clips\x.mkv`, Dur: 30, R: 30, FPS: 360, N: 902, Load: 1, WL: 1, Tr: tr[:1]}
		}
		st.wave = Wave{}
		return
	}
	env := func(seed float64) []float32 {
		v := make([]float32, 3000)
		for i := range v {
			x := float64(i) / 100
			v[i] = float32(math.Abs(math.Sin(x*1.7+seed)*math.Sin(x*9.1)) * (0.4 + 0.6*math.Abs(math.Sin(x*.3+seed))))
		}
		return v
	}
	st.wave = Wave{ID: 2, Per: 100, Tr: [][]float32{env(0), env(2)}}
	var items []LibItem
	for i := 0; i < 14; i++ {
		items = append(items, LibItem{X: i, P: fmt.Sprintf(`D:\Clips\Recording_2026-12-%02d_21-0%d-11.mkv`, 1+i%9, i%10), Z: int64(200+i*37) << 20, M: time.Now().Add(-time.Duration(i) * 7 * time.Hour).Unix(), D: 30, F: 360, Sel: b2i(i == 2)})
		st.thumbs[i] = synthThumb(160, 90, float64(i))
	}
	st.lib = LibState{A: 1, Items: items}
	st.shots = map[int]*Thumb{}
	for _, it := range st.q.Items {
		st.shots[it.ID] = synthThumb(240, 136, float64(it.ID)*1.7)
	}
	// pictures
	src := [slots18]*Frame{synthFrame(1280, 720, 0), synthFrame(1280, 720, 1), synthFrame(1920, 1080, 2)}
	cache := map[[3]int]*Frame{}
	e.frameHook = func(slot, w, h int) *Frame {
		f := src[slot]
		k := math.Min(float64(w)/float64(f.W), float64(h)/float64(f.H))
		dw, dh := max(1, int(float64(f.W)*k)), max(1, int(float64(f.H)*k))
		key := [3]int{slot, dw, dh}
		if c, ok := cache[key]; ok {
			return c
		}
		c := &Frame{Seq: f.Seq, W: dw, H: dh, SW: f.W, SH: f.H, Pix: scaleBGRA(f.Pix, f.W, f.H, dw, dh)}
		cache[key] = c
		return c
	}
	_ = json.Marshal
}

func b2i(b bool) int {
	if b {
		return 1
	}
	return 0
}

func synthThumb(w, h int, seed float64) *Thumb {
	f := synthFrame(w, h, seed)
	return &Thumb{W: w, H: h, Pix: f.Pix}
}

func synthFrame(w, h int, seed float64) *Frame {
	px := make([]byte, w*h*4)
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			fx, fy := float64(x)/float64(w), float64(y)/float64(h)
			r := 90 + 80*math.Sin(fx*6+seed)
			g := 110 + 70*math.Sin(fy*5+seed*1.3)
			b := 140 + 90*math.Sin((fx+fy)*4+seed*.7)
			if fy > .62 { // a horizon
				r, g, b = r*.45+30, g*.6+40, b*.35+20
			}
			o := (y*w + x) * 4
			px[o], px[o+1], px[o+2], px[o+3] = clamp8(float32(b)), clamp8(float32(g)), clamp8(float32(r)), 255
		}
	}
	return &Frame{Seq: uint32(seed + 1), W: w, H: h, SW: w, SH: h, Pix: px}
}

func savePNG(name string, pix []byte, w, h int) {
	img := image.NewRGBA(image.Rect(0, 0, w, h))
	for i := 0; i < w*h; i++ {
		img.Pix[i*4], img.Pix[i*4+1], img.Pix[i*4+2], img.Pix[i*4+3] = pix[i*4+2], pix[i*4+1], pix[i*4], 255
	}
	f, _ := os.Create(name)
	png.Encode(f, img)
	f.Close()
}

// reflTest: interact (hover, press, tab switches) and compare with a clean full repaint
func reflTest(u *UI, w, h int) {
	pix := make([]byte, w*h*4)
	c := newCanvas(w, h, pix)
	u.page = pageRecording
	for i := 0; i < 40; i++ {
		u.frame(c, 0.016)
	}
	// hover and click around: tabs, apply
	if os.Getenv("NOZOOM") != "" {
		u.sw().Kind = "none"
	}
	sc := u.s
	pts := [][2]float64{{float64(w) - 100*sc, float64(h) - 40*sc}, {700 * sc, 30 * sc}, {620 * sc, 30 * sc}, {780 * sc, 30 * sc}, {float64(w) - 100*sc, float64(h) - 40*sc}}
	for _, p := range pts {
		for k := 0; k < 3; k++ {
			u.events = append(u.events, event{k: evMove, x: p[0] + float64(k*7), y: p[1]})
			u.frame(c, 0.016)
		}
		u.events = append(u.events, event{k: evDown, x: p[0], y: p[1]}, event{k: evUp, x: p[0], y: p[1]})
		for k := 0; k < 12; k++ {
			u.frame(c, 0.016)
		}
	}
	u.events = append(u.events, event{k: evLeave})
	for i := 0; i < 60; i++ {
		u.frame(c, 0.016)
	}
	a := append([]byte(nil), pix...)
	u.full = true
	for i := 0; i < 60; i++ {
		u.frame(c, 0.016)
	}
	diff := 0
	for i := range a {
		d := int(a[i]) - int(pix[i])
		if d > 12 || d < -12 {
			diff++
		}
	}
	fmt.Println("pixels differing after interaction vs clean repaint:", diff)
	savePNG("/tmp/shots/refl_a.png", a, w, h)
	savePNG("/tmp/shots/refl_b.png", pix, w, h)
}

// CFG: the config window - opening, a wheel spun, the preview, full size, timings
func cfgShots(u *UI, w, h int) {
	if os.Getenv("PROFALL") != "" {
		pf, _ := os.Create("/tmp/cfgall.prof")
		pprof.StartCPUProfile(pf)
		defer func() { pprof.StopCPUProfile(); pf.Close() }()
	}
	os.Setenv("APPDATA", "/tmp/cfgtest")
	os.RemoveAll("/tmp/cfgtest")
	pix := make([]byte, w*h*4)
	c := newCanvas(w, h, pix)
	u.page = pageClips
	for i := 0; i < 20; i++ {
		u.frame(c, 0.016)
	}
	a := u.ui
	a.openConfig()
	shot := func(name string) { savePNG("/tmp/shots/"+name+".png", u.win.Pix, w, h) }
	timeF := func(n int) time.Duration {
		var t time.Duration
		for i := 0; i < n; i++ {
			t0 := time.Now()
			u.frame(c, 0.016)
			t += time.Since(t0)
		}
		return t / time.Duration(n)
	}
	u.win = newCanvas(w, h, make([]byte, w*h*4))
	frame := func() { u.frame(u.win, 0.016) }
	tm := func(name string, n int, each func(i int)) {
		var tt, mx time.Duration
		for i := 0; i < n; i++ {
			if each != nil {
				each(i)
			}
			t0 := time.Now()
			frame()
			d := time.Since(t0)
			tt += d
			mx = max(mx, d)
		}
		fmt.Println(name, "avg", tt/time.Duration(n), "max", mx)
	}
	tm("open frames 1-6", 6, nil)
	shot("cfg_opening")
	tm("open frames 7-40", 34, nil)
	shot("cfg_open")
	{ // drag it by the title
		b := a.cfg.box()
		x0, y0 := b.x+b.w-130, b.y+20
		u.events = append(u.events, event{k: evMove, x: x0, y: y0}, event{k: evDown, x: x0, y: y0})
		frame()
		fmt.Println("drag act", u.act, "grab", a.cfg.grabbing, "hit", func() string {
			h := u.hitAt(x0, y0)
			if h == nil {
				return ""
			}
			return h.id
		}())
		var dragProf *os.File
		if os.Getenv("PROFDRAG") != "" {
			dragProf, _ = os.Create("/tmp/drag.prof")
			pprof.StartCPUProfile(dragProf)
		}
		tm("drag frames", 40, func(i int) {
			u.events = append(u.events, event{k: evMove, x: x0 - float64(i%40)*9, y: y0 + float64(i%40)*3})
		})
		if dragProf != nil {
			pprof.StopCPUProfile()
			dragProf.Close()
		}
		shot("cfg_dragging")
		u.events = append(u.events, event{k: evUp, x: x0 - 360, y: y0 + 120})
		tm("after drag", 10, nil)
		shot("cfg_dropped")
		u.set.CfgX, u.set.CfgY = 0, 0
		a.cfg.curOK = false
		tm("recentre", 20, nil)
	}
	{
		sum := func(px []byte) int {
			t := 0
			for y := 400; y < 800; y++ {
				for x := 30; x < 340; x++ {
					t += int(px[(y*w+x)*4+1])
				}
			}
			return t / (400 * 310)
		}
		fmt.Println("back", sum(u.back.Pix), "win", sum(u.win.Pix), "c", sum(c.Pix))
	}
	box := a.cfg.cur
	fmt.Println("box", box)
	// open the blur amount row (click it)
	click := func(x, y float64) {
		u.events = append(u.events, event{k: evMove, x: x, y: y}, event{k: evDown, x: x, y: y}, event{k: evUp, x: x, y: y})
		frame()
	}
	for _, hh := range u.prevHits {
		if hh.id == "cfgr:blur amount" {
			click(hh.r.cx(), hh.r.cy())
		}
	}
	for i := 0; i < 40; i++ {
		frame()
	}
	shot("cfg_row")
	// spin it with the mouse wheel and time the frames
	var wr rect
	for _, hh := range u.prevHits {
		if hh.id == "cfgw:blur amount" {
			wr = hh.r
		}
	}
	fmt.Println("wheel", wr)
	var tt time.Duration
	for i := 0; i < 30; i++ {
		if i%3 == 0 {
			u.events = append(u.events, event{k: evWheel, x: wr.cx(), y: wr.cy(), d: -1})
		}
		t0 := time.Now()
		frame()
		tt += time.Since(t0)
		if i == 10 {
			shot("cfg_spin")
		}
	}
	fmt.Println("wheel spin frame avg", tt/30)
	// a drag fling
	u.events = append(u.events, event{k: evMove, x: wr.cx(), y: wr.cy()}, event{k: evDown, x: wr.cx(), y: wr.cy()})
	frame()
	for i := 1; i <= 6; i++ {
		u.events = append(u.events, event{k: evMove, x: wr.cx(), y: wr.cy() - float64(i)*14})
		frame()
	}
	u.events = append(u.events, event{k: evUp, x: wr.cx(), y: wr.cy() - 84})
	tt = 0
	for i := 0; i < 60; i++ {
		t0 := time.Now()
		frame()
		tt += time.Since(t0)
	}
	fmt.Println("fling frame avg", tt/60, "value", a.cfg.wheels["blur amount"].idx)
	b, _ := os.ReadFile(blurCfgPath(1))
	fmt.Println(strings.SplitN(string(b), "\n", 5)[2])
	shot("cfg_flung")
	// list scroll
	u.events = append(u.events, event{k: evWheel, x: box.x + 60, y: box.y + box.h - 120, d: -3})
	tt = 0
	for i := 0; i < 30; i++ {
		t0 := time.Now()
		frame()
		tt += time.Since(t0)
	}
	fmt.Println("list scroll frame avg", tt/30)
	shot("cfg_scrolled")
	// the preview
	for _, hh := range u.prevHits {
		if hh.id == "cfg:pv" {
			click(hh.r.cx(), hh.r.cy())
		}
	}
	var ep *os.File
	if os.Getenv("PROFEXP") != "" {
		runtime.SetCPUProfileRate(2000)
		ep, _ = os.Create("/tmp/exp.prof")
		pprof.StartCPUProfile(ep)
	}
	{
		var te, mx time.Duration
		for i := 0; i < 24; i++ {
			t0 := time.Now()
			frame()
			d := time.Since(t0)
			te += d
			if os.Getenv("EXPT") != "" {
				fmt.Printf("%.1f ", float64(d.Microseconds())/1000)
			}
			if d > mx {
				mx = d
			}
			if i == 11 {
				shot("cfg_expanding")
			}
		}
		fmt.Println("expanding frames avg", te/24, "max", mx)
	}
	if ep != nil {
		pprof.StopCPUProfile()
		ep.Close()
	}
	if os.Getenv("PROF") != "" {
		pf, _ := os.Create("/tmp/cfgexp.prof")
		pprof.StartCPUProfile(pf)
		defer func() { pprof.StopCPUProfile(); pf.Close() }()
	}
	tt = 0
	for i := 0; i < 60; i++ {
		t0 := time.Now()
		frame()
		tt += time.Since(t0)
	}
	fmt.Println("expand frames avg", tt/60)
	shot("cfg_preview")
	a.cfg.full = true
	if os.Getenv("PROF2") != "" {
		pf, _ := os.Create("/tmp/cfgfs.prof")
		pprof.StartCPUProfile(pf)
		tm("fullscreen anim", 30, nil)
		pprof.StopCPUProfile()
		pf.Close()
	} else {
		tm("fullscreen anim", 30, nil)
	}
	tm("fullscreen settle", 30, nil)
	shot("cfg_full")
	a.cfg.full = false
	tm("un-full anim", 30, nil)
	u.set.Theme = os.Getenv("CFGTHEME")
	if u.set.Theme == "" {
		u.set.Theme = "amoled_dark"
	}
	u.applyTheme()
	for i := 0; i < 30; i++ {
		frame()
	}
	shot("cfg_full_amoled")
	a.closeConfig()
	tm("close frames", 14, nil)
	shot("cfg_closed")
	_ = timeF
}

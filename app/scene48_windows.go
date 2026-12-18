package main

import (
	"math"
	"path/filepath"
	"strings"
	"sync/atomic"
	"time"
)

func (s *sceneEditor) addBrowser48(u *UI, raw string, allow bool) {
	if s.target != "" || !s.addingWeb {
		return
	}
	if id, err := newFeed48(raw, u.eng, allow); err != nil {
		u.say(err.Error())
	} else if j := s.editWeb; j >= 0 && j < len(s.Layers) && s.Layers[j].Web != "" { // (a new address for this layer)
		stopWeb48(s.Layers[j].Web)
		s.Layers[j].Web, s.Layers[j].Start = id, now48()
		s.selected, s.editWeb = j, -1
		s.address = ""
		s.addingWeb = false
		s.commit(u)
	} else {
		now := now48()
		s.editWeb = -1
		s.Layers = append(s.Layers, layer48{Web: id, X: .04, Y: .94, W: .42, Start: now, From: now})
		s.selected = len(s.Layers) - 1
		s.address = ""
		s.addingWeb = false
		s.commit(u)
	}
}

func (s *sceneEditor) toolbar(a *appUI, c *mCanvas, r *rect, ed EdState) {
	u := a.u
	k := u.s
	if u.rec && !u.warming {
		target := ed.Path
		if a.capOn || ed.A == 0 {
			target = ""
		}
		s.load(u, target)
		if s.target == "" {
			s.clock = now48()
		} else if ed.R > 0 {
			s.clock = float64(ed.Pos) / ed.R
		}
		if s.dirty && !u.down {
			s.commit(u)
		}
	}
	if s.addingWeb {
		box := rect{r.x, r.y, max(30*k, r.w-136*k), 30 * k}
		u.placeholder = "https://… or http://localhost:…"
		u.textBox(c, "scene:url", box, s.address, false, true, "This site reopens with Clipper until you remove the layer. Only add a trusted widget.", func(v string) { s.address = strings.TrimSpace(v) })
		u.placeholder = ""
		if u.btn(c, "scene:connect", rect{box.x + box.w + 6*k, r.y, 62 * k, 30 * k}, map[bool]string{true: "Save", false: "Add"}[s.editWeb >= 0], stPrimary, true, "Record the transparent browser layer with new clips and recordings") {
			u.commitEdit()
			raw := s.address
			if localWidget48(raw) {
				u.dialog = &question{id: "widgetLocal", title: "Allow localhost access?", body: "overlay.girlglock.com needs access to input-overlay-ws to display your inputs. This lets the site contact services on this PC whenever this layer loads, including after restart. Remove the layer to revoke access.", no: "Cancel", yes: "Allow & remember", onAnswer: func(yes bool) {
					if yes {
						s.addBrowser48(u, raw, true)
					}
				}}
				u.changed = true
			} else {
				s.addBrowser48(u, raw, false)
			}
		}
		if u.btn(c, "scene:cancel", rect{box.x + box.w + 74*k, r.y, 62 * k, 30 * k}, "Cancel", stGlass, true, "Close browser input") {
			s.addingWeb = false
			s.editWeb = -1
			s.address = ""
			u.changed = true
		}
		r.y += 36 * k
		r.h = max(1, r.h-36*k)
		return
	}
	label := "Show screen"
	if a.capOn {
		label = "Hide screen"
	}
	gap := 6 * k
	w := min(116*k, (r.w-2*gap)/3)
	b := rect{r.x, r.y, w, 30 * k}
	if u.btn(c, "scene:screen", b, label, stGlass, true, "Your screen, live: as it's captured with the buffer on, the desktop with it off") {
		a.capOn = !a.capOn
		u.changed = true
		// (never an old picture when it comes back: it starts from the next one)
		u.eng.releaseFrames()
		u.eng.raw2.Store(nil)
		s.frame = nil
	}
	b.x += w + gap
	if u.btn(c, "scene:add", b, "Add overlay", stPrimary, true, "Add to the open clip, or use Show screen to set up future recordings") {
		opts := []string{"Picture, GIF or video", "Web browser"}
		u.openPopup(&popup{id: "scene:add", at: mPt{b.x, b.y + b.h}, opts: opts, sel: -1, speed: 1, pick: func(i int) {
			if i < 0 {
				return
			}
			if i == 1 {
				a.capOn = true
				s.load(u, "")
				s.addingWeb = true
				u.say("Live browser for new captures · Paste your widget URL")
				u.changed = true
				return
			}
			l := layer48{X: .06, Y: .08, W: .3, Path: pick48()}
			if l.Path == "" {
				return
			}
			if s.target == "" {
				a.capOn = true
				l.Start = now48()
				l.From = l.Start
			}
			s.Layers = append(s.Layers, l)
			s.selected = len(s.Layers) - 1
			s.commit(u)
		}})
	}
	b.x += w + gap
	// 1.48: Layers always shows (with the screen hidden too) and opens a list with a switch per overlay
	layersLbl := "Layers"
	if len(s.Layers) > 0 {
		layersLbl += " (" + itoa(len(s.Layers)) + ")"
	}
	if u.btn(c, "scene:list", b, layersLbl, map[bool]int{true: stOn, false: stGlass}[s.panel], true, "Turn overlays on or off, resize, reorder or remove them") {
		s.panel = !s.panel
		u.changed = true
	}
	// (room under the buttons for their glow, squish and ripple: the picture below never cuts them off)
	r.y += 44 * k
	r.h = max(1, r.h-44*k)
	// the list unrolls and fades in (and rolls back up when closed) instead of appearing at once
	if open := u.tween("scene:panel", b2f(s.panel), 240, curveCubic); open > .002 {
		full := 44 * k
		if len(s.Layers) > 0 {
			full = float64(len(s.Layers))*36*k + 8*k
		}
		// 1.48: the list unrolls (revealed top to bottom as it fades in, rolled back up when closed). Its room is taken
		// at once, so the picture below resizes once - not on every frame (the old lag) - and only the list's own area is
		// redrawn as it moves; the rows stay put, so their glass is drawn once. Once open nothing clips it: every
		// switch's glow shows whole.
		// (the list's room grows with it: the picture below shrinks smoothly, frame by frame, as the list unrolls)
		e := open * open * (3 - 2*open) // smoothstep on the eased value: soft at both ends
		h := (full + 6*k) * e
		pad := 16 * k // (room for the glow round the rows)
		area := rect{r.x - pad, r.y - pad, r.w + 2*pad, h + pad}
		u.mark("scene:panel", area, newH().f(math.Round(e*1000)).h)
		if u.rec {
			s.anim = e < .999
		}
		if e < .999 {
			vis := rect{area.x, area.y, area.w, pad + h}
			prev, oc, oldA := u.hclip, c.clip, c.Alpha
			if prev != nil {
				vis = clipRect(vis, *prev)
			}
			u.hclip = &vis
			if !c.NoDraw {
				c.setClip(math.Max(vis.x, float64(oc[0])), math.Max(vis.y, float64(oc[1])), math.Min(vis.x+vis.w, float64(oc[2])), math.Min(vis.y+vis.h, float64(oc[3])))
				c.Alpha = oldA * e
			}
			s.layerPanel(a, c, rect{r.x, r.y + 6*k, r.w, 0})
			u.hclip = prev
			if !c.NoDraw {
				c.clip, c.Alpha = oc, oldA
			}
		} else {
			s.layerPanel(a, c, rect{r.x, r.y + 6*k, r.w, 0})
		}
		r.y += h
		r.h = max(1, r.h-h)
	} else if u.rec {
		s.anim = false
	}
}

// layerPanel: one row per overlay - a switch (on: shown and recorded; off: kept for later), then size, front and remove
func (s *sceneEditor) layerPanel(a *appUI, c *mCanvas, r rect) float64 {
	u := a.u
	k := u.s
	if len(s.Layers) == 0 {
		return u.para(c, "scene:none", r.x+4*k, r.y, r.w-8*k, "No overlays yet. Add overlay puts pictures, videos and web widgets here.", 13, muted()) + 10*k
	}
	y := r.y
	for i := range s.Layers {
		l := s.Layers[i]
		name := filepath.Base(l.Path)
		if l.Web != "" {
			name = "Web browser " + itoa(i+1)
		}
		if i == s.selected {
			name = "• " + name
		}
		id := "scene:row" + itoa(i)
		bw := 34 * k
		tw := max(60*k, r.w-5*(bw+6*k))
		if u.toggle(c, id, rect{r.x, y, tw, 30 * k}, name, !l.Off, true, "On: shown on the screen and in new clips. Off: kept here for later.") {
			s.Layers[i].Off = !l.Off
			s.selected = i
			s.commit(u)
		}
		bx := r.x + tw + 6*k
		var retry *webFeed48 // a browser that failed: its third button reconnects it
		if s.target == "" && l.Web != "" {
			if v, ok := feeds48.Load(l.Web); ok {
				f := v.(*webFeed48)
				f.Lock()
				if f.failure != nil {
					retry = f
				}
				f.Unlock()
			}
		}
		edit := "Choose a different picture or video"
		if l.Web != "" {
			edit = "Change the web address"
		}
		acts := []struct{ lbl, tip string }{{"−", "Smaller"}, {"+", "Larger"}, {"⤒", "Bring to front"}, {"✎", edit}, {"×", "Remove"}}
		if retry != nil {
			acts[2] = struct{ lbl, tip string }{"↻", "Retry browser"}
		}
		for j, act := range acts {
			if u.btn(c, id+":"+itoa(j), rect{bx, y, bw, 30 * k}, act.lbl, stQuiet, true, act.tip) {
				s.selected = i
				if j == 2 && retry != nil {
					if nid, err := newFeed48(retry.raw, u.eng, retry.allow); err != nil {
						u.say(err.Error())
					} else {
						s.Layers[i].Web = nid
						s.Layers[i].Start = now48()
						s.commit(u)
					}
					return y - r.y + 36*k
				}
				switch j {
				case 0:
					s.Layers[i].W = max(.04, l.W/1.2)
				case 1:
					s.Layers[i].W = min(1, l.W*1.2)
				case 2:
					s.Layers = append(append(s.Layers[:i:i], s.Layers[i+1:]...), l)
					s.selected = len(s.Layers) - 1
				case 3: // edit in place: a new address, or a different file (position and size kept)
					if l.Web != "" {
						if s.target != "" {
							u.say("A recorded web layer can't change its address. Add a new one for new captures.")
							return y - r.y + 36*k
						}
						addr := ""
						if v, ok := feeds48.Load(l.Web); ok {
							addr = v.(*webFeed48).raw
						}
						s.editWeb, s.addingWeb, s.address = i, true, addr
						u.changed = true
						return y - r.y + 36*k
					}
					p := pick48()
					if p == "" {
						return y - r.y + 36*k
					}
					s.Layers[i].Path = p
					if s.target == "" {
						s.Layers[i].Start = now48()
					}
				case 4:
					if s.target == "" && l.Web != "" {
						stopWeb48(l.Web)
					}
					s.Layers = append(s.Layers[:i:i], s.Layers[i+1:]...)
					s.selected = len(s.Layers) - 1
				}
				s.commit(u)
				return y - r.y + 36*k // (the list changed: drawn afresh next frame)
			}
			bx += bw + 6*k
		}
		y += 36 * k
	}
	return y - r.y + 8*k
}

var stretch48 = gdi32.NewProc("StretchBlt")

func (s *sceneEditor) desktop(u *UI, r rect, f *Frame) *Frame {
	misc := u.eng.st.Misc()
	// 1.48: the engine's own picture whenever there is one - with the buffer off too (its view capture: the GDI read of
	// the screen below made dragged windows lag); the desktop is only read when the engine sends nothing for 1.5 s
	if f != nil {
		s.liveAt, s.frame, s.called = time.Now(), nil, time.Now()
		return f
	}
	// waiting for it (the view just opened, capture restarting): nothing for a moment rather than an old picture
	if time.Since(s.called) > time.Second {
		s.liveAt = time.Now() // (the view was hidden: a fresh wait)
	}
	s.called = time.Now()
	if misc.Clip != 0 || misc.Rec != 0 || time.Since(s.liveAt) < 3*time.Second {
		return nil
	}
	if !u.rec || u.warming || u.eng.hidden.Load() {
		return s.frame
	}
	// (not busy: each picture wakes the window itself, about 30 a second, instead of redrawing at the monitor's refresh)
	if f := desktopNext48.Swap(nil); f != nil {
		s.frame = f
	}
	// 1.48: the desktop is read on its own thread (a GDI read of the screen took the UI thread 5-15 ms a frame)
	if time.Since(s.last) < 32*time.Millisecond || !desktopBusy48.CompareAndSwap(false, true) {
		return s.frame
	}
	s.last = time.Now()
	wake := u.eng.wake
	go func(rw, rh float64, at time.Time) {
		got := false
		defer func() { // pause to 33 ms after the last picture, then free the grab and wake the window (which asks for the next)
			if d := 33*time.Millisecond - time.Since(at); d > 0 {
				time.Sleep(d)
			}
			desktopBusy48.Store(false)
			if got && wake != nil {
				wake()
			}
		}()
		sw, _, _ := pGetSystemMetrics.Call(0)
		sh, _, _ := pGetSystemMetrics.Call(1)
		if sw == 0 || sh == 0 {
			return
		}
		z := min(rw/float64(sw), rh/float64(sh))
		w, h := int(float64(sw)*z), int(float64(sh)*z)
		if w < 2 || h < 2 {
			return
		}
		dc, bmp, old, bits := newDIB(w, h)
		if dc == 0 {
			return
		}
		src, _, _ := pGetDC.Call(0)
		pSetStretchBltMode48.Call(dc, 3) // COLORONCOLOR: HALFTONE cost the CPU several times as much at 30 a second
		ok, _, _ := stretch48.Call(dc, 0, 0, uintptr(w), uintptr(h), src, 0, 0, sw, sh, 0x00CC0020)
		pReleaseDC.Call(0, src)
		gdi32.NewProc("GdiFlush").Call()
		if ok != 0 {
			px := append([]byte(nil), bits...)
			for i := 3; i < len(px); i += 4 {
				px[i] = 255 // (the screen's bits carry no alpha)
			}
			desktopNext48.Store(&Frame{W: w, H: h, Seq: uint32(at.UnixMilli()), Pix: px})
			got = true
		}
		pSelectObject.Call(dc, old)
		pDeleteObject.Call(bmp)
		pDeleteDC.Call(dc)
	}(r.w, r.h, s.last)
	return s.frame
}

var (
	desktopNext48        atomic.Pointer[Frame]
	desktopBusy48        atomic.Bool
	pSetStretchBltMode48 = gdi32.NewProc("SetStretchBltMode")
)

// paint: the overlays on a picture shown at dr (the view's rectangle for it: fitted or at its own size)
func (s *sceneEditor) paint(a *appUI, c *mCanvas, id string, dr rect, f *Frame) {
	if id != "v0" && id != "v1" && id != "screen48" {
		return
	}
	u := a.u
	if u.warming || !s.loaded {
		return
	}
	vw, vh := dr.w, dr.h
	ox, oy := dr.x, dr.y
	// 1.48: the live layers as they are right now (a move or resize included) go to the engine, which draws them into the
	// picture - painting them here as well would show them twice; their handles and outlines are still drawn here
	engineDraws := false
	if id == "screen48" && s.target == "" {
		if cur := ovSnap48.Load(); cur == nil || !sameLayers48(*cur, s.Layers) {
			snap := append([]layer48(nil), s.Layers...)
			ovSnap48.Store(&snap)
		}
		misc := u.eng.st.Misc()
		engineDraws = ovEngine48.Load() && (misc.Clip == 1 || misc.Rec == 1)
	}
	for i, l := range s.Layers {
		if l.Off || s.clock < l.From || l.End > 0 && s.clock >= l.End {
			continue
		}
		var pic *Frame
		key := id + ":overlay:" + itoa(i)
		if l.Web != "" {
			var status string
			pic, status = s.browserFrame(u, l.Web)
			if pic == nil {
				if status != "" {
					u.mark(key, dr, newH().s(status).h)
					if !c.NoDraw {
						u.textC(c, dr, status, 13, muted(), true)
					}
				}
				continue
			}
		} else {
			name := l.Path + dec48(l.Start)
			d := s.dec[name]
			if d == nil && u.rec {
				d = &decoder48{req: make(chan float64, 1)}
				s.dec[name] = d
				go d.run(l, u.eng.wake)
			}
			if d == nil {
				continue
			}
			d.Lock()
			pic = d.frame
			bad := d.bad
			if u.rec {
				if d.req == nil {
					delete(s.dec, name)
				} else {
					select {
					case d.req <- s.clock:
					default:
					}
				}
				if s.target == "" && d.m.Duration > 0 && !still48(d.m) {
					u.busy = true
				}
			}
			d.Unlock()
			if pic == nil {
				if bad {
					if u.rec {
						u.mark(key, dr, newH().s(l.Path).h)
					} else if !c.NoDraw {
						u.textC(c, dr, "Unavailable: "+filepath.Base(l.Path), 13, muted(), true)
					}
				}
				continue
			}
		}
		w, h := dims48(l, media48{W: pic.W, H: pic.H}, int(math.Round(vw)), int(math.Round(vh)))
		box := rect{ox + math.Round(l.X*(vw-float64(w))), oy + math.Round(l.Y*(vh-float64(h))), float64(w), float64(h)}
		grip := rect{box.x + box.w - 14*u.s, box.y + box.h - 14*u.s, 14 * u.s, 14 * u.s}
		if u.rec {
			u.mark(key, box, newH().f(box.x, box.y, box.w, box.h, float64(pic.Seq), float64(s.selected)).s(l.Path, l.Web).h)
			u.addHit(key, box, true, "Drag to move. Drag the lower right corner to resize.")
			if s.selected == i {
				u.addHit(key+":size", grip, true, "Resize overlay")
			}
			if u.ev != nil && (u.pressed(key) || u.pressed(key+":size")) {
				if u.ev.k == evDown {
					s.selected = i
					s.dx = u.mx - box.x
					s.dy = u.my - box.y
					u.changed = true
				}
				if u.ev.k == evMove {
					if u.pressed(key + ":size") {
						l.W = clampF((u.mx-box.x)/vw, .04, 1)
						l.X = clampF((box.x-ox)/max(1, vw*(1-l.W)), 0, 1)
						l.Y = clampF((box.y-oy)/max(1, vh-vw*l.W*float64(pic.H)/float64(pic.W)), 0, 1)
					} else {
						l.X = clampF((u.mx-s.dx-ox)/max(1, vw-box.w), 0, 1)
						l.Y = clampF((u.my-s.dy-oy)/max(1, vh-box.h), 0, 1)
					}
					s.Layers[i] = l
					s.dirty = true
					u.changed = true
				}
			}
		} else if !c.NoDraw {
			if !engineDraws {
				composite48(c, box, pic)
			}
			if i == s.selected {
				c.fill([][]mPt{roundRect(grip.x, grip.y, grip.w, grip.h, 4*u.s)}, solid(c8(62, 206, 245, 235)))
			}
		}
	}
}
func composite48(c *mCanvas, r rect, p *Frame) {
	x0, y0 := int(r.x), int(r.y)
	for y := max(y0, c.clip[1]); y < min(y0+int(r.h), c.clip[3]); y++ {
		row := (y - y0) * p.H / int(r.h) * p.W
		for x := max(x0, c.clip[0]); x < min(x0+int(r.w), c.clip[2]); x++ {
			src := 4 * (row + (x-x0)*p.W/int(r.w))
			dst := 4 * ((y-c.OY)*c.W + x - c.OX)
			alpha := int(p.Pix[src+3])
			for k := 0; k < 3; k++ {
				c.Pix[dst+k] = byte((int(p.Pix[src+k])*alpha + int(c.Pix[dst+k])*(255-alpha) + 127) / 255)
			}
		}
	}
}

package main

import (
	"math"
	"runtime/debug"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"
)

// Show screen: the engine's finished pictures (made on the GPU at the view's size, read back a frame late, so the capture never
// waits for the app) are shown by a thread of their own on a small flip-model surface (present488), in step with the monitor it's
// on. Windows composes a texture that's already on the graphics card; copied onto the window with GDI instead, the desktop's
// composition had to upload up to 8 MB for each: every monitor waited, and with them a pointer that Windows draws.
// Anything drawn over it (menus, dialogs, transitions, layers being placed) puts the window's own picture back.
type screen488 struct {
	p         *present488
	old       []*present488 // ending: their windows go once their threads are done
	area      rect
	visible   bool
	way       int            // how pictures get to the screen (present488)
	scores    [ways488]int32 // each way, measured
	wayFor    string         // for these refresh rates
	settled   bool
	measuring bool
	alone     bool // the desktop was measured without the preview too (for the log)
	restart   bool // another way: the surface is made again after this frame
	seenAt    time.Time
	leaving   bool   // the window's own picture takes over once it's drawn (display483.leave)
	shown     uint64 // the UI frame it was last laid out in (not laid out: hidden)
	mhz, w, h int    // what the engine was told
	cpu       bool
	nextHz    time.Time
	hiddenAt  time.Time
	retryAt   time.Time
	monAt     time.Time
	mon       int // the monitor's rate, as Windows names it (thousandths)
	seq       uint32
	seqAt     time.Time
	kick      time.Time
}

var pGetForeground488 = user32.NewProc("GetForegroundWindow")
var pMonitorFromWindow = user32.NewProc("MonitorFromWindow")

// monitorRate488: the refresh rate of the monitor Clipper's window is on, in thousandths
func (a *appUI) monitorRate488() int {
	g := &a.scr
	if theWin != nil && time.Since(g.monAt) > 500*time.Millisecond && (!a.u.resizing || g.mon == 0) { // (being dragged: once it's let go)
		g.monAt = time.Now()
		mon, _, _ := pMonitorFromWindow.Call(theWin.hwnd, 2)
		g.mon = int(math.Round(monitorHz488(mon) * 1000))
	}
	if g.mon == 0 {
		return 60000
	}
	if g.p != nil && g.p.mhz.Load() != 0 && math.Abs(float64(int(g.p.mhz.Load())-g.mon)) < float64(g.mon)*.03 {
		return int(g.p.mhz.Load())
	}
	return g.mon
}

func (g *screen488) leave() {
	if g.p != nil && g.p.on.Swap(false) || g.visible {
		g.hiddenAt = time.Now()
	}
	if g.visible {
		g.visible, g.leaving = false, true
	}
}
func (g *screen488) leaveNow() {
	if g.leaving {
		g.leaving = false
		if g.p != nil {
			under488(g.area)
			pShowWindow.Call(g.p.hwnd, 0)
		}
	}
}

// end: the surface goes, without waiting for its thread
func (g *screen488) end() {
	g.leave()
	g.leaveNow()
	if g.p != nil {
		g.p.quit.Store(true)
		g.old = append(g.old, g.p)
		g.p = nil
	}
}

// gpuScreen shows the screen view on its surface when nothing the window draws needs to be over it; true while it shows.
func (a *appUI) gpuScreen(id string, r rect) bool {
	u := a.u
	g := &a.scr
	if g.p != nil && g.p.failed.Load() { // (tried again later: a passing failure never leaves it off)
		g.scores[g.p.way] = 1
		g.end()
		g.settled, g.retryAt = false, time.Now().Add(30*time.Second)
		for w, s := range g.scores { // (or another way, now)
			if s == 0 {
				g.way, g.retryAt = w, time.Time{}
				break
			}
		}
	}
	// (clicks, typing and menus elsewhere leave it alone: only what's drawn over the view itself takes it away)
	over := func(b rect) bool { return b.w > 0 && b.inter(r) }
	ok := theWin != nil && theWin.ui == u && time.Now().After(g.retryAt) && !u.warming && !u.eng.hidden.Load() && a.capOn &&
		u.dialog == nil && (u.pop == nil || !over(u.pop.box) && !over(u.pop.r)) && u.picker == nil && u.pfx == nil && u.intro == nil && u.wipe == nil &&
		!u.modal.animating && !u.cfgComp && !u.ui.cfgOpen() && u.setup == 0 && !u.tools.libraryEditor && !u.ui.askLive
	if a.layers.anim { // (the Layers list moving: the window's own picture follows it, a surface would show bands as it's moved)
		ok = false
	}
	if ok && id == "screen48" && a.layers.panel { // (editing the layers: their handles are drawn over the picture)
		ok = false
	}
	if misc := u.eng.st.Misc(); ok && id == "screen48" && !(ovEngine48.Load() && misc.Clip+misc.Rec > 0) { // (while it captures, the engine draws them into the picture itself)
		for _, l := range a.layers.Layers {
			if !l.Off {
				ok = false // (layers are drawn and placed over the picture by the window)
				break
			}
		}
	}
	if !u.rec {
		return g.visible
	}
	a.layers.tellEngine()
	if a.capOn {
		u.shows488(4) // (its browser opens with the view, not with the first picture)
	}
	if now := time.Now(); now.After(g.nextHz) || ok == g.cpu {
		g.nextHz, g.cpu = now.Add(250*time.Millisecond), !ok
		// the picture at the size it's shown (the engine shrinks it on the GPU before it's copied out: a fraction of
		// the recording's frame crosses to the app, whatever the recording's resolution or frame rate)
		mhz, w, h := previewRate488(u.set.PreviewFPS, a.monitorRate488()), int(r.w), int(r.h)
		if !ok {
			mhz = min(mhz, 30000) // (the window's own picture stands in: each one costs far more)
		}
		if mhz != g.mhz || w != g.w || h != g.h {
			g.mhz, g.w, g.h = mhz, w, h
			u.eng.Send("pvhz", itoa(mhz), itoa(w), itoa(h))
		}
	}
	if !ok {
		g.leave()
		return false
	}
	if g.p == nil {
		a.chooseWay488()
		hw := bareWindow488(0x08000000, 0x40000000, theWin.hwnd, max(2, int(r.w)), max(2, int(r.h)))
		if hw == 0 {
			g.retryAt = time.Now().Add(30 * time.Second)
			return false
		}
		g.p, g.area = &present488{e: u.eng, hwnd: hw, way: g.way}, rect{}
		g.measuring = false
		go func(p *present488) { defer caught48("screen view"); p.run() }(g.p)
	}
	p := g.p
	if !p.on.Load() {
		p.gen.Add(1)
		p.on.Store(true)
	}
	g.shown = u.frameNo
	size := p.size.Load()
	if p.ready.Load() != p.gen.Load() || size == 0 { // (shown once it has a picture: the window's own stays until then)
		return g.visible
	}
	at := frameRect488(r, &Frame{W: int(size >> 32), H: int(uint32(size))}, true) // (exactly where the window's own picture would be)
	at = rect{math.Round(at.x), math.Round(at.y), math.Round(at.w), math.Round(at.h)}
	if g.leaving || !g.visible || at != g.area {
		pSetWindowPos.Call(p.hwnd, 0, uintptr(at.x), uintptr(at.y), uintptr(at.w), uintptr(at.h), 0x10|0x40) // SWP_NOACTIVATE, SWP_SHOWWINDOW
		p.box.Store(uint64(at.w)<<32 | uint64(at.h))
		if !g.visible {
			p.again.Store(true)
			g.seenAt = time.Now()
		}
		g.leaving, g.visible, g.area = false, true, at
	}
	u.eng.surface.Store(true)
	a.tryWays488()
	return g.visible
}

// chooseWay488: the way that measured best with these monitors, or the first to try
func (a *appUI) chooseWay488() {
	g := &a.scr
	mon, _, _ := pMonitorFromWindow.Call(theWin.hwnd, 2)
	rates := itoa(int(monitorHz488(primaryMonitor488())+.5)) + "/" + itoa(int(monitorHz488(mon)+.5))
	if rates == g.wayFor {
		return
	}
	g.wayFor, g.scores, g.way, g.settled = rates, [ways488]int32{}, 0, false
	if w, ok := a.u.set.PreviewWays[rates]; ok && w >= 0 && w < ways488 {
		g.way, g.settled = w, true
	}
}

// tryWays488: once the preview has been up for a moment, with Clipper in front and nothing going on, what it costs the
// desktop is measured; too much, and the next way is tried. The best is remembered for these monitors.
func (a *appUI) tryWays488() {
	u := a.u
	g := &a.scr
	p := g.p
	if g.settled && g.scores[p.way] != 0 { // (measured already since Clipper started)
		return
	}
	if s := p.score.Load(); s == 0 {
		front, _, _ := pGetForeground488.Call()
		if !g.measuring && front == theWin.hwnd && !u.resizing && !u.down && time.Since(g.seenAt) > 800*time.Millisecond && time.Since(u.lastInput) > 300*time.Millisecond {
			g.measuring = true
			go func() { defer caught48("screen view"); p.measure() }()
		}
		if !g.measuring || p.busy.Load() {
			u.wakeIn488(250 * time.Millisecond)
		}
		return
	}
	if g.scores[p.way] != 0 {
		return
	}
	g.scores[p.way] = p.score.Load()
	if g.settled && g.scores[p.way] >= 850 {
		return
	}
	g.settled = false
	best, next := p.way, -1
	for w, s := range g.scores {
		if s == 0 && next < 0 {
			next = w
		}
		if s > g.scores[best]+30 || s != 0 && w < best && s >= g.scores[best]-30 {
			best = w
		}
	}
	if g.scores[p.way] < 950 && next >= 0 {
		g.way = next
	} else {
		g.way, g.settled = best, true
		if u.set.PreviewWays == nil {
			u.set.PreviewWays = map[string]int{}
		}
		u.set.PreviewWays[g.wayFor] = best
		u.save()
	}
	if g.way != p.way {
		g.restart = true
		g.leave() // (the window's own picture meanwhile, from this frame on)
	}
}

// wakeIn488: the window looks again after a while, though nothing happens
func (u *UI) wakeIn488(d time.Duration) {
	if w := u.eng.wake; w != nil && u.waking488.CompareAndSwap(false, true) {
		time.AfterFunc(d, func() { u.waking488.Store(false); w() })
	}
}

// catchUp488: the surface just stepped aside: the window's own picture carries on from the newest one, at once
func (a *appUI) catchUp488(f *Frame) *Frame {
	e := a.u.eng
	e.surface.Store(false)
	if n := e.ringNewest488(); a.u.rec && n != 0 && (f == nil || int32(n-f.Seq) > 2) {
		if nf := e.ringFrame488(n); nf != nil {
			e.fmu.Lock()
			e.frames[2] = nf
			e.fmu.Unlock()
			return nf
		}
	}
	return f
}

func (a *appUI) screenSeq488() uint32 { return a.u.eng.ringNewest488() }

// screenWatch488: with capture running, the screen view gets a new picture many times a second; none for 1.5 s and
// the engine is asked again (it once stayed on an old picture after a page or mode change)
func (a *appUI) screenWatch488(seq uint32) {
	u := a.u
	g := &a.scr
	now := time.Now()
	if seq != g.seq || u.eng.st.Misc().Clip+u.eng.st.Misc().Rec == 0 {
		g.seq, g.seqAt = seq, now
		return
	}
	// 1.48: the view stood still for 1 s while capture runs (the engine's view sends pictures at its rate even of a still
	// screen). The engine has newer ones: this side lost track (as after a capture switch) - started afresh, exactly as a
	// page switch did. It has none: the engine's view copies are started afresh (pvreset), and the view asked for again.
	if now.Sub(g.seqAt) > time.Second && now.Sub(g.kick) > 2*time.Second {
		g.kick = now
		if a.screenSeq488() == seq || seq == 0 {
			u.eng.Send("pvreset")
			u.eng.Send("capview", "0")
			a.capSent = -1 // (told again at once: capview 1)
		} else {
			u.eng.releaseFrames()
			a.lastScreen = nil
		}
		g.mhz = -1
		u.changed = true
	}
}

// screenTick: after each frame, the surface goes when its view wasn't laid out (another page, Show screen off), and its
// GPU device and swap chain are let go once it has been unused for 3 s (spam-clicking through the tabs never pays to
// make them again)
func (a *appUI) screenTick() {
	g := &a.scr
	if g.p != nil && g.p.on.Load() && g.shown != a.u.frameNo {
		g.leave()
		g.leaveNow()
	}
	if g.restart {
		g.restart = false
		g.end()
	}
	if g.p != nil && !g.p.on.Load() && time.Since(g.hiddenAt) > 3*time.Second {
		g.end()
		g.mhz = -1 // (told again when it comes back)
		if front, _, _ := pGetForeground488.Call(); !g.alone && theWin != nil && front == theWin.hwnd {
			g.alone = true
			job48("desktop rate", func() { desktopRate488("without the preview", new(atomic.Bool)) })
		}
	}
	for i := len(g.old) - 1; i >= 0; i-- {
		if g.old[i].done.Load() {
			pDestroyWindow.Call(g.old[i].hwnd)
			g.old = append(g.old[:i], g.old[i+1:]...)
		}
	}
}

// unloadPage488: a page switch lets go of what only the page you leave was showing
func (a *appUI) unloadPage488(next int) {
	u := a.u
	a.scr.leave()
	u.eng.surface.Store(false)
	u.eng.releaseFrames()
	a.lastScreen = nil
	trimMemory488()
}

// releaseScreen488: minimized or in the tray - the GPU surface and every picture of the screen view go, and nothing of
// them is reused when the window comes back (a reused surface came back blank)
func (a *appUI) releaseScreen488() {
	a.lastScreen = nil // (back from the tray or minimized: never an old picture first)
	a.scr.end()
	a.scr = screen488{old: a.scr.old, mhz: -1, way: a.scr.way, scores: a.scr.scores, wayFor: a.scr.wayFor, settled: a.scr.settled}
	a.u.eng.surface.Store(false)
}

var pSetWorkingSet488 = syscall.NewLazyDLL("kernel32.dll").NewProc("SetProcessWorkingSetSize")

// trimWorkingSet488: memory not touched since goes back to Windows (it comes back on use, from RAM, without a disk read)
func init() {
	trimHidden488 = func() {
		go func() {
			debug.FreeOSMemory()
			trimWorkingSet488()
		}()
	}
}

func trimWorkingSet488() {
	cur, _ := syscall.GetCurrentProcess()
	pSetWorkingSet488.Call(uintptr(cur), ^uintptr(0), ^uintptr(0))
}

// fillSurfaces: a picture of the window as it's shown, with what the GPU shows on surfaces of its own (the screen view, a playing
// video): the window's own pixels under those are old or empty
func (a *appUI) fillSurfaces(px []uint32, W, H int) {
	c := newCanvas(W, H, unsafe.Slice((*byte)(unsafe.Pointer(&px[0])), 4*len(px)))
	if g := &a.scr; g.visible {
		if f := a.u.eng.ringFrame488(a.u.eng.ringNewest488()); f != nil && f.W > 1 && f.H > 1 {
			blitScaledFast(c, &glassPiece{w: f.W, h: f.H, px: f.Pix}, g.area.x, g.area.y, g.area.w, g.area.h, 1)
		}
	}
	v := &a.watch
	if v.display.visible && v.run != nil && v.view.w >= 2 && v.view.h >= 2 {
		v.run.mu.Lock()
		f := v.run.frame
		v.run.mu.Unlock()
		dw, dh := int(math.Round(v.view.w)), int(math.Round(v.view.h))
		if f.W > 0 && len(f.Pix) == f.W*f.H*3/2 {
			if rgb := partNV12(f.Pix, f.W, f.H, v.display.part, dw, dh); rgb != nil {
				blitBGRA(c, rgb, dw, dh, int(math.Round(v.view.x)), int(math.Round(v.view.y)), nil)
			}
		}
	}
}

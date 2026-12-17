package main

import (
	"runtime/debug"
	"syscall"
	"time"
	"unsafe"
)

// 1.48.8 Show screen on the GPU. The capture's NV12 picture goes straight to a flip-model surface (the Library player's,
// display483): no BGRA conversion, CPU scaling or repaint of the page per frame, so it runs at the recording's own frame
// rate - limited to the refresh rate of the monitor the window is on, followed as the window moves between monitors.
// Anything the CPU draws over it (menus, dialogs, transitions, overlay layers being placed) puts the CPU picture back.
type screen488 struct {
	disp     display483
	shown    uint64 // the UI frame it was last laid out in (not laid out: hidden)
	hz       int
	maxW     int
	maxH     int
	gpu      bool
	nextHz   time.Time
	hiddenAt time.Time
	retryAt  time.Time
	seq      uint32
	seqAt    time.Time
	kick     time.Time
	share    bool // the engine was told to draw into its shared texture
	noShare  bool // opening it failed here
}

var (
	pMonitorFromWindow  = user32.NewProc("MonitorFromWindow")
	pEnumDisplaySetting = user32.NewProc("EnumDisplaySettingsW")
	pSetWindowRgn       = user32.NewProc("SetWindowRgn")
	pCreateRoundRectRgn = gdi32.NewProc("CreateRoundRectRgn")
)

// monitorHz488: the refresh rate of the monitor showing hwnd (0 when Windows doesn't say)
func monitorHz488(hwnd uintptr) int {
	mon, _, _ := pMonitorFromWindow.Call(hwnd, 2)
	if mon == 0 {
		return 0
	}
	var mi [104]byte // MONITORINFOEXW
	*(*uint32)(unsafe.Pointer(&mi[0])) = uint32(len(mi))
	if ok, _, _ := pGetMonitorInfo.Call(mon, uintptr(unsafe.Pointer(&mi[0]))); ok == 0 {
		return 0
	}
	var dm [220]byte // DEVMODEW
	*(*uint16)(unsafe.Pointer(&dm[68])) = uint16(len(dm))
	if ok, _, _ := pEnumDisplaySetting.Call(uintptr(unsafe.Pointer(&mi[40])), ^uintptr(0), uintptr(unsafe.Pointer(&dm[0]))); ok == 0 {
		return 0
	}
	hz := int(*(*uint32)(unsafe.Pointer(&dm[184])))
	if hz <= 1 || hz > 1000 {
		return 0
	}
	return hz
}

// gpuScreen draws the screen view on the GPU surface when nothing the CPU draws needs to be over it; true while it shows.
func (a *appUI) gpuScreen(id string, r rect) bool {
	u := a.u
	g := &a.scr
	if g.disp.failed && !g.retryAt.IsZero() && time.Now().After(g.retryAt) {
		g.disp.failed, g.retryAt = false, time.Time{}
	}
	// (clicks, typing and menus elsewhere leave it alone: only what's drawn over the view itself takes it away)
	over := func(b rect) bool { return b.w > 0 && b.inter(r) }
	ok := theWin != nil && theWin.ui == u && !g.disp.failed && !u.warming && !u.eng.hidden.Load() && u.eng.st.Misc().Clip+u.eng.st.Misc().Rec > 0 &&
		u.dialog == nil && (u.pop == nil || !over(u.pop.box) && !over(u.pop.r)) && u.picker == nil && u.pfx == nil && u.intro == nil && u.wipe == nil &&
		!u.modal.animating && !u.cfgComp && !u.ui.cfgOpen() && u.setup == 0 && !u.tools.libraryEditor && !u.ui.askLive
	if a.layers.anim { // (the Layers list moving: the CPU picture follows it, the window would show bands as it's moved)
		ok = false
	}
	// 1.48.8: never a swap chain of its own - the engine hands over finished pixels at the view's size, copied onto the window
	// like any picture. A swap chain presenting on a 60 Hz monitor tied the desktop's composition to it: dragging a window
	// on a 360 Hz one lagged while the screen view was on.
	ok = false
	if ok && id == "screen48" && a.layers.panel { // (editing the layers: their handles are drawn over the picture by the CPU)
		ok = false
	}
	if ok && id == "screen48" && !ovEngine48.Load() { // (1.48.8: the engine draws them into the picture itself: GPU view as well)
		for _, l := range a.layers.Layers {
			if !l.Off {
				ok = false // (layers are drawn and placed over the picture by the CPU)
				break
			}
		}
	}
	if !u.rec {
		return g.disp.visible
	}
	u.eng.rawOn.Store(ok)
	if share := ok && !g.noShare; share != g.share { // the engine's own texture while the GPU draws it (nothing copied)
		g.share = share
		u.eng.Send("pvshare", itoa(int(b2f(share))))
	}
	if now := time.Now(); now.After(g.nextHz) || ok != g.gpu {
		g.nextHz, g.gpu = now.Add(500*time.Millisecond), ok
		// the picture at the size it's shown (the engine shrinks it on the GPU before it's copied out: a fraction of
		// the recording's frame crosses to the app, whatever the recording's resolution or frame rate)
		hz, maxW, maxH := 0, int(r.w), int(r.h)
		if theWin != nil {
			hz = monitorHz488(theWin.hwnd)
		}
		if hz == 0 || hz > 60 {
			hz = 60 // 1.48.8: the screen view never updates more than 60 times a second
		}
		if hz != g.hz || maxW != g.maxW || maxH != g.maxH {
			g.hz, g.maxW, g.maxH = hz, maxW, maxH
			u.eng.Send("pvhz", itoa(hz), itoa(maxW), itoa(maxH))
		}
	}
	f := u.eng.raw2.Load()
	if !ok || f == nil || f.W < 2 {
		g.disp.hide()
		return false
	}
	g.disp.stretch = a.layers.anim
	g.disp.lowPri = true
	if !g.disp.draw(theWin.hwnd, r, nil, *f) {
		if f.Shared != 0 { // (this GPU won't share it: copied pictures from now on)
			g.noShare, g.share = true, false
			u.eng.Send("pvshare", "0")
			return false
		}
		g.disp.close()
		g.disp.failed = true
		g.retryAt = time.Now().Add(5 * time.Second) // (tried again then: a passing failure never leaves it off)
		u.eng.rawOn.Store(false)
		return false
	}
	if g.disp.rgnW != g.disp.area.w || g.disp.rgnH != g.disp.area.h {
		g.disp.rgnW, g.disp.rgnH = g.disp.area.w, g.disp.area.h
		// rounded only where the picture reaches the card's own rounded corners; a letterboxed picture stays square
		// (rounding it left odd corners inside the card)
		pSetWindowRgn.Call(g.disp.hwnd, 0, 1) // (square: the picture sits inside its card's rounded edge)
	}
	g.shown = u.frameNo
	return true
}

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
	// 1.48.8: the view stood still for 1 s while capture runs (the engine's view sends pictures at its rate even of a still
	// screen). The engine has newer ones: this side lost track (as after a capture switch) - started afresh, exactly as a
	// page switch did. It has none: the engine's view copies are started afresh (pvreset), and the view asked for again.
	if now.Sub(g.seqAt) > time.Second && now.Sub(g.kick) > 2*time.Second {
		g.kick = now
		if es := u.eng.screenSeq488(); es != 0 && es&1 == 0 && es != seq {
			u.eng.releaseFrames()
			a.lastScreen = nil
		} else {
			u.eng.Send("pvreset")
			u.eng.Send("capview", "0")
			a.capSent = -1 // (told again at once: capview 1)
		}
		g.hz, g.maxW = -1, -1
		u.changed = true
	}
}

// screenTick: after each frame, the surface goes when its view wasn't laid out (another page, Show screen off), and its
// GPU device and swap chain are let go once it has been unused for 3 s (spam-clicking through the tabs never pays to
// make them again)
func (a *appUI) screenTick() {
	g := &a.scr
	if g.disp.visible && g.shown != a.u.frameNo {
		g.disp.hide()
		a.u.eng.rawOn.Store(false)
		if g.share {
			g.share = false
			a.u.eng.Send("pvshare", "0")
		}
		g.hiddenAt = time.Now()
	}
	if g.disp.hwnd != 0 && !g.disp.visible && !g.hiddenAt.IsZero() && time.Since(g.hiddenAt) > 3*time.Second {
		g.disp.close()
		g.hiddenAt = time.Time{}
		g.hz, g.maxW = -1, -1 // (told again when it comes back)
	}
}

// unloadPage488: a page switch lets go of what only the page you leave was showing
func (a *appUI) unloadPage488(next int) {
	u := a.u
	if a.scr.disp.visible {
		a.scr.disp.hide()
		a.scr.hiddenAt = time.Now()
	}
	u.eng.rawOn.Store(false)
	u.eng.releaseFrames()
	if next != pageClips {
		a.layers.frame = nil // (the desktop picture used while the buffer is off)
	}
	trimMemory488()
}

// releaseScreen488: minimized or in the tray - the GPU surface and every picture of the screen view go, and nothing of
// them is reused when the window comes back (a reused surface came back blank)
func (a *appUI) releaseScreen488() {
	a.lastScreen = nil // (back from the tray or minimized: never an old picture first)
	g := &a.scr
	g.disp.close()
	if g.share {
		a.u.eng.Send("pvshare", "0")
	}
	*g = screen488{hz: -1, maxW: -1}
	a.u.eng.rawOn.Store(false)
	a.u.eng.raw2.Store(nil)
	a.layers.frame = nil
	desktopNext48.Store(nil)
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

package main

// The tray: Clipper's icon by the clock, and a glass menu on a right-click - the same liquid glass, ripples,
// hover and entrance as the menus inside the window, drawn into a layered window over a picture of the desktop
// behind it (taken just before it opens, so the glass bends and frosts what's really there).

import (
	"math"
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"time"
	"unsafe"
)

var (
	shell32t          = syscall.NewLazyDLL("shell32.dll")
	pShellNotifyIcon  = shell32t.NewProc("Shell_NotifyIconW")
	user32t           = syscall.NewLazyDLL("user32.dll")
	pUpdateLayered    = user32t.NewProc("UpdateLayeredWindow")
	pRegisterWinMsg   = user32t.NewProc("RegisterWindowMessageW")
	pMonitorFromPoint = user32t.NewProc("MonitorFromPoint")
	pGetMonitorInfo   = user32t.NewProc("GetMonitorInfoW")
	pDestroyWindow    = user32t.NewProc("DestroyWindow")
	pIsWindowVisible  = user32t.NewProc("IsWindowVisible")
	pSetDispAffinity  = user32t.NewProc("SetWindowDisplayAffinity")
	pBringToTop       = user32t.NewProc("BringWindowToTop")
)

const wmTray = 0x8000 + 7

var wmTaskbarCreated uintptr

type notifyIconData struct {
	cbSize           uint32
	hWnd             uintptr
	uID              uint32
	uFlags           uint32
	uCallbackMessage uint32
	hIcon            uintptr
	szTip            [128]uint16
	dwState          uint32
	dwStateMask      uint32
	szInfo           [256]uint16
	uVersion         uint32
	szInfoTitle      [64]uint16
	dwInfoFlags      uint32
	guidItem         [16]byte
	hBalloonIcon     uintptr
}

var trayIcon uintptr

func trayAdd(hwnd, icon uintptr) {
	trayIcon = icon
	if wmTaskbarCreated == 0 {
		wmTaskbarCreated, _, _ = pRegisterWinMsg.Call(uintptr(unsafe.Pointer(u16("TaskbarCreated"))))
	}
	var d notifyIconData
	d.cbSize = uint32(unsafe.Sizeof(d))
	d.hWnd, d.uID, d.uFlags, d.uCallbackMessage, d.hIcon = hwnd, 1, 1|2|4, wmTray, icon // NIF_MESSAGE|ICON|TIP
	copy(d.szTip[:], utf16From("Clipper"))
	if ok, _, _ := pShellNotifyIcon.Call(0, uintptr(unsafe.Pointer(&d))); ok == 0 { // NIM_ADD
		// signing in, the taskbar can be too busy to answer: it may have the icon after all, else it's tried until it has
		if ok, _, _ = pShellNotifyIcon.Call(1, uintptr(unsafe.Pointer(&d))); ok == 0 && trayTries < 60 { // NIM_MODIFY
			trayTries++
			user32t.NewProc("SetTimer").Call(hwnd, trayTimer488, 2000, 0)
			return
		}
	}
	trayTries = 0
	user32t.NewProc("KillTimer").Call(hwnd, trayTimer488)
}

const trayTimer488 = 0x7488

var trayTries int

func trayRemove(hwnd uintptr) {
	var d notifyIconData
	d.cbSize = uint32(unsafe.Sizeof(d))
	d.hWnd, d.uID = hwnd, 1
	pShellNotifyIcon.Call(2, uintptr(unsafe.Pointer(&d))) // NIM_DELETE
}

// ---- the menu ----

type trayMenu struct {
	s              float64 // 1.48: the scale of the monitor it opens on (not the window's: that could be another monitor)
	hwnd           uintptr
	x, y, w, h     int // the window, on the screen (the menu body inside it, past the shadow's margin)
	m              int
	items          []trayItem
	shot           []byte // the desktop under it
	t, t0, ct0     float64
	cop            float64
	closing        bool
	fire, clickRow int
	ft0            float64
	hot            int
	glow           rowGlow
	base           []byte // the menu without its highlight and labels
	intro, click   clickFx
	started        bool
	last           time.Time
	dc, bmp, old   uintptr
	bits           []byte
	lastHash       uint64
	tracking       bool
}

var tray *trayMenu
var trayClassDone bool

func trayMenuProc(hwnd, msg, wp, lp uintptr) uintptr {
	tm := tray
	if tm == nil || tm.hwnd != hwnd {
		r, _, _ := pDefWindowProcW.Call(hwnd, msg, wp, lp)
		return r
	}
	x, y := float64(int16(lp&0xFFFF)), float64(int16(lp>>16&0xFFFF))
	switch msg {
	case 0x0200: // WM_MOUSEMOVE
		if !tm.tracking {
			tme := struct {
				size, flags uint32
				hwnd        uintptr
				hover       uint32
				_           uint32
			}{flags: 2, hwnd: hwnd} // TME_LEAVE
			tme.size = uint32(unsafe.Sizeof(tme))
			pTrackMouseEvent.Call(uintptr(unsafe.Pointer(&tme)))
			tm.tracking = true
		}
		tm.hot = tm.rowNear(x, y)
		return 0
	case 0x02A3: // WM_MOUSELEAVE
		tm.tracking = false
		tm.hot = -1
		return 0
	case 0x0201, 0x0204: // WM_LBUTTONDOWN, WM_RBUTTONDOWN: the press ripple (it answers on the press)
		if i := tm.rowAt(x, y); i >= 0 && tm.items[i].on && !tm.closing && tm.fire < 0 {
			tm.clickRow = i
			tm.click.trigger(x, y, tm.t)
		}
		return 0
	case 0x0202, 0x0205: // WM_LBUTTONUP, WM_RBUTTONUP: the pick (acted on once the ripple has had its moment)
		if i := tm.rowAt(x, y); i >= 0 && i == tm.clickRow && tm.items[i].on && !tm.closing && tm.fire < 0 {
			tm.fire, tm.ft0 = i, tm.t
		}
		return 0
	case 0x0006: // WM_ACTIVATE: clicking anywhere else closes it
		if wp&0xFFFF == 0 {
			tm.close()
		}
		return 0
	case 0x0100: // WM_KEYDOWN: Esc closes
		if wp == 0x1B {
			tm.close()
		}
		return 0
	case 0x0021: // WM_MOUSEACTIVATE
		return 1
	}
	r, _, _ := pDefWindowProcW.Call(hwnd, msg, wp, lp)
	return r
}

func (tm *trayMenu) close() {
	if tm.closing || tm.fire >= 0 {
		return
	}
	tm.cop = tm.opacity()
	tm.closing, tm.ct0 = true, tm.t
}

func (tm *trayMenu) k() float64 {
	k := math.Max(speedOf(theWin.ui.set.Glass.Motion), 1e-6)
	if speedOf(theWin.ui.set.Glass.Motion) <= .001 {
		k = 1e-6
	}
	return k
}

func (tm *trayMenu) opacity() float64 { return easeOutCubic((tm.t - tm.t0) / (.22 * tm.k())) }

func (tm *trayMenu) rowH() float64 { return 34 * tm.s }

// scaleAt488: the display scale of the monitor at a screen point
func scaleAt488(x, y int32) float64 {
	mon, _, _ := pMonitorFromPoint.Call(uintptr(uint32(x))|uintptr(uint32(y))<<32, 2)
	var dx, dy uint32
	if mon != 0 && pGetDpiForMonitor.Find() == nil {
		if r, _, _ := pGetDpiForMonitor.Call(mon, 0, uintptr(unsafe.Pointer(&dx)), uintptr(unsafe.Pointer(&dy))); r == 0 && dx >= 48 {
			return float64(dx) / 96
		}
	}
	return theWin.ui.s
}

var pGetDpiForMonitor = syscall.NewLazyDLL("shcore.dll").NewProc("GetDpiForMonitor")

func (tm *trayMenu) rowRect(i int) rect {
	s := tm.s
	y := float64(tm.m) + 6*s
	for j := 0; j < i; j++ {
		y += tm.rowH()
		if tm.items[j+1].sep {
			y += 9 * s
		}
	}
	return rect{float64(tm.m) + 6*s, y, float64(tm.w-2*tm.m) - 12*s, tm.rowH()}
}

func (tm *trayMenu) rowAt(x, y float64) int {
	for i := range tm.items {
		r := tm.rowRect(i)
		if x >= r.x && x < r.x+r.w && y >= r.y && y < r.y+r.h {
			return i
		}
	}
	return -1
}

// rowNear: the row the highlight goes to: between two of them (at a line) the nearer one, so it doesn't blink on the way
func (tm *trayMenu) rowNear(x, y float64) int {
	n := len(tm.items)
	if a, b := tm.rowRect(0), tm.rowRect(n-1); x < a.x || x >= a.x+a.w || y < a.y || y >= b.y+b.h {
		return -1
	}
	best, d := -1, 1e9
	for i := range tm.items {
		if v := math.Abs(tm.rowRect(i).cy() - y); v < d {
			best, d = i, v
		}
	}
	return best
}

// openTrayMenu: at the pointer (above it, the way the tray's menus open), the desktop under it caught first
func openTrayMenu(owner uintptr) {
	w := theWin
	u := w.ui
	if tray != nil {
		tray.destroy()
	}
	misc := u.eng.st.Misc()
	clipOK := false
	if c, ok := u.eng.st.Ctl(IDC_CLIP); ok {
		clipOK = c.E != 0
	}
	rec := "Start recording"
	if misc.Pending == 1 {
		rec = "Starting…  ·  Cancel request"
	}
	if misc.Rec == 1 {
		rec = "Stop recording"
	}
	buf := "Turn replay buffer on"
	if misc.Clip == 1 {
		buf = "Turn replay buffer off"
	}
	items := []trayItem{
		{label: "Open Clipper", on: true, act: func() { showMain(owner) }},
		{label: "Save replay", on: clipOK && misc.Clip == 1, act: func() { u.eng.Click(IDC_CLIP) }, sep: true},
		{label: rec, on: true, act: func() { u.eng.Click(IDC_RECORD) }},
		{label: buf, on: true, act: func() { u.eng.Click(IDC_CLIPONOFF) }},
		{label: "Exit", on: true, act: func() { quitApp(owner) }, sep: true},
	}
	var cur [2]int32
	pGetCursorPos.Call(uintptr(unsafe.Pointer(&cur)))
	s := scaleAt488(cur[0], cur[1])
	tm := &trayMenu{s: s, items: items, fire: -1, clickRow: -1, hot: -1, last: time.Now()}
	defer func(old float64) { u.s = old }(u.s)
	u.s = s // (text measured at the menu's own scale)
	tm.intro.dur, tm.click.dur = 1.1, .95
	tm.m = int(math.Ceil(18 * s))
	bw := 200 * s
	for _, it := range items {
		bw = math.Max(bw, u.tw(it.label, 13, false)+56*s)
	}
	bh := 12 * s
	for _, it := range items {
		bh += tm.rowH()
		if it.sep {
			bh += 9 * s
		}
	}
	tm.w, tm.h = int(math.Ceil(bw))+2*tm.m, int(math.Ceil(bh))+2*tm.m
	var pt [2]int32
	pGetCursorPos.Call(uintptr(unsafe.Pointer(&pt)))
	work := [4]int32{0, 0, 1920, 1080}
	if mon, _, _ := pMonitorFromPoint.Call(uintptr(*(*uint64)(unsafe.Pointer(&pt))), 2); mon != 0 {
		var mi [40]byte
		*(*uint32)(unsafe.Pointer(&mi[0])) = 40
		if r, _, _ := pGetMonitorInfo.Call(mon, uintptr(unsafe.Pointer(&mi[0]))); r != 0 {
			work = *(*[4]int32)(unsafe.Pointer(&mi[20]))
		}
	}
	bx, by := int(pt[0])-tm.m, int(pt[1])-tm.h+tm.m
	if by < int(work[1]) {
		by = int(pt[1]) - tm.m
	}
	bx = max(int(work[0])-tm.m, min(bx, int(work[2])-tm.w+tm.m))
	by = max(int(work[1])-tm.m, min(by, int(work[3])-tm.h+tm.m))
	tm.x, tm.y = bx, by
	// what's behind it, from the screen
	tm.dc, tm.bmp, tm.old, tm.bits = newDIB(tm.w, tm.h)
	if tm.bits == nil {
		return
	}
	sdc, _, _ := pGetDC.Call(0)
	pBitBlt.Call(tm.dc, 0, 0, uintptr(tm.w), uintptr(tm.h), sdc, uintptr(bx), uintptr(by), 0x00CC0020|0x40000000) // CAPTUREBLT
	pReleaseDC.Call(0, sdc)
	tm.shot = append([]byte(nil), tm.bits...)
	if !trayClassDone {
		inst, _, _ := pGetModuleHandleW.Call(0)
		arrow, _, _ := pLoadCursorW.Call(0, 32512)
		wc := wndClassEx{wndProc: syscall.NewCallback(trayMenuProc), instance: inst, cursor: arrow, className: u16("ClipperTrayMenu")}
		wc.cbSize = uint32(unsafe.Sizeof(wc))
		pRegisterClassExW.Call(uintptr(unsafe.Pointer(&wc)))
		trayClassDone = true
	}
	inst, _, _ := pGetModuleHandleW.Call(0)
	tm.hwnd, _, _ = pCreateWindowExW.Call(0x00080000|0x00000080|0x00000008, // WS_EX_LAYERED | TOOLWINDOW | TOPMOST
		uintptr(unsafe.Pointer(u16("ClipperTrayMenu"))), 0, 0x80000000, // WS_POPUP
		uintptr(bx), uintptr(by), uintptr(tm.w), uintptr(tm.h), 0, 0, inst, 0) // no owner: showing it never brings the window back
	if tm.hwnd == 0 {
		tm.destroy()
		return
	}
	// Keep the interactive tray menu capturable. The initial desktop snapshot
	// prevents the menu from repeatedly sampling its own pixels.
	tray = tm
	tm.t, tm.t0 = 0, 0
	tm.render()
	pShowWindow.Call(tm.hwnd, 5)
	pSetForegroundWindow.Call(tm.hwnd)
}

func (tm *trayMenu) destroy() {
	if tm.hwnd != 0 {
		pDestroyWindow.Call(tm.hwnd)
		tm.hwnd = 0
	}
	if tm.bmp != 0 {
		pSelectObject.Call(tm.dc, tm.old)
		pDeleteObject.Call(tm.bmp)
		pDeleteDC.Call(tm.dc)
		tm.bmp = 0
	}
	if tray == tm {
		tray = nil
	}
}

// trayTick: one frame of the menu (from the window's loop); false once it's gone
func trayTick() bool {
	tm := tray
	if tm == nil {
		return false
	}
	now := time.Now()
	dt := math.Min(.05, now.Sub(tm.last).Seconds())
	tm.last = now
	tm.t += dt
	k := tm.k()
	if !tm.closing { // (a pick holds it on its row)
		row := tm.hot
		if tm.fire >= 0 {
			row = tm.fire
		}
		tm.glow.step(tm.rowRect(max(row, 0)).y, row >= 0, dt, speedOf(theWin.ui.set.Glass.Motion))
	}
	if tm.closing {
		dur := math.Max(.07, .22*math.Max(tm.cop, .25)) * k
		if (tm.t-tm.ct0)/dur >= 1 {
			tm.destroy()
			return false
		}
	}
	if tm.fire >= 0 {
		if el := tm.t - tm.ft0; el > (.26+.15)*k {
			act := tm.items[tm.fire].act
			if act != nil { // while the menu still has the foreground (so the window may take it)
				act()
			}
			tm.destroy()
			return false
		}
	}
	tm.render()
	return true
}

// render: the glass menu, into the layered window
func (tm *trayMenu) render() {
	u := theWin.ui
	s := tm.s
	defer func(old float64) { u.s = old }(u.s)
	u.s = s // (drawn at its monitor's scale; the window's own is back right after)
	op := tm.opacity()
	dy := -8 * s * (1 - op)
	if tm.closing {
		v := easeOutCubic((tm.t - tm.ct0) / (math.Max(.07, .22*math.Max(tm.cop, .25)) * tm.k()))
		op, dy = tm.cop*(1-v), -8*s*tm.cop*v
	}
	if tm.fire >= 0 {
		wait, fade := .26*tm.k(), .15*tm.k()
		if el := tm.t - tm.ft0; el > wait {
			op = 1 - easeOutCubic((el-wait)/fade)
		}
		dy = 0
	}
	ut := u.t // the ripples run on the menu's own clock
	u.t = tm.t
	defer func() { u.t = ut }()
	h := newH().f(math.Round(op*255), math.Round(dy*4))
	h.f(tm.glow.y, math.Round(tm.glow.a*100), math.Round(tm.glow.v*shutter18))
	tm.intro.hash(u, h)
	tm.click.hash(u, h)
	live := tm.intro.live(u) || tm.click.live(u)
	if h.h == tm.lastHash && !live {
		return
	}
	tm.lastHash = h.h
	W, H := tm.w, tm.h
	bd := float64(tm.m)
	x, y, w, hh := bd, bd, float64(W)-2*bd, float64(H)-2*bd
	if !tm.started {
		tm.started = true
		var pt [2]int32
		pGetCursorPos.Call(uintptr(unsafe.Pointer(&pt)))
		tm.intro.trigger(clampF(float64(int(pt[0])-tm.x), x, x+w), clampF(float64(int(pt[1])-tm.y), y, y+hh), tm.t)
	}
	clear(tm.bits)
	drawTrayMenu(u, tm.shot, tm.bits, W, H, float64(tm.m), tm.items, tm.glow, &tm.base, &tm.intro, &tm.click, tm.clickRow, tm.rowRect)
	// on the screen, faded and lifted as it opens and closes
	sdc, _, _ := pGetDC.Call(0)
	pos := [2]int32{int32(tm.x), int32(tm.y + int(math.Round(dy)))}
	size := [2]int32{int32(W), int32(H)}
	src := [2]int32{0, 0}
	blend := uint32(0) | uint32(0)<<8 | uint32(clampF(op, 0, 1)*255)<<16 | uint32(1)<<24 // AC_SRC_OVER, AC_SRC_ALPHA
	pUpdateLayered.Call(tm.hwnd, sdc, uintptr(unsafe.Pointer(&pos)), uintptr(unsafe.Pointer(&size)), tm.dc,
		uintptr(unsafe.Pointer(&src)), 0, uintptr(unsafe.Pointer(&blend)), 2) // ULW_ALPHA
	pReleaseDC.Call(0, sdc)
}

// showMain: the window back from the tray, with entrance
func showMain(h uintptr) {
	if v, _, _ := pIsWindowVisible.Call(h); v == 0 { // from the tray: the entrance ripple, from where the pointer is
		// shown cloaked, its first frame drawn, then uncloaked: Windows never gets to show an empty (white) window
		one := int32(1)
		pDwmSetAttr.Call(h, 13, uintptr(unsafe.Pointer(&one)), 4) // DWMWA_CLOAK
		if theWin != nil && theWin.ui.set.Maximized {
			pShowWindow.Call(h, 3)
		} else {
			pShowWindow.Call(h, 5)
		}
		if ic, _, _ := pIsIconic.Call(h); ic != 0 {
			pShowWindow.Call(h, 9)
		}
		if w := theWin; w != nil {
			u := w.ui
			u.full = true
			var pt [2]int32
			pGetCursorPos.Call(uintptr(unsafe.Pointer(&pt)))
			pScreenToClient.Call(h, uintptr(unsafe.Pointer(&pt)))
			u.startIntro(float64(pt[0]), float64(pt[1])) // (outside the window: from its nearest edge)
			w.hidden = false
			u.eng.setHidden(false) // (1.48: else the pictures stayed parked: Show screen came back blank from the tray)
			u.eng.Send("away", "0")
			u.awakeTick()
			u.reshown = true
			w.last = time.Now()
			w.frame()
			pDwmFlush.Call()
		}
		zero := int32(0)
		pDwmSetAttr.Call(h, 13, uintptr(unsafe.Pointer(&zero)), 4)
	} else if ic, _, _ := pIsIconic.Call(h); ic != 0 { // minimized: just back, no entrance
		pShowWindow.Call(h, 9)
	}
	// to the front (Windows only lets the app that has the foreground hand it on: the tray's menu, or a click)
	pBringToTop.Call(h)
	pSetForegroundWindow.Call(h)
}

var quitAsked time.Time

// quitApp: Clipper closes for real (the engine saves anything in flight first)
func quitApp(h uintptr) {
	w := theWin
	if w != nil {
		w.ui.commitEdit()
		w.saveRect()
		if err := w.ui.saveForUpdate(); err != nil && time.Since(quitAsked) > 30*time.Second {
			quitAsked = time.Now()
			w.ui.say("Could not save settings. Check free space, or press Exit again to close without saving them.")
			showMain(h) // (from the tray nobody would see why nothing happened)
			return
		}
	}
	trayRemove(h)
	if w == nil {
		os.Exit(0)
	}
	u := w.ui
	u.eng.quit.Store(true)
	u.eng.Send("quit")
	pShowWindow.Call(h, 0)
	go exitAll48(u)
}

// exitAll48 (1.48): Exit leaves nothing behind. The engine finishes in-flight saves and ends itself (15 s at most; a
// recording being written gets up to 10 minutes) - after that it's ended from here. Overlay browsers and FFmpeg go too,
// and a browser that won't close isn't waited for.
func exitAll48(u *UI) {
	killHelpers48()
	limit := 400 // 20 s
	for i := 0; i < limit && u.eng.running(); i++ {
		if i == 399 && u.eng.st.Misc().Rec != 0 {
			limit = 12000 // (a recording still being written: 10 minutes)
		}
		time.Sleep(50 * time.Millisecond)
	}
	if pid := u.eng.plat.pid.Load(); pid > 0 && u.eng.running() {
		if h, err := syscall.OpenProcess(syscall.PROCESS_TERMINATE, false, uint32(pid)); err == nil {
			syscall.TerminateProcess(h, 0)
			syscall.CloseHandle(h)
		}
	}
	for i := 0; i < 40 && jobs48.Load() > 0; i++ { // (settings, a layout being written: a moment)
		time.Sleep(25 * time.Millisecond)
	}
	done := make(chan struct{})
	go func() { defer close(done); defer caught48("closing"); shutdownWeb48() }()
	select {
	case <-done:
	case <-time.After(1500 * time.Millisecond):
	}
	killHelpers48()
	keepNow()
	u.eng.st.saveLast()
	os.Exit(0)
}

// ---- starting with Windows: the Run key (HKCU), with --tray when it should start quietly

var (
	advapi32t      = syscall.NewLazyDLL("advapi32.dll")
	pRegOpenKeyEx  = advapi32t.NewProc("RegOpenKeyExW")
	pRegSetValueEx = advapi32t.NewProc("RegSetValueExW")
	pRegQueryValue = advapi32t.NewProc("RegQueryValueExW")
	pRegDeleteVal  = advapi32t.NewProc("RegDeleteValueW")
	pRegCloseKey   = advapi32t.NewProc("RegCloseKey")
	pShellExecute  = shell32t.NewProc("ShellExecuteW")
)

const runKey = `Software\Microsoft\Windows\CurrentVersion\Run`

func runKeyOpen(write bool) uintptr {
	var k uintptr
	acc := uintptr(0x20019) // KEY_READ
	if write {
		acc = 0x20006 // KEY_WRITE
	}
	if r, _, _ := pRegOpenKeyEx.Call(0x80000001, uintptr(unsafe.Pointer(u16(runKey))), 0, acc, uintptr(unsafe.Pointer(&k))); r != 0 {
		return 0
	}
	return k
}

func autoStartOn() bool {
	k := runKeyOpen(false)
	if k == 0 {
		return false
	}
	defer pRegCloseKey.Call(k)
	var n uint32
	r, _, _ := pRegQueryValue.Call(k, uintptr(unsafe.Pointer(u16("Clipper"))), 0, 0, 0, uintptr(unsafe.Pointer(&n)))
	return r == 0 && n > 0
}

func setAutoStart(on, shown bool) {
	k := runKeyOpen(true)
	if k == 0 {
		return
	}
	defer pRegCloseKey.Call(k)
	if !on {
		pRegDeleteVal.Call(k, uintptr(unsafe.Pointer(u16("Clipper"))))
		return
	}
	exe, err := os.Executable()
	if err != nil {
		return
	}
	cmd := `"` + exe + `"`
	if !shown {
		cmd += " --tray"
	}
	v := utf16From(cmd)
	v = append(v, 0)
	pRegSetValueEx.Call(k, uintptr(unsafe.Pointer(u16("Clipper"))), 0, 1 /* REG_SZ */, uintptr(unsafe.Pointer(&v[0])), uintptr(len(v)*2))
}

// openFolder: Explorer at p, in front even when an Explorer window is already open (it gets reused; without the foreground
// handed on it only blinked in the taskbar). Off the UI thread: Explorer can take a moment.
func openFolder(p string) {
	job48("open folder", func() {
		allowFgHook()
		if err := exec.Command(filepath.Join(os.Getenv("WINDIR"), "explorer.exe"), p).Run(); err == nil {
			return
		}
		r, _, _ := pShellExecute.Call(0, uintptr(unsafe.Pointer(u16("explore"))), uintptr(unsafe.Pointer(u16(p))), 0, 0, 1)
		if r <= 32 {
			pShellExecute.Call(0, uintptr(unsafe.Pointer(u16("open"))), uintptr(unsafe.Pointer(u16("explorer.exe"))), uintptr(unsafe.Pointer(u16(`"`+p+`"`))), 0, 1)
		}
	})
}

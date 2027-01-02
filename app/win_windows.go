//go:build windows

package main

// The window: an ordinary resizable Windows window that the app paints itself. One thread
// owns it: it pumps messages, runs a frame and shows only what changed, then waits for the display's next
// refresh (DwmFlush) while anything moves, or sleeps until input or the engine wakes it.

import (
	"log"
	"math"
	"os"
	"path/filepath"
	"runtime"
	"runtime/debug"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

var (
	user32   = syscall.NewLazyDLL("user32.dll")
	gdi32    = syscall.NewLazyDLL("gdi32.dll")
	kernel32 = syscall.NewLazyDLL("kernel32.dll")
	shell32  = syscall.NewLazyDLL("shell32.dll")
	dwmapi   = syscall.NewLazyDLL("dwmapi.dll")

	pRegisterClassExW    = user32.NewProc("RegisterClassExW")
	pCreateWindowExW     = user32.NewProc("CreateWindowExW")
	pDefWindowProcW      = user32.NewProc("DefWindowProcW")
	pPeekMessageW        = user32.NewProc("PeekMessageW")
	pGetMessageW         = user32.NewProc("GetMessageW")
	pTranslateMessage    = user32.NewProc("TranslateMessage")
	pDispatchMessageW    = user32.NewProc("DispatchMessageW")
	pPostMessageW        = user32.NewProc("PostMessageW")
	pPostQuitMessage     = user32.NewProc("PostQuitMessage")
	pShowWindow          = user32.NewProc("ShowWindow")
	pSetForegroundWindow = user32.NewProc("SetForegroundWindow")
	pGetClientRect       = user32.NewProc("GetClientRect")
	pGetDC               = user32.NewProc("GetDC")
	pGetDCEx             = user32.NewProc("GetDCEx")
	pReleaseDC           = user32.NewProc("ReleaseDC")
	pValidateRect        = user32.NewProc("ValidateRect")
	pLoadCursorW         = user32.NewProc("LoadCursorW")
	pSetCursor           = user32.NewProc("SetCursor")
	pLoadIconW           = user32.NewProc("LoadIconW")
	pSetCapture          = user32.NewProc("SetCapture")
	pAllowSetFG          = user32.NewProc("AllowSetForegroundWindow")
	pReleaseCapture      = user32.NewProc("ReleaseCapture")
	pGetKeyState         = user32.NewProc("GetKeyState")
	pScreenToClient      = user32.NewProc("ScreenToClient")
	pGetCursorPos        = user32.NewProc("GetCursorPos")
	pGetKeyState2        = user32.NewProc("GetKeyState")
	pGetForeground2      = user32.NewProc("GetForegroundWindow")
	pGetOpenFileNameW    = syscall.NewLazyDLL("comdlg32.dll").NewProc("GetOpenFileNameW")
	pGetDpiForWindow     = user32.NewProc("GetDpiForWindow")
	pSetWindowPos        = user32.NewProc("SetWindowPos")
	pGetSystemMetrics    = user32.NewProc("GetSystemMetrics")
	pIsIconic            = user32.NewProc("IsIconic")
	pIsZoomed            = user32.NewProc("IsZoomed")
	pTrackMouseEvent     = user32.NewProc("TrackMouseEvent")
	pMsgWaitForMultiple  = user32.NewProc("MsgWaitForMultipleObjectsEx")
	pFindWindowW         = user32.NewProc("FindWindowW")

	pSetThreadDpiCtx    = user32.NewProc("SetThreadDpiAwarenessContext")
	pGetWindowRect      = user32.NewProc("GetWindowRect")
	pOpenClipboard      = user32.NewProc("OpenClipboard")
	pCloseClipboard     = user32.NewProc("CloseClipboard")
	pGetClipboardData   = user32.NewProc("GetClipboardData")
	pAllowSetFg         = user32.NewProc("AllowSetForegroundWindow")
	pGetWindowPlacement = user32.NewProc("GetWindowPlacement")
	pBitBlt             = gdi32.NewProc("BitBlt")
	pGdiFlush           = gdi32.NewProc("GdiFlush")
	pCreateCompatibleDC = gdi32.NewProc("CreateCompatibleDC")
	pCreateDIBSection   = gdi32.NewProc("CreateDIBSection")
	pSelectObject       = gdi32.NewProc("SelectObject")
	pDeleteObject       = gdi32.NewProc("DeleteObject")
	pDeleteDC           = gdi32.NewProc("DeleteDC")
	pGetModuleHandleW   = kernel32.NewProc("GetModuleHandleW")
	pCreateMutexW       = kernel32.NewProc("CreateMutexW")
	pMoveMemory         = kernel32.NewProc("RtlMoveMemory")
	pGlobalSize         = kernel32.NewProc("GlobalSize")
	pGlobalLock         = kernel32.NewProc("GlobalLock")
	pGlobalUnlock       = kernel32.NewProc("GlobalUnlock")
	pDragAcceptFiles    = shell32.NewProc("DragAcceptFiles")
	pDragQueryFileW     = shell32.NewProc("DragQueryFileW")
	pDragFinish         = shell32.NewProc("DragFinish")
	pDwmFlush           = dwmapi.NewProc("DwmFlush")
	pDwmSetAttr         = dwmapi.NewProc("DwmSetWindowAttribute")
	pDwmExtendFrame     = dwmapi.NewProc("DwmExtendFrameIntoClientArea")
	pGetSysMetricsDpi   = user32.NewProc("GetSystemMetricsForDpi")
)

const wmWake = 0x8000 + 1

type wndClassEx struct {
	cbSize     uint32
	style      uint32
	wndProc    uintptr
	clsExtra   int32
	wndExtra   int32
	instance   uintptr
	icon       uintptr
	cursor     uintptr
	background uintptr
	menuName   *uint16
	className  *uint16
	iconSm     uintptr
}

type msgT struct {
	hwnd    uintptr
	message uint32
	wParam  uintptr
	lParam  uintptr
	time    uint32
	pt      [2]int32
	private uint32
}

func u16(s string) *uint16 { p, _ := syscall.UTF16PtrFromString(s); return p }

type win struct {
	drew               bool       // (its first picture is out)
	placed, shown      bool       // it has its place and size; it's on the screen
	pace               refresh488 // its monitor's refreshes (nextRefresh)
	hidden             bool       // minimized or in the tray
	inFrame            bool       // a frame is being drawn: anything that would start another (a resize) waits for it
	hwnd               uintptr
	ui                 *UI
	dc, bmp, old       uintptr
	bits               []byte
	bw, bh             int
	cv                 *mCanvas
	last               time.Time
	even               evenClock18
	paced              float64 // the refresh the last wait was for, in seconds (0: it wasn't for one)
	tracking           bool
	rim, rimFrom       uint32 // the window's outline, and the last theme's (outline)
	arrow, hand, cross uintptr
	sizes              [5]uintptr // the resize cursors (UI.cursorKind)
}

var theWin *win

func newDIB(width, height int) (dc, bmp, old uintptr, bits []byte) {
	if width <= 0 || height <= 0 || width > 1<<30-1 || height > 1<<30-1 || width > int(^uint(0)>>1)/4/height {
		return 0, 0, 0, nil
	}
	var bi [44]byte
	*(*uint32)(unsafe.Pointer(&bi[0])) = 40
	*(*int32)(unsafe.Pointer(&bi[4])) = int32(width)
	*(*int32)(unsafe.Pointer(&bi[8])) = -int32(height)
	*(*uint16)(unsafe.Pointer(&bi[12])) = 1
	*(*uint16)(unsafe.Pointer(&bi[14])) = 32
	dc, _, _ = pCreateCompatibleDC.Call(0)
	if dc == 0 {
		return 0, 0, 0, nil
	}
	var p *byte
	bmp, _, _ = pCreateDIBSection.Call(dc, uintptr(unsafe.Pointer(&bi[0])), 0, uintptr(unsafe.Pointer(&p)), 0, 0)
	if bmp == 0 || p == nil {
		if bmp != 0 {
			pDeleteObject.Call(bmp)
		}
		pDeleteDC.Call(dc)
		return 0, 0, 0, nil
	}
	old, _, _ = pSelectObject.Call(dc, bmp)
	if old == 0 || old == ^uintptr(0) {
		pDeleteObject.Call(bmp)
		pDeleteDC.Call(dc)
		return 0, 0, 0, nil
	}
	return dc, bmp, old, unsafe.Slice(p, width*height*4)
}

// readFonts: read while the settings are, so that the window doesn't wait for them
func readFonts() chan [2]*ttFont {
	got := make(chan [2]*ttFont, 1)
	go func() {
		var f [2]*ttFont
		defer func() { got <- f }()
		defer caught48("fonts")
		f = theFonts()
	}()
	return got
}

func theFonts() (f [2]*ttFont) {
	dir := filepath.Join(os.Getenv("WINDIR"), "Fonts")
	if os.Getenv("WINDIR") == "" {
		dir = `C:\Windows\Fonts`
	}
	j := func(n ...string) []string {
		for i := range n {
			n[i] = filepath.Join(dir, n[i])
		}
		return n
	}
	f[0] = loadFont(j("segoeui.ttf", "arial.ttf")...)
	f[1] = loadFont(j("seguisb.ttf", "segoeuib.ttf", "arialbd.ttf", "segoeui.ttf")...)
	if f[1] == nil {
		f[1] = f[0]
	}
	symbols := sync.OnceValue(func() *ttFont { return loadFont(j("seguisym.ttf")...) }) // (2.5 MB: read when a symbol asks for it)
	for _, f := range f {
		if f != nil {
			f.Fallback = symbols
		}
	}
	return
}

func (w *win) applyDWM() {
	dark := uint32(0)
	if T.dwmDark {
		dark = 1
	}
	pDwmSetAttr.Call(w.hwnd, 20, uintptr(unsafe.Pointer(&dark)), 4)
	cap, txt := T.dwmCaption, T.dwmText
	pDwmSetAttr.Call(w.hwnd, 35, uintptr(unsafe.Pointer(&cap)), 4)
	pDwmSetAttr.Call(w.hwnd, 36, uintptr(unsafe.Pointer(&txt)), 4)
	w.rimFrom = w.rim
	w.outline()
}

// outline: the line Windows draws round the window, in the theme's colour: with the new theme as it spreads (composeWipe)
func (w *win) outline() {
	rim := uint32(T.dwmBorder)
	if x := w.ui.wipe; x != nil && w.rimFrom|rim < 1<<24 { // (0x00BBGGRR; anything above is one of Windows' own choices)
		rim = mix32(w.rimFrom, rim, ga256(x.k))
	}
	if rim != w.rim {
		w.rim = rim
		pDwmSetAttr.Call(w.hwnd, 34, uintptr(unsafe.Pointer(&rim)), 4)
	}
}

func runWindow(u *UI, e *Engine, fonts chan [2]*ttFont) {
	runtime.LockOSThread()
	// the window's thread first: menus, the tray's menu and the glass keep their frame rate while a blur works the CPU
	// (the engine is another process at normal priority; this one is just above it)
	{
		k32 := syscall.NewLazyDLL("kernel32.dll")
		cur, _, _ := k32.NewProc("GetCurrentProcess").Call()
		k32.NewProc("SetPriorityClass").Call(cur, 0x8000) // ABOVE_NORMAL_PRIORITY_CLASS
		th, _, _ := k32.NewProc("GetCurrentThread").Call()
		k32.NewProc("SetThreadPriority").Call(th, 2) // THREAD_PRIORITY_HIGHEST
	}
	pSetThreadDpiCtx.Call(^uintptr(3)) // per-monitor v2
	inst, _, _ := pGetModuleHandleW.Call(0)
	cb := syscall.NewCallback(wndProc)
	arrow, _, _ := pLoadCursorW.Call(0, 32512)
	hand, _, _ := pLoadCursorW.Call(0, 32649)
	cross, _, _ := pLoadCursorW.Call(0, 32515)
	icon, _, _ := pLoadIconW.Call(inst, 1)
	wc := wndClassEx{style: 0x0008 /* CS_DBLCLKS */, wndProc: cb, instance: inst, cursor: 0, icon: icon, iconSm: icon, className: u16("ClipperWindow")}
	wc.cbSize = uint32(unsafe.Sizeof(wc))
	pRegisterClassExW.Call(uintptr(unsafe.Pointer(&wc)))
	const style = 0x02CF0000 // WS_OVERLAPPEDWINDOW: resizable, maximize box
	h, _, err := pCreateWindowExW.Call(0x10 /* WS_EX_ACCEPTFILES */, uintptr(unsafe.Pointer(u16("ClipperWindow"))), uintptr(unsafe.Pointer(u16("Clipper"))),
		style, 0x80000000, 0x80000000, 1400, 900, 0, 0, inst, 0)
	if h == 0 {
		log.Println("window:", err)
		return
	}
	w := &win{rim: 1<<32 - 1, hwnd: h, ui: u, last: time.Now(), arrow: arrow, hand: hand, cross: cross}
	for i, id := range []uintptr{0, 32644, 32645, 32642, 32643} { // IDC_SIZEWE, SIZENS, SIZENWSE, SIZENESW
		if id != 0 {
			w.sizes[i], _, _ = pLoadCursorW.Call(0, id)
		}
	}
	theWin = w
	startMark("window made")
	e.links.hwnd.Store(h)
	var alerts saveAlerts
	picks := u.set.Sounds
	job48("sounds", func() {
		for i, v := range picks {
			cachedCue(i+1, v)
		}
	})
	u.previewEffect = func(kind int, demo bool) { alerts.trigger(u, kind, demo) }
	defer alerts.close()
	job48("update check", func() { startupUpdateCheck(w.ui) }) // every start: a newer release asks to update
	f := <-fonts
	u.fontR, u.fontB = f[0], f[1]
	startMark("fonts")
	u.onTheme = w.applyDWM
	w.applyDWM()
	// the app draws its own title bar (the header): the system's caption goes, the frame's shadow and the
	// resizing edges stay, and Windows' own animations (snap, minimize) still work
	{
		m := [4]int32{0, 0, 1, 0}
		pDwmExtendFrame.Call(h, uintptr(unsafe.Pointer(&m)))
		pSetWindowPos.Call(h, 0, 0, 0, 0, 0, 0x0001|0x0002|0x0004|0x0010|0x0020) // SWP_FRAMECHANGED
	}
	// posted, not called: the buttons are pressed in the middle of drawing a frame, and ShowWindow would resize
	// the window (and its buffers) right then, inside that frame
	u.winMin = func() { pPostMessageW.Call(h, 0x0112, 0xF020, 0) } // WM_SYSCOMMAND SC_MINIMIZE
	u.winMax = func() {
		if z, _, _ := pIsZoomed.Call(h); z != 0 {
			pPostMessageW.Call(h, 0x0112, 0xF120, 0) // SC_RESTORE
		} else {
			pPostMessageW.Call(h, 0x0112, 0xF030, 0) // SC_MAXIMIZE
		}
	}
	u.winClose = func() { pPostMessageW.Call(h, 0x0010, 0, 0) }
	u.isMax = func() bool { z, _, _ := pIsZoomed.Call(h); return z != 0 }
	e.wake = func() { pPostMessageW.Call(h, wmWake, 0, 0) }
	// size: the last one, else a comfortable one for this screen
	dpi, _, _ := pGetDpiForWindow.Call(h)
	if dpi == 0 {
		dpi = 96
	}
	sc := float64(dpi) / 96
	sw, _, _ := pGetSystemMetrics.Call(0)
	sh, _, _ := pGetSystemMetrics.Call(1)
	ww, hh := u.set.WinW, u.set.WinH
	x, y := u.set.WinX, u.set.WinY
	if ww < 400 || hh < 300 || x+ww < 50 || y < -10 || x > int(sw)-50 || y > int(sh)-50 {
		ww, hh = min(int(1480*sc), int(sw)-40), min(int(940*sc), int(sh)-80)
		x, y = (int(sw)-ww)/2, (int(sh)-hh)/2
	}
	quiet := false
	for _, a := range os.Args[1:] {
		quiet = quiet || a == "--tray"
	}
	u.autoStart, u.setAutoStart, u.openFolder = autoStartOn, setAutoStart, openFolder
	w.placed = !quiet && !u.set.Maximized // (its first picture is made once, at the size it's shown at)
	pSetWindowPos.Call(h, 0, uintptr(x), uintptr(y), uintptr(ww), uintptr(hh), 0x0004|0x0010)
	w.placed = true
	// Tray startup takes the same hidden transition as minimizing, including
	// discarding surfaces created by the initial WM_SIZE.
	if !quiet {
		if u.set.Maximized {
			pShowWindow.Call(h, 3)
		} else {
			pShowWindow.Call(h, 1)
		}
		pSetForegroundWindow.Call(h)
	}
	startMark("window shown")
	if !quiet {
		w.shown = true
		w.frame()
	}
	// what the first picture doesn't need: Explorer, the registry and the overlays' links can each take their time after a restart
	pDragAcceptFiles.Call(h, 1)
	allowMsg := user32.NewProc("ChangeWindowMessageFilterEx")
	for _, m := range []uintptr{0x0233, 0x0049, 0x004A, wmTray} { // (files dropped or handed over, or a second start, while Clipper runs as administrator)
		allowMsg.Call(h, m, 1, 0)
	}
	trayAdd(h, icon)
	if err := restoreLive487(u); err != nil {
		u.say("Could not restore all overlays. Check Layers and browser availability.")
	}
	if autoStartOn() { // keep the Run entry pointing at this exe (it may have been moved or renamed)
		setAutoStart(true, u.set.StartShown)
	}
	u.ctrlHeld = func() bool {
		k, _, _ := pGetKeyState2.Call(0x11)
		f, _, _ := pGetForeground2.Call()
		return k&0x8000 != 0 && f == h
	}
	if !quiet { // entrance: a ripple opens the window from the pointer
		var pt [2]int32
		pGetCursorPos.Call(uintptr(unsafe.Pointer(&pt)))
		pScreenToClient.Call(h, uintptr(unsafe.Pointer(&pt)))
		u.startIntro(float64(pt[0]), float64(pt[1]))
	}
	var msg msgT
	var mainAt, hiddenTrimAt time.Time
	pollNow := func() { u.tools.nextPoll = time.Time{} }
	fgHook488(pollNow)
	restRuntime48 = func(on bool) {
		if on {
			fgHook488(nil)
			debug.SetGCPercent(-1)
			debug.FreeOSMemory()
			trimWorkingSet488()
		} else {
			debug.SetGCPercent(gcPercent48)
			fgHook488(pollNow)
			pollNow()
		}
	}
	for {
		for {
			r, _, _ := pPeekMessageW.Call(uintptr(unsafe.Pointer(&msg)), 0, 0, 0, 1)
			if r == 0 {
				break
			}
			if msg.message == 0x0012 { // WM_QUIT
				return
			}
			pTranslateMessage.Call(uintptr(unsafe.Pointer(&msg)))
			pDispatchMessageW.Call(uintptr(unsafe.Pointer(&msg)))
		}
		u.studioTick()
		menu := trayTick()
		// Consume a burst together, including saves received while the tray was asleep.
		for n := len(e.signals); n > 0; n-- {
			alerts.trigger(u, <-e.signals, false)
		}
		quietWait := uintptr(500)
		popup := false // a save popup is moving: the loop keeps the display's pace for it, and the window's own frames go on as ever
		if alerts.tick(u) {
			if alerts.still {
				quietWait = uintptr(clampF(1820-float64(time.Since(alerts.since).Milliseconds()), 1, 500))
			} else {
				popup = true
			}
		}
		ic, _, _ := pIsIconic.Call(h)
		vis, _, _ := pIsWindowVisible.Call(h)
		if hidden := ic != 0 || vis == 0; hidden != w.hidden {
			w.hidden = hidden
			if hidden {
				job48("last state", e.st.saveLast)
			}
			e.setHidden(hidden)
			u.eng.Send("away", itoa(int(b2f(hidden)))) // (its ticks slow down while nobody looks)
			if hidden && u.ui.watch.path != "" {
				u.ui.watch.display.close()
				u.ui.pauseWatch()
			}
			hiddenTrimAt = time.Now()
			if hidden { // minimized or in the tray: only the engine's own work goes on (recording, the buffer, exports)
				u.eng.Send("live", "-1")   // no live frames
				u.eng.Send("capview", "0") // no screen view (Home): back on when the window is
				u.eng.Send("page", "0")    // no library thumbnails
				u.closePopup()
				w.releaseBitmap()
				u.eng.st.dropThumbs()
				u.releaseDrawing()
				u.ui.clipPlay.last, u.ui.clipPlay.lastPath = Frame{}, ""
				u.ui.releaseScreen488() // (made afresh when the window is back: Show screen works again at once)
				u.eng.Send("trim")      // the engine lets go of its caches and spare memory too
				go func() {
					debug.FreeOSMemory()
					trimWorkingSet488()
				}()
			} else {
				u.awakeTick()
				u.reshown, u.full = true, true
			}
		}
		if ic != 0 || vis == 0 { // minimized or in the tray: nothing to draw but the tray's menu
			sweep483(u.ui.wake482())
			// 1.48: memory stays at the minimum while hidden - what the few timers still running touch (the tray, the
			// foreground check) goes back to Windows every 30 s, and the engine's too while nothing is being captured
			// (never while the buffer runs: its pages are in use 60+ times a second)
			if u.restTick(!menu && !alerts.showing(), time.Now()) { // nothing to do at all: asleep until Windows wakes it
				pMsgWaitForMultiple.Call(0, 0, 0xFFFFFFFF, 0x04FF, 0x0004)
				continue
			}
			if !menu && !popup && !e.resting() && time.Since(hiddenTrimAt) > 30*time.Second {
				hiddenTrimAt = time.Now()
				trimWorkingSet488()
				if !webNeeded48.Load() {
					u.eng.Send("trim")
				}
			}
			if menu || popup {
				if r, _, _ := pDwmFlush.Call(); r != 0 {
					pMsgWaitForMultiple.Call(0, 0, 1, 0x04FF, 0x0004)
				}
			} else {
				if quietWait == 500 { // (nobody's looking: whatever happens wakes it anyway)
					quietWait = 1000
				}
				pMsgWaitForMultiple.Call(0, 0, quietWait, 0x04FF, 0x0004)
			}
			continue
		}
		// 1.48: while the tray's menu is open it comes first - the window behind it (a live screen view, a playing
		// clip) is redrawn at most 30 times a second, so the menu's own frames are never late
		if !menu || time.Since(mainAt) >= 33*time.Millisecond {
			mainAt = time.Now()
			w.frame()
			u.ui.screenTick()
			u.idleTrim488()
		}
		if u.ui.watch.display.visible {
			if ok, _ := e.st.Up(); !ok || u.page != pageLibrary && !(u.ui.watch.clips && u.page == pageClips) {
				u.ui.watch.display.hide()
			}
		}
		if menu || popup {
			u.busy = true
		}
		// while anything moves, the next frame waits for the display's refresh; when still, sleep until something happens
		if u.ui.watch.display.visible && !u.ui.watch.paused && !menu {
			// New video frames wake this loop. Avoid an additional DwmFlush after Present.
			pMsgWaitForMultiple.Call(0, 0, 4, 0x04FF, 0x0004)
		} else if menu { // (at the pace of the monitor it's on, whatever the window's own is)
			if r, _, _ := pDwmFlush.Call(); r != 0 {
				pMsgWaitForMultiple.Call(0, 0, 1, 0x04FF, 0x0004)
			}
		} else if u.busy || time.Since(u.lastInput) < 120*time.Millisecond { // (input wakes the loop at once anyway)
			w.nextRefresh()
		} else if u.ambient { // only the recording light breathes: ~60 frames a second, still on the refresh
			// (beside the screen view 15: each of its own is one more composition of the monitor, and it's a dot)
			rest := uintptr(12)
			if u.ui.scr.visible {
				rest = 66
			} else if u.calm {
				rest = 30
			}
			pMsgWaitForMultiple.Call(0, 0, rest, 0x04FF, 0x0004)
			w.nextRefresh()
		} else {
			pMsgWaitForMultiple.Call(0, 0, min(quietWait, 250), 0x04FF, 0x0004) // QS_ALLINPUT, MWMO_INPUTAVAILABLE
		}
	}
}

// nextRefresh: until the window's own monitor refreshes. Windows' composition runs at the fastest monitor's rate: a window on a
// slower one that drew at that pace gave it several frames for each it can show, and everything on both waited for it.
func (w *win) nextRefresh() {
	mon, _, _ := pMonitorFromWindow.Call(w.hwnd, 2)
	if own, main := monitorHz488(mon), monitorHz488(primaryMonitor488()); own < main*.9 {
		w.pace.wait(w.hwnd)
		w.paced = 1 / own
	} else if r, _, _ := pDwmFlush.Call(); r != 0 {
		pMsgWaitForMultiple.Call(0, 0, 1, 0x04FF, 0x0004)
	} else {
		w.paced = 1 / math.Max(own, main)
	}
}

func (w *win) releaseBitmap() {
	if w.bmp != 0 {
		pSelectObject.Call(w.dc, w.old)
		pDeleteObject.Call(w.bmp)
		pDeleteDC.Call(w.dc)
	}
	w.dc, w.bmp, w.old = 0, 0, 0
	w.cv, w.bits = nil, nil
}

func (w *win) frame() {
	if !w.placed {
		return
	}
	if w.inFrame {
		w.ui.full = true
		pPostMessageW.Call(w.hwnd, wmWake, 0, 0)
		return
	}
	w.inFrame = true
	defer func() {
		w.inFrame = false // a failed frame is skipped, never the end of the window
		if r := recover(); r != nil {
			log.Printf("frame: %v\n%s", r, debug.Stack())
			w.ui.full = true
		}
	}()
	var r [4]int32
	pGetClientRect.Call(w.hwnd, uintptr(unsafe.Pointer(&r)))
	cw, ch := int(r[2]), int(r[3])
	if cw < 50 || ch < 50 {
		return
	}
	if cw != w.bw || ch != w.bh || w.bits == nil {
		w.releaseBitmap()
		w.dc, w.bmp, w.old, w.bits = newDIB(cw, ch)
		if w.bits == nil {
			return
		}
		w.bw, w.bh = cw, ch
		w.cv = newCanvas(cw, ch, w.bits)
	}
	dpi, _, _ := pGetDpiForWindow.Call(w.hwnd)
	if dpi == 0 {
		dpi = 96
	}
	if s := float64(dpi) / 96; s != w.ui.s {
		w.ui.s = s
		w.ui.full = true
		w.ui.staticGen++
	}
	now := time.Now()
	raw := now.Sub(w.last).Seconds()
	w.last = now
	dt := math.Min(.05, w.even.step(raw, w.paced))
	w.paced = 0
	dirty := w.ui.frame(w.cv, dt)
	if len(dirty) > 0 {
		dc, _, _ := pGetDC.Call(w.hwnd)
		if dc != 0 {
			for _, d := range dirty {
				pBitBlt.Call(dc, uintptr(int(d.x)), uintptr(int(d.y)), uintptr(int(d.w)), uintptr(int(d.h)), w.dc, uintptr(int(d.x)), uintptr(int(d.y)), 0x00CC0020)
			}
			pReleaseDC.Call(w.hwnd, dc)
		}
	}
	w.ui.ui.watch.display.leaveNow()
	w.ui.ui.scr.leaveNow()
	w.outline()
	sweep483(w.ui.ui.wake482())
	if w.shown && startPending() {
		if !w.drew {
			w.drew = true
			startMark("first picture")
		}
		if up, _ := w.ui.eng.st.Ready(); up && w.ui.ui.ctl(IDC_CFGSEL).E != 0 {
			startDone()
		}
	}
}

func mods() uintptr {
	var m uintptr
	k := func(vk uintptr) bool { r, _, _ := pGetKeyState.Call(vk); return r&0x8000 != 0 }
	if k(0x11) {
		m |= 1
	}
	if k(0x10) {
		m |= 2
	}
	if k(0x12) {
		m |= 4
	}
	return m
}

func (w *win) saveRect() {
	z, _, _ := pIsZoomed.Call(w.hwnd)
	ic, _, _ := pIsIconic.Call(w.hwnd)
	if ic != 0 {
		return
	}
	w.ui.set.Maximized = z != 0
	if z == 0 {
		var r [4]int32
		pGetWindowRect.Call(w.hwnd, uintptr(unsafe.Pointer(&r)))
		w.ui.set.WinX, w.ui.set.WinY, w.ui.set.WinW, w.ui.set.WinH = int(r[0]), int(r[1]), int(r[2]-r[0]), int(r[3]-r[1])
	}
	w.ui.save()
}

func wndProc(hwnd, msg, wp, lp uintptr) uintptr {
	if msg == wmTaskbarCreated && wmTaskbarCreated != 0 { // Explorer restarted: the icon again
		trayAdd(hwnd, trayIcon)
		return 0
	}
	defer func() {
		if r := recover(); r != nil {
			log.Printf("input: %v\n%s", r, debug.Stack())
		}
	}()
	w := theWin
	if w == nil || w.hwnd != hwnd {
		r, _, _ := pDefWindowProcW.Call(hwnd, msg, wp, lp)
		return r
	}
	u := w.ui
	xy := func() (float64, float64) { return float64(int16(lp & 0xFFFF)), float64(int16(lp >> 16 & 0xFFFF)) }
	push := func(e event) { u.events = append(u.events, e) }
	switch msg {
	case wmWake:
		return 0
	case 0x0113: // WM_TIMER
		if wp == trayTimer488 { // (the taskbar wasn't ready for the icon)
			trayAdd(hwnd, trayIcon)
			return 0
		}
	case 0x004A: // WM_COPYDATA: clips from Explorer's menu, handed on by a second Clipper
		if paths := handedPaths48(lp); len(paths) > 0 {
			u.eng.Send(append([]string{"blend"}, paths...)...)
			return 1
		}
	case 0x0011, 0x0016: // WM_QUERYENDSESSION, WM_ENDSESSION: Windows is shutting down - the tray icon goes
		if msg == 0x0016 && wp == 0 { // (another program kept Windows from it)
			trayAdd(hwnd, trayIcon)
			break
		}
		trayRemove(hwnd)
		u.saveBook18(true)
		if msg == 0x0016 && wp != 0 { // (the engine finishes a recording first: it ends with this window)
			for i := 0; i < 42; i++ {
				if m := u.eng.st.Misc(); m.Rec == 0 && i > 3 && !strings.HasPrefix(m.Status, "Finishing the recording") {
					break
				}
				time.Sleep(100 * time.Millisecond)
			}
		}
	case 0x0010: // WM_CLOSE: Clipper goes to the tray and keeps running (Exit in the tray's menu closes it)
		if u.set.CloseExits {
			quitApp(hwnd)
			return 0
		}
		w.saveRect()
		pShowWindow.Call(hwnd, 0)
		return 0
	case wmTray: // the tray icon: a right-click opens the menu, a click brings the window back
		switch lp & 0xFFFF {
		case 0x0205: // WM_RBUTTONUP
			openTrayMenu(hwnd)
		case 0x0202, 0x0203: // WM_LBUTTONUP, WM_LBUTTONDBLCLK (and a second start of Clipper)
			showMain(hwnd)
		}
		return 0
	case 0x0002: // WM_DESTROY
		pPostQuitMessage.Call(0)
		return 0
	case 0x0014: // WM_ERASEBKGND
		return 1
	case 0x000F: // WM_PAINT: show the frame we have
		if w.bits != nil {
			dc, _, _ := pGetDC.Call(hwnd)
			pBitBlt.Call(dc, 0, 0, uintptr(w.bw), uintptr(w.bh), w.dc, 0, 0, 0x00CC0020)
			pReleaseDC.Call(hwnd, dc)
		}
		pValidateRect.Call(hwnd, 0)
		return 0
	case 0x0024: // WM_GETMINMAXINFO
		dpi, _, _ := pGetDpiForWindow.Call(hwnd)
		if dpi == 0 {
			dpi = 96
		}
		// Only ptMinTrackSize belongs to us in MINMAXINFO.
		if lp != 0 {
			pt := [2]int32{int32(900 * dpi / 96), int32(600 * dpi / 96)}
			pMoveMemory.Call(lp+24, uintptr(unsafe.Pointer(&pt)), unsafe.Sizeof(pt))
		}
		return 0
	case 0x02E0: // WM_DPICHANGED
		if lp == 0 {
			return 0
		}
		var r [4]int32
		pMoveMemory.Call(uintptr(unsafe.Pointer(&r)), lp, unsafe.Sizeof(r))
		pSetWindowPos.Call(hwnd, 0, uintptr(r[0]), uintptr(r[1]), uintptr(r[2]-r[0]), uintptr(r[3]-r[1]), 0x0004|0x0010)
		return 0
	case 0x0005: // WM_SIZE: repaint at once, so resizing (and Windows' own resize loop) stays live
		if wp != 1 {
			w.frame()
		}
	case 0x007E: // WM_DISPLAYCHANGE
		displayChanged488()
	case 0x0231: // WM_ENTERSIZEMOVE
		u.resizing = true
	case 0x0232: // WM_EXITSIZEMOVE
		u.resizing = false
		u.full = true
		w.saveRect()
	case 0x0006: // WM_ACTIVATE
		if wp&0xFFFF != 0 {
			u.eng.Send("focus", "1")
		} else {
			u.eng.Send("focus", "0")
		}
	case 0x0083: // WM_NCCALCSIZE: the whole window is ours (maximized, the part off the screen's edge is left out)
		if wp != 0 {
			if z, _, _ := pIsZoomed.Call(hwnd); z != 0 {
				dpi, _, _ := pGetDpiForWindow.Call(hwnd)
				fx, _, _ := pGetSysMetricsDpi.Call(32, dpi) // SM_CXFRAME
				fy, _, _ := pGetSysMetricsDpi.Call(33, dpi)
				pb, _, _ := pGetSysMetricsDpi.Call(92, dpi) // SM_CXPADDEDBORDER
				if lp == 0 {
					return 0
				}
				var rc [4]int32
				pMoveMemory.Call(uintptr(unsafe.Pointer(&rc)), lp, unsafe.Sizeof(rc))
				rc[0] += int32(fx + pb)
				rc[1] += int32(fy + pb)
				rc[2] -= int32(fx + pb)
				rc[3] -= int32(fy + pb)
				pMoveMemory.Call(lp, uintptr(unsafe.Pointer(&rc)), unsafe.Sizeof(rc))
			}
			return 0
		}
	case 0x0084: // WM_NCHITTEST: the edges resize, the header's empty parts move the window
		pt := [2]int32{int32(int16(lp & 0xFFFF)), int32(int16(lp >> 16 & 0xFFFF))}
		pScreenToClient.Call(hwnd, uintptr(unsafe.Pointer(&pt)))
		var rc [4]int32
		pGetClientRect.Call(hwnd, uintptr(unsafe.Pointer(&rc)))
		x, y := pt[0], pt[1]
		if z, _, _ := pIsZoomed.Call(hwnd); z == 0 {
			b := int32(6 * u.s)
			l, r, t, bt := x < b, x >= rc[2]-b, y < b, y >= rc[3]-b
			switch {
			case t && l:
				return 13
			case t && r:
				return 14
			case bt && l:
				return 16
			case bt && r:
				return 17
			case l:
				return 10
			case r:
				return 11
			case t:
				return 12
			case bt:
				return 15
			}
		}
		if float64(y) < 60*u.s {
			if h := u.hitAt(float64(x), float64(y)); h == nil || h.id == "" {
				return 2 // HTCAPTION: drag, double-click to maximize, Win+arrows, snap
			}
		}
		return 1
	case 0x0020: // WM_SETCURSOR
		if lp&0xFFFF == 1 { // HTCLIENT
			if u.picker != nil && u.picker.dropping {
				pSetCursor.Call(w.cross)
			} else if u.cursorKind > 0 && u.cursorKind < 5 {
				pSetCursor.Call(w.sizes[u.cursorKind])
			} else if u.cursorHand {
				pSetCursor.Call(w.hand)
			} else {
				pSetCursor.Call(w.arrow)
			}
			return 1
		}
	case 0x0200: // WM_MOUSEMOVE
		if !w.tracking {
			tme := struct {
				size, flags uint32
				hwnd        uintptr
				hover       uint32
				_           uint32
			}{flags: 2, hwnd: hwnd} // TME_LEAVE
			tme.size = uint32(unsafe.Sizeof(tme))
			pTrackMouseEvent.Call(uintptr(unsafe.Pointer(&tme)))
			w.tracking = true
		}
		x, y := xy()
		push(event{k: evMove, x: x, y: y, mods: mods()})
		return 0
	case 0x02A3: // WM_MOUSELEAVE
		w.tracking = false
		push(event{k: evLeave})
		return 0
	case 0x0201, 0x0203: // left down / double
		pSetCapture.Call(hwnd)
		pAllowSetFG.Call(0xFFFFFFFF) // ASFW_ANY: what this click asks the engine for (Explorer, a question) may come to the front
		x, y := xy()
		k := evDown
		if msg == 0x0203 {
			k = evDbl
		}
		push(event{k: k, x: x, y: y, mods: mods()})
		return 0
	case 0x0202:
		pReleaseCapture.Call()
		x, y := xy()
		push(event{k: evUp, x: x, y: y, mods: mods()})
		return 0
	case 0x0204: // right down
		x, y := xy()
		push(event{k: evDown, x: x, y: y, btn: 2, mods: mods()})
		return 0
	case 0x020A: // wheel (screen coordinates)
		pt := [2]int32{int32(int16(lp & 0xFFFF)), int32(int16(lp >> 16 & 0xFFFF))}
		pScreenToClient.Call(hwnd, uintptr(unsafe.Pointer(&pt)))
		push(event{k: evWheel, x: float64(pt[0]), y: float64(pt[1]), d: float64(int16(wp>>16&0xFFFF)) / 120})
		return 0
	case 0x0102: // WM_CHAR
		push(event{k: evChar, r: rune(wp)})
		return 0
	case 0x0100, 0x0104: // key down
		pAllowSetFG.Call(0xFFFFFFFF)     // (a key that asks the engine for something, too)
		if wp == 0x73 && mods()&4 != 0 { // Alt+F4: let Windows close it
			break
		}
		push(event{k: evKey, vk: wp, mods: mods(), held: lp&(1<<30) != 0})
		if msg == 0x0104 && wp != 0x12 {
			return 0
		}
		return 0
	case 0x0233: // WM_DROPFILES
		n, _, _ := pDragQueryFileW.Call(wp, 0xFFFFFFFF, 0, 0)
		paths := []string{"add"}
		for i := uintptr(0); i < n; i++ {
			var buf [1024]uint16
			l, _, _ := pDragQueryFileW.Call(wp, i, uintptr(unsafe.Pointer(&buf[0])), 1024)
			paths = append(paths, syscall.UTF16ToString(buf[:l]))
		}
		pDragFinish.Call(wp)
		if len(paths) == 2 && isImagePath(paths[1]) { // an image: the wallpaper (the drop zone)
			u.ui.useWallpaper(paths[1])
			return 0
		}
		u.eng.Send(paths...)
		u.ui.addAt = u.t // the clips page follows once they're in the list
		u.say("Adding " + itoa(int(n)) + " file(s)...")
		return 0
	}
	r, _, _ := pDefWindowProcW.Call(hwnd, msg, wp, lp)
	return r
}

func clipboardText() string {
	if r, _, _ := pOpenClipboard.Call(0); r == 0 {
		return ""
	}
	defer pCloseClipboard.Call()
	h, _, _ := pGetClipboardData.Call(13) // CF_UNICODETEXT
	if h == 0 {
		return ""
	}
	return globalText(h)
}
func globalText(h uintptr) string {
	n, _, _ := pGlobalSize.Call(h)
	if n < 2 {
		return ""
	}
	p, _, _ := pGlobalLock.Call(h)
	if p == 0 {
		return ""
	}
	defer pGlobalUnlock.Call(h)
	// Copy while locked. Ignore odd padding and cap a paste at 64K UTF-16 units.
	buf := make([]uint16, min(n/2, 1<<16))
	pMoveMemory.Call(uintptr(unsafe.Pointer(&buf[0])), p, uintptr(len(buf))*2)
	return syscall.UTF16ToString(buf)
}

func bringToFront() { // (from the engine's goroutine: handed to the window's own thread)
	if theWin != nil {
		pPostMessageW.Call(theWin.hwnd, wmTray, 0, 0x0203)
	}
}

// pickImageFile: Windows' own file picker (the Vista one, as Explorer's), showing pictures, starting in Pictures
func pickImageFile() string { return pickLocal("image") }
func pickLocal(kind string) string {
	ole := syscall.NewLazyDLL("ole32.dll")
	coInit, coCreate, coFree := ole.NewProc("CoInitializeEx"), ole.NewProc("CoCreateInstance"), ole.NewProc("CoTaskMemFree")
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	hr, _, _ := coInit.Call(0, 2)
	if hr == 0 || hr == 1 {
		defer ole.NewProc("CoUninitialize").Call()
	} else if uint32(hr) != 0x80010106 {
		return ""
	}
	type guid struct {
		a    uint32
		b, c uint16
		d    [8]byte
	}
	clsid := guid{0xDC1C5A9C, 0xE88A, 0x4DDE, [8]byte{0xA5, 0xA1, 0x60, 0xF8, 0x2A, 0x20, 0xAE, 0xF7}}
	iid := guid{0xD57C7288, 0xD4AD, 0x4768, [8]byte{0xBE, 0x02, 0x9D, 0x96, 0x95, 0x32, 0xD9, 0x60}}
	var dlg *struct{ vt *[21]uintptr }
	if hr, _, _ := coCreate.Call(uintptr(unsafe.Pointer(&clsid)), 0, 1 /* CLSCTX_INPROC_SERVER */, uintptr(unsafe.Pointer(&iid)), uintptr(unsafe.Pointer(&dlg))); hr != 0 || dlg == nil || dlg.vt == nil {
		return ""
	}
	defer syscall.SyscallN(dlg.vt[2], uintptr(unsafe.Pointer(dlg)))
	n1, _ := syscall.UTF16PtrFromString("Pictures (PNG, JPG, GIF)")
	p1, _ := syscall.UTF16PtrFromString("*.png;*.jpg;*.jpeg;*.jfif;*.gif")
	n2, _ := syscall.UTF16PtrFromString("All files")
	p2, _ := syscall.UTF16PtrFromString("*.*")
	if kind == "exe" {
		n1, _ = syscall.UTF16PtrFromString("Applications")
		p1, _ = syscall.UTF16PtrFromString("*.exe")
	}
	if kind == "folder" {
		syscall.SyscallN(dlg.vt[9], uintptr(unsafe.Pointer(dlg)), 0x20|0x40|0x800)
	}
	spec := [2][2]*uint16{{n1, p1}, {n2, p2}}
	if kind != "folder" {
		syscall.SyscallN(dlg.vt[4], uintptr(unsafe.Pointer(dlg)), 2, uintptr(unsafe.Pointer(&spec[0]))) // SetFileTypes
		syscall.SyscallN(dlg.vt[5], uintptr(unsafe.Pointer(dlg)), 1)                                    // SetFileTypeIndex (1-based)
	}
	title := map[string]string{"image": "Choose a wallpaper", "exe": "Choose a game or app", "folder": "Choose a parent folder"}[kind]
	t, _ := syscall.UTF16PtrFromString(title)
	syscall.SyscallN(dlg.vt[17], uintptr(unsafe.Pointer(dlg)), uintptr(unsafe.Pointer(t))) // SetTitle
	var owner uintptr
	if theWin != nil {
		owner = theWin.hwnd
	}
	if hr, _, _ := syscall.SyscallN(dlg.vt[3], uintptr(unsafe.Pointer(dlg)), owner); hr != 0 { // Show (cancelled or failed)
		return ""
	}
	var item *struct{ vt *[6]uintptr }
	if hr, _, _ := syscall.SyscallN(dlg.vt[20], uintptr(unsafe.Pointer(dlg)), uintptr(unsafe.Pointer(&item))); hr != 0 || item == nil || item.vt == nil { // GetResult
		return ""
	}
	defer syscall.SyscallN(item.vt[2], uintptr(unsafe.Pointer(item)))
	var ps *uint16
	if hr, _, _ := syscall.SyscallN(item.vt[5], uintptr(unsafe.Pointer(item)), 0x80058000 /* SIGDN_FILESYSPATH */, uintptr(unsafe.Pointer(&ps))); hr != 0 || ps == nil { // GetDisplayName
		return ""
	}
	defer coFree.Call(uintptr(unsafe.Pointer(ps)))
	path := windowsUTF16(ps)
	if kind == "exe" && !strings.EqualFold(filepath.Ext(path), ".exe") || kind == "image" && !isImagePath(path) {
		return ""
	}
	return path
}

func windowsUTF16(p *uint16) string {
	var u []uint16
	for ptr := unsafe.Pointer(p); ; ptr = unsafe.Add(ptr, 2) {
		c := *(*uint16)(ptr)
		if c == 0 {
			break
		}
		u = append(u, c)
	}
	return syscall.UTF16ToString(u)
}

func utf16From(s string) []uint16 {
	r := make([]uint16, 0, len(s))
	for _, c := range s {
		r = append(r, uint16(c))
	}
	return r
}

func init() { allowFgHook = func() { pAllowSetFg.Call(uintptr(0xFFFFFFFF)) } } // ASFW_ANY

package main

import (
	"math"

	"runtime"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

var playCue = syscall.NewLazyDLL("winmm.dll").NewProc("PlaySoundW")
var alertClass bool
var readAffinity = user32.NewProc("GetWindowDisplayAffinity")
var audioBank [4][20]struct {
	once sync.Once
	data []byte
}

func cachedCue(kind, choice int) []byte {
	if !validCue(kind, choice) {
		return nil
	}
	b := &audioBank[kind-1][choice-1]
	b.once.Do(func() { b.data = cueWAV(kind, choice) })
	return b.data
}

// One worker replaces the playing sound. Never accumulate pending playback.
var cueWorker sync.Once
var latestCue = make(chan [2]int, 1)

func playDefaultCue(kind, choice int) {
	if !validCue(kind, choice) {
		return
	}
	cueWorker.Do(func() {
		loop48("sounds", func() {
			for req := range latestCue {
				wave := cachedCue(req[0], req[1])
				// The global audio bank retains the buffer throughout async playback.
				playCue.Call(uintptr(unsafe.Pointer(&wave[0])), 0, 7)
				runtime.KeepAlive(wave)
			}
		})
	})
	select {
	case <-latestCue:
	default:
	}
	latestCue <- [2]int{kind, choice}
}
func excludeAlert(hwnd uintptr) bool {
	if ok, _, _ := pSetDispAffinity.Call(hwnd, 0x11); ok == 0 {
		return false
	}
	var policy uint32
	ok, _, _ := readAffinity.Call(hwnd, uintptr(unsafe.Pointer(&policy)))
	return ok != 0 && policy == 0x11
}

type saveAlerts struct {
	lastClip time.Time
	layer    *trayMenu
	since    time.Time
	kind     int
	left     bool
	pending  int
	demo     bool
	base     []byte
	canvas   *mCanvas
	still    bool
	skin     []byte
	theme    string
	glass    GlassSettings
	scale    float64
}

func (a *saveAlerts) allowSound(kind int, demo bool, now time.Time) bool {
	if demo || kind != 1 {
		return true
	}
	prev := a.lastClip
	a.lastClip = now
	return now.Sub(prev) >= 750*time.Millisecond
}

func (a *saveAlerts) trigger(u *UI, kind int, demo bool) {
	if kind == 5 || kind == 6 { // 1.48: a clip or recording that failed: always shown (even with save popups off), no cue
		a.pending = kind
		a.demo = demo
		return
	}
	if kind < 1 || kind > 4 {
		return
	}
	index := kind - 1
	if kind == 4 {
		index = 0
	}
	if a.allowSound(index+1, demo, time.Now()) {
		playDefaultCue(kind, u.set.Sounds[index])
	}
	if u.set.ShowSave {
		a.pending = kind
		a.demo = demo
	}
}
func (a *saveAlerts) showing() bool { return a.layer != nil || a.pending != 0 }
func (a *saveAlerts) close() {
	if a.layer != nil {
		a.layer.destroy()
	}
	a.layer = nil
	a.canvas = nil
	a.base = nil
}
func alertBounds(area [4]int32, w, h, pos, pad int) (int, int) {
	x := int(area[0]) + pad
	if pos >= 3 {
		x = int(area[2]) - w - pad
	}
	y := int(area[1]) + pad
	switch pos % 3 {
	case 1:
		y = (int(area[1]) + int(area[3]) - h) / 2
	case 2:
		y = int(area[3]) - h - pad
	}
	return x, y
}
func (a *saveAlerts) start(u *UI) {
	a.close()
	a.still = false
	a.kind = a.pending
	a.pending = 0
	pos := clampI(u.set.SavePosition, 0, 5)
	a.left = pos < 3
	fg, _, _ := user32.NewProc("GetForegroundWindow").Call()
	mon, _, _ := user32.NewProc("MonitorFromWindow").Call(fg, 1)
	s := u.s // 1.48: the scale of the monitor it shows on (the window's own monitor may be another)
	var dx, dy uint32
	if pGetDpiForMonitor.Find() == nil {
		if r, _, _ := pGetDpiForMonitor.Call(mon, 0, uintptr(unsafe.Pointer(&dx)), uintptr(unsafe.Pointer(&dy))); r == 0 && dx >= 48 {
			s = float64(dx) / 96
		}
	}
	defer func(old float64) { u.s = old }(u.s)
	u.s = s // (its glass and text at that scale; the window's is back right after)
	t := &trayMenu{s: s, w: int(286 * s), h: int(94 * s), m: int(13 * s)}
	mi := [10]int32{40}
	if ok, _, _ := pGetMonitorInfo.Call(mon, uintptr(unsafe.Pointer(&mi))); ok == 0 {
		return
	}
	t.x, t.y = alertBounds([4]int32(mi[5:9]), t.w, t.h, pos, int(8*s))
	inst, _, _ := pGetModuleHandleW.Call(0)
	name := u16("ClipperSaveAlert")
	if !alertClass {
		wc := wndClassEx{wndProc: pDefWindowProcW.Addr(), instance: inst, className: name}
		wc.cbSize = uint32(unsafe.Sizeof(wc))
		if ok, _, _ := pRegisterClassExW.Call(uintptr(unsafe.Pointer(&wc))); ok == 0 {
			return
		}
		alertClass = true
	}
	// Layered, click-through, tool window, topmost, never activates.
	t.hwnd, _, _ = pCreateWindowExW.Call(0x080800A8, uintptr(unsafe.Pointer(name)), 0, 0x80000000, uintptr(t.x), uintptr(t.y), uintptr(t.w), uintptr(t.h), 0, 0, inst, 0)
	if t.hwnd == 0 {
		return
	}
	if !excludeAlert(t.hwnd) {
		t.destroy()
		if a.demo {
			u.say("Windows couldn't exclude this alert from capture.")
		}
		return
	}
	t.dc, t.bmp, t.old, t.bits = newDIB(t.w, t.h)
	if t.bits == nil {
		t.destroy()
		return
	}
	a.layer = t
	a.base = make([]byte, len(t.bits))
	if len(a.skin) != len(t.bits) || a.theme != u.set.Theme || a.glass != u.set.Glass || a.scale != s {
		a.skin = make([]byte, len(t.bits))
		renderAlertGlass(u, t, a.skin)
		a.theme, a.glass, a.scale = u.set.Theme, u.set.Glass, s
	}
	copy(a.base, a.skin)
	a.canvas = newCanvas(t.w, t.h, t.bits)
	c := newCanvas(t.w, t.h, a.base)
	label := "CLIPPER"
	if a.demo {
		label += "   /   PREVIEW"
	}
	u.textAt(c, 76*s, 36*s, label, 10, muted(), true)
	u.textAt(c, 76*s, 56*s, alertLabel(a.kind), 15, textC(), true)
	a.since = time.Now()
}

// Render the same backdrop and refracting floating material as the app.
// Preserve live desktop transparency with premultiplied alpha, without
// synchronously reading a game frame back from the GPU.
func renderAlertGlass(u *UI, t *trayMenu, dst []byte) {
	g := u.set.Glass
	shot := paintBackdrop(t.w, t.h, g.Grain, g.Dim, hx(g.Tint), g.TintAmt, nil, loadWall(g.Wallpaper), g.Blur*u.s)
	drawTrayMenu(u, shot, dst, t.w, t.h, float64(t.m), nil, rowGlow{}, nil, &t.intro, &t.click, -1, nil)
	alpha := uint32(256 * clampF(.73+.18*g.Glass+.12*g.Clarity, .58, .97))
	for i, v := range dst {
		dst[i] = byte(uint32(v) * alpha >> 8)
	}
}
func alertMotion(sec, k float64, left bool, width int) (int, float64) {
	if k < .01 {
		return 0, 1
	}
	enter := clampF(sec/(.32*k), 0, 1)
	exit := clampF((sec-1.82)/(.26*k), 0, 1)
	shift := math.Pow(1-enter, 4) + exit*exit*exit
	if left {
		shift = -shift
	}
	return int(math.Round(shift * float64(width))), math.Min(1, enter*3) * (1 - exit*exit)
}
func drawSignal(c *mCanvas, s, sec float64, kind int, accent mCol) {
	x, y := 46*s, 47*s
	p := clampF(sec/.48, 0, 1)
	fade := 1 - math.Pow(1-p, 3)
	col := c8(48, 223, 146, 255)
	strength := fade
	if kind == 2 {
		col = c8(255, 62, 78, 255)
		strength = .45 + .55*math.Pow(math.Cos(sec*math.Pi*1.65), 2)
	}
	if kind == 3 {
		col = c8(255, 62, 78, 255)
		strength = 1 - easeOutCubic(clampF((sec-.30)/.47, 0, 1))
	}
	if kind >= 5 { // a failure: a steady red dot
		col = c8(255, 62, 78, 255)
		strength = fade
	}
	drawGlyph(c, "capture", x, y, (38-6*fade)*s, withA(accent, .94), s)
	if strength > .005 {
		c.dot(x, y, (10+strength*2)*s, withA(col, .14*strength))
		c.dot(x, y, (4.5+strength*2)*s*math.Sqrt(strength), withA(col, strength))
		c.outline(circlePoly(x, y, (7+12*fade)*s), true, 1.6*s, false, solid(withA(col, .7*(1-p))))
	}
	if kind == 3 && sec > .56 {
		f := clampF((sec-.56)/.32, 0, 1)
		c.stroke([]mPt{{x - 6*s, y}, {x - 1.5*s, y + 4*s}, {x + 7*s, y - 5*s}}, false, 2.5*s, solid(withA(accent, f)))
	}
}
func (a *saveAlerts) tick(u *UI) bool {
	if !u.set.ShowSave && a.pending < 5 && (a.layer == nil || a.kind < 5) {
		a.pending = 0
		if a.layer != nil {
			a.close()
		}
		return false
	}
	fresh := a.pending != 0
	if fresh {
		a.start(u)
	}
	t := a.layer
	if t == nil {
		return false
	}
	sec := time.Since(a.since).Seconds()
	k := clampF(speedOf(u.set.Glass.Motion), 0, 1.8)
	if sec >= 1.82+.26*k {
		a.close()
		return false
	}
	if sec < 1.82 && sec >= math.Max(.32*k, .9) && a.kind != 2 {
		if a.still {
			return true
		}
		a.still = true
	}
	if sec >= 1.82 {
		a.still = false
	}
	dx, opacity := alertMotion(sec, k, a.left, t.w)
	copy(t.bits, a.base)
	drawSignal(a.canvas, float64(t.w)/286, sec, a.kind, u.accent)
	pos := [2]int32{int32(t.x + dx), int32(t.y)}
	size := [2]int32{int32(t.w), int32(t.h)}
	src := [2]int32{}
	blend := uint32(opacity*255)<<16 | 1<<24
	ok, _, _ := pUpdateLayered.Call(t.hwnd, 0, uintptr(unsafe.Pointer(&pos)), uintptr(unsafe.Pointer(&size)), t.dc, uintptr(unsafe.Pointer(&src)), 0, uintptr(unsafe.Pointer(&blend)), 2)
	if ok == 0 {
		a.close()
		return false
	}
	if fresh {
		pShowWindow.Call(t.hwnd, 4)
	}
	return true
}

package main

import (
	"runtime"
	"sort"
	"testing"
	"time"
)

// the tray's menu: one highlight that glides to the row under the pointer, over the lines between rows and the greyed row too, and stays on
// the row that's picked
func TestTrayMenuGlides(t *testing.T) {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	u, _ := ui32(t)
	old := theWin
	theWin = &win{ui: u}
	defer func() { theWin = old }()
	openTrayMenu(0)
	tm := tray
	if tm == nil {
		t.Skip("no window here")
	}
	defer func() {
		if tray != nil {
			tray.destroy()
		}
	}()
	move := func(x, y float64) {
		trayMenuProc(tm.hwnd, 0x0200, 0, uintptr(uint16(int16(x)))|uintptr(uint16(int16(y)))<<16)
	}
	var ts []float64
	tick := func(n int) {
		for i := 0; i < n; i++ {
			tm.last = time.Now().Add(-time.Second / 360)
			t0 := time.Now()
			if !trayTick() {
				t.Fatal("gone")
			}
			ts = append(ts, time.Since(t0).Seconds()*1000)
		}
	}
	x := tm.rowRect(0).cx()
	tick(30)
	move(x, tm.rowRect(0).cy())
	tick(70)
	if tm.glow.y != tm.rowRect(0).y || tm.glow.a != 1 {
		t.Fatal("first row:", tm.glow)
	}
	for y := tm.rowRect(0).cy(); y < tm.rowRect(4).cy(); y += 5 { // down over all of it: never blinks, never goes back
		was := tm.glow.y
		move(x, y)
		tick(2)
		if tm.glow.a != 1 || tm.glow.y < was-1e-9 {
			t.Fatal("at", y, tm.glow, was)
		}
	}
	move(x, tm.rowRect(4).cy())
	tick(120)
	if d := tm.glow.y - tm.rowRect(4).y; d < -.1 || d > .1 {
		t.Fatal("last row:", tm.glow.y, tm.rowRect(4).y)
	}
	trayMenuProc(tm.hwnd, 0x02A3, 0, 0)
	tick(130)
	if tm.glow.a != 0 {
		t.Fatal("still lit with the pointer gone:", tm.glow)
	}
	sort.Float64s(ts)
	t.Logf("a frame: %.2f ms (middle), %.2f (95%%)", ts[len(ts)/2], ts[len(ts)*95/100])
}

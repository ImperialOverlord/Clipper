//go:build !windows

package main

import (
	"math"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
)

func TestProfileSend488(t *testing.T) {
	e := newEngine(nil)
	sample(e)
	e.st.hellos = 1
	u := newUI(e, defaultSettings())
	u.set.SortGames = true
	u.set.Profiles = []gameProfile{{Folder: "Desktop", FPS: 60}, {Match: `C:\R\Versions\v1\RobloxPlayerBeta.exe`, Folder: "Roblox", FPS: 240, Rate: 80}}
	foregroundPath = func() string { return `C:\Users\x\AppData\Local\Roblox\Versions\v2\RobloxPlayerBeta.exe` }
	u.tools.nextPoll = time.Time{}
	u.studioTick()
	var got []string
	for len(e.out) > 0 {
		got = append(got, <-e.out)
	}
	// then no window is in front for a moment (alt-tab): the game's settings stay
	foregroundPath = func() string { return fgKeep488 }
	u.tools.nextPoll = time.Time{}
	u.studioTick()
	for len(e.out) > 0 {
		got = append(got, <-e.out)
	}
	last := ""
	for _, g := range got {
		if strings.HasPrefix(g, "profile\t") {
			last = g
		}
	}
	if !strings.Contains(last, "240") {
		t.Fatal("game settings lost between two windows:", last)
	}
}

func drain488(e *Engine) (last string) {
	for len(e.out) > 0 {
		if g := <-e.out; strings.HasPrefix(g, "profile\t") {
			last = g
		}
	}
	return
}

// switching games: the new game's settings go to the engine in the same tick the foreground hook fires (not at the next poll)
func TestProfileLatency488(t *testing.T) {
	e := newEngine(nil)
	sample(e)
	e.st.hellos = 1
	u := newUI(e, defaultSettings())
	u.set.Profiles = []gameProfile{{Folder: "Desktop", FPS: 60}, {Match: `C:\G\a.exe`, Folder: "A", FPS: 240}, {Match: `C:\G\b.exe`, Folder: "B", FPS: 144}}
	fg := `C:\G\a.exe`
	foregroundPath = func() string { return fg }
	u.tools.nextPoll = time.Time{}
	u.studioTick()
	if l := drain488(e); !strings.Contains(l, "\t240\t") {
		t.Fatal("first game:", l)
	}
	for _, c := range []struct{ fg, want string }{{`C:\G\b.exe`, "\t144\t"}, {fgKeep488, "\t144\t"}, {`C:\G\a.exe`, "\t240\t"}, {`C:\Windows\explorer.exe`, "\t60\t"}} {
		fg = c.fg
		u.studioTick() // a poll isn't due: nothing may change yet
		if l := drain488(e); l != "" {
			t.Fatal("changed before the hook:", l)
		}
		t0 := time.Now()
		u.tools.nextPoll = time.Time{} // what fgHook488's callback does
		u.studioTick()
		l, d := drain488(e), time.Since(t0)
		if c.fg == fgKeep488 {
			if l != "" {
				t.Fatal("Clipper/taskbar in front changed the settings:", l)
			}
			continue
		}
		if !strings.Contains(l, c.want) || d > 20*time.Millisecond {
			t.Fatalf("%s: got %q after %v", c.fg, l, d)
		}
		t.Logf("%s -> profile sent in %v", c.fg, d)
	}
}

// minimized with the buffer off: ticks allocate next to nothing (the heap stays flat over a simulated hour)
func TestHiddenIdleHeap488(t *testing.T) {
	e := newEngine(nil)
	sample(e)
	e.st.hellos = 1
	u := newUI(e, defaultSettings())
	e.hidden.Store(true)
	foregroundPath = func() string { return `C:\Windows\explorer.exe` }
	var m0, m1 runtime.MemStats
	tick := func(n int) {
		for i := 0; i < n; i++ {
			u.tools.nextPoll = time.Time{}
			u.studioTick()
			for len(e.out) > 0 {
				<-e.out
			}
		}
	}
	tick(200)
	runtime.GC()
	runtime.ReadMemStats(&m0)
	tick(1800) // an hour of 2 s polls
	runtime.GC()
	runtime.ReadMemStats(&m1)
	grow := int64(m1.HeapInuse) - int64(m0.HeapInuse)
	t.Logf("heap in use %d KB -> %d KB", m0.HeapInuse>>10, m1.HeapInuse>>10)
	if grow > 256<<10 {
		t.Fatalf("heap grew %d KB while idle", grow>>10)
	}
}

// capture stays at the game's settings while the game runs: tabbing out doesn't switch it, closing the game does
func TestProfileLock488(t *testing.T) {
	e := newEngine(nil)
	sample(e)
	e.st.hellos = 1
	u := newUI(e, defaultSettings())
	u.set.SortGames = true
	u.set.Profiles = []gameProfile{{Folder: "Desktop", FPS: 360}, {Match: `C:\R\RobloxPlayerBeta.exe`, Folder: "Roblox", FPS: 60}}
	fg, pid, alive := `C:\R\RobloxPlayerBeta.exe`, uint32(4242), true
	oldPath, oldPID, oldAlive := foregroundPath, foregroundPID48, processAlive48
	defer func() { foregroundPath, foregroundPID48, processAlive48 = oldPath, oldPID, oldAlive }()
	foregroundPath = func() string { return fg }
	foregroundPID48 = func() uint32 { return pid }
	processAlive48 = func(uint32) bool { return alive }
	step := func() (fps, folder string) {
		u.tools.nextPoll, u.tools.lockCheck = time.Time{}, time.Time{}
		u.studioTick()
		l := drain488(e)
		if l == "" {
			return "", ""
		}
		f := strings.Split(l, "\t")
		return f[2], f[1]
	}
	if fps, dir := step(); fps != "60" {
		t.Fatalf("in Roblox: fps %s dir %q", fps, dir)
	}
	fg, pid = `C:\Windows\explorer.exe`, 100 // tabbed out: still 60, the desktop's folder
	if fps, dir := step(); fps != "60" || strings.Contains(dir, "Roblox") {
		t.Fatalf("tabbed out: fps %s dir %q (want 60, desktop folder)", fps, dir)
	}
	fg, pid = "", 0 // Clipper's own window
	if fps, _ := step(); fps != "" && fps != "60" {
		t.Fatalf("Clipper in front: fps %s", fps)
	}
	alive = false // Roblox closed: back to the desktop's 360
	if fps, _ := step(); fps != "360" {
		t.Fatalf("game closed: fps %s (want 360)", fps)
	}
}

// a game is found by its process: running when Clipper starts, or launched later - in front or not
func TestProfileProcess488(t *testing.T) {
	e := newEngine(nil)
	sample(e)
	e.st.hellos = 1
	u := newUI(e, defaultSettings())
	u.set.Profiles = []gameProfile{{Folder: "Desktop", FPS: 360}, {Match: `C:\R\RobloxPlayerBeta.exe`, Folder: "Roblox", FPS: 60}, {Match: `C:\G\cs2.exe`, Folder: "CS2", FPS: 240}}
	running := map[uint32]string{}
	alive := map[uint32]bool{}
	oldPath, oldPID, oldAlive, oldRun := foregroundPath, foregroundPID48, processAlive48, runningGames48
	defer func() {
		foregroundPath, foregroundPID48, processAlive48, runningGames48 = oldPath, oldPID, oldAlive, oldRun
	}()
	foregroundPath = func() string { return `C:\Windows\explorer.exe` } // (the games are never in front)
	foregroundPID48 = func() uint32 { return 1 }
	processAlive48 = func(pid uint32) bool { return alive[pid] }
	runningGames48 = func(names map[string]bool) map[uint32]string {
		out := map[uint32]string{}
		for pid, p := range running {
			if names[strings.ToLower(filepath.Base(p))] {
				out[pid] = p
			}
		}
		return out
	}
	step := func() string {
		u.tools.nextPoll, u.tools.lockCheck, u.tools.nextProcScan = time.Time{}, time.Time{}, time.Time{}
		u.studioTick()
		for i := 0; i < 1000 && u.tools.procCh != nil; i++ { // (looked up in the background: used at the next tick)
			if len(u.tools.procCh) > 0 {
				u.tools.nextPoll = time.Time{}
				u.studioTick()
			}
			time.Sleep(time.Millisecond)
		}
		if l := drain488(e); l != "" {
			return strings.Split(l, "\t")[2]
		}
		return ""
	}
	running[100], alive[100] = `C:\R\RobloxPlayerBeta.exe`, true // already running when Clipper starts
	if fps := step(); fps != "60" {
		t.Fatalf("Roblox already running: fps %q", fps)
	}
	running[200], alive[200] = `C:\G\cs2.exe`, true // CS2 launched (not in front): the newest launch wins
	if fps := step(); fps != "240" {
		t.Fatalf("CS2 launched: fps %q", fps)
	}
	delete(running, 200)
	alive[200] = false // CS2 closed: Roblox still runs
	if fps := step(); fps != "60" {
		t.Fatalf("CS2 closed, Roblox running: fps %q", fps)
	}
	delete(running, 100)
	alive[100] = false
	if fps := step(); fps != "360" {
		t.Fatalf("all closed: fps %q", fps)
	}
}

// Game Capture: the locked game's choice goes to the engine with the game's process; off when it closes. Hook only after
// two warnings, each with its accept held 5 s; cancel changes nothing.
func TestGameCapture488(t *testing.T) {
	e := newEngine(nil)
	sample(e)
	e.st.hellos = 1
	u := newUI(e, defaultSettings())
	u.set.Profiles = []gameProfile{{Folder: "Desktop"}, {Match: `C:\M\javaw.exe`, Folder: "Minecraft", FPS: 60}}
	running := map[uint32]string{300: `C:\M\javaw.exe`}
	oldPath, oldPID, oldAlive, oldRun := foregroundPath, foregroundPID48, processAlive48, runningGames48
	defer func() {
		foregroundPath, foregroundPID48, processAlive48, runningGames48 = oldPath, oldPID, oldAlive, oldRun
	}()
	foregroundPath = func() string { return `C:\Windows\explorer.exe` }
	foregroundPID48 = func() uint32 { return 1 }
	processAlive48 = func(pid uint32) bool { _, ok := running[pid]; return ok }
	runningGames48 = func(map[string]bool) map[uint32]string { return running }
	gs := func() string {
		u.tools.nextPoll, u.tools.lockCheck, u.tools.nextProcScan = time.Time{}, time.Time{}, time.Time{}
		u.studioTick()
		for i := 0; i < 1000 && u.tools.procCh != nil; i++ { // (looked up in the background: used at the next tick)
			if len(u.tools.procCh) > 0 {
				u.tools.nextPoll = time.Time{}
				u.studioTick()
			}
			time.Sleep(time.Millisecond)
		}
		last := ""
		for len(e.out) > 0 {
			if g := <-e.out; strings.HasPrefix(g, "gamesrc\t") {
				last = strings.TrimSpace(g)
			}
		}
		return last
	}
	if g := gs(); g != "gamesrc\t0\t0" {
		t.Fatalf("no Game Capture chosen: %q", g)
	}
	u.setCapture488(`C:\M\javaw.exe`, 1) // window: no warnings
	if u.dialog != nil || u.profile(`C:\M\javaw.exe`).Capture != 1 {
		t.Fatal("window capture should be set at once")
	}
	if g := gs(); g != "gamesrc\t1\t300" {
		t.Fatalf("window: %q", g)
	}
	u.setCapture488(`C:\M\javaw.exe`, 2)
	if u.dialog == nil || u.dialog.holdUntil.Before(time.Now().Add(4*time.Second)) {
		t.Fatal("hook: first warning with a 5 s hold")
	}
	u.finishQuestion(false) // cancel
	if u.dialog != nil || u.profile(`C:\M\javaw.exe`).Capture != 1 {
		t.Fatal("cancel must change nothing")
	}
	u.setCapture488(`C:\M\javaw.exe`, 2)
	u.finishQuestion(true)
	if u.dialog == nil || u.dialog.id != "gcap2" || u.profile(`C:\M\javaw.exe`).Capture != 1 {
		t.Fatal("hook: a second warning before anything changes")
	}
	u.finishQuestion(true)
	if u.profile(`C:\M\javaw.exe`).Capture != 2 {
		t.Fatal("hook not set after both warnings")
	}
	if g := gs(); g != "gamesrc\t2\t300" {
		t.Fatalf("hook: %q", g)
	}
	delete(running, 300) // the game closed
	if g := gs(); g != "gamesrc\t0\t0" {
		t.Fatalf("game closed: %q", g)
	}
}

// the overlays and the picture share one rectangle: a picture made for another size is fitted (and the overlays with it)
func TestFrameRect488(t *testing.T) {
	r := rect{100, 50, 1000, 600}
	if d := frameRect488(r, &Frame{W: 1000, H: 562}, true); d != (rect{100, 69, 1000, 562}) {
		t.Fatalf("fits: %+v", d)
	}
	if d := frameRect488(r, &Frame{W: 1280, H: 720}, true); math.Abs(d.w-1000) > .01 || math.Abs(d.h-562.5) > .01 || math.Abs(d.x-100) > .01 || math.Abs(d.y-68.75) > .01 {
		t.Fatalf("bigger, fitted: %+v", d)
	}
	if d := frameRect488(r, &Frame{W: 640, H: 360}, true); math.Abs(d.w-1000) > .01 {
		t.Fatalf("smaller, fitted: %+v", d)
	}
	if d := frameRect488(r, &Frame{W: 1280, H: 720}, false); d.w != 1280 {
		t.Fatalf("not fitted: %+v", d)
	}
}

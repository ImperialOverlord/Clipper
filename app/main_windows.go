//go:build windows

package main

import (
	"fmt"
	"log"
	"os"
	"path/filepath"
	"runtime"
	"runtime/debug"
	"syscall"
	"time"
	"unsafe"
)

// the window, its message loop and the foreground hook (fgHook488) stay on the main thread: a hook's events go to the
// thread that set it, and a goroutine could otherwise move to another thread between two calls
func init() { runtime.LockOSThread() }

const gcPercent48 = 35

func main() {
	// 1.48: a smaller heap - the collector runs at 50% growth (was 100%) and works harder near 512 MB
	debug.SetGCPercent(gcPercent48)
	debug.SetMemoryLimit(512 << 20)
	if len(os.Args) == 6 && (os.Args[1] == "--compose48" || os.Args[1] == "--queue487") {
		os.Exit(renderJob48(os.Args[2:]))
	}
	if p := settingsPath(); p != "" {
		os.MkdirAll(filepath.Dir(p), 0o755)
		lp := filepath.Join(filepath.Dir(p), "app.log")
		flag := os.O_CREATE | os.O_WRONLY | os.O_APPEND // 1.48: kept across starts (what went wrong last time), cut at 1 MB
		if fi, err := os.Stat(lp); err == nil && fi.Size() > 1<<20 {
			flag |= os.O_TRUNC
		}
		if f, err := os.OpenFile(lp, flag, 0o644); err == nil {
			fmt.Fprintf(f, "\n===== Clipper start %s =====\n", time.Now().Format(time.RFC3339))
			log.SetOutput(f)
		}
		if f, err := os.OpenFile(filepath.Join(filepath.Dir(p), "crash.log"), os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o644); err == nil {
			debug.SetCrashOutput(f, debug.CrashOptions{}) // a fatal error (not a panic) leaves its trace here
		}
	}
	// one window at a time: a second start brings the first one forward
	_, _, merr := pCreateMutexW.Call(0, 1, uintptr(unsafe.Pointer(u16("Clipper_window_single_instance"))))
	if errno, ok := merr.(syscall.Errno); ok && (errno == 183 || errno == 5) { // ERROR_ALREADY_EXISTS; ERROR_ACCESS_DENIED: it runs as administrator
		var h uintptr
		for i := 0; i < 80 && h == 0; i++ { // (it may be starting up itself: started twice in a row)
			if h, _, _ = pFindWindowW.Call(uintptr(unsafe.Pointer(u16("ClipperWindow"))), 0); h == 0 {
				time.Sleep(100 * time.Millisecond)
			}
		}
		if h != 0 {
			pAllowSetFg.Call(^uintptr(0)) // ASFW_ANY: the running one may come to the front
			if files := blendArgs48(os.Args[1:]); len(files) > 0 {
				handPaths48(h, files)
			}
			pPostMessageW.Call(h, wmTray, 0, 0x0203) // as a click on its tray icon: back from the tray, with its entrance
		}
		return
	}
	startClock()
	startMark("main")
	fonts := readFonts()
	seedStarter() // (someone who never had Clipper: starter.go)
	back := bringBack()
	keepSoon() // (the copy is brought up to date a moment later)
	set := loadSettings()
	if freshSetup() {
		set.SetupPending = true
	} else if _, err := os.Stat(libraryPath(settingsPath())); os.IsNotExist(err) {
		// Snapshot the legacy installation before any UI events or automatic scans.
		if err = writeSettings(settingsPath(), set); err != nil {
			log.Print("Settings migration: ", err)
		}
	}
	if set.SetupPending {
		saveSettings(set)
	}
	startMark("settings")
	e := newEngine(nil)
	e.st.loadLast()
	keep := e.st.saveLast
	stateKept.Store(&keep)
	time.AfterFunc(12*time.Second, func() { defer caught48("last state"); keep() })
	u := newUI(e, set)
	if len(back) > 0 {
		u.say("The settings an older Clipper had dropped are back")
	}
	e.st.onFront = bringToFront
	startMark("interface")
	e.start()
	if files := blendArgs48(os.Args[1:]); len(files) > 0 { // (Explorer's menu, with Clipper closed)
		e.Send(append([]string{"blend"}, files...)...)
	}
	startOvPump48(e)                                                           // 1.48: the live overlays, handed to the engine (drawn into the frames on the GPU)
	job48("overlays", func() { time.Sleep(15 * time.Second); burnResume48() }) // (overlays not yet drawn into clips when Clipper last closed)
	runWindow(u, e, fonts)
	exitAll48(u)
}

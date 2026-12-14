//go:build windows

package main

import (
	"log"
	"os"
	"path/filepath"
	"runtime/debug"
	"syscall"
	"unsafe"
)

func main() {
	if p := settingsPath(); p != "" {
		os.MkdirAll(filepath.Dir(p), 0o755)
		if f, err := os.OpenFile(filepath.Join(filepath.Dir(p), "app.log"), os.O_CREATE|os.O_WRONLY|os.O_APPEND|os.O_TRUNC, 0o644); err == nil {
			log.SetOutput(f)
		}
		if f, err := os.OpenFile(filepath.Join(filepath.Dir(p), "crash.log"), os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o644); err == nil {
			debug.SetCrashOutput(f, debug.CrashOptions{}) // a fatal error (not a panic) leaves its trace here
		}
	}
	// one window at a time: a second start brings the first one forward
	_, _, merr := pCreateMutexW.Call(0, 1, uintptr(unsafe.Pointer(u16("Clipper_window_single_instance"))))
	if errno, ok := merr.(syscall.Errno); ok && errno == 183 { // ERROR_ALREADY_EXISTS
		if h, _, _ := pFindWindowW.Call(uintptr(unsafe.Pointer(u16("ClipperWindow"))), 0); h != 0 {
			pAllowSetFg.Call(^uintptr(0))            // ASFW_ANY: the running one may come to the front
			pPostMessageW.Call(h, wmTray, 0, 0x0203) // as a click on its tray icon: back from the tray, with its entrance
		}
		return
	}
	set := loadSettings()
	if freshSetup() {
		set.SetupPending = true
		saveSettings(set)
	}
	e := newEngine(nil)
	u := newUI(e, set)
	e.st.onFront = bringToFront
	e.start()
	runWindow(u, e)
}

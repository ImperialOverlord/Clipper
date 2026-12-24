package main

import (
	"runtime/debug"
	"sync"
	"sync/atomic"
	"time"
)

// webNeeded48: live web overlays only take snapshots while something can use them (set by studioTick)
var webNeeded48 atomic.Bool

// ovEngine48 (1.48): the engine draws the live overlays into the captured frames (clips, recordings and the screen view
// have them as they happen); the app then neither paints them over the screen view nor draws them into clips afterwards
var ovEngine48 atomic.Bool

// histKeep48: seconds of overlay frames kept for clips (the longest clip any game saves, plus a margin; set by studioTick)
var histKeep48 atomic.Int64

func init() { histKeep48.Store(1830) }

// trimMemory488: once the tabs have been still for 2 s, memory the pages you left were using goes back to Windows
var trim488 struct {
	sync.Mutex
	t *time.Timer
}

// trimHidden488: everything unused goes back to Windows now (Go's free memory, then the working set)
var trimHidden488 = func() { go debug.FreeOSMemory() }

func trimMemory488() {
	trim488.Lock()
	defer trim488.Unlock()
	if trim488.t != nil {
		trim488.t.Stop()
	}
	trim488.t = time.AfterFunc(2*time.Second, debug.FreeOSMemory)
}

// webShown48: a live web overlay is on the page the window shows
var webShown48 atomic.Bool

func (u *UI) shows488(what int) {
	if !u.warming {
		u.shown488 |= what
	}
}

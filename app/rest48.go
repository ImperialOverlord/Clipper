package main

// Clipper in the tray with the replay buffer off has nothing to do, so nothing runs: the engine's process is let go (it leaves the clip
// list with the app: src/session.h), the collector's clock stops, and every loop that would look for work waits on a gate instead of a
// timer. The window's own loop then sleeps until Windows has something for it. Whatever needs the engine - the window, the tray's menu, a
// second start - brings it back; what was on screen stays on screen meanwhile.

import (
	"strings"
	"sync"
	"time"
)

// gate: wait returns at once while it's open and sleeps while it's shut - no polling
type gate struct {
	mu sync.Mutex
	c  chan struct{} // nil: open; else closed when it opens
}

var openGate = func() chan struct{} { c := make(chan struct{}); close(c); return c }()

func (g *gate) set(open bool) {
	g.mu.Lock()
	defer g.mu.Unlock()
	if open && g.c != nil {
		close(g.c)
		g.c = nil
	} else if !open && g.c == nil {
		g.c = make(chan struct{})
	}
}

// ch is closed while the gate is open
func (g *gate) ch() <-chan struct{} {
	g.mu.Lock()
	defer g.mu.Unlock()
	if g.c == nil {
		return openGate
	}
	return g.c
}
func (g *gate) wait() { <-g.ch() }

// capturing48: open while there's a buffer or a recording (webNeeded48, for those who wait for it)
var capturing48 = func() *gate { g := &gate{}; g.set(false); return g }()

const (
	restAfter48 = 12 * time.Second // in the tray this long with nothing going on
	restRetry48 = time.Minute      // the engine had something to do: asked again
)

// what the engine is told and says about it (Engine.rest)
const (
	awake48   = int32(iota)
	asked48   // "rest" is on its way
	resting48 // its process is gone, on purpose
)

func (e *Engine) resting() bool { return e.rest.Load() == resting48 }

// setHidden: the window went to the tray (or was minimized), or is back
func (e *Engine) setHidden(on bool) {
	e.hidden.Store(on)
	e.showing.set(!on)
}

// restTick, from the window's loop while it's hidden: true once everything rests, and the loop may sleep until Windows has something.
// quiet: no tray menu, no popup.
func (u *UI) restTick(quiet bool, now time.Time) bool {
	e, r := u.eng, &u.rest
	if e.resting() {
		if !r.on {
			r.on = true
			u.presenceOff()
			restRuntime48(true)
			r.trim = now.Add(1500 * time.Millisecond)
		}
		if !quiet { // (the menu used some memory: given back once it's gone)
			r.trim = now.Add(1500 * time.Millisecond)
			return false
		}
		if !r.trim.IsZero() {
			if now.Before(r.trim) {
				return false
			}
			r.trim = time.Time{}
			restRuntime48(true)
		}
		return true
	}
	if r.on {
		r.on = false
		restRuntime48(false)
	}
	if m := e.st.Misc(); !quiet || webNeeded48.Load() || m.Clip == 1 || m.Rec == 1 || m.Pending == 1 || u.restBusy() {
		r.at = now.Add(restAfter48)
	} else if r.at.IsZero() {
		r.at = now.Add(restAfter48)
	} else if now.After(r.at) && e.rest.CompareAndSwap(awake48, asked48) {
		r.at = now.Add(restRetry48)
		e.Send(restLine48)
	}
	return false
}

// awakeTick: the window shows again
func (u *UI) awakeTick() {
	u.rest.at = time.Time{}
	if u.rest.on {
		u.rest.on = false
		restRuntime48(false)
	}
	u.eng.unrest()
}

const restLine48 = "rest"

// housekeeping48: a command the app gives by itself, and gives again to every new engine - no reason to start one
func housekeeping48(line string) bool {
	op, _, _ := strings.Cut(strings.TrimSuffix(line, "\n"), "\t")
	switch op {
	case "ping", "trim", "away", "focus", "meters", "live", "capview", "page", "ovmap", "layerson", "profile", "profilemax", "profiledirs", "gains",
		"gamesrc", "ffmpeg", "yuv444", "libfolder", "blurdir", "replaykeys", restLine48:
		return true
	}
	return false
}

// restBusy: the app itself is still working on something
func (u *UI) restBusy() bool {
	t := &u.tools
	return t.scan != nil || t.disk != nil || t.renamed != nil || len(u.eng.out) > 0 || jobs48.Load() > 0 || u.eng.links.busy()
}

// restRuntime48: the collector's clock, the memory and the foreground hook, for resting and for waking up (win_windows.go)
var restRuntime48 = func(on bool) {}

// presenceOff: Discord isn't told anything while Clipper rests (nor asked)
func (u *UI) presenceOff() {
	if u.tools.presenceCh == nil || u.tools.presence == (presenceState488{}) {
		return
	}
	u.tools.presence = presenceState488{}
	select {
	case <-u.tools.presenceCh:
	default:
	}
	u.tools.presenceCh <- presenceState488{}
}

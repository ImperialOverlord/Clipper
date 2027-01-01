package main

import (
	"math"
	"slices"
	"time"
)

// The Clips page's open clip in the Library's player: the same picture, sound, speeds, zoom and frame steps. The engine keeps the
// clip's edits (trim, tracks, preview) and shows its own picture only while the timeline is dragged - it is the quicker one at
// jumping about - and until the player has its first frame.
type clipsPlay488 struct {
	ext        bool // the engine was told this player has the clip
	hello      int
	sent       float64 // the position the engine knows
	sentAt     time.Time
	resume     bool   // playing when the timeline was grabbed
	bad        string // a clip this player can't open: the engine shows it as before
	strip      *strip482
	stripPath  string
	mute, open bool
	last       Frame // the picture it was left on, and the clip's: shown at once when the page is back
	lastPath   string
}

func (s *sceneEditor) on(path string) bool {
	return s.loaded && s.target == path && len(s.Layers) > 0
}

// clipsSolo: the open clip is this player's
func (a *appUI) clipsSolo(ed EdState) bool {
	u := a.u
	if u.page != pageClips || u.set.ClipOnly || u.warming || ed.A != 1 || ed.N < 1 || ed.Dur <= 0 || ed.R <= 0 || ed.Path == "" ||
		a.capOn || a.preview || u.set.ShowPreview || a.clipPlay.bad == ed.Path || a.inlineLive() || u.eng.hidden.Load() {
		return false
	}
	// (the clip being exported: its file is let go - it may be deleted once it's done)
	it, run := a.running()
	return !run || it.ID != ed.ID && !(it.Blur == 0 && u.set.InlineLive == "yes")
}

func (a *appUI) clipExt(on bool) {
	p := &a.clipPlay
	if h := a.u.eng.st.Hellos(); h != p.hello { // (a new engine knows nothing)
		p.hello, p.ext, p.sent = h, false, -1
	}
	if on != p.ext {
		p.ext = on
		a.u.eng.Send("edext", itoa(int(b2f(on))))
	}
}

// clipsKeep: the filmstrip outlives its player (the blur preview's two views and back)
func (a *appUI) clipsKeep() {
	v := &a.watch
	if v.strip == nil {
		return
	}
	for i := range v.strip.pix {
		if v.strip.pix[i].Load() == nil {
			return
		}
	}
	a.clipPlay.strip, a.clipPlay.stripPath = v.strip, v.path
}

func (a *appUI) clipsOpen(ed EdState) {
	v, p := &a.watch, &a.clipPlay
	if v.clips && v.path == ed.Path {
		return
	}
	a.closeWatch()
	master488.Store(int32(clampI(a.u.set.MasterVol, 0, 200)))
	pos := float64(ed.Pos) / ed.R
	*v = watch482{clips: true, path: ed.Path, items: []string{ed.Path}, speed: a.clipSpeed(), mute: p.mute, mixes: map[string]*levels483{}, duration: ed.Dur, hi: ed.Dur}
	if p.strip != nil && p.stripPath == ed.Path {
		v.strip, v.stopStrip = p.strip, func() {}
	}
	p.sent = pos
	if u := a.u; u.pfx != nil || u.t-a.lastSwitch < .15 { // (pages are changing: nothing's started for one that may be left again in a moment)
		v.run = &watchRun482{cancel: func() {}, pos: pos, began: time.Now(), clk: newClock488(v.speed)}
		if p.lastPath == ed.Path {
			v.run.frame = p.last
		}
		v.parked, v.paused, v.pos, v.from = true, true, pos, pos
		u.busy = true
		return
	}
	a.clipsStart(pos, ed.R)
}

func (a *appUI) clipsStart(pos, rate float64) {
	v := &a.watch
	a.seekWatch(max(0, pos-.2/rate), true)
	v.pos = pos
}

// clipsLeave: another page: the engine knows where the clip was, and its picture is there as soon as you're back
func (a *appUI) clipsLeave() {
	v, p := &a.watch, &a.clipPlay
	if !v.clips || v.run == nil {
		return
	}
	v.run.mu.Lock()
	pos, f := v.pos, v.run.frame
	if !v.paused {
		pos = v.run.pos
	}
	v.run.mu.Unlock()
	if f.W == 0 {
		f = v.held
	}
	if f.W > 0 && !v.parked {
		f.Pix = slices.Clone(f.Pix)
		p.last, p.lastPath = f, v.path
	}
	a.u.eng.Send("edpos", fmtF(pos, 6))
}

// clipsView draws the open clip; false: the engine's view does (nothing open, an export, the blur preview's two views)
func (a *appUI) clipsView(c *mCanvas, r rect, ed EdState) bool {
	u := a.u
	v, p := &a.watch, &a.clipPlay
	if !a.clipsSolo(ed) {
		if u.rec && !u.warming {
			if v.clips {
				pos := v.pos
				a.closeWatch()
				if ed.A == 1 {
					u.eng.Send("edpos", fmtF(pos, 6))
				}
			}
			a.clipExt(false)
		}
		return false
	}
	if u.rec {
		if p.bad != "" && p.bad != ed.Path {
			p.bad = ""
		}
		a.clipsOpen(ed)
		if v.parked && u.pfx == nil && u.t-a.lastSwitch >= .15 {
			a.clipsStart(v.pos, ed.R)
		} else if v.parked {
			u.busy = true
		}
	}
	if !v.clips || v.run == nil {
		return false
	}
	a.watchState()
	v.run.mu.Lock()
	err, has := v.run.err, v.run.frame.W > 0
	v.run.mu.Unlock()
	has = has || v.held.W > 0
	if u.rec {
		if err != "" && !has {
			p.bad = ed.Path
			a.closeWatch()
			a.clipExt(false)
			u.changed, u.busy = true, true
			return false
		}
		v.duration = ed.Dur
		v.lo, v.hi = a.trimOf(ed)
		if v.levels != nil && len(v.levels.gain) == len(ed.Tr) { // (heard as it will be exported)
			for i, t := range ed.Tr {
				g := t.Gain
				if g == 0 {
					g = 100
				}
				if t.M != 0 {
					g = 0
				}
				v.levels.gain[i].Store(int32(g))
				v.levels.late[i].Store(int32(t.La))
				v.levels.mono[i].Store(t.Mo == 1)
			}
		}
		if a.cfg != nil && a.cfg.open && !v.paused {
			a.toggleWatch()
		}
		a.clipExt(has && !a.seekHeld)
	}
	var alt *Frame
	if a.seekHeld || !has {
		if !a.scrub.on {
			a.scrub.begin(math.Inf(1))
		}
		want := v.pos
		if a.seekHeld {
			want = a.seekT
		}
		alt = a.scrub.pick(u.eng.FrameOf(0, ed.ID, int(r.w), int(r.h)), want)
	} else if u.rec {
		a.scrub = scrub18{}
	}
	a.watchPicture(c, r, alt)
	if u.rec && v.paused && !a.seekHeld && p.ext && math.Abs(v.pos-p.sent) > 1e-6 && time.Since(p.sentAt) > 60*time.Millisecond {
		p.sent, p.sentAt = v.pos, time.Now()
		u.eng.Send("edpos", fmtF(v.pos, 6))
	}
	return true
}

func (a *appUI) clipsPlaying() bool {
	return a.watch.clips && (!a.watch.paused || a.seekHeld && a.clipPlay.resume)
}
func (a *appUI) clipsPos() float64  { return a.watch.pos }
func (a *appUI) clipsZoom() float64 { return a.watch.zoom.level() }

// clipsSync: the engine is at the shown frame (before something that goes by its position)
func (a *appUI) clipsSync() {
	if v := &a.watch; v.clips {
		if !v.paused {
			a.toggleWatch()
		}
		a.clipPlay.sent = v.pos
		a.u.eng.Send("edpos", fmtF(v.pos, 6))
	}
}

func (a *appUI) clipsToggle() { a.toggleWatch() }
func (a *appUI) clipsStep(d int) {
	a.frameStep488(d)
}

// clipsSeek: to a moment (on a frame of the clip), playing on or standing still
func (a *appUI) clipsSeek(t, rate float64, play bool) {
	v := &a.watch
	n := math.Round(clampF(t, 0, max(0, v.duration-1/rate)) * rate)
	a.seekWatch(max(0, (n-.2)/rate), !play)
	v.pos, v.put = n/rate, n/rate
}

// clipsGrab / clipsDrop: the timeline is dragged - the engine's picture follows it - and let go
func (a *appUI) clipsGrab() {
	v := &a.watch
	a.clipPlay.resume = !v.paused
	a.pauseWatch()
	a.stepDrop()
	a.clipExt(false)
}
func (a *appUI) clipsDrop(t, rate float64) {
	a.clipsSeek(t, rate, a.clipPlay.resume)
	a.watch.held = Frame{} // (the engine's picture of this very spot stays until the player has it)
	a.clipPlay.sent = a.watch.pos
}
func (a *appUI) clipsSpeed(x float64) { a.watchSpeed(x) }
func (a *appUI) clipsMuted() bool     { return a.clipPlay.mute }
func (a *appUI) clipsMute() {
	a.clipPlay.mute = !a.clipPlay.mute
	a.watch.mute = a.clipPlay.mute
	if a.watch.levels != nil {
		a.watch.levels.muted.Store(a.watch.mute)
	}
	a.u.changed = true
}

// clipsStrip draws the clip's filmstrip; false: there's none (yet)
func (a *appUI) clipsStrip(c *mCanvas, r rect, path string) (uint64, bool) {
	s, bars, src := a.watch.strip, a.watch.bars, a.watch.src
	if !a.watch.clips || a.watch.path != path {
		s, bars = nil, bars488{}
		if a.clipPlay.stripPath == path {
			s = a.clipPlay.strip
		}
	}
	if s == nil {
		return 0, false
	}
	h := newH().f(float64(bars.l), float64(bars.t))
	for i := range s.pix {
		f := s.pix[i].Load()
		h.f(b2f(f != nil))
		if f != nil && c != nil && !c.NoDraw {
			f = s.clean(i, f, bars, src)
			blitScaledFast(c, &glassPiece{w: f.W, h: f.H, px: f.Pix}, r.x+float64(i)*r.w/10, r.y, r.w/10, r.h, 1)
		}
	}
	return h.h, true
}

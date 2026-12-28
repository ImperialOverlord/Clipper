package main

// The interface toolkit: immediate-mode widgets drawn by the software renderer, with two passes per frame.
// The first pass only lays out, handles input and notes each widget's look (a hash); the second paints, and
// only where something's look changed. So a still window costs nothing, a hover repaints one button, and a
// burst of clicks is handled one click per pass with none dropped.

import (
	"bytes"
	"fmt"
	"hash/fnv"
	"math"
	"runtime"
	"runtime/debug"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
	"unicode/utf8"
)

const (
	pageClips = iota
	pageLive
	pageLibrary
	pageRecording
	pageThemes
	pageSettings
	pageHome // 1.48: Home as its own tab beside Clips (Noob mode's Home is the Clips tab)
	numPages
)

// onHome: the Home page is showing (its own tab, or Noob mode's Clips tab)
func (u *UI) onHome() bool {
	return u.page == pageHome || u.set.ClipOnly && u.page == pageClips
}

type rect struct{ x, y, w, h float64 }

func (r rect) has(x, y float64) bool { return x >= r.x && y >= r.y && x < r.x+r.w && y < r.y+r.h }
func (r rect) inter(o rect) bool {
	return r.x < o.x+o.w && o.x < r.x+r.w && r.y < o.y+o.h && o.y < r.y+r.h
}
func (r rect) union(o rect) rect {
	if r.w <= 0 || r.h <= 0 {
		return o
	}
	if o.w <= 0 || o.h <= 0 {
		return r
	}
	x0, y0 := math.Min(r.x, o.x), math.Min(r.y, o.y)
	x1, y1 := math.Max(r.x+r.w, o.x+o.w), math.Max(r.y+r.h, o.y+o.h)
	return rect{x0, y0, x1 - x0, y1 - y0}
}
func (r rect) inset(d float64) rect { return rect{r.x + d, r.y + d, r.w - 2*d, r.h - 2*d} }
func (r rect) cy() float64          { return r.y + r.h/2 }
func (r rect) cx() float64          { return r.x + r.w/2 }

type evKind int

const (
	evMove evKind = iota
	evDown
	evUp
	evWheel
	evKey
	evChar
	evDbl
	evLeave
)

type event struct {
	k    evKind
	x, y float64
	btn  int
	d    float64
	vk   uintptr
	mods uintptr // 1 ctrl, 2 shift, 4 alt
	r    rune
}

type hit struct {
	id     string
	r      rect
	hand   bool
	scroll string
	tip    string
}

type item struct {
	id        string
	r         rect
	h         uint64
	glass     bool
	liveField bool
	m         float64 // glass: how far around it it reads what's behind (bend + frost)
}

type scroller struct {
	pos, target, max float64
	v                float64
	drag             bool
	grabY, grabPos   float64
}

// popup: the glass menu (dropdown lists and the right-click menu)
type popup struct {
	id                                string
	r                                 rect // the dropdown button (zero for a right-click menu)
	at                                mPt  // a right-click menu: where
	opts                              []string
	sel                               int // the ticked choice (-1: none)
	pick                              func(i int)
	speed                             float64 // 2.2 for dropdowns (GlassDropdown), 1 for menus
	t0                                float64
	closing                           bool
	ct0, cop                          float64
	fire                              int // the chosen item: the menu waits, fades, then acts
	ft0                               float64
	glow                              rowGlow // the highlight, in rows
	intro                             clickFx
	click                             clickFx
	clickRow                          int
	started                           bool
	scroll                            float64 // target, in rows
	scrollPos, scrollFrom, scrollTime float64
	dragThumb                         bool
	thumbGrab                         float64
	box                               rect // the body, as last drawn
	// 1.48 compositor: the menu is a cached layer laid over the shown frame, so its motion never repaints the page
	cOp, cSc, cDy    float64 // this frame's opacity, scale and lift
	cBox             rect    // the body at rest
	lx, ly, lw, lh   int     // the layer's place and size at rest
	lHash, drawnHash uint64  // what the layer should show / shows
	glassT           float64 // when its glass was last sampled
	layerOK          bool
	layer            []byte
	canvas           mCanvas
	surface          []byte
	surfaceBox       rect
	surfaceGen       uint64
	surfaceScale     float64
	sampledBackdrop
	shadow []byte
	lens   *glassPiece
}

type textEdit struct {
	id            string
	text          []rune
	caret, anchor int
	numeric       bool
	commit        func(string)
	blink         float64
}

type UI struct {
	rest struct { // rest48.go
		on       bool
		at, trim time.Time
	}
	shown488      int         // what the page has on it, so only that is kept up to date: level meters (1), the buffer's memory (2), a live web overlay (4)
	waking488     atomic.Bool // 1.48: a countdown dialog wakes the window to tick
	tools         studioState
	feedbackGlass [4]fieldGlass
	setup         int
	modal         modalTransition
	guideBar      navDock
	startupDone   atomic.Bool
	previewEffect func(int, bool)
	setupError    string
	questions     chan *question
	dialog        *question
	s             float64
	W, H          int
	fontR, fontB  *ttFont
	set           Settings
	gv            glassVars
	accent        mCol
	eng           *Engine
	// input
	mx, my     float64
	down       bool
	events     []event
	ev         *event
	hot, act   string
	clicked    string
	rclicked   string
	dbl        string
	hotScroll  string
	focusKey   *event
	hits       []hit
	prevHits   []hit
	cursorHand bool
	cfgComp    bool // the last frame was composed by the config window
	cursorKind int  // a resize edge under the pointer: 1 left-right, 2 up-down, 3 and 4 the diagonals
	// paint tracking
	flatRows                      bool
	settingsView                  rect
	settingsStart, settingsEnd    int
	settingsOffset, paintedOffset int
	shifted                       bool // the last paint moved the rows instead of drawing them
	items                         []item
	prevItems                     map[string]item
	full                          bool
	staticGen                     uint64
	rec                           bool
	changed                       bool
	busy                          bool
	// state
	anim                     map[string]float64
	animF                    map[string]uint64 // the frame each eased value last moved in (several layout passes per frame move it once)
	frameNo                  uint64
	overlayGrab              bool // the floating config is being dragged or resized: nothing under it presses
	ambient                  bool // only slow ambient motion (the recording light): a lower frame rate is plenty
	resizing                 bool // the window is being resized: glass in its quick form until it stops
	frameStart               time.Time
	glassSpent               time.Duration // time spent on new glass this frame
	redo                     []rect        // repaint these next frame (glass that got its quick form)
	twCache                  map[twKey]float64
	fitCache                 map[fitKey]string
	scroll                   map[string]*scroller
	pop                      *popup
	edit                     *textEdit
	capture                  string // a hotkey box waiting for keys
	captureFn                func(code int)
	tipID                    string
	tipStart                 time.Time
	tipText                  string
	tipX, tipY               float64     // where the pointer rested: it stays there
	tipTimer                 *time.Timer // wakes the window when it's due
	tipAt                    [2]float64
	toast                    string
	toastT                   float64
	boxSuffix                string // the next textBox looks like a button, with this after what's typed
	overs                    []rect // what the last frame drew over the page (covered488)
	t, dt                    float64
	page                     int
	pageT                    float64
	bg                       []byte
	bgW, bgH                 int
	bgKey                    string
	lastInput                time.Time
	ui                       *appUI // the pages
	onTheme                  func()
	placeholder              string   // the next text box's hint when empty
	back                     *mCanvas // the UI paints here; the window gets what changed (or a transition's mix)
	win                      *mCanvas
	tweens                   map[string]*tween
	ripples                  map[string][]ripple
	pfx                      *pageIntro
	swb                      swBuffers
	intro                    *introFx
	fxs                      map[string]*clickFx
	strs                     map[string]string
	pieceRec                 bool
	pieces                   []piece
	noPiece                  int
	bleed                    float64 // the next scroll area may draw this far past its sides (glows, up to its panel's edge)
	glowIn                   *rect   // the panel (20 px corners) a switch's glow stays inside
	hclip                    *rect   // hits are kept inside this (a scroll area's view)
	cardRefH                 float64 // > 0: the next card is drawn stretched from one this tall
	flatGlass                int     // glass in its plain look (long lists of it)
	frozen                   frozen488
	clipIdx                  clipIndex488
	iconCh                   chan colorFound488
	iconTried                map[string]bool
	noBudget                 int    // glass is always drawn in full (pictures taken once)
	opaque                   []rect // parts of the window something opaque covers whole (the video views)
	revealing                int    // drawing rows that are unrolling (their glass is never rendered then)
	picker                   *colorPicker
	winMin, winMax, winClose func()           // (Windows) the title bar's buttons
	reshown                  bool             // back from minimized or the tray: the engine is told the page again
	autoStart                func() bool      // (Windows) is Clipper started with Windows
	setAutoStart             func(bool, bool) // on/off, and whether it opens into the tray
	openFolder               func(string)
	isMax                    func() bool
	ctrlHeld                 func() bool // (Windows) Ctrl is down and the window is in front
	grab                     bool        // drawGlass hands its piece back instead of drawing it
	grabbed, reuseGlass      *glassPiece
	popPass                  bool    // composePopup is drawing the menu's layer
	trimmed                  bool    // idleTrim488 has run for this still spell
	popShown                 rect    // where the menu was last laid over the shown frame
	popKey                   uint64  // its opacity, scale and place then
	gsq                      rect    // a squished button: its full box (the glass is cached at that size)
	glassDY                  float64 // inside a scroll area: its offset (glass is cached by where it sits in the content)
	wipe                     *wipeFx
	fxEnd                    bool
	paintClip                [4]int          // the region being repainted
	warm                     map[string]bool // pages whose cards and glass are already drawn for this size and theme
	scratch                  *mCanvas
	warming                  bool
	warmAgain                bool
}

func newUI(e *Engine, set Settings) *UI {
	u := &UI{questions: make(chan *question, 1), s: 1, eng: e, set: set, anim: map[string]float64{}, animF: map[string]uint64{}, scroll: map[string]*scroller{}, prevItems: map[string]item{}, full: true,
		twCache: map[twKey]float64{}, fitCache: map[fitKey]string{}, tweens: map[string]*tween{}, ripples: map[string][]ripple{}, fxs: map[string]*clickFx{}, strs: map[string]string{}}
	e.links.auto.Store(set.AutoLink)
	e.links.pomfAll.Store(set.PomfAll)
	e.links.legacy.Store(set.LegacyLinks)
	u.page = set.Page
	if u.page < 0 || u.page >= numPages {
		u.page = pageClips
	}
	u.pageT = 1
	u.applyTheme()
	u.ui = newAppUI(u)
	return u
}

func (u *UI) applyTheme() {
	T = themes[u.baseKey(u.set.Theme)]
	if T == nil {
		T = themes["liquid_blue"]
	}
	u.accent = T.brand
	themeDef := false
	if wi := loadWall(u.set.Glass.Wallpaper); wi != nil && u.set.Glass.AccentAuto { // "From wallpaper"
		setAccent(true, wi.accent)
	} else if !u.set.Glass.AccentAuto {
		setAccent(true, hx(u.set.Glass.AccentCustom))
	} else if a := themeAccent[u.baseKey(u.set.Theme)]; a != "" { // the theme's own accent, used like a picked one
		setAccent(true, hx(a))
		themeDef = true
	} else {
		setAccent(false, T.brand)
	}
	if accCustom {
		u.accent = accRaw // highlights and marks: the accent's colour (white: the text colour, nothing tinted)
		if accK < .15 {
			u.accent = T.text
		}
	}
	u.gv = u.set.Glass.vars(T.brand)
	if accCustom {
		g := mixC(accRaw, c8(255, 255, 255, 255), 0)
		if themeDef { // a theme's own accent tints its glass gently (picked by hand, it's as strong as intended)
			g = mixC(accRaw, c8(255, 255, 255, 255), .5)
		}
		u.gv = u.set.Glass.vars(hx(hexOf(g.R, g.G, g.B)))
	}
	u.staticGen++
	u.full = true
	u.bgKey = ""
	if u.onTheme != nil {
		u.onTheme()
	}
}

func (u *UI) save() { saveSettings(u.settingsSnapshot()) }
func (u *UI) settingsSnapshot() Settings {
	u.stashGlass() // (the glass being edited belongs to this theme, or to every theme)
	s := u.set
	s.PastFolders = append([]string(nil), s.PastFolders...)
	s.Profiles = append([]gameProfile(nil), s.Profiles...)
	s.Gains = append([]deviceGain(nil), s.Gains...)
	s.Custom = append([]CustomTheme(nil), u.set.Custom...)
	s.ThemeGlass = map[string]GlassSettings{}
	for k, v := range u.set.ThemeGlass {
		s.ThemeGlass[k] = v
	}
	u.stashSwitch() // (and so with the page switch)
	sw := *u.sw()
	s.PageSwitch, s.SharedSwitch = &sw, u.set.SharedSwitch
	s.ThemeSwitch = map[string]SwitchSettings{}
	for k, v := range u.set.ThemeSwitch {
		s.ThemeSwitch[k] = v
	}
	return s
}

// ---- the frame
// frame: input -> layout -> repaint what changed. Returns the parts of the window to show (nil: nothing changed).
func (u *UI) frame(c *mCanvas, dt float64) []rect {
	d := u.frameBase(c, dt)
	if d == nil && u.pop == nil && u.popShown.w == 0 {
		return nil
	}
	if len(d) == 1 && d[0].w >= float64(u.W) && d[0].h >= float64(u.H) {
		u.popShown, u.popKey = rect{}, 0 // (the whole page was just shown: the menu goes on afresh)
	}
	return u.composePopup(c, d)
}

func (u *UI) frameBase(c *mCanvas, dt float64) []rect {
	u.ui.watchTick()
	u.eng.links.mu.Lock()
	if msg := u.eng.links.notice; msg != "" {
		u.say(msg)
		u.eng.links.notice = ""
	}
	u.eng.links.mu.Unlock()
	u.dt = dt
	u.t += dt
	u.busy = false
	u.ambient = false
	u.frameNo++
	u.frameStart = time.Now()
	u.glassSpent = 0
	win := c
	u.win = win
	if u.W != c.W || u.H != c.H || u.back == nil {
		u.W, u.H = c.W, c.H
		u.full = true
		u.staticGen++
		var buf []byte // reuse the old buffer when it's big enough (no clearing: every pixel is repainted)
		if u.back != nil && cap(u.back.Pix) >= c.W*c.H*4 {
			buf = u.back.Pix[:c.W*c.H*4]
		} else {
			buf = make([]byte, c.W*c.H*4)
		}
		u.back = newCanvas(c.W, c.H, buf)
		u.modal = modalTransition{}
		u.guideBar.ready = false
		u.pfx, u.wipe = nil, nil // a resize ends a transition at once
	}
	c = u.back
	u.ensureBG()
	// one pass per input event, so a fast burst of clicks never loses one
	evs := u.previewEvents(u.events)
	u.events = nil
	n := 0
	for i := range evs {
		e := evs[i]
		if e.k == evMove && i+1 < len(evs) && evs[i+1].k == evMove {
			continue // only the last of a run of moves matters
		}
		u.handle(e)
		u.layout(c)
		n++
		if u.ui.pv.on { // (that press began a preview: what came after it is dropped)
			break
		}
	}
	if n == 0 {
		u.layout(c)
	}
	if u.changed { // a click changed what's shown: lay out again so the paint matches
		u.changed = false
		u.layout(c)
	}
	u.prepareModal()
	dirty := u.paint(c)
	if !u.busy && len(dirty) == 0 && u.pfx == nil && u.wipe == nil && u.intro == nil && time.Since(u.lastInput) > 700*time.Millisecond {
		u.warmUp()
	}
	all := []rect{{0, 0, float64(u.W), float64(u.H)}}
	if u.modal.animating {
		// Give dialogs priority over any entrance already in flight.
		if !u.modal.closing {
			u.intro = nil
			u.pfx = nil
		}
		if u.composeModal(win, len(dirty) != 0) {
			return all
		}
	}
	if u.cfgComp && (u.wipe != nil || u.pfx != nil || u.intro != nil || u.fxEnd) && u.ui.cfg != nil {
		u.ui.cfg.lastComposeOK = false
	}
	if u.wipe != nil {
		u.composeWipe(win)
		u.busy = true
		return all
	}
	if u.pfx != nil {
		u.composePage(win, dirty)
		u.busy = true
		if u.intro != nil {
			u.intro = nil
		}
		return all
	}
	if u.intro != nil {
		if u.composeIntro(win) {
			u.busy = true
			return all
		}
		copy(win.Pix, c.Pix)
		return all
	}
	if u.fxEnd {
		u.fxEnd = false
		copy(win.Pix, c.Pix)
		return all
	}
	if u.ui.cfgComposing() { // the config window opening, closing or moving: composed over the page
		region := u.ui.cfgCompose(win)
		u.busy = true
		u.cfgComp = true
		if region.w < 0 {
			return nil
		}
		if region.w > 0 {
			all[0] = region
		}
		return all
	}
	if u.cfgComp { // (and back to the normal repaint: the whole frame once)
		u.cfgComp = false
		if u.ui.cfg != nil {
			u.ui.cfg.lastComposeOK = false // (the shown frame is the page again: the next compose starts whole)
		}
		copy(win.Pix, c.Pix)
		return all
	}
	u.copyRegions(win, c, dirty)
	return dirty
}
func (u *UI) copyRegions(win, c *mCanvas, dirty []rect) {
	for _, d := range dirty {
		x0, y0 := int(d.x), int(d.y)
		x1, y1 := min(int(d.x+d.w), u.W), min(int(d.y+d.h), u.H)
		for y := y0; y < y1; y++ {
			o := (y*u.W + x0) * 4
			copy(win.Pix[o:o+(x1-x0)*4], c.Pix[o:o+(x1-x0)*4])
		}
	}
}

func (u *UI) layout(c *mCanvas) {
	u.modal.next = modalBounds{}
	u.rec = true
	c.NoDraw = true
	c.resetClip()
	u.hclip, u.glassDY, u.bleed, u.glowIn = nil, 0, 0, nil // (a draw that stopped part way - a recovered panic - can't leave hits clipped)
	u.settingsView = rect{}
	u.items = u.items[:0]
	u.opaque = u.opaque[:0]
	u.hits = u.hits[:0]
	u.cursorHand = false
	if !u.frozen.on(u) {
		if !u.warming {
			u.shown488 = 0
		}
		u.ui.draw(c)
	}
	u.drawOverlays(c)
	if !u.warming {
		webShown48.Store(u.shown488&4 != 0)
	}
	c.NoDraw = false
	u.rec = false
	u.prevHits = append(u.prevHits[:0], u.hits...)
	u.clicked, u.rclicked, u.dbl = "", "", ""
	u.ev = nil
	// tooltips: after a still moment over something that has one
	if h := u.hitAt(u.mx, u.my); h != nil && h.tip != "" && !u.down && (u.pop == nil || u.pop.closing) {
		if u.tipID != h.id || !u.tipDue() && math.Hypot(u.mx-u.tipX, u.my-u.tipY) > 3*u.s {
			u.tipID, u.tipStart, u.tipText, u.tipX, u.tipY = h.id, time.Now(), h.tip, u.mx, u.my
			if u.eng.wake != nil { // (nothing runs meanwhile: the window used to draw every refresh until a tip was due)
				if u.tipTimer == nil {
					u.tipTimer = time.AfterFunc(tipDelay+10*time.Millisecond, u.eng.wake)
				} else {
					u.tipTimer.Reset(tipDelay + 10*time.Millisecond)
				}
			}
		}
	} else {
		u.tipID = ""
	}
	u.cursorHand = func() bool { h := u.hitAt(u.mx, u.my); return h != nil && h.hand }()
	u.cursorKind = 0
	rid := u.act
	if !u.down {
		if h := u.hitAt(u.mx, u.my); h != nil {
			rid = h.id
		}
	}
	if strings.HasPrefix(rid, "cfg:rs:") {
		f, _ := strconv.Atoi(rid[7:])
		switch f {
		case 1, 2:
			u.cursorKind = 1
		case 4, 8:
			u.cursorKind = 2
		case 5, 10:
			u.cursorKind = 3
		case 6, 9:
			u.cursorKind = 4
		}
	}
}

// Slide already composited rows only over a vertically invariant background.
// Live backdrops, overlays and transitions always take the normal render path.
func (u *UI) shiftSettings(c *mCanvas) (rect, rect) {
	r := u.settingsView
	u.shifted = false
	dy := u.paintedOffset - u.settingsOffset
	if !u.flatRows || dy == 0 || r.w <= 0 || u.full || u.resizing || len(u.redo) > 0 ||
		u.pfx != nil || u.wipe != nil || u.intro != nil || u.setup != 0 || u.dialog != nil ||
		u.pop != nil || u.picker != nil || u.ui.cfgOpen() || u.ui.askLive || u.toastT > 0 ||
		u.tipDue() || len(u.items) != len(u.prevItems) {
		return rect{}, rect{}
	}
	l, e := r.x+r.w, r.x // from the leftmost to the rightmost thing on the page, with an edge's softness
	for _, it := range u.items[u.settingsStart:u.settingsEnd] {
		l, e = math.Min(l, it.r.x-2), math.Max(e, it.r.x+it.r.w+2)
	}
	l, e = math.Floor(math.Max(l, r.x)), math.Ceil(math.Min(e, r.x+r.w))
	if e <= l {
		return rect{}, rect{}
	}
	r.x, r.w = l, e-l
	x0, x1 := int(l), int(e)
	y0, y1 := int(math.Floor(r.y)), int(math.Ceil(r.y+r.h))
	if x0 < 0 || x1 > c.W || y0 < 0 || y1 > c.H || max(dy, -dy) >= y1-y0 {
		return rect{}, rect{}
	}
	for i, it := range u.items {
		p, ok := u.prevItems[it.id]
		if !ok {
			return rect{}, rect{}
		}
		if i < u.settingsStart || i >= u.settingsEnd {
			if it.id != "hdr:buf" && (it.r.inter(r) || p.r.inter(r)) {
				return rect{}, rect{}
			}
		} else if math.Abs(p.r.y+float64(dy)-it.r.y) > .001 {
			return rect{}, rect{}
		}
	}
	stride := c.W * 4
	lo, hi := y0+max(0, dy), y1+min(0, dy)
	for n := 0; n < hi-lo; n++ {
		y := lo + n
		if dy > 0 {
			y = hi - 1 - n
		}
		off := y * stride
		copy(c.Pix[off+x0*4:off+x1*4], c.Pix[off-dy*stride+x0*4:off-dy*stride+x1*4])
	}
	for _, it := range u.items[u.settingsStart:u.settingsEnd] {
		p := u.prevItems[it.id]
		p.r.y = it.r.y
		u.prevItems[it.id] = p
	}
	u.shifted = true
	edge := rect{r.x, float64(hi), r.w, float64(y1 - hi)}
	if dy > 0 {
		edge.y, edge.h = float64(y0), float64(dy)
	}
	return rect{float64(x0), float64(lo), float64(x1 - x0), float64(hi - lo)}, edge
}

func (u *UI) paint(c *mCanvas) []rect {
	moved, edge := u.shiftSettings(c)
	u.paintedOffset = u.settingsOffset
	dirty := u.redo
	if moved.w > 0 {
		dirty = append(dirty, edge)
		// Repaint the opposite boundary too. Clipped controls sample a changing lens margin.
		y := moved.y
		if edge.y < moved.y {
			y += moved.h - 24*u.s
		}
		margin := rect{moved.x, y, moved.w, 24 * u.s}
		for _, it := range u.items[u.settingsStart:u.settingsEnd] {
			if it.liveField && it.r.inter(margin) {
				dirty = append(dirty, it.r)
				break
			}
		}
	}
	u.redo = nil
	seen := make(map[string]bool, len(u.items))
	if !u.full {
		for _, it := range u.items {
			seen[it.id] = true
			if p, ok := u.prevItems[it.id]; !ok {
				dirty = append(dirty, it.r)
			} else if p.h != it.h || p.r != it.r {
				dirty = append(dirty, it.r, p.r)
				if debugDirty {
					println("dirty:", it.id)
				}
			}
		}
		for id, p := range u.prevItems {
			if !seen[id] {
				dirty = append(dirty, p.r)
			}
		}
	}
	clear(u.prevItems)
	for _, it := range u.items {
		u.prevItems[it.id] = it
	}
	win := rect{0, 0, float64(u.W), float64(u.H)}
	if u.full {
		dirty = []rect{win}
		u.full = false
	}
	if len(dirty) == 0 {
		return nil
	}
	// glass reads what's behind it: any glass a change touches is repainted whole, with room for its frost
	for i := range dirty {
		for k := 0; k < 2; k++ {
			for _, it := range u.items {
				if it.glass && it.r.inter(dirty[i]) {
					m := it.m
					dirty[i] = dirty[i].union(rect{it.r.x - m, it.r.y - m, it.r.w + 2*m, it.r.h + 2*m})
				}
			}
		}
	}
	// overlapping pieces merge; many pieces (or most of their box) become one box
	rects := dirty
	for pass := 0; pass < 3; pass++ {
		var mg []rect
		for _, r := range rects {
			done := false
			for j := range mg {
				if mg[j].inter(r) {
					mg[j] = mg[j].union(r)
					done = true
					break
				}
			}
			if !done {
				mg = append(mg, r)
			}
		}
		rects = mg
	}
	var box rect
	area := 0.0
	for _, r := range rects {
		box = box.union(r)
		area += r.w * r.h
	}
	if len(rects) > 6 || area > box.w*box.h*.6 {
		rects = []rect{box}
	}
	var shown []rect
	for _, r := range rects {
		r = clipRect(rect{math.Floor(r.x - 2), math.Floor(r.y - 2), math.Ceil(r.w + 4), math.Ceil(r.h + 4)}, win)
		if r.w <= 0 || r.h <= 0 {
			continue
		}
		frozen := u.frozen.on(u)
		if frozen {
			u.frozen.restore(c, r)
		} else {
			u.restoreBG(c, r)
		}
		c.setClip(r.x, r.y, r.x+r.w, r.y+r.h)
		u.paintClip = c.clip
		if !frozen {
			u.ui.draw(c)
		}
		u.drawOverlays(c)
		c.resetClip()
		shown = append(shown, r)
	}
	if moved.w > 0 {
		shown = append(shown, moved)
	}
	return shown
}

func clipRect(r, b rect) rect {
	x0, y0 := math.Max(r.x, b.x), math.Max(r.y, b.y)
	x1, y1 := math.Min(r.x+r.w, b.x+b.w), math.Min(r.y+r.h, b.y+b.h)
	return rect{x0, y0, math.Max(0, x1-x0), math.Max(0, y1-y0)}
}

// the backdrop, cached per size and theme
func (u *UI) ensureBG() {
	g := u.set.Glass
	grain := g.Grain
	if u.resizing { // the grain comes back when the resize ends
		grain = 0
	}
	key := T.key + "|" + itoa(u.W) + "x" + itoa(u.H) + "|" + ftoa(grain) + ftoa(g.Dim) + g.Tint + ftoa(g.TintAmt) + "|" + g.Wallpaper + ftoa(g.Blur)
	if key == u.bgKey && u.bg != nil {
		return
	}
	tint := hx(g.Tint)
	wblur := g.Blur * u.s
	if u.resizing {
		wblur = 0
	}
	u.bg = paintBackdrop(u.W, u.H, grain, g.Dim, tint, g.TintAmt, u.bg, loadWall(g.Wallpaper), wblur)
	stride := u.W * 4
	u.flatRows = bytes.Equal(u.bg[stride:], u.bg[:len(u.bg)-stride])
	u.bgW, u.bgH, u.bgKey = u.W, u.H, key
	u.full = true
	u.staticGen++
}

func (u *UI) restoreBG(c *mCanvas, r rect) {
	x0, y0 := int(r.x), int(r.y)
	x1, y1 := min(int(r.x+r.w), u.W), min(int(r.y+r.h), u.H)
	for y := y0; y < y1; y++ {
		o := (y*u.W + x0) * 4
		a, b := x0, x1
		for _, op := range u.opaque { // what an opaque view covers anyway is left alone (a playing clip repaints only that)
			if float64(y) >= op.y && float64(y)+1 <= op.y+op.h {
				oa, ob := int(math.Ceil(op.x)), int(math.Floor(op.x+op.w))
				if oa <= a && ob >= b {
					a = b
				} else if oa <= a && ob > a {
					a = ob
				} else if ob >= b && oa < b {
					b = oa
				}
			}
		}
		if b > a {
			copy(c.Pix[o+(a-x0)*4:o+(b-x0)*4], u.bg[(y*u.W+a)*4:(y*u.W+b)*4])
		}
	}
}

// ---- marks and hits
var debugDirty bool

type hasher struct{ h uint64 }

func newH() *hasher { return &hasher{14695981039346656037} }
func (h *hasher) f(v ...float64) *hasher {
	for _, x := range v {
		b := math.Float64bits(math.Round(x*256) / 256)
		for i := 0; i < 8; i++ {
			h.h ^= b & 255
			h.h *= 1099511628211
			b >>= 8
		}
	}
	return h
}
func (h *hasher) s(v ...string) *hasher {
	for _, x := range v {
		f := fnv.New64a()
		f.Write([]byte(x))
		h.f(float64(f.Sum64() & 0xFFFFFFFFFFFF))
	}
	return h
}
func (h *hasher) b(v ...bool) *hasher {
	for _, x := range v {
		if x {
			h.f(1)
		} else {
			h.f(0)
		}
	}
	return h
}

// mark notes how a widget looks this frame (layout pass only)
func (u *UI) mark(id string, r rect, h uint64) {
	if u.rec {
		u.items = append(u.items, item{id: id, r: r, h: h})
	}
}
func (u *UI) markGlass(id string, r rect, h uint64) {
	if u.rec {
		band := math.Max(1.5*u.s, math.Min(44*u.s, math.Min(r.w, r.h)*.46))
		m := band*1.15*u.gv.lensK + 1.5*u.gv.blur*u.s + 8*u.s
		u.items = append(u.items, item{id: id, r: r, h: h, glass: true, m: m})
	}
}
func (u *UI) addHit(id string, r rect, hand bool, tip string) {
	if u.hclip != nil {
		x0, y0 := math.Max(r.x, u.hclip.x), math.Max(r.y, u.hclip.y)
		x1, y1 := math.Min(r.x+r.w, u.hclip.x+u.hclip.w), math.Min(r.y+r.h, u.hclip.y+u.hclip.h)
		if x1 <= x0 || y1 <= y0 {
			return
		}
		r = rect{x0, y0, x1 - x0, y1 - y0}
	}
	if u.rec {
		u.hits = append(u.hits, hit{id: id, r: r, hand: hand, tip: tip})
	}
}
func (u *UI) hitAt(x, y float64) *hit {
	for i := len(u.prevHits) - 1; i >= 0; i-- {
		if u.prevHits[i].r.has(x, y) {
			return &u.prevHits[i]
		}
	}
	return nil
}

// ---- input
func (u *UI) handle(e event) {
	if (u.ui.askLive || u.dialog != nil) && (e.k == evKey || e.k == evChar || e.k == evWheel) {
		if e.k == evKey && e.vk == 0x1B {
			if u.dialog != nil {
				u.finishQuestion(false)
			} else {
				u.chooseLive("no")
			}
		}
		return
	}
	u.ev = &e
	u.lastInput = time.Now()
	switch e.k {
	case evMove:
		u.mx, u.my = e.x, e.y
		if h := u.hitAt(e.x, e.y); h != nil {
			u.hot = h.id
		} else {
			u.hot = ""
		}
	case evLeave:
		if u.down {
			return
		}
		u.hot = ""
		u.mx, u.my = -1e4, -1e4
	case evDown, evDbl:
		u.mx, u.my = e.x, e.y
		h := u.hitAt(e.x, e.y)
		id := ""
		if h != nil {
			id = h.id
		}
		if u.pickerInput(e, id) {
			return
		}
		u.ui.cfgDown(id)
		if p := u.pop; p != nil && !p.closing && p.fire < 0 && !strings.HasPrefix(id, "pop:") {
			u.closePopup()
			u.changed = true
			if id == p.id {
				return
			}
		}
		if u.edit != nil && id != u.edit.id {
			u.commitEdit()
		}
		if u.capture != "" && id != u.capture {
			u.capture = ""
		}
		if e.btn == 2 {
			u.rclicked = id
			return
		}
		u.down = true
		u.act = id
		u.hot = id
		if e.k == evDbl {
			u.dbl = id
		}
	case evUp:
		u.mx, u.my = e.x, e.y
		h := u.hitAt(e.x, e.y)
		if e.btn == 0 {
			if u.act == "pop:scroll" && u.pop != nil && u.pop.dragThumb {
				u.pop.dragThumb = false
				u.pop.scrollFrom, u.pop.scrollTime, u.pop.scroll = u.pop.scrollPos, u.t, math.Round(u.pop.scrollPos)
			}
			if h != nil && h.id == u.act && u.act != "" {
				u.clicked = u.act
			}
			u.down = false
			for _, sc := range u.scroll {
				sc.drag = false
			}
			u.act = ""
		}
	case evWheel:
		// A menu owns its wheel events even at either end of the list,
		// including short lists with no scroll range.
		if p := u.pop; p != nil && (p.box.has(e.x, e.y) || p.r.has(e.x, e.y)) {
			if !p.closing && p.fire < 0 && !u.pressed("pop:scroll") {
				p.advanceScroll(u)
				p.scrollFrom, p.scrollTime = p.scrollPos, u.t
				p.scroll -= e.d * 3
				u.mx, u.my = e.x, e.y
			}
			return
		}
		if u.ui.liveWheel(e) || u.ui.watchWheel(e) || u.ui.pairWheel(e) {
			return
		}
		for i := len(u.prevHits) - 1; i >= 0; i-- {
			hh := u.prevHits[i]
			if hh.r.has(e.x, e.y) && u.ui.cfgWheelInput(hh.id, e.d) {
				break
			}
			if hh.r.has(e.x, e.y) && strings.HasPrefix(hh.id, "scroll:") {
				if sc := u.scroll[hh.id[7:]]; sc != nil {
					sc.target = clampF(sc.target-e.d*120*u.s, 0, sc.max)
					u.busy = true
				}
				break
			}
		}
	case evKey:
		if u.capture != "" {
			u.captureKey(e)
			return
		}
		if u.edit != nil {
			u.editKey(e)
			return
		}
		if u.pickerKey(e) {
			return
		}
		if e.vk == 0x1B && u.pop != nil {
			u.closePopup()
			return
		}
		if u.tools.libraryEditor {
			if e.vk == 0x1B {
				u.closeGameEditor()
			}
			return
		}
		if u.ui.cfgKey(e) {
			return
		}
		if u.setup == 0 {
			u.ui.key(e)
		}
	case evChar:
		if u.edit != nil {
			u.editChar(e.r)
		}
	}
}

func (u *UI) pressed(id string) bool { return u.down && u.act == id }
func (u *UI) hovered(id string) bool { return u.hot == id && (!u.down || u.act == id) }

// ease: a value that eases towards target at the display's own rate (Motion scales the time)
func (u *UI) ease(key string, target, rate float64) float64 {
	v, ok := u.anim[key]
	if !ok {
		u.anim[key] = target
		return target
	}
	if !u.rec || u.animF[key] == u.frameNo {
		return v
	}
	u.animF[key] = u.frameNo
	k := speedOf(u.set.Glass.Motion)
	if k <= 0.001 {
		v = target
	} else {
		v = target + (v-target)*math.Exp(-rate/k*u.dt)
	}
	if math.Abs(v-target) < 0.002 {
		v = target
	} else {
		u.busy = true
	}
	u.anim[key] = v
	return v
}

func (u *UI) say(s string) { u.toast, u.toastT = s, 3.5 }

// ---- text
func (u *UI) font(bold bool) *ttFont {
	if bold && u.fontB != nil {
		return u.fontB
	}
	return u.fontR
}

type twKey struct {
	s    string
	px   float64
	bold bool
}
type fitKey struct {
	s     string
	px, w float64
	bold  bool
}

// tw: text width, remembered (layout measures the same labels every frame)
func (u *UI) tw(text string, px float64, bold bool) float64 {
	k := twKey{text, px * u.s, bold}
	if v, ok := u.twCache[k]; ok {
		return v
	}
	v := u.font(bold).measure(px*u.s, text)
	if len(u.twCache) > 20000 {
		clear(u.twCache)
	}
	u.twCache[k] = v
	return v
}

// fit: text shortened with an ellipsis to fit w, remembered
// shortNames: what a control is called where its whole name has no room (a small window): a shorter word instead of half of the long one
var shortNames = map[string]string{
	"Show in folder":                  "Folder",
	"Add to clip list":                "To Clips",
	"Create link":                     "Link",
	"To DaVinci":                      "DaVinci",
	"Add to queue (A)":                "Queue (A)",
	"Add to queue":                    "Queue",
	"Export only":                     "Export",
	"Custom share size":               "Share size",
	"Smart Blur (best quality, slow)": "Smart Blur",
}

func (u *UI) fit(text string, px, w float64, bold bool) string {
	k := fitKey{text, px * u.s, math.Round(w), bold}
	if v, ok := u.fitCache[k]; ok {
		return v
	}
	v := fitText(u.font(bold), px*u.s, text, w)
	if v != text {
		if n := shortNames[text]; n != "" {
			v = fitText(u.font(bold), px*u.s, n, w)
		}
	}
	if len(u.fitCache) > 8000 {
		clear(u.fitCache)
	}
	u.fitCache[k] = v
	return v
}

// textAt draws text with its vertical middle at cy
func (u *UI) textAt(c *mCanvas, x, cy float64, text string, px float64, col mCol, bold bool) float64 {
	if c.NoDraw {
		return u.tw(text, px, bold)
	}
	return c.text(u.font(bold), px*u.s, x, cy+px*u.s*.36, text, col)
}
func (u *UI) textC(c *mCanvas, r rect, text string, px float64, col mCol, bold bool) {
	w := u.tw(text, px, bold)
	u.textAt(c, r.x+(r.w-w)/2, r.cy(), text, px, col, bold)
}
func (u *UI) textFit(c *mCanvas, x, cy, w float64, text string, px float64, col mCol, bold bool) {
	if c.NoDraw {
		return
	}
	u.textAt(c, x, cy, u.fit(text, px, w, bold), px, col, bold)
}

// wrap: lines of text that fit width w
func (u *UI) wrap(text string, px, w float64, bold bool) []string {
	var out []string
	for _, para := range strings.Split(text, "\n") {
		words := strings.Fields(para)
		line := ""
		for _, wd := range words {
			t := wd
			if line != "" {
				t = line + " " + wd
			}
			if line != "" && u.tw(t, px, bold) > w {
				out = append(out, line)
				line = wd
			} else {
				line = t
			}
			// A path or long device name may have no spaces. Keep it inside its card.
			if w > 0 && u.tw(line, px, bold) > w {
				runes := []rune(line)
				for len(runes) > 1 && u.tw(string(runes), px, bold) > w {
					lo, hi := 1, len(runes)
					for lo+1 < hi {
						mid := (lo + hi) / 2
						if u.tw(string(runes[:mid]), px, bold) <= w {
							lo = mid
						} else {
							hi = mid
						}
					}
					out = append(out, string(runes[:lo]))
					runes = runes[lo:]
				}
				line = string(runes)
			}
		}
		out = append(out, line)
	}
	return out
}
func (u *UI) para(c *mCanvas, id string, x, y, w float64, text string, px float64, col mCol) float64 {
	lines := u.wrap(text, px, w, false)
	lh := px * u.s * 1.42
	u.mark(id, rect{x, y, w, lh * float64(len(lines))}, newH().s(text).f(col.R, col.G, col.B, col.A, w).h)
	if !c.NoDraw {
		for i, l := range lines {
			u.textAt(c, x, y+lh*(float64(i)+.5), l, px, col, false)
		}
	}
	return lh * float64(len(lines))
}

// ---- widgets
const (
	stGlass = iota
	stPrimary
	stDanger
	stQuiet
	stOn    // a glass button that's switched on (toggled modes)
	stFloat // floating glass (menus, the colour picker)
)

// btn: a liquid glass button. Returns true when clicked.
func (u *UI) btn(c *mCanvas, id string, r rect, label string, style int, enabled bool, tip string) bool {
	hv := u.ease(id+"#h", b2f(enabled && u.hovered(id)), 18)
	pr := u.ease(id+"#p", b2f(enabled && u.pressed(id)), 30)
	en := u.ease(id+"#e", b2f(enabled), 10)
	// glass button: a press squishes it (110 ms in, 520 ms OutBack 2.6 back) and sends a ripple from the
	// pointer; it glows for a moment after
	fx := u.fxOf(id, 950)
	if enabled && u.pressedNow(id) && !u.overlayGrab {
		fx.trigger(u.mx, u.my, u.t)
	}
	sq := 0.0
	if enabled && u.pressed(id) && !u.overlayGrab {
		sq = u.tween(id+"#sq", 1, 110, curveCubic)
	} else {
		sq = u.tween(id+"#sq", 0, 520, curveBack26)
	}
	live := fx.live(u)
	glow := fx.glow(u)
	full := r
	if math.Abs(sq) > .001 {
		cx, cy := r.x+r.w/2, r.y+r.h/2
		r.w, r.h = r.w*(1-.035*sq), r.h*(1-.07*sq)
		r.x, r.y = cx-r.w/2, cy-r.h/2
	}
	lx, ly := u.mx-r.x, u.my-r.y
	if hv < 0.02 {
		lx, ly = 0, 0
	}
	h := newH().s(label).f(float64(style), hv, pr, en, r.w, r.h, sq, glow)
	if hv > 0.02 {
		h.f(math.Round(lx/2), math.Round(ly/2))
	}
	fx.hash(u, h)
	gm := 9 * u.s
	u.markGlass(id, rect{full.x - gm, full.y - gm, full.w + 2*gm, full.h + 2*gm}, h.h)
	u.addHit(id, full, enabled, tip)
	if !c.NoDraw {
		u.gsq = full   // the glass is cached at its full size and drawn squished
		rad := r.h / 2 // the buttons are capsules (border-radius: 999px)
		var tint mCol
		tcol := textC()
		ta := .55
		switch style {
		case stPrimary, stOn:
			// the accent-filled glass (FILL_A: Subscribe, a picked chip)
			if !T.dark {
				ta = .86 // on a light backdrop .55 washes out and white text loses its contrast
			}
			plain := withA(accentOne(), u.gv.fill) // the accent at the glass fill (white: clear glass)
			if !T.dark {
				plain = withA(c8(255, 255, 255, 255), .34+u.gv.fill)
			}
			tint = withA(accentOne(), ta) // the filled glass: the accent itself (white: frosted white, dark text)
			if style == stPrimary {
				tint = plain // its accent (the theme's gradient) is laid over the glass below
			}
			tcol = onAcc(ta)
			if !T.dark && style == stOn && !accCustom {
				tcol = T.text
			}
			if style == stPrimary {
				tcol = mixC(textC(), tcol, en)
			}
		case stDanger:
			tint = withA(T.danger, .5)
			if !T.dark {
				tcol = c8(255, 255, 255, 255)
			}
		default: // every other button is the plain glass button: the accent at the glass fill (white: clear)
			tint = withA(accentOne(), u.gv.fill)
			if !T.dark {
				tint = withA(c8(255, 255, 255, 255), .34+u.gv.fill)
			}
		}
		old := c.Alpha
		c.Alpha = old * (.45 + .55*en)
		u.drawGlass(c, r.x, r.y, r.w, r.h, rad, tint, style, hv, pr, lx, ly)
		u.gsq = rect{}
		if glow > 0 { // brighter for a moment after the press
			c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, rad)}, solid(withA(mCol{tint.R, tint.G, tint.B, 1}, math.Min(.35, 70./255*glow))))
		}
		if style == stPrimary && en > .01 { // the accent (the theme's gradient) under the label; a disabled one is plain glass
			c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, rad)}, linear(mPt{r.x, r.y}, mPt{r.x + r.w, r.y}, accA(0, ta*en), accA(1, ta*en)))
			c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, rad)}, linear(mPt{r.x, r.y}, mPt{r.x, r.y + r.h}, withA(c8(255, 255, 255, 255), .16*u.gv.hl), withA(c8(255, 255, 255, 255), 0)))
			if T.prism { // white neon rim
				c.outline(roundRect(r.x+.5, r.y+.5, r.w-1, r.h-1, rad), true, 1.2*u.s, false, solid(withA(c8(255, 255, 255, 255), .7+.3*hv)))
			}
		}
		px := 13.0
		if r.h < 28*u.s {
			px = 12
		}
		if label == "+" || label == "×" { // drawn as strokes: crisp at any size
			cx, cy, k := r.x+r.w/2, r.y+r.h/2+pr*u.s, math.Min(r.w, r.h)*.2
			lw := math.Max(1.6*u.s, math.Min(r.w, r.h)*.07)
			if label == "+" {
				c.stroke([]mPt{{cx - k, cy}, {cx + k, cy}}, false, lw, solid(tcol))
				c.stroke([]mPt{{cx, cy - k}, {cx, cy + k}}, false, lw, solid(tcol))
			} else {
				k *= .8
				c.stroke([]mPt{{cx - k, cy - k}, {cx + k, cy + k}}, false, lw, solid(tcol))
				c.stroke([]mPt{{cx - k, cy + k}, {cx + k, cy - k}}, false, lw, solid(tcol))
			}
		} else {
			lbl := u.fit(label, px, r.w-16*u.s, true)
			if tcol.R+tcol.G+tcol.B > 600 && (style == stPrimary || style == stOn || style == stDanger) { // light text on colour: a soft shadow keeps it crisp
				u.textC(c, rect{r.x, r.y + pr*u.s + 1*u.s, r.w, r.h}, lbl, px, withA(c8(0, 0, 0, 255), .28), true)
			}
			u.textC(c, rect{r.x, r.y + pr*u.s, r.w, r.h}, lbl, px, tcol, true)
		}
		if live {
			fx.paint(u, c, [][]mPt{roundRect(r.x, r.y, r.w, r.h, rad)}, r, tc(160, 192, 255, 255))
		}
		if glow > .01 { // the glow round it ()
			for _, g := range [][3]float64{{6, .05, 5}, {3, .11, 3}, {0, .85, 1.5}, {1, .30, 1.5}} {
				i := g[0] * u.s
				c.outline(roundRect(r.x-i, r.y-i, r.w+2*i, r.h+2*i, rad+i), true, g[2]*u.s, false, solid(tc(170, 200, 255, 255*g[1]*glow)))
			}
		}
		c.Alpha = old
	}
	return enabled && u.clicked == id
}

func b2f(b bool) float64 {
	if b {
		return 1
	}
	return 0
}

// toggle: a switch with its label - the knob springs over with an overshoot (OutBack 1.2, 320 ms),
// stretches while pressed (120 ms in, 460 ms OutBack 2.2 back), a click sends a ripple across the glass track and
// a soft glow round the knob. Returns true when flipped.
func (u *UI) toggle(c *mCanvas, id string, r rect, label string, on, enabled bool, tip string) bool {
	s := u.s
	fx := u.fxOf(id, 950)
	// Clipper flips its switches on the press, not the release: they always answer at once
	flip := enabled && u.pressedNow(id)
	if flip {
		fx.trigger(u.mx, u.my, u.t)
		on = !on
		u.anim[id+"#want"], u.anim[id+"#wt"] = b2f(on)+1, u.t // shown at once, until the engine agrees (or 1.5 s)
		u.anim[id+"#pt"] = u.t
	}
	if w := u.anim[id+"#want"]; w != 0 {
		if b2f(on) == w-1 && !flip || u.t-u.anim[id+"#wt"] > 1.5 {
			if !u.warming {
				delete(u.anim, id+"#want")
			}
		} else {
			on = w == 2
		}
	}
	pos := u.tween(id+"#k", b2f(on), 320, curveBack12)
	// the knob's stretch: a pulse on the press (120 ms out, 460 ms OutBack back), so the knob is already all the
	// way over while the button is still held
	pr := 0.0
	if pt, ok := u.anim[id+"#pt"]; ok && u.t-pt < .12*speedOf(u.set.Glass.Motion) {
		pr = u.tween(id+"#p", 1, 120, curveCubic)
	} else {
		pr = u.tween(id+"#p", 0, 460, curveBack22)
	}
	en := u.ease(id+"#e", b2f(enabled), 10)
	live := fx.live(u)
	TW, TH := 44*s, 27*s
	track := rect{r.x + 3*s, r.cy() - TH/2, TW, TH}
	d := TH - 6*s
	glowM := d * 1.7
	h := newH().s(label).f(pos, pr, en, r.w, b2f(on))
	fx.hash(u, h)
	u.mark(id, rect{r.x - glowM, r.y - glowM, r.w + 2*glowM, r.h + 2*glowM}, h.h)
	// only the switch itself is pressed. Its name just says what it does (in the title bar it's part of the drag area)
	if label != "" && !strings.HasPrefix(id, "hdr:") {
		u.addHit(id+"#name", r, false, tip)
	}
	u.addHit(id, track, enabled, tip)
	if c.NoDraw {
		return flip
	}
	old := c.Alpha
	c.Alpha = old * (.5 + .5*en)
	tcl := clampF(pos, 0, 1)
	onC := withA(accentOne(), math.Max(.85, T.switchOn.A)) // the switch: an accent track (white: a white track)
	col := mixC(ink(38), onC, tcl)
	u.paintGlass(c, track.x, track.y, track.w, track.h, TH/2, col, .22, .10)
	if live { // the ripple, inside the rounded track only
		fx.paint(u, c, [][]mPt{roundRect(track.x, track.y, track.w, track.h, TH/2)}, track, mixC(accentOne(), c8(255, 255, 255, 255), .45))
	}
	kw := d + 8*s*pr
	kx := track.x + 3*s + pos*(TW-kw-6*s)
	knob := rect{kx, track.y + 3*s, kw, d}
	c.fill([][]mPt{roundRect(knob.x, knob.y+1.6*s, knob.w, knob.h, d/2)}, solid(withA(c8(0, 0, 0, 255), 55./255)))
	c.fill([][]mPt{roundRect(knob.x, knob.y, knob.w, knob.h, d/2)}, linear(mPt{knob.x, knob.y}, mPt{knob.x, knob.y + knob.h}, c8(255, 255, 255, 255), tc(226, 231, 246, 255)))
	c.outline(roundRect(knob.x+.5, knob.y+.5, knob.w-1, knob.h-1, d/2), true, 1, false, solid(withA(c8(255, 255, 255, 255), 140./255)))
	// the knob's glow (outer layer: over everything round it, never over the knob)
	if g := fx.glow(u); g > .01 {
		cx, cy := knob.x+knob.w/2, knob.y+knob.h/2
		gc := tc(170, 240, 210, 120*g)
		hb, hk, kr := knob.w/2, knob.h/2, d/2
		in := u.glowIn
		c.fill([][]mPt{circlePoly(cx, cy, glowM)}, fnPaint(func(x, y float64) mCol {
			if sdBox(x-cx, y-cy, hb, hk, kr) < 0 {
				return mCol{}
			}
			if p := in; p != nil && sdBox(x-p.cx(), y-p.cy(), p.w/2, p.h/2, 20*s) > -.5 {
				return mCol{}
			}
			return withA(gc, gc.A*(1-math.Min(1, math.Hypot(x-cx, y-cy)/glowM)))
		}))
	}
	tcol := textC()
	if !enabled {
		tcol = withA(T.text, 110./255)
	}
	if label != "" {
		u.textFit(c, r.x+TW+16*s, r.cy(), r.w-TW-16*s, label, 13, tcol, false)
	}
	c.Alpha = old
	return flip
}

// pressedNow: this pass carries the left press (or a double click's second press) on id
func (u *UI) pressedNow(id string) bool {
	return u.rec && u.ev != nil && (u.ev.k == evDown || u.ev.k == evDbl) && u.ev.btn == 0 && u.act == id && id != ""
}

// dropdown: a glass button showing the choice; opens a glass list
func (u *UI) dropdown(c *mCanvas, id string, r rect, opts []string, sel int, enabled bool, tip string, pick func(i int)) {
	u.dropdownField(c, nil, id, r, opts, sel, enabled, tip, pick)
}
func (u *UI) dropdownField(c *mCanvas, live *fieldGlass, id string, r rect, opts []string, sel int, enabled bool, tip string, pick func(i int)) {
	label := ""
	if sel >= 0 && sel < len(opts) {
		label = opts[sel]
	}
	hv := u.ease(id+"#h", b2f(enabled && u.hovered(id)), 18)
	open := u.popOpen(id)
	// the label crossfades when the choice changes (GlassDropdown: 260 ms)
	if cur := u.strs[id+"#cur"]; cur != label {
		if cur != "" && u.rec {
			u.strs[id+"#old"] = cur
			u.anim[id+"#tx0"] = u.t
		}
		u.strs[id+"#cur"] = label
	}
	tx := 1.0
	if u.strs[id+"#old"] != "" {
		tx = easeOutCubic((u.t - u.anim[id+"#tx0"]) / math.Max(1e-6, .26*speedOf(u.set.Glass.Motion)))
		if tx < 1 {
			u.busy = true
		} else {
			delete(u.strs, id+"#old")
		}
	}
	oldLabel := u.strs[id+"#old"]
	u.markGlass(id, r, newH().s(label, oldLabel).f(hv, r.w, b2f(enabled), b2f(open), tx).h)
	if u.rec && live != nil {
		u.items[len(u.items)-1].liveField = true
	}
	u.addHit(id, r, enabled, tip)
	if enabled && u.clicked == id {
		if open {
			u.closePopup()
		} else if !(u.pop != nil && u.pop.id == id) {
			u.openPopup(&popup{id: id, r: r, opts: opts, sel: sel, pick: pick, speed: 2.2})
			u.pop.scroll = math.Max(0, float64(sel)-4) // start with the choice in view
		}
		u.changed = true
	}
	if !c.NoDraw {
		old := c.Alpha
		if !enabled {
			c.Alpha = old * .45
		}
		rad := math.Min(r.h/2, 12*u.s)
		tint := withA(c8(255, 255, 255, 255), u.gv.fill+.02)
		if !T.dark {
			tint.A += .3
		}
		u.drawGlassSource(c, live, r.x, r.y, r.w, r.h, rad, tint, 0, hv, 0, u.mx-r.x, u.my-r.y)
		if tx < .999 && oldLabel != "" {
			u.textFit(c, r.x+12*u.s, r.cy(), r.w-36*u.s, oldLabel, 13, withA(textC(), textC().A*(1-tx)), false)
		}
		u.textFit(c, r.x+12*u.s, r.cy(), r.w-36*u.s, label, 13, withA(textC(), textC().A*tx), false)
		ax, ay := r.x+r.w-18*u.s, r.cy()
		a := 4 * u.s
		c.stroke([]mPt{{ax - a, ay - a/2}, {ax, ay + a/2}, {ax + a, ay - a/2}}, false, 1.6*u.s, solid(muted()))
		c.Alpha = old
	}
}

// floatTint: the floating glass (menus, the colour picker): the accent's glass colour at its share of the
// light times the float strength (none for a white accent), on light themes a milky body so dark text reads
func (u *UI) floatTint() mCol {
	if !T.dark {
		return withA(c8(255, 255, 255, 255), .34+u.gv.fill)
	}
	// POP_BG's body is the accent glass (laid in drawGlass), over a little white that follows Clear <-> Tinted, so
	// the setting shows on menus even with a white (clear) accent
	return withA(c8(255, 255, 255, 255), math.Max(.02, u.gv.fill))
}

// openPopup shows a menu with the floating window transition.
func (u *UI) openPopup(p *popup) {
	p.t0, p.fire, p.glow, p.clickRow = u.t, -1, rowGlow{}, -1
	if p.speed <= 0 {
		p.speed = 1
	}
	p.intro.dur, p.click.dur = 1.1, .95/p.speed
	// Stop residual page motion so the button stays under its dropdown.
	if p.r.w > 0 {
		for _, h := range u.prevHits {
			if strings.HasPrefix(h.id, "scroll:") && h.r.has(p.r.cx(), p.r.cy()) {
				if sc := u.scroll[h.id[7:]]; sc != nil {
					sc.target, sc.v = sc.pos, 0
				}
			}
		}
	}
	u.pop = p
	u.busy = true
}

func (u *UI) popOpen(id string) bool {
	return u.pop != nil && u.pop.id == id && !u.pop.closing && u.pop.fire < 0
}

// closePopup: the menu fades out and lifts 8 px from wherever its entrance had got to
func (u *UI) closePopup() {
	p := u.pop
	if p == nil || p.closing || p.fire >= 0 {
		return
	}
	p.cop = u.popOpacity(p)
	p.closing, p.ct0 = true, u.t
	u.busy = true
}

func (u *UI) popOpacity(p *popup) float64 {
	k := math.Max(speedOf(u.set.Glass.Motion), 1e-6)
	op, _, _, _ := panelMotion(u.t-p.t0, k, u.s, false)
	return op
}

// Compare the sampled pixels on every repaint, including entrance and exit.
type sampledBackdrop struct{ backdrop []byte }

func (p *sampledBackdrop) backdropChanged(c *mCanvas, box rect, pad int) bool {
	x, y := max(0, int(math.Floor(box.x))-pad), max(0, int(math.Floor(box.y))-pad)
	w, h := min(c.W, int(math.Ceil(box.x+box.w))+pad)-x, min(c.H, int(math.Ceil(box.y+box.h))+pad)-y
	if w <= 0 || h <= 0 {
		return false
	}
	stride := w * 4
	changed := len(p.backdrop) != stride*h
	if changed {
		p.backdrop = make([]byte, stride*h)
	}
	for i := 0; i < h; i++ {
		start := ((i+y)*c.W + x) * 4
		row := c.Pix[start : start+stride]
		old := p.backdrop[i*stride : (i+1)*stride]
		if !bytes.Equal(old, row) {
			copy(old, row)
			changed = true
		}
	}
	return changed
}

// Retarget from the current eased position, even when a precision
// wheel sends deltas on every frame.
func (p *popup) advanceScroll(u *UI) {
	if p.scrollPos == p.scroll || p.dragThumb {
		return
	}
	k := speedOf(u.set.Glass.Motion)
	if k <= .001 || u.t-p.scrollTime >= .20*k {
		p.scrollPos = p.scroll
		return
	}
	p.scrollPos = p.scrollFrom + (p.scroll-p.scrollFrom)*easeOutCubic((u.t-p.scrollTime)/(.20*k))
	u.busy = true
}

// drawPopup: the menu, drawn above everything
func (u *UI) drawPopup(c *mCanvas) {
	p := u.pop
	if p == nil {
		return
	}
	s := u.s
	k := math.Max(speedOf(u.set.Glass.Motion), 1e-6)
	if speedOf(u.set.Glass.Motion) <= .001 {
		k = 1e-6
	}
	// where it stands: opening, closing, or waiting to act on a pick
	op, sc, dy, done := panelMotion(u.t-p.t0, k, s, false)
	if p.closing {
		op, sc, dy, done = panelMotion(u.t-p.ct0, k, s, true)
		op *= p.cop
		if done {
			if u.rec {
				u.pop = nil
				u.changed = true
			}
			return
		}
	}
	if p.fire >= 0 {
		wait, fade := .26/p.speed*k, .15/p.speed*k
		el := u.t - p.ft0
		if el > wait {
			op, sc, dy, done = panelMotion((el-wait)/fade*.18, 1, s, true)
			if done {
				if u.rec {
					f, i := p.pick, p.fire
					u.pop = nil
					u.changed = true
					if f != nil {
						f(i)
					}
				}
				return
			}
		}
	}
	if !done || p.fire >= 0 || p.closing {
		u.busy = true
	}
	rowH := 32 * s
	n := len(p.opts)
	vis := min(n, 10)
	gutter := 0.0
	if n > vis {
		gutter = 16 * s
	}
	check := p.sel >= 0
	pad := 14 * s
	if check {
		pad += 22 * s
	}
	w := math.Max(p.r.w, 160*s)
	for _, o := range p.opts {
		w = math.Max(w, u.tw(o, 13, false)+pad+24*s+gutter)
	}
	w = math.Min(w, float64(u.W)-16*s)
	h := float64(vis)*rowH + 12*s
	var x, y float64
	if p.r.w > 0 {
		x = math.Min(p.r.x, float64(u.W)-w-8*s)
		y = p.r.y + p.r.h + 2*s
		if y+h > float64(u.H)-8*s {
			y = p.r.y - h - 2*s
		}
	} else {
		x = math.Min(p.at.X, float64(u.W)-w-8*s)
		y = math.Min(p.at.Y, float64(u.H)-h-8*s)
	}
	x, y = math.Max(8*s, x), math.Max(8*s, y)
	box := rect{x, y, w, h}
	transform := func(r rect) rect {
		return rect{box.cx() + (r.x-box.cx())*sc, box.cy() + (r.y-box.cy())*sc + dy, r.w * sc, r.h * sc}
	}
	px, py := box.cx()+(u.mx-box.cx())/sc, box.cy()+(u.my-dy-box.cy())/sc
	p.box = transform(box)
	if !p.started { // the entrance ripple, from the pointer (kept inside the menu)
		p.started = true
		p.scrollPos = clampF(p.scroll, 0, float64(n-vis))
		p.scrollFrom = p.scrollPos
		p.intro.trigger(clampF(u.mx, x, x+w), clampF(u.my, y, y+h), u.t)
	}
	p.scroll = clampF(p.scroll, 0, float64(n-vis))
	interactive := !p.closing && p.fire < 0
	var rail, thumb rect
	barHeat := 0.0
	if n > vis {
		rail = rect{x + w - gutter - 4*s, y + 12*s, gutter, h - 24*s}
		length := math.Max(28*s, rail.h*float64(vis)/float64(n))
		travel := rail.h - length
		limit := float64(n - vis)
		if interactive {
			barHeat = u.ease("pop:scroll#hover", b2f(u.hovered("pop:scroll") || u.pressed("pop:scroll")), 24)
			pointer := py - rail.y
			down := u.pressedNow("pop:scroll")
			if down {
				p.thumbGrab = pointer - travel*p.scrollPos/limit
				p.dragThumb = p.thumbGrab >= 0 && p.thumbGrab <= length
				if !p.dragThumb {
					p.thumbGrab = length / 2
				}
			}
			if down || (u.rec && u.pressed("pop:scroll") && u.ev != nil && u.ev.k == evMove) {
				p.scroll = clampF((pointer-p.thumbGrab)/travel, 0, 1) * limit
				p.dragThumb = p.dragThumb || !down
				if p.dragThumb {
					p.scrollPos, p.scrollFrom = p.scroll, p.scroll
				} else {
					p.scrollFrom, p.scrollTime = p.scrollPos, u.t
				}
			}
		}
		if interactive && (!strings.HasPrefix(u.act, "pop:") || u.pressed("pop:scroll")) {
			p.advanceScroll(u)
		}
		width := (5 + 2*barHeat) * s
		thumb = rect{rail.cx() - width/2, rail.y + travel*p.scrollPos/limit, width, length}
	}
	start := int(math.Floor(p.scrollPos))
	end := min(n, int(math.Ceil(p.scrollPos))+vis)
	viewport := rect{x + 6*s, y + 6*s, w - 12*s - gutter, rowH * float64(vis)}
	rowR := func(i int) rect {
		return rect{viewport.x, viewport.y + (float64(i)-p.scrollPos)*rowH, viewport.w, rowH}
	}
	// the highlight glides to the row under the pointer; a pick holds it on its row
	if u.rec && u.animF["pop#hov"] != u.frameNo && !p.closing {
		u.animF["pop#hov"] = u.frameNo
		row, on := float64(p.fire), p.fire >= 0
		if interactive && !u.pressed("pop:scroll") && viewport.has(px, py) {
			row, on = clampF(math.Floor((py-viewport.y)/rowH+p.scrollPos), 0, float64(n-1)), true
		}
		if p.glow.step(row, on, math.Min(.05, u.dt), speedOf(u.set.Glass.Motion)) {
			u.busy = true
		}
	}
	m := 10 * s
	hh := newH().f(p.scrollPos*rowH, float64(n), w, barHeat, x, y, h) // (not op, scale or lift: those are composed)
	hh.f(p.glow.y*rowH, p.glow.a*100)
	p.intro.hash(u, hh)
	p.click.hash(u, hh)
	samplePad := glassReadPad(14*s*1.15*u.gv.lensK, u.gv.blur*s)
	margin := math.Max(m, float64(samplePad)) + 1
	bounds := rect{x - margin, y - margin - 8*s, w + 2*margin, h + 2*margin + 24*s}
	_ = bounds
	u.addHit("pop:box", p.box, false, "")
	if interactive && n > vis {
		hit := transform(rail)
		u.addHit("pop:scroll", hit, true, "")
	}

	if interactive {
		for i := start; i < end; i++ {
			id := "pop:" + itoa(i)
			rr := clipRect(rowR(i), viewport)
			u.addHit(id, transform(rr), true, "")
			if u.pressedNow(id) {
				p.scroll, p.scrollFrom = p.scrollPos, p.scrollPos
				p.clickRow = i
				p.click.trigger(px, py, u.t)
			}
			// (not in its first quarter second: a quick second click on the button - or one that bounced - landed on whatever
			// row opened under the pointer and picked it, the last one, without being meant)
			if u.clicked == id && u.t-p.t0 > .25 {
				p.fire, p.ft0 = i, u.t
			}
		}
	}
	p.intro.live(u)
	p.click.live(u)
	LW, LH := int(math.Ceil(w+2*m)), int(math.Ceil(h+2*m))
	if u.rec {
		p.cOp, p.cSc, p.cDy, p.cBox = op, sc, dy, box
		p.lx, p.ly, p.lw, p.lh = int(math.Floor(x-m)), int(math.Floor(y-m)), LW, LH
		p.lHash = hh.h
	}
	// drawn only by composePopup, into the menu's own layer (never during the page's repaint)
	if c.NoDraw || !u.popPass || op <= .003 {
		return
	}
	if cap(p.layer) < LW*LH*4 {
		p.layer = make([]byte, LW*LH*4)
	}
	p.layer = p.layer[:LW*LH*4]
	ox, oy := math.Floor(x-m), math.Floor(y-m)
	lc := &p.canvas
	lc.W, lc.H, lc.Pix, lc.Alpha, lc.OX, lc.OY = LW, LH, p.layer, 1, int(ox), int(oy)
	lc.clip = [4]int{int(ox), int(oy), int(ox) + LW, int(oy) + LH}
	lc.base = lc.clip
	body := roundRect(x, y, w, h, 16*s)
	// Sample the frame at the menu's animated location. Only static
	// decoration is independent of the pixels behind the glass.
	// (sampled at rest: the entrance doesn't re-blur every frame; a moving page behind refreshes it at most 10x a second)
	sample := box
	changed := p.backdropChanged(c, sample, samplePad)
	rebuild := p.surfaceBox != box || p.surfaceGen != u.staticGen || p.surfaceScale != s || len(p.surface) != len(p.layer)
	if changed && !rebuild && u.t-p.glassT < .1 {
		changed = false
		p.backdrop = nil // (compared afresh next frame)
		u.busy = true
	}
	if !rebuild && !changed && p.layerOK && p.drawnHash == p.lHash {
		return // the layer already shows this
	}
	p.drawnHash, p.layerOK = p.lHash, true
	if rebuild || changed {
		p.glassT = u.t
	}
	if rebuild {
		p.lens = nil
		clear(p.layer)
		for _, g := range [][2]float64{{8, .025}, {6, .035}, {4, .05}, {2, .07}} {
			gr := g[0] * s
			lc.fill([][]mPt{roundRect(x-gr, y-gr+6*s, w+2*gr, h+2*gr, 16*s+gr)}, solid(withA(T.shadow, clampF(g[1]*T.shadowK, 0, 1))))
		}
		p.shadow = append(p.shadow[:0], p.layer...)
	}
	if rebuild || changed {
		if !rebuild {
			copy(p.layer, p.shadow)
		}
		prev := u.reuseGlass
		u.reuseGlass = p.lens
		p.lens = u.glassPieceFor(c, x, sample.y, w, h, 16*s, u.floatTint())
		u.reuseGlass = prev
		if p.lens != nil {
			gp := *p.lens
			gp.y0 = int(math.Floor(y))
			u.blitPiece(lc, &gp)
		} else {
			u.paintGlass(lc, x, y, w, h, 16*s, tc(34, 40, 68, 240), .26, .08)
		}
		lc.fill([][]mPt{body}, linear(mPt{x, y}, mPt{x, y + h*.44}, withA(c8(255, 255, 255, 255), .10*u.gv.hl), withA(c8(255, 255, 255, 255), 0)))
		p.surface = append(p.surface[:0], p.layer...)
		p.surfaceBox, p.surfaceGen, p.surfaceScale = box, u.staticGen, s
	} else {
		copy(p.layer, p.surface)
	}
	lc.setClip(viewport.x, viewport.y, viewport.x+viewport.w, viewport.y+viewport.h)
	if a := p.glow.a; a > .004 {
		lc.fill([][]mPt{roundRect(viewport.x+4*s, viewport.y+(p.glow.y-p.scrollPos)*rowH, viewport.w-8*s, rowH, 10*s)}, solid(ink(34*a)))
	}
	lc.resetClip()
	if len(p.intro.rs) > 0 {
		p.intro.paint(u, lc, [][]mPt{body}, box, accFx())
	}
	lc.setClip(viewport.x, viewport.y, viewport.x+viewport.w, viewport.y+viewport.h)
	if len(p.click.rs) > 0 && p.clickRow >= start && p.clickRow < end {
		rr := rowR(p.clickRow)
		cr := rect{rr.x + 4*s, rr.y, rr.w - 8*s, rr.h}
		p.click.paint(u, lc, [][]mPt{roundRect(cr.x, cr.y, cr.w, cr.h, 10*s)}, cr, accFx())
	}
	for i := start; i < end; i++ {
		rr := rowR(i)
		tx := rr.x + 14*s
		if check {
			if i == p.sel { // GlassDropdown's tick
				cx, cy := rr.x+18*s, rr.cy()
				lc.stroke([]mPt{{cx - 4.5*s, cy}, {cx - 1.2*s, cy + 3.5*s}, {cx + 5*s, cy - 4*s}}, false, 1.8*s, solid(textC()))
			}
			tx += 22 * s
		}
		u.textFit(lc, tx, rr.cy(), rr.x+rr.w-tx-10*s, p.opts[i], 13, textC(), false)
	}
	lc.resetClip()
	if n > vis {
		rrFill(lc, rail.cx()-2*s, rail.y, 4*s, rail.h, 2*s, ink(35), nil, 0)
		rrFill(lc, thumb.x, thumb.y, thumb.w, thumb.h, thumb.w/2, withA(textC(), .55+.3*barHeat), nil, 0)
	}
}

// composePopup lays the menu's cached layer over the shown frame at this frame's opacity, scale and lift - the
// CPU stand-in for a GPU-composited layer: opening, closing, hover and ripples never repaint the page underneath,
// whatever the menu's size or what else is animating.
func (u *UI) composePopup(win *mCanvas, dirty []rect) []rect {
	p := u.pop
	last := u.popShown
	if p == nil || p.cOp <= .003 || u.warming || len(p.layer) == 0 && p.lw == 0 {
		if last.w > 0 {
			u.popShown = rect{}
			u.copyRegions(win, u.back, []rect{last})
			dirty = append(dirty, last)
		}
		return dirty
	}
	c := u.back
	c.resetClip()
	pc := u.paintClip
	u.paintClip = c.clip
	u.popPass = true
	drawn := p.drawnHash
	u.drawPopup(c)
	u.popPass = false
	u.paintClip = pc
	if !p.layerOK || len(p.layer) != p.lw*p.lh*4 {
		return dirty
	}
	sc, dy, b := p.cSc, p.cDy, p.cBox
	var next rect
	if math.Abs(sc-1) > .0001 {
		next = rect{b.cx() + (float64(p.lx)-b.cx())*sc, b.cy() + (float64(p.ly)-b.cy())*sc + dy, float64(p.lw) * sc, float64(p.lh) * sc}
	} else {
		next = rect{float64(p.lx), float64(p.ly) + math.Floor(dy), float64(p.lw), float64(p.lh) + 1}
	}
	key := newH().f(p.cOp, sc, dy, next.x, next.y).h
	touched := drawn != p.drawnHash || key != u.popKey || last.w == 0
	for _, d := range dirty {
		touched = touched || d.inter(last) || d.inter(next)
	}
	if !touched {
		return dirty
	}
	u.popKey = key
	area := clipRect(rect{math.Floor(next.x - 2), math.Floor(next.y - 2), math.Ceil(next.w + 4), math.Ceil(next.h + 4)}, rect{0, 0, float64(u.W), float64(u.H)})
	if last.w > 0 {
		u.copyRegions(win, u.back, []rect{last})
	}
	u.copyRegions(win, u.back, []rect{area})
	win.resetClip()
	q := glassPiece{p.lx, p.ly + int(math.Floor(dy)), p.lw, p.lh, p.layer}
	old := win.Alpha
	if math.Abs(sc-1) > .0001 {
		blitScaledFast(win, &q, next.x, next.y, next.w, next.h, old*p.cOp)
	} else {
		win.Alpha = old * p.cOp
		blitPieceY(win, &q, uint32((dy-math.Floor(dy))*256+.5))
		win.Alpha = old
	}
	u.popShown = area
	if last.w > 0 {
		dirty = append(dirty, last)
	}
	return append(dirty, area)
}

// slider: a track with a glass knob; onChange while dragging
func (u *UI) slider(c *mCanvas, id string, r rect, v, lo, hi float64, enabled bool, tip string, onChange func(float64)) {
	if enabled && u.pressed(id) && u.rec && u.ev != nil && (u.ev.k == evMove || u.ev.k == evDown) {
		nv := lo + clampF((u.mx-r.x-8*u.s)/(r.w-16*u.s), 0, 1)*(hi-lo)
		if nv != v {
			v = nv
			onChange(nv)
		}
	}
	k := clampF((v-lo)/(hi-lo), 0, 1)
	hv := u.ease(id+"#h", b2f(enabled && (u.hovered(id) || u.pressed(id))), 18)
	u.mark(id, r, newH().f(k, hv, r.w, b2f(enabled)).h)
	u.addHit(id, r, enabled, tip)
	if !c.NoDraw {
		old := c.Alpha
		if !enabled {
			c.Alpha = old * .45
		}
		th := 6 * u.s
		x0, x1 := r.x+8*u.s, r.x+r.w-8*u.s
		c.fill([][]mPt{roundRect(x0, r.cy()-th/2, x1-x0, th, th/2)}, solid(ink(26)))
		kx := x0 + (x1-x0)*k
		c.fill([][]mPt{roundRect(x0, r.cy()-th/2, math.Max(th, kx-x0), th, th/2)}, solid(ink(60*(1-accK))))
		c.fill([][]mPt{roundRect(x0, r.cy()-th/2, math.Max(th, kx-x0), th, th/2)}, linear(mPt{x0, 0}, mPt{x1, 0}, accA(0, 1), accA(1, 1)))
		kr := (8 + 2*hv) * u.s
		c.fill([][]mPt{circlePoly(kx, r.cy()+1.2*u.s, kr)}, solid(withA(c8(0, 0, 0, 255), .22)))
		c.fill([][]mPt{circlePoly(kx, r.cy(), kr)}, solid(withA(c8(255, 255, 255, 255), .97)))
		c.outline(circlePoly(kx, r.cy(), kr), true, 1, false, solid(withA(u.accent, .5)))
		c.Alpha = old
	}
}

// textBox: an input; commits on Enter or when focus leaves
func (u *UI) textBox(c *mCanvas, id string, r rect, val string, numeric, enabled bool, tip string, commit func(string)) {
	ph := u.placeholder
	editing := u.edit != nil && u.edit.id == id
	if enabled && u.clicked == id && !editing {
		u.edit = &textEdit{id: id, text: []rune(val), anchor: utf8.RuneCountInString(val), caret: utf8.RuneCountInString(val), numeric: numeric, commit: commit}
		editing = true
		u.changed = true
	}
	shown := val
	caret := -1
	if editing {
		shown = string(u.edit.text)
		u.edit.blink += u.dt
		if math.Mod(u.edit.blink, 1.06) < .6 {
			caret = u.edit.caret
		}
		u.busy = true
	}
	lo, hi := 0, 0
	if editing {
		lo, hi = u.edit.bounds()
	}
	hv := u.ease(id+"#h", b2f(enabled && u.hovered(id)), 18)
	f := u.ease(id+"#f", b2f(editing), 16)
	u.mark(id, r, newH().s(shown, ph).f(float64(lo), float64(hi)).f(hv, f, float64(caret), r.w, b2f(enabled)).h)
	u.addHit(id, r, enabled, tip)
	if !c.NoDraw {
		old := c.Alpha
		if !enabled {
			c.Alpha = old * .45
		}
		rad, px, bold := 10*u.s, 13.0, false
		if u.boxSuffix != "" { // (as the wheel's middle row is written)
			rad, px, bold = r.h/2, 16, true
		}
		box := func(c *mCanvas, x, y float64) {
			if u.boxSuffix != "" { // (its button is there already, with the outline)
				return
			}
			c.fill([][]mPt{roundRect(x, y, r.w, r.h, rad)}, solid(surface(14+8*hv)))
			c.outline(roundRect(x+.5, y+.5, r.w-1, r.h-1, rad), true, 1, false, solid(mixC(ink(30), withA(u.accent, .9), f)))
		}
		if hv == 0 && f == 0 && u.boxSuffix == "" { // at rest every box of a size looks the same: one picture for all
			u.layer(c, "tbox", r.x, r.y, r.w, r.h, 2, box)
		} else {
			box(c, r.x, r.y)
		}
		tx := r.x + 10*u.s
		disp := u.fit(shown, px, r.w-20*u.s, bold)
		if sx := u.boxSuffix; sx != "" {
			w := u.tw(shown, px, bold)
			tx = math.Max(tx, r.cx()-(w+u.tw(sx, px, bold))/2)
			u.textAt(c, tx+w, r.cy(), sx, px, textC(), bold)
		}
		if shown == "" && ph != "" && !editing {
			u.textAt(c, tx, r.cy(), u.fit(ph, 13, r.w-20*u.s, false), 13, faint(), false)
		}
		if editing {
			oc := c.clip
			c.setClip(math.Max(tx, float64(oc[0])), float64(oc[1]), math.Min(r.x+r.w-8*u.s, float64(oc[2])), float64(oc[3]))
			width := func(i int) float64 { return u.tw(string(u.edit.text[:i]), px, bold) }
			cx := width(u.edit.caret)
			tx -= math.Max(0, cx-r.w+23*u.s)
			if lo < hi {
				rrFill(c, tx+width(lo), r.cy()-(px-4)*u.s, width(hi)-width(lo), 2*(px-4)*u.s, 0, withA(u.accent, .45), nil, 0)
			}
			u.textAt(c, tx, r.cy(), shown, px, textC(), bold)
			if caret >= 0 {
				rrFill(c, tx+cx, r.cy()-(px-5)*u.s, 1.4*u.s, 2*(px-5)*u.s, 0, u.accent, nil, 0)
			}
			c.clip = oc
		} else {
			u.textAt(c, tx, r.cy(), disp, px, textC(), bold)
		}
		c.Alpha = old
	}
}

func (u *UI) commitEdit() {
	if u.edit == nil {
		return
	}
	e := u.edit
	u.edit = nil
	u.changed = true
	if e.commit != nil {
		e.commit(string(e.text))
	}
}

func (t *textEdit) bounds() (int, int) { return min(t.anchor, t.caret), max(t.anchor, t.caret) }
func (t *textEdit) replaceSelection(v []rune) {
	lo, hi := t.bounds()
	t.text = append(t.text[:lo], append(v, t.text[hi:]...)...)
	t.caret = lo + len(v)
	t.anchor = t.caret
	t.blink = 0
}
func (t *textEdit) accept(r rune) bool {
	return r >= 32 && r != 127 && (!t.numeric || r >= '0' && r <= '9' || r == '.' || r == '-')
}
func (u *UI) editKey(e event) {
	t := u.edit
	lo, hi := t.bounds()
	ctrl, shift := e.mods&1 != 0, e.mods&2 != 0
	t.blink = 0
	switch e.vk {
	case 13:
		u.commitEdit()
	case 27:
		u.edit = nil
	case 8, 46:
		if lo == hi {
			if e.vk == 8 {
				t.anchor = max(0, lo-1)
			} else {
				t.anchor = min(len(t.text), hi+1)
			}
		}
		t.replaceSelection(nil)
	case 37, 39, 36, 35:
		switch e.vk {
		case 36:
			t.caret = 0
		case 35:
			t.caret = len(t.text)
		case 37:
			if lo != hi && !shift {
				t.caret = lo
			} else {
				t.caret = max(0, t.caret-1)
			}
		case 39:
			if lo != hi && !shift {
				t.caret = hi
			} else {
				t.caret = min(len(t.text), t.caret+1)
			}
		}
		if !shift {
			t.anchor = t.caret
		}
	case 'A':
		if ctrl {
			t.anchor = 0
			t.caret = len(t.text)
		}
	case 'C', 'X':
		if ctrl && lo < hi && copyShareLink(u.eng.links.hwnd.Load(), string(t.text[lo:hi])) && e.vk == 'X' {
			t.replaceSelection(nil)
		}
	case 'V':
		if ctrl {
			var v []rune
			for _, r := range clipboardText() {
				if t.accept(r) {
					v = append(v, r)
				}
			}
			if len(v) > 0 {
				t.replaceSelection(v)
			}
		}
	}
}

func (u *UI) editChar(r rune) {
	t := u.edit
	if t.accept(r) {
		t.replaceSelection([]rune{r})
	}

}

// hotkeyBox: click, then press the keys (the classic window's hotkey control format: vk | modifiers << 8)
func (u *UI) hotkeyBox(c *mCanvas, id string, r rect, code int, enabled bool, tip string, set func(code int)) {
	waiting := u.capture == id
	if enabled && u.clicked == id {
		u.capture, u.captureFn = id, set
		waiting = true
		u.changed = true
	}
	label := hotkeyName(code)
	if waiting {
		label = "Press the keys..."
		u.busy = true
	}
	hv := u.ease(id+"#h", b2f(enabled && u.hovered(id)), 18)
	pulse := 0.0
	if waiting {
		pulse = .5 + .5*math.Sin(u.t*5)
	}
	u.mark(id, r, newH().s(label).f(hv, pulse, r.w).h)
	u.addHit(id, r, enabled, tip)
	if !c.NoDraw {
		rad := 10 * u.s
		c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, rad)}, solid(surface(14+8*hv)))
		c.outline(roundRect(r.x+.5, r.y+.5, r.w-1, r.h-1, rad), true, 1, false, solid(mixC(ink(30), u.accent, pulse)))
		u.textFit(c, r.x+10*u.s, r.cy(), r.w-20*u.s, label, 13, textC(), waiting)
	}
}

func (u *UI) captureKey(e event) {
	vk := int(e.vk)
	switch vk {
	case 0x10, 0x11, 0x12, 0x5B, 0x5C: // a modifier alone: keep waiting
		return
	case 0x1B:
		u.capture = ""
		return
	}
	mods := 0
	if e.mods&2 != 0 {
		mods |= 1 // HOTKEYF_SHIFT
	}
	if e.mods&1 != 0 {
		mods |= 2 // HOTKEYF_CONTROL
	}
	if e.mods&4 != 0 {
		mods |= 4 // HOTKEYF_ALT
	}
	if vk == 0x08 || vk == 0x2E { // Backspace / Delete: none
		vk, mods = 0, 0
	}
	f := u.captureFn
	u.capture = ""
	u.changed = true
	if f != nil {
		f(vk | mods<<8)
	}
}

func hotkeyName(code int) string {
	vk, m := code&0xFF, code>>8
	if vk == 0 {
		return "None"
	}
	s := ""
	if m&2 != 0 {
		s += "Ctrl+"
	}
	if m&4 != 0 {
		s += "Alt+"
	}
	if m&1 != 0 {
		s += "Shift+"
	}
	return s + vkName(vk)
}

func vkName(vk int) string {
	switch {
	case vk >= 0x30 && vk <= 0x39, vk >= 0x41 && vk <= 0x5A:
		return string(rune(vk))
	case vk >= 0x70 && vk <= 0x87:
		return "F" + itoa(vk-0x6F)
	case vk >= 0x60 && vk <= 0x69:
		return "Num " + itoa(vk-0x60)
	}
	names := map[int]string{0x20: "Space", 0x09: "Tab", 0x0D: "Enter", 0x2D: "Insert", 0x24: "Home", 0x23: "End", 0x21: "Page Up", 0x22: "Page Down",
		0x25: "Left", 0x26: "Up", 0x27: "Right", 0x28: "Down", 0x13: "Pause", 0x91: "Scroll Lock", 0x2C: "Print Screen", 0xC0: "`", 0xBD: "-", 0xBB: "=",
		0xDB: "[", 0xDD: "]", 0xDC: "\\", 0xBA: ";", 0xDE: "'", 0xBC: ",", 0xBE: ".", 0xBF: "/", 0x6A: "Num *", 0x6B: "Num +", 0x6D: "Num -", 0x6E: "Num .", 0x6F: "Num /"}
	if n, ok := names[vk]; ok {
		return n
	}
	return "Key " + itoa(vk)
}

// scrollArea: a clipped region that scrolls smoothly; draw gets the canvas and the scroll offset and returns the content height
func (u *UI) scrollArea(c *mCanvas, id string, r rect, draw func(c *mCanvas, oy float64) float64) {
	sc := u.scroll[id]
	if sc == nil {
		sc = &scroller{}
		u.scroll[id] = sc
	}
	if u.rec && u.animF["sc:"+id] != u.frameNo { // critically damped: follows the wheel at the display's rate, never overshoots
		u.animF["sc:"+id] = u.frameNo
		k := speedOf(u.set.Glass.Motion)
		if sc.drag || k <= .001 {
			sc.pos, sc.v = sc.target, 0
		} else {
			// Exact critically damped solution, independent of the refresh interval.
			w := 26.0 / k
			delta := sc.pos - sc.target
			dt := u.dt
			// An idle window may have slept for several refreshes before the first wheel event.
			if sc.v == 0 && u.ev != nil && u.ev.k == evWheel {
				dt = math.Min(dt, 1.0/360)
			}
			step := (sc.v + w*delta) * dt
			decay := math.Exp(-w * dt)
			sc.pos = sc.target + (delta+step)*decay
			sc.v = (sc.v - w*step) * decay
			if sc.pos < 0 || sc.pos > sc.max {
				sc.pos, sc.v = clampF(sc.pos, 0, sc.max), 0
			}
			if (sc.pos-sc.target)*delta <= 0 {
				sc.pos, sc.v = sc.target, 0
			}
			if math.Abs(sc.target-sc.pos) < .3 && math.Abs(sc.v) < 5 {
				sc.pos, sc.v = sc.target, 0
			} else {
				u.busy = true
			}
		}
	}
	u.addHit("scroll:"+id, r, false, "")
	oc, side := c.clip, u.bleed
	u.bleed = 0
	c.setClip(math.Max(r.x-side, float64(oc[0])), math.Max(r.y, float64(oc[1])), math.Min(r.x+r.w+side, float64(oc[2])), math.Min(r.y+r.h, float64(oc[3])))
	if c.clip[2] > c.clip[0] && c.clip[3] > c.clip[1] || c.NoDraw {
		oh, ogd := u.hclip, u.glassDY
		hc := r
		if oh != nil {
			x0, y0 := math.Max(r.x, oh.x), math.Max(r.y, oh.y)
			hc = rect{x0, y0, math.Max(0, math.Min(r.x+r.w, oh.x+oh.w)-x0), math.Max(0, math.Min(r.y+r.h, oh.y+oh.h)-y0)}
		}
		u.hclip = &hc
		u.glassDY = ogd + math.Round(sc.pos)
		start := len(u.items)
		ch := draw(c, -math.Round(sc.pos))
		if u.rec && id == "settings" {
			u.settingsView, u.settingsStart, u.settingsEnd, u.settingsOffset = hc, start, len(u.items), int(math.Round(sc.pos))
		}
		u.hclip, u.glassDY = oh, ogd
		if u.rec {
			sc.max = math.Max(0, ch-r.h)
			sc.target = clampF(sc.target, 0, sc.max)
		}
	}
	c.clip = oc
	// the bar
	if sc.max > 0 {
		bh := math.Max(30*u.s, r.h*r.h/(r.h+sc.max))
		by := r.y + (r.h-bh)*sc.pos/sc.max
		br := rect{r.x + r.w + 5*u.s, by, 4 * u.s, bh} // in the margin beside the content, never over it
		bid := id + "#bar"
		hv := u.ease(bid+"#h", b2f(u.hovered(bid) || sc.drag), 16)
		u.mark(bid, rect{br.x - 4*u.s, r.y, 12 * u.s, r.h}, newH().f(by, bh, hv).h)
		u.addHit(bid, rect{br.x - 6*u.s, r.y, 14 * u.s, r.h}, true, "")
		if u.rec && u.ev != nil {
			if u.ev.k == evDown && u.act == bid {
				sc.drag, sc.grabY, sc.grabPos = true, u.my, sc.pos
			}
			if sc.drag && u.ev.k == evMove {
				sc.target = clampF(sc.grabPos+(u.my-sc.grabY)*sc.max/math.Max(1, r.h-bh), 0, sc.max)
			}
		}
		if !c.NoDraw {
			c.fill([][]mPt{roundRect(br.x-hv*2*u.s, br.y, br.w+hv*2*u.s, br.h, 3*u.s)}, solid(ink(40+40*hv)))
		}
	}
}

func (u *UI) scrollTo(id string, y float64) {
	if sc := u.scroll[id]; sc != nil {
		sc.target = clampF(y, 0, sc.max)
	}
}

const tipDelay = 600 * time.Millisecond

func (u *UI) tipDue() bool { return u.tipID != "" && time.Since(u.tipStart) > tipDelay }

// overlays: the popup list, tooltips, the toast
func (u *UI) drawOverlays(c *mCanvas) {
	if u.rec {
		n := len(u.items)
		defer func() { // (where they are, for a video on a surface of its own: covered488)
			u.overs = u.overs[:0]
			for _, it := range u.items[min(n, len(u.items)):] {
				u.overs = append(u.overs, it.r)
			}
		}()
	}
	u.ui.drawConfig(c)
	if u.setup > 0 && !u.warming {
		u.drawSetup(c)
	}
	if u.tools.libraryEditor && !u.warming {
		u.drawLibraryEditor(c)
	}
	u.drawPopup(c)
	u.drawPicker(c)
	if u.rec && !u.warming && !u.tools.libraryEditor && u.setup == 0 && !u.ui.askLive && !u.down && u.picker == nil && u.pop == nil && !u.ui.cfgOpen() {
		// A file action already has a selection. An editor that took focus
		// while the engine was responding must not strand its confirmation.
		if u.dialog == nil || u.dialog.token != "" {
			select {
			case q := <-u.eng.confirmations:
				u.commitEdit()
				u.dialog = q
				u.changed = true
				u.full = true
				// Never use a release from the preceding dialog as consent.
				u.clicked = ""
			default:
			}
		}
		if u.dialog == nil && u.edit == nil {
			select {
			case u.dialog = <-u.questions:
				u.changed = true
			default:
				if u.offerSetup() {
					u.changed = true
				}
			}
		}
	}
	if u.ui.askLive || u.dialog != nil {
		u.liveQuestion(c)
		return
	}
	// tooltip after 600 ms still
	if u.tipDue() && u.tipText != "" {
		lines := u.wrap(u.tipText, 12, 320*u.s, false)
		w := 0.0
		for _, l := range lines {
			w = math.Max(w, u.tw(l, 12, false))
		}
		w += 24 * u.s
		lh := 12 * u.s * 1.45
		h := lh*float64(len(lines)) + 16*u.s
		x := math.Min(u.tipX+14*u.s, float64(u.W)-w-6*u.s)
		y := u.tipY + 22*u.s
		if y+h > float64(u.H)-6*u.s {
			y = u.tipY - h - 10*u.s
		}
		o := u.ease("tip#o", 1, 20)
		u.mark("tip", rect{x - 20*u.s, y - 20*u.s, w + 40*u.s, h + 40*u.s}, newH().s(u.tipText).f(math.Round(x), math.Round(y), o).h)
		if !c.NoDraw {
			old := c.Alpha
			c.Alpha = old * o
			u.flatGlass++ // (a plain, kept picture: frosting it afresh with every move of the mouse was the stutter)
			c.fill([][]mPt{roundRect(x, y, w, h, 10*u.s)}, solid(withA(T.dialog, .9)))
			u.menuBody(c, x, y, w, h, 10*u.s)
			u.flatGlass--
			for i, l := range lines {
				u.textAt(c, x+12*u.s, y+8*u.s+lh*(float64(i)+.5), l, 12, textC(), false)
			}
			c.Alpha = old
		}
	} else {
		u.anim["tip#o"] = 0
		if u.tipID != "" && u.eng.wake == nil {
			u.busy = true // (no window to wake: tests)
		}
	}
	if u.toastT > 0 && u.toast != "" {
		if u.rec {
			u.toastT -= u.dt
			u.busy = true
		}
		o := clampF(u.toastT/0.4, 0, 1) * u.ease("toast#in", 1, 14)
		w := math.Min(u.tw(u.toast, 13, false)+40*u.s, float64(u.W)-40*u.s)
		h := 40 * u.s
		x := (float64(u.W) - w) / 2
		y := float64(u.H) - h - 22*u.s + (1-o)*12*u.s
		u.mark("toast", rect{x - 30*u.s, y - 30*u.s, w + 60*u.s, h + 60*u.s}, newH().s(u.toast).f(o, y).h)
		if !c.NoDraw {
			old := c.Alpha
			c.Alpha = old * o
			u.menuBody(c, x, y, w, h, h/2)
			u.textFit(c, x+20*u.s, y+h/2, w-40*u.s, u.toast, 13, textC(), false)
			c.Alpha = old
		}
	} else {
		u.anim["toast#in"] = 0
	}
}

// small formatting helpers
func itoa(v int) string {
	if v == 0 {
		return "0"
	}
	neg := v < 0
	if neg {
		v = -v
	}
	var b [20]byte
	i := len(b)
	for v > 0 {
		i--
		b[i] = byte('0' + v%10)
		v /= 10
	}
	if neg {
		i--
		b[i] = '-'
	}
	return string(b[i:])
}

func ftoa(v float64) string {
	return strings.TrimRight(strings.TrimRight(fmtF(v, 3), "0"), ".")
}

func fmtF(v float64, prec int) string {
	neg := v < 0
	if neg {
		v = -v
	}
	p := math.Pow(10, float64(prec))
	n := int64(math.Round(v * p))
	ip, fp := n/int64(p), n%int64(p)
	s := itoa(int(ip))
	if prec > 0 {
		f := itoa(int(fp))
		for len(f) < prec {
			f = "0" + f
		}
		s += "." + f
	}
	if neg && n != 0 {
		s = "-" + s
	}
	return s
}

// ---- tweens: a value that runs from where it is to a new target along a curve, by the frame clock (so every
// pass of a frame sees the same value), the length scaled by Animation speed
type tween struct {
	from, to, t0, dur float64
	curve             int
	seen              uint64 // the last frame it was asked for
}

const (
	curveCubic = iota
	curveBack12
	curveBack22
	curveIO
	curveBack26
	curveIOCubic // row ease (4p^3, then 1 - (2 - 2p)^3 / 2)
)

type ripple struct{ x, y, t0 float64 }

func easeCurve(c int, t float64) float64 {
	t = clampF(t, 0, 1)
	switch c {
	case curveBack12, curveBack22:
		k := 1.2
		if c == curveBack22 {
			k = 2.2
		}
		q := t - 1
		return 1 + (k+1)*q*q*q + k*q*q
	case curveIO:
		return .5 - .5*math.Cos(math.Pi*t)
	case curveBack26:
		q := t - 1
		return 1 + 3.6*q*q*q + 2.6*q*q
	case curveIOCubic:
		if t < .5 {
			return 4 * t * t * t
		}
		return 1 - math.Pow(-2*t+2, 3)/2
	}
	return 1 - math.Pow(1-t, 3)
}

func (u *UI) tween(key string, target, ms float64, curve int) float64 {
	tw := u.tweens[key]
	if tw == nil {
		tw = &tween{from: target, to: target, t0: -1e9, dur: 0}
		u.tweens[key] = tw
	}
	cur := tw.from + (tw.to-tw.from)*easeCurve(tw.curve, (u.t-tw.t0)/math.Max(tw.dur, 1e-6))
	if tw.dur <= 0 || u.t-tw.t0 >= tw.dur {
		cur = tw.to
	}
	if u.warming { // an idle pre-draw of another page never moves anything (it made the tab pill wander)
		return cur
	}
	if u.rec {
		// a thing that wasn't on screen last frame (another page, before a theme change) shows its value at once: it never
		// springs from a stale one when its page comes back (switches bounced after a theme change)
		gone := tw.seen+2 < u.frameNo
		tw.seen = u.frameNo
		if gone && target != tw.to {
			tw.from, tw.to, tw.dur = target, target, 0
			return target
		}
	}
	if target != tw.to {
		k := speedOf(u.set.Glass.Motion)
		tw.from, tw.to, tw.t0, tw.dur, tw.curve = cur, target, u.t, ms/1000*k, curve
		if tw.dur <= 0 {
			return target
		}
		u.busy = true
		return cur
	}
	if u.t-tw.t0 < tw.dur {
		u.busy = true
	}
	return cur
}

// menuBody: menus, tooltips and toasts - liquid glass over the theme's own menu colour, so text always reads
func (u *UI) menuBody(c *mCanvas, x, y, w, h, r float64) {
	u.drawGlass(c, x, y, w, h, r, withA(T.dialog, .84), 0, 0, 0, 0, 0)
}

// paintGlass: (glass themes) / (flat themes) for a small part, without a shadow
func (u *UI) paintGlass(c *mCanvas, x, y, w, h, r float64, fill mCol, top, bottom float64) {
	path := [][]mPt{roundRect(x, y, w, h, r)}
	if !T.glass {
		fb := fill
		fb.A *= .93
		c.fill(path, linear(mPt{x, y}, mPt{x, y + h}, fill, fb))
		if T.sheenK > 0 && top > 0 {
			c.fill(path, linear(mPt{x, y}, mPt{x, y + math.Min(h, 28*u.s)}, sheen(math.Min(1, top*.3)*255), withA(c8(255, 255, 255, 255), 0)))
		}
		if T.line.A > 0 {
			c.outline(roundRect(x+.5, y+.5, w-1, h-1, r), true, 1, false, solid(T.line))
		}
		return
	}
	ft, fb := fill, fill
	ft.A = math.Min(1, fill.A*1.3)
	fb.A = fill.A * .78
	c.fill(path, linear(mPt{x, y}, mPt{x, y + h}, ft, fb))
	if T.sheenK > 0 && top > 0 {
		c.fill(path, linear(mPt{x, y}, mPt{x, y + h*.62}, sheen(math.Min(1, top*.3)*255), withA(c8(255, 255, 255, 255), 0)))
	}
	c.outline(roundRect(x+.5, y+.5, w-1, h-1, math.Max(0, r-.5)), true, 1, false,
		linear(mPt{x, y}, mPt{x + w, y + h}, withA(c8(255, 255, 255, 255), math.Min(1, top*1.8)), withA(c8(255, 255, 255, 255), math.Min(1, (bottom+.12)*1.3))))
}

// parallelRows: rows [y0, y1) split over the CPU's cores (for whole-window mixes)
func parallelRows(y0, y1 int, f func(a, b int)) {
	n := min(12, runtime.GOMAXPROCS(0))
	if y1-y0 < 64 || n == 1 {
		f(y0, y1)
		return
	}
	var wg sync.WaitGroup
	var bad atomic.Value
	run := func(i int) {
		defer wg.Done()
		defer func() {
			if r := recover(); r != nil {
				bad.Store(fmt.Sprint(r))
			}
		}()
		f(y0+(y1-y0)*i/n, y0+(y1-y0)*(i+1)/n)
	}
	wg.Add(n)
	for i := 1; i < n; i++ {
		go run(i)
	}
	run(0)
	wg.Wait()
	if r := bad.Load(); r != nil {
		panic(r)
	}
}

// ---- theme switch: a clean diagonal edge sweeps from the old theme to the new one, lit in the new theme's
// accent - a soft glow and a faint sheen trail it, a fine bright line rides on it, a light shadow falls just ahead of
// it, and sparks peel off it and fade (760 ms; TILT 0.30, GLOW 190, SHEEN 540, SHADE 120, 30 sparks)
type wipeFx struct {
	old             []byte
	t0              float64
	nx, ny, s0, s1  float64
	dlo, dhi        float64
	acc, acc2, core mCol
	dark            bool
	sparks          [][6]float64
}

func (u *UI) startWipe(newKey string) {
	oldIdx, newIdx := 0, 0
	keys := append([]string(nil), themeOrder...)
	for _, c := range u.set.Custom {
		keys = append(keys, "c:"+c.ID)
	}
	for i, k := range keys {
		if k == u.set.Theme {
			oldIdx = i
		}
		if k == newKey {
			newIdx = i
		}
	}
	if speedOf(u.set.Glass.Motion) > .001 && u.win != nil && len(u.win.Pix) == u.W*u.H*4 {
		t := themes[u.baseKey(newKey)]
		w := &wipeFx{old: append([]byte(nil), u.win.Pix...), t0: u.t, acc: t.brand, acc2: t.lavender, dark: t.dark}
		w.core = c8(255, 255, 255, 255)
		if !t.dark {
			w.core = mixC(t.brand, c8(0, 0, 0, 255), .13)
		}
		tilt := 0.30
		w.nx, w.ny = math.Cos(tilt), math.Sin(tilt)
		if newIdx < oldIdx {
			w.nx, w.ny = -w.nx, -w.ny
		}
		dx, dy := -w.ny, w.nx
		lo, hi, dlo, dhi := math.Inf(1), math.Inf(-1), math.Inf(1), math.Inf(-1)
		for _, p := range [][2]float64{{0, 0}, {float64(u.W), 0}, {0, float64(u.H)}, {float64(u.W), float64(u.H)}} {
			sp := p[0]*w.nx + p[1]*w.ny
			v := p[0]*dx + p[1]*dy
			lo, hi, dlo, dhi = math.Min(lo, sp), math.Max(hi, sp), math.Min(dlo, v), math.Max(dhi, v)
		}
		sc := u.s
		w.s0, w.s1, w.dlo, w.dhi = lo-24*sc, hi+(540+40)*sc, dlo, dhi
		seed := uint32(u.frameNo*2654435761 + 12345)
		rnd := func(a, b float64) float64 {
			seed ^= seed << 13
			seed ^= seed >> 17
			seed ^= seed << 5
			return a + (b-a)*float64(seed%10000)/10000
		}
		for i := 0; i < 30; i++ {
			w.sparks = append(w.sparks, [6]float64{rnd(.06, .78), rnd(dlo, dhi), rnd(.26, .52), rnd(16, 70) * sc, rnd(.9, 2) * sc, rnd(0, 1)})
		}
		u.wipe = w
	}
	u.set.Theme = newKey
	u.save()
	u.applyTheme()
	u.changed = true
}

func smoothStep(a, b, x float64) float64 {
	t := clampF((x-a)/math.Max(b-a, 1e-9), 0, 1)
	return t * t * (3 - 2*t)
}

func (u *UI) composeWipe(win *mCanvas) {
	w := u.wipe
	dur := .76 * speedOf(u.set.Glass.Motion)
	t := (u.t - w.t0) / dur
	if t >= 1 {
		u.wipe = nil
		copy(win.Pix, u.back.Pix)
		return
	}
	sc := u.s
	s := w.s0 + (w.s1-w.s0)*easeCurve(curveIO, t)
	env := smoothStep(0, .06, t) * (1 - smoothStep(.88, 1, t))
	kk := 1.0
	if !w.dark {
		kk = .6
	}
	W, H := u.W, u.H
	const shade, glow, sheenW = 120.0, 190.0, 540.0
	if !gpuWipe(win.Pix, w.old, u.back.Pix, W, H, s, w.nx, w.ny, sc, env, kk, w.dark, w.acc, w.core) {
		// per pixel: which picture, then the light (screen-blended on dark themes)
		parallelRows(0, H, func(ya, yb int) {
			for y := ya; y < yb; y++ {
				o := y * W * 4
				row, oldR, newR := win.Pix[o:o+W*4], w.old[o:o+W*4], u.back.Pix[o:o+W*4]
				xe := (s - float64(y)*w.ny) / w.nx // where the edge crosses this row
				xi := clampI(int(math.Floor(xe)), 0, W)
				if w.nx > 0 {
					copy(row[:xi*4], newR[:xi*4])
					copy(row[xi*4:], oldR[xi*4:])
				} else {
					copy(row[:xi*4], oldR[:xi*4])
					copy(row[xi*4:], newR[xi*4:])
				}
				if env <= .002 {
					continue
				}
				// the band of light around the edge on this row
				xa := (s - sheenW*sc - float64(y)*w.ny) / w.nx
				xb := (s + shade*sc - float64(y)*w.ny) / w.nx
				if xa > xb {
					xa, xb = xb, xa
				}
				for x := max(0, int(xa)); x < min(W, int(xb)+2); x++ {
					d := (float64(x)+.5)*w.nx + (float64(y)+.5)*w.ny - s // + ahead (old), - behind (new)
					i := x * 4
					b, g, r := float64(row[i]), float64(row[i+1]), float64(row[i+2])
					over := func(col mCol, a float64) {
						if a <= 0 {
							return
						}
						b, g, r = b+(col.B-b)*a, g+(col.G-g)*a, r+(col.R-r)*a
					}
					light := func(col mCol, a float64) {
						if a <= 0 {
							return
						}
						if w.dark { // screen
							b, g, r = b+a*col.B*(1-b/255), g+a*col.G*(1-g/255), r+a*col.R*(1-r/255)
						} else {
							over(col, a)
						}
					}
					if d >= 0 && d < shade*sc {
						over(c8(0, 0, 0, 255), 64./255*env*(1-d/(shade*sc)))
					}
					if d < -glow*.3*sc && d > -sheenW*sc { // sheen: 0 ... 20 at .78 ... 0
						q := (d + sheenW*sc) / ((sheenW - glow*.3) * sc)
						a := 0.0
						if q < .78 {
							a = q / .78
						} else {
							a = 1 - (q-.78)/.22
						}
						light(c8(255, 255, 255, 255), 20./255*env*kk*a)
					}
					if d < 0 && d > -glow*sc { // accent glow: 0 ... 52 at .62 ... 128 at the edge
						q := (d + glow*sc) / (glow * sc)
						a := 0.0
						if q < .62 {
							a = 52 * q / .62
						} else {
							a = 52 + (128-52)*(q-.62)/.38
						}
						light(w.acc, a/255*env*kk)
					}
					ad := math.Abs(d)
					if ad < 3*sc+1 { // the edge: a soft accent line with a fine bright core
						over(w.acc, 120./255*env*clampF(3*sc+.5-ad, 0, 1))
						over(w.core, 235./255*env*clampF(.75*sc+.5-ad, 0, 1))
					}
					row[i], row[i+1], row[i+2] = byte(clampF(b, 0, 255)+.5), byte(clampF(g, 0, 255)+.5), byte(clampF(r, 0, 255)+.5) // (as the shader rounds)
				}
			}
		})
	}
	// sparks: born on the edge, drifting back into the new theme as they fade
	if env > .002 {
		dx, dy := -w.ny, w.nx
		for _, sp := range w.sparks {
			tb, v, life, drift, size, hue := sp[0], sp[1], sp[2], sp[3], sp[4], sp[5]
			age := (t - tb) * dur / life
			if age <= 0 || age >= 1 {
				continue
			}
			sb := w.s0 + (w.s1-w.s0)*easeCurve(curveIO, tb) - drift*age
			x, y := w.nx*sb+dx*v, w.ny*sb+dy*v
			if x < -24 || y < -24 || x > float64(W)+24 || y > float64(H)+24 {
				continue
			}
			al := math.Sin(math.Pi*age) * env
			r := size * (1.35 - .45*age)
			col := w.acc
			if hue >= .62 {
				col = w.acc2
			}
			win.fill([][]mPt{circlePoly(x, y, r*4.5)}, radial(mPt{x, y}, r*4.5, withA(col, 120./255*al), withA(col, 0)))
			win.fill([][]mPt{circlePoly(x, y, r)}, solid(withA(w.core, 235./255*al)))
		}
	}
}

// Drop only derived surfaces. The next frame rebuilds from app and engine state.
// idleTrim488: 5 s with nothing moving and no input - the scratch buffers only drawing new glass or warming pages use
// are let go and the memory goes back to Windows (once per still spell; nothing on screen changes)
func (u *UI) idleTrim488() {
	if u.busy || u.pop != nil || u.pfx != nil || u.wipe != nil || u.intro != nil || time.Since(u.lastInput) < 5*time.Second {
		u.trimmed = false
		return
	}
	if u.trimmed {
		return
	}
	u.trimmed = true
	if u.warm != nil { // (pages not warmed yet keep their scratch canvas)
		all := true
		key := T.key + "|" + itoa(u.W) + "x" + itoa(u.H) + "|" + ftoa(u.s) + "|" + itoa(int(u.staticGen))
		for p := 0; p < numPages; p++ {
			all = all && (p == u.page || u.warm[key+"|p"+itoa(p)])
		}
		if all {
			u.scratch = nil
		}
	}
	scrSharp, scrFrost, scrTmp, scrCols = nil, nil, nil, nil
	u.swb = swBuffers{}
	go debug.FreeOSMemory()
}

func (u *UI) releaseDrawing() {
	u.modal = modalTransition{}
	u.bg, u.win, u.back, u.scratch = nil, nil, nil, nil
	u.feedbackGlass = [4]fieldGlass{}
	u.pfx, u.wipe, u.intro = nil, nil, nil
	u.swb = swBuffers{}
	u.grabbed, u.reuseGlass = nil, nil
	u.full = true
	releaseGlassGPU()
	clear(glassCache)
	clear(glassProgs)
	clear(layerCache)
	clear(scaleCache)
	scrSharp, scrFrost, scrTmp, scrCols = nil, nil, nil, nil
}

// warmUp: while nothing happens, draw the other pages once off screen, so their cards and glass are ready the
// first time they open. New glass keeps its time budget per pass.
func (u *UI) warmUp() {
	key := T.key + "|" + itoa(u.W) + "x" + itoa(u.H) + "|" + ftoa(u.s) + "|" + itoa(int(u.staticGen))
	if u.warm == nil || u.warm["key"] != true || u.warm[key] != true {
		if u.warm == nil || !u.warm[key] {
			u.warm = map[string]bool{"key": true, key: true}
		}
	}
	for p := 0; p < numPages; p++ {
		pk := key + "|p" + itoa(p)
		if p == u.page || u.warm[pk] {
			continue
		}
		if u.scratch == nil || u.scratch.W != u.W || u.scratch.H != u.H {
			u.scratch = newCanvas(u.W, u.H, make([]byte, u.W*u.H*4))
		}
		copy(u.scratch.Pix, u.bg)
		cur, redo := u.page, u.redo
		u.page = p
		u.redo = nil
		u.paintClip = [4]int{0, 0, u.W, u.H}
		u.scratch.resetClip()
		u.warming = true
		u.warmAgain = false
		oh, ogd := u.hclip, u.glassDY
		func() {
			defer func() { recover() }()
			u.ui.draw(u.scratch)
		}()
		u.hclip, u.glassDY = oh, ogd
		u.warming = false
		done := len(u.redo) == 0 && !u.warmAgain // nothing was left for later: this page is ready
		u.page, u.redo = cur, redo
		if done {
			u.warm[pk] = true
		} else {
			u.busy = false
		}
		return // one page (or part of one) per idle frame
	}
	u.scratch = nil
}

// accFx: the colour of a menu's ripples - the accent, lightened a little so it glows (white stays white)
func accFx() mCol { return mixC(accentOne(), c8(255, 255, 255, 255), .3) }

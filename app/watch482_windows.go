package main

import (
	"context"
	"errors"
	"math"
	"slices"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

type watchRun482 struct {
	clk             *clock488 // where playback is, at its speed
	div             int       // one of every div frames is shown (very fast clips)
	variable        bool      // the frame rate varies (or frames are missing)
	bars            bars488
	noBlack         bool
	initialMute     bool
	levels          *levels483
	fps             float64
	mu              sync.Mutex
	frame           Frame
	pos, duration   float64
	done, audioFail bool
	began           time.Time
	err             string
	cancel          context.CancelFunc
}
type watch482 struct {
	clips                      bool      // the Clips page's open clip (Library's viewer otherwise)
	from, put                  float64   // where playback started; where the playhead was put (it never steps back from there)
	stepUsed                   time.Time // when Q or E was last pressed
	speed                      float64
	zoom                       zoom488
	view                       rect    // where the picture is
	box                        rect    // where there's room for it
	born                       float64 // when the clip's own picture first showed (hero18.go: the card's shows until then, and fades)
	thumb                      *Thumb
	src                        [2]int
	bars                       bars488
	step                       *step488
	stepping                   bool // a frame asked for with Q / E is on its way
	held                       Frame
	mixes                      map[string]*levels483
	display                    display483
	displayTime                float64
	levels                     *levels483
	mixer                      bool
	path                       string
	items                      []string
	index                      int
	run                        *watchRun482
	paused, mute, drag, resume bool
	pos, duration, lo, hi      float64
	strip                      *strip482
	stopStrip                  context.CancelFunc
	result                     string
	lastLo, lastHi             float64
	parked                     bool // (Clips: nothing's playing or read yet: the page is still coming in)
}
type trimJob482 struct {
	path     string
	from, to float64
	gains    []int
	master   int
	more     trim18
	progress atomic.Int32
	cancel   context.CancelFunc
	done     chan trimResult482
}
type trimResult482 struct {
	out string
	err error
}

func (a *appUI) wake482() func() {
	if a.u.eng.wake != nil {
		return a.u.eng.wake
	}
	return func() {}
}
func (a *appUI) openWatch(path string) {
	if path == "" {
		return
	}
	grows := a.watch.path == "" && a.heroOpen(path) // (out of its card: hero18.go)
	a.closeWatch()
	a.watch.speed = 1
	master488.Store(int32(clampI(a.u.set.MasterVol, 0, 200)))
	if !grows {
		a.u.startPageFx() // (no card to come from: with the page entrance)
	}
	v := &a.watch
	shown := first488(a.u.clips488()).Items // (the next clip is the next one of the game you're looking at)
	if !hasClip488(shown, path) {
		shown = a.u.eng.st.Lib().Items
	}
	for _, it := range shown {
		if it.P == path {
			v.index = len(v.items)
		}
		v.items = append(v.items, it.P)
	}
	if len(v.items) == 0 || v.items[v.index] != path {
		v.items = []string{path}
		v.index = 0
	}
	v.mixer = !a.u.set.TracksHidden // (the tracks panel stays open unless you close it)

	a.stepWatch(0)
}
func (a *appUI) closeWatch() {
	v := &a.watch
	if v.path != "" && !v.clips && !a.heroLeave('c', v.path, 0) {
		a.u.startPageFx()
	}
	if v.clips {
		a.clipsKeep()
	}
	a.stepDrop()
	if !v.clips {
		a.peekEnd18()
	}
	v.display.close()
	if v.run != nil {
		v.run.cancel()
	}
	if v.stopStrip != nil {
		v.stopStrip()
	}
	*v = watch482{}
	a.u.full = true
}
func (a *appUI) stepWatch(delta int) {
	if n := len(a.watch.items); n > 0 {
		a.goWatch((a.watch.index+delta+n)%n, delta, a.watch.items)
	}
}

// goWatch: on to items[idx], which comes in from the side dir says (0: it's just there)
func (a *appUI) goWatch(idx, dir int, items []string) {
	v := &a.watch
	a.stepDrop()
	a.peekEnd18()
	if dir != 0 {
		a.heroLeave('s', items[idx], float64(dir))
	}
	if v.run != nil {
		v.run.cancel()
	}
	if v.stopStrip != nil {
		v.stopStrip()
	}
	if v.mixes == nil {
		v.mixes = map[string]*levels483{}
	}
	if v.levels != nil {
		v.mixes[v.path] = v.levels
	}
	v.display.leave() // (the last picture stays until the page shows the next clip)
	v.display.run = nil
	*v = watch482{path: items[idx], index: idx, items: items, mute: v.mute, mixes: v.mixes, levels: v.mixes[items[idx]], display: v.display, mixer: v.mixer, speed: v.speed}
	if v.levels != nil {
		v.levels.muted.Store(v.mute)
	}
	a.u.full = true
	a.startWatch(0)
	a.u.changed = true
}

// heroLeave: the player's picture sets off: back to its card (c), or out of the way of the next clip's (s)
func (a *appUI) heroLeave(kind byte, path string, dir float64) bool {
	u, v := a.u, &a.watch
	view := v.view
	if kind == 's' && view.w < 2 { // (no picture of the clip yet: the next one slides in all the same)
		view = v.box
	}
	if v.clips || view.w < 2 || u.win == nil || u.pfx != nil && u.pfx.kind != nil && !u.pfx.first || u.hero != nil && kind == 's' {
		return false
	}
	at := rect{math.Round(view.x), math.Round(view.y), math.Round(view.w), math.Round(view.h)}
	if v.display.visible && v.view.w >= 2 && v.run != nil { // (on a surface of its own: into the window's own picture, which shows once that goes)
		v.run.mu.Lock()
		f := v.run.frame
		var px []byte
		if f.W > 0 && len(f.Pix) == f.W*f.H*3/2 {
			px = partNV12(f.Pix, f.W, f.H, part488(v.bars, &v.zoom, f.W, f.H), int(at.w), int(at.h))
		}
		v.run.mu.Unlock()
		if px == nil {
			return false
		}
		u.win.resetClip()
		blitBGRA(u.win, px, int(at.w), int(at.h), int(at.x), int(at.y), nil)
	}
	pic := cutPiece18(u.win, at)
	if kind == 's' {
		pic = &glassPiece{w: u.W, h: u.H, px: append([]byte(nil), u.win.Pix...)}
	}
	if pic == nil || !u.heroStart(kind, path, *pic, at) {
		return false
	}
	u.hero.dir, u.hero.box, u.hero.known = dir, v.box, false
	return true
}
func (a *appUI) startWatch(at float64) { a.seekWatch(at, false) }
func (a *appUI) seekWatch(at float64, still bool) {
	v := &a.watch
	v.parked = false
	a.stepDrop()
	if v.speed <= 0 {
		v.speed = 1
	}
	black := false
	if v.run != nil {
		v.run.cancel()
		v.run.mu.Lock()
		black = v.run.noBlack
		if f := v.run.frame; f.W > 0 {
			v.held = f
			v.held.Pix = slices.Clone(f.Pix)
		}
		v.run.mu.Unlock()
	}
	ctx, cancel := context.WithCancel(context.Background())
	p := &watchRun482{cancel: cancel, pos: at, levels: v.levels, initialMute: v.mute, began: time.Now(), clk: newClock488(v.speed), bars: v.bars, noBlack: black}
	v.run = p
	v.pos, v.from, v.put = at, at, 0
	v.paused = still
	path, wake := v.path, a.wake482()
	go func() { defer caught48("player"); p.decode(ctx, path, at, still, still, wake) }()
}

// watchSeek: to a moment, on the frame of the clip that's shown then, playing on or standing still. The playhead stays where it was put
func (a *appUI) watchSeek(t float64, play bool) {
	v := &a.watch
	at := t
	if p := v.run; p != nil {
		p.mu.Lock()
		if p.fps > 0 {
			at = max(0, (math.Round(t*p.fps)-.2)/p.fps)
		}
		p.mu.Unlock()
	}
	a.seekWatch(at, !play)
	v.pos, v.put = t, t
}
func (a *appUI) pauseWatch() {
	v := &a.watch
	if v.run != nil {
		v.run.cancel()
		v.paused = true
	}
}
func (a *appUI) toggleWatch() {
	v := &a.watch
	if !v.paused {
		if v.run != nil {
			v.run.mu.Lock()
			v.pos = v.run.pos
			v.run.cancel() // (in one go: a frame that came in between was shown after the pause)
			v.run.mu.Unlock()
		}
		a.pauseWatch()
		a.stepReady() // (Q and E answer at once)
		return
	}
	if v.clips { // (anywhere in the clip plays; at its end, the kept part again)
		if v.pos >= v.duration-.06 {
			v.pos = v.lo
		}
	} else if v.pos >= v.hi-.06 || v.pos < v.lo {
		v.pos = v.lo
	}
	at := v.pos
	if p := v.run; p != nil && p.fps > 0 { // (just before the shown frame's own time: playback starts on that very frame)
		at = max(0, at-.2/p.fps)
	}
	a.startWatch(at)
}
func (a *appUI) beginRename(path string) {
	if path == "" {
		return
	}
	u := a.u
	if a.trim != nil && a.trim.path == path {
		u.say("Wait for this export to finish")
		return
	}
	for _, it := range u.eng.st.Queue().Items {
		if strings.EqualFold(it.Path, path) || strings.EqualFold(it.Out, path) && it.St == 1 {
			u.say("Remove the video from Clips before renaming it")
			return
		}
	}
	if a.watch.path == path {
		if a.watch.stopStrip != nil {
			a.watch.stopStrip()
		}
		a.pauseWatch()
	}
	t := []rune(stem(path))
	u.edit = &textEdit{id: "library:name", text: t, caret: len(t), commit: func(name string) {
		if a.watch.path == path {
			a.watch.stopStrip = nil
		}
		if name == stem(path) {
			return
		}
		next, err := renameWatch482(path, name)
		if err != nil {
			u.say(err.Error())
			return
		}
		if a.watch.path == path {
			v := &a.watch
			v.path = next
			v.items[v.index] = next
			v.strip = nil
		}
		u.eng.Click(IDL_REFRESH)
		u.say("Renamed to " + stem(next))
		u.full = true
	}}
	u.full = true
	u.changed = true
}
func (a *appUI) trimStart(share bool) {
	v := &a.watch
	if a.trim != nil || v.hi <= v.lo {
		return
	}
	a.pauseWatch()
	ctx, cancel := context.WithCancel(context.Background())
	job := &trimJob482{master: int(master488.Load()), gains: v.levels.snapshot(), more: trim18{v.levels.how18(), a.gameLine18(v.path)}, path: v.path, from: v.lo, to: v.hi, cancel: cancel, done: make(chan trimResult482, 1)}
	a.trim = job
	wake := a.wake482()
	eng := a.u.eng
	mb := a.shareLimit486()
	fps := a.u.trimFPS488()
	clean := v.bars.filter()
	job48("trim", func() {
		defer cancel()
		out, e := "", errors.New("The export failed. Details are in app.log")
		defer func() {
			job.done <- trimResult482{out, e}
			wake()
		}()
		out, e = exportTrim488(ctx, job.path, job.from, job.to, func(n int) { job.progress.Store(int32(n)); wake() }, fps, mb, job.master, clean, job.more, job.gains...)
		if e == nil {
			eng.Click(IDL_REFRESH)
			if share {
				eng.shareSized486(out, "watch:share", 0) // (already made at the chosen size and frame rate)
			}
		}
	})
}
func (a *appUI) watchTick() {
	a.binTick()
	if v := &a.watch; v.path != "" {
		if want := pageLibrary; a.u.page != want && !v.clips || v.clips && a.u.page != pageClips {
			a.closeWatch()
		} else if v.step != nil && v.paused && !v.stepping && time.Since(v.stepUsed) > 20*time.Second {
			a.stepDrop() // (up to 190 MB of frames kept for Q and E: not while nobody steps)
		}
	}
	if j := a.trim; j != nil {
		select {
		case r := <-j.done:
			if r.err != nil {
				a.u.say(r.err.Error())
			} else {
				if a.watch.path == j.path && slices.Equal(a.watch.levels.snapshot(), j.gains) && slices.Equal(a.watch.levels.how18(), j.more.how) && j.master == int(master488.Load()) {
					a.watch.result = r.out
					a.watch.lastLo = j.from
					a.watch.lastHi = j.to
				}
				a.u.say("Saved " + stem(r.out) + ".mp4 beside the original")
			}
			a.trim = nil
			a.u.changed = true
		default:
		}
	}
}
func (a *appUI) watchKey(e event) bool {
	if a.watch.path == "" {
		return false
	}
	switch e.vk {
	case 27:
		a.closeWatch()
	case 37:
		a.stepWatch(-1)
	case 39:
		a.stepWatch(1)
	case 32:
		a.toggleWatch()
	case 'Q', 'E':
		if e.mods&5 != 0 { // (Ctrl or Alt: not ours)
			return false
		}
		a.frameStep488(map[uintptr]int{'Q': -1, 'E': 1}[e.vk])
	case 0xDB, 0xDD: // [ ]
		a.watchSpeed(speeds488[clampI(speedIndex488(a.watch.speed)+map[uintptr]int{0xDB: -1, 0xDD: 1}[e.vk], 0, len(speeds488)-1)])
	case 'I':
		a.watch.lo = clampF(a.watch.pos, 0, max(0, a.watch.hi-.1))
	case 'O':
		a.watch.hi = clampF(a.watch.pos, min(a.watch.duration, a.watch.lo+.1), a.watch.duration)
	case 0x71:
		a.beginRename(a.watch.path)
	case 46: // (held down it's one clip, not one after the other)
		if e.mods == 0 && !e.held {
			a.watchDelete(a.watch.path)
		}
	case 'M':
		a.watch.mute = !a.watch.mute
		if a.watch.levels != nil {
			a.watch.levels.muted.Store(a.watch.mute)
		}
	}
	a.u.changed = true
	return true
}
func (a *appUI) watchDraw(c *mCanvas, r rect) {
	u, v := a.u, &a.watch
	s := u.s
	a.watchState()
	video := rect{r.x + 56*s, r.y + 48*s, r.w - 112*s, max(8*s, r.h-196*s)}
	panel := rect{}
	if v.mixer { // (its room is kept from the start: the picture never moves over for it)
		pw := min(290*s, r.w*.32)
		video.w -= pw + 12*s
		panel = rect{video.x + video.w + 12*s, video.y, pw, video.h}
	}
	a.watchPicture(c, video, nil)
	if panel.w > 0 {
		l := v.levels
		if l == nil {
			l = &levels483{}
		}
		a.watchMixer483(c, panel, l)
	}
	if u.btn(c, "watch:back", rect{r.x, r.y, 94 * s, 34 * s}, "‹  Library", stGlass, true, "Back to Library · Escape") {
		a.closeWatch()
		return
	}
	if a.watchBin(c, rect{r.x + r.w - 94*s, r.y, 94 * s, 34 * s}) {
		return
	}
	// 1.48: the clip's name, large, over the picture: click it to rename (Enter or clicking away saves, Escape cancels)
	head := rect{r.x + 106*s, r.y - 2*s, r.w - 212*s, 38 * s}
	if u.edit != nil && u.edit.id == "library:name" {
		u.textBox(c, "library:name", head, stem(v.path), false, true, "Enter or clicking away saves · Escape cancels", nil)
	} else {
		hv := u.ease("watch:title#h", b2f(u.hovered("watch:title")), 18)
		name := u.fit(stem(v.path), 19, head.w-24*s, true)
		u.mark("watch:title", head, newH().s(name).f(hv).h)
		u.addHit("watch:title", head, true, "Click to rename · F2")
		if !c.NoDraw {
			if hv > .01 {
				rrFill(c, head.x, head.y, head.w, head.h, 12*s, ink(22*hv), nil, 0)
			}
			u.textC(c, head, name, 19, textC(), true)
		}
		if u.clicked == "watch:title" {
			a.beginRename(v.path)
		}
	}
	y := video.cy() - 21*s
	if u.btn(c, "watch:prev", rect{r.x + 4*s, y, 42 * s, 42 * s}, "‹", stGlass, len(v.items) > 1, "Previous video · Left arrow") {
		a.stepWatch(-1)
		return
	}
	if u.btn(c, "watch:next", rect{r.x + r.w - 46*s, y, 42 * s, 42 * s}, "›", stGlass, len(v.items) > 1, "Next video · Right arrow") {
		a.stepWatch(1)
		return
	}
	y = r.y + r.h - 138*s
	play := "Pause"
	if v.paused && !(v.drag && v.resume) { // (held still by the pointer on its timeline: it goes on)
		play = "Play"
	}
	if u.btn(c, "watch:play", rect{r.x, y, 82 * s, 32 * s}, play, stGlass, true, "Play or pause · Space") {
		a.toggleWatch()
	}
	audio := "Mute"
	if v.mute {
		audio = "Unmute"
	}
	if u.btn(c, "watch:mute", rect{r.x + 90*s, y, 88 * s, 32 * s}, audio, stGlass, true, "Toggle audio · M") {
		v.mute = !v.mute
		if v.levels != nil {
			v.levels.muted.Store(v.mute)
		}
	}
	if u.btn(c, "watch:audio", rect{r.x + 186*s, y, 96 * s, 32 * s}, "Tracks", map[bool]int{true: stOn, false: stGlass}[v.mixer], v.levels != nil && len(v.levels.names) > 0, "Audio tracks, file size and frame rate (stays open)") {
		v.mixer = !v.mixer
		u.set.TracksHidden = !v.mixer
		u.save()
		u.full = true
		u.changed = true
	}
	left := r.x + 290*s
	sp := rect{left, y, 84 * s, 32 * s}
	if r.w >= 1130*s { // the speeds, right beside the playback buttons
		sp.w = 292 * s
	}
	a.speedBar488(c, sp, r.w >= 1130*s, v.speed, a.watchSpeed)
	left += sp.w + 8*s
	if v.paused || v.drag || math.Abs(v.pos-v.displayTime) > .032 {
		v.displayTime = v.pos
	}
	stamp := fmtTime(v.displayTime) + "  /  " + fmtTime(v.duration) + "     ·     " + itoa(v.index+1) + " of " + itoa(len(v.items))
	if z := v.zoom.level(); z > 1.01 {
		stamp += "     ·     " + strconv.FormatFloat(z, 'f', 1, 64) + "× zoom"
	}
	u.mark("watch:time", rect{left, y, max(1, r.x+r.w-112*s-left), 32 * s}, newH().s(stamp).h)
	if !c.NoDraw {
		u.textC(c, rect{left, y, max(1, r.x+r.w-112*s-left), 32 * s}, stamp, 13, textC(), false)
	}
	if u.btn(c, "watch:reset", rect{r.x + r.w - 104*s, y, 104 * s, 32 * s}, "Reset trim", stQuiet, v.lo > 0 || v.hi < v.duration, "Restore the full range") {
		v.lo = 0
		v.hi = v.duration
	}
	a.watchBar(c, rect{r.x + 10*s, y + 43*s, r.w - 20*s, 43 * s})
	y = r.y + r.h - 39*s
	valid := v.hi > v.lo
	bw := math.Min(150*s, r.w*.22)
	if j := a.trim; j != nil {
		pct := int(j.progress.Load())
		if u.btn(c, "watch:cancel", rect{r.x + r.w - 2*bw, y, 2 * bw, 36 * s}, "Exporting "+itoa(pct)+"%   ·   Cancel", stGlass, true, "Cancel trim export") {
			j.cancel()
		}
		u.uploadBar(c, "watch:cancel", rect{r.x + r.w - 2*bw, y, 2 * bw, 36 * s}, pct)
	} else {
		if u.btn(c, "watch:export", rect{r.x + r.w - 2*bw - 8*s, y, bw, 36 * s}, "Export trim", stGlass, valid, "Save a new MP4 beside the original with mixed audio") {
			a.trimStart(false)
		}
		if v.result != "" && v.lo == v.lastLo && v.hi == v.lastHi {
			u.linkButton(c, "watch:share", rect{r.x + r.w - bw, y, bw, 36 * s}, v.result)
		} else if u.btn(c, "watch:share", rect{r.x + r.w - bw, y, bw, 36 * s}, "Share trim", stPrimary, valid, "Export this range, upload the MP4 publicly and copy its link") {
			a.trimStart(true)
		}
	}
	label := fmtTime(v.lo) + "  –  " + fmtTime(v.hi) + "     ·     " + fmtTime(v.hi-v.lo) + " selected"
	area := rect{r.x, y, r.w - 2*bw - 26*s, 36 * s} // (size and frame rate: under the audio tracks)
	if area.w < 245*s {
		label = fmtTime(v.hi-v.lo) + " selected"
	}
	u.mark("watch:range", area, newH().s(label).h)
	if !c.NoDraw {
		u.textC(c, area, u.fit(label, 13, area.w, false), 13, textC(), false)
	}
}
func (a *appUI) watchBar(c *mCanvas, r rect) {
	u, v := a.u, &a.watch
	s := u.s
	if v.duration <= 0 {
		return
	}
	x := func(t float64) float64 { return r.x + clampF(t/v.duration, 0, 1)*r.w }
	u.addHit("watch:seek", r, true, "")
	for i, t := range []float64{v.lo, v.hi} {
		u.addHit("watch:edge"+itoa(i), rect{x(t) - 9*s + float64(2*i-1)*max(0, 9*s-(x(v.hi)-x(v.lo))/2), r.y - 4*s, 18 * s, r.h + 8*s}, true, "")
	}
	if u.rec && !u.warming {
		if u.pressed("watch:seek") || u.pressed("watch:edge0") || u.pressed("watch:edge1") {
			if !v.drag {
				v.resume = !v.paused && u.act == "watch:seek"
				v.drag = true
				a.pauseWatch()
				a.scrub.begin(v.pos)
			}
			t := clampF((u.mx-r.x)/r.w, 0, 1) * v.duration
			gap := min(v.duration, .1)
			switch u.act {
			case "watch:edge0":
				v.lo = clampF(t, 0, v.hi-gap)
				v.pos = v.lo
			case "watch:edge1":
				v.hi = clampF(t, v.lo+gap, v.duration)
				v.pos = max(v.lo, v.hi-.05)
			default:
				v.pos = min(t, max(0, v.duration-.05)) // (anywhere in the clip, outside the trim too: exactly there)
			}
			a.scrub.ask(u, v.pos, "peek", v.path)
		} else if v.drag && !u.down {
			v.drag = false
			a.scrub.when = time.Time{}
			a.scrub.ask(u, v.pos, "peek", v.path)
			a.watchSeek(v.pos, v.resume)
		}
	}
	end0, end1 := u.slideTo("watch:0", v.path, v.lo, v.drag), u.slideTo("watch:1", v.path, v.hi, v.drag || v.duration == 0)
	hash := newH().s(v.path).f(float64(v.bars.l), float64(v.bars.t)).f(end0, end1, r.w)
	var frames [10]*Frame
	if v.strip != nil {
		for i := range frames {
			frames[i] = v.strip.pix[i].Load()
			hash.f(b2f(frames[i] != nil))
		}
	}
	u.mark("watch:strip", rect{r.x - 10*s, r.y - 5*s, r.w + 20*s, r.h + 10*s}, hash.h)
	u.mark("watch:head", rect{x(v.pos) - 2*s, r.y - 5*s, 4 * s, r.h + 10*s}, newH().f(x(v.pos)).h)
	if c.NoDraw {
		return
	}
	fillRRectOpaque(c, r, 4*s, 25, 25, 25)
	for i, f := range frames {
		if f != nil {
			f = v.strip.clean(i, f, v.bars, v.src)
			blitScaledFast(c, &glassPiece{w: f.W, h: f.H, px: f.Pix}, r.x+float64(i)*r.w/10, r.y, r.w/10, r.h, 1)
		}
	}
	lo, hi := x(end0), x(end1)
	for _, b := range []rect{{r.x, r.y, lo - r.x, r.h}, {hi, r.y, r.x + r.w - hi, r.h}} {
		if b.w > 0 {
			rrFill(c, b.x, b.y, b.w, b.h, 0, c8(0, 0, 0, 175), nil, 0)
		}
	}
	c.outline(roundRect(lo, r.y, hi-lo, r.h, 4*s), true, 2*s, false, solid(u.accent))
	for _, xx := range []float64{lo, hi} {
		rrFill(c, xx-6*s, r.y-2*s, 12*s, r.h+4*s, 5*s, u.accent, nil, 0)
		rrFill(c, xx-s, r.cy()-6*s, 2*s, 12*s, s, withA(textC(), .7), nil, 0)
	}
	rrFill(c, x(v.pos)-s, r.y-4*s, 2*s, r.h+8*s, s, c8(255, 255, 255, 255), nil, 0)
}

// watchState: where the player is, once a frame
func (a *appUI) watchState() {
	u, v := a.u, &a.watch
	if u.rec && !u.warming {
		a.watchZoom()
		a.stepShow()
	}
	p := v.run
	p.mu.Lock()
	if p.frame.W > 0 {
		v.bars, v.src = p.bars, [2]int{p.frame.W, p.frame.H}
	}
	if v.levels != p.levels && p.levels != nil {
		v.levels = p.levels
		v.levels.muted.Store(v.mute)
	}
	if u.rec && !v.paused && !v.drag {
		v.pos = max(p.pos, v.put)
		if p.duration > 0 && v.duration == 0 {
			v.duration = p.duration
			v.hi = p.duration
		}
		end := v.hi
		if v.from >= v.hi-.06 { // (started past the trim's end, to see what's there)
			end = v.duration
		}
		if p.done || end > 0 && v.pos >= end {
			a.pauseWatch()
			if p.done && p.err == "" {
				v.pos = end
			}
		}
	}
	if u.rec && v.duration > 0 && v.stopStrip == nil && u.edit == nil && !v.parked { // (1.48: at once, not after the first picture)
		ctx, cancel := context.WithCancel(context.Background())
		v.stopStrip = cancel
		v.strip = &strip482{}
		s, path, dur, wake := v.strip, v.path, v.duration, a.wake482()
		go func() { defer caught48("timeline"); s.load(ctx, path, dur, wake) }()
	}
	p.mu.Unlock()
}

// watchPicture: the video itself, in the given area (Library's viewer and the Clips page): on the GPU when nothing lies over it
func (a *appUI) watchPicture(c *mCanvas, video rect, alt *Frame) {
	u, v := a.u, &a.watch
	s := u.s
	p := v.run
	p.mu.Lock()
	f := p.frame
	hint := p.err
	if f.W > 0 {
		v.held = Frame{}
		if u.rec && !v.drag && !v.clips && a.scrub.on { // (the player has the picture where it was let go)
			a.peekEnd18()
		}
	} else if v.held.W > 0 {
		f = v.held
		f.Seq = 0
	} else if hint == "" && v.duration == 0 {
		hint = "Opening video…"
	}
	if alt != nil { // (Clips: the engine's picture, while its timeline is dragged and until this player has its first)
		f, hint = *alt, ""
	}
	if !v.clips && a.scrub.on && (v.drag || p.frame.W == 0) { // (dragged, and until the player has the picture of where it was let go)
		if sh := a.scrub.pick(u.eng.FrameOf(0, peekItem18, int(video.w), int(video.h)), v.pos); sh != nil {
			alt = sh
			f, hint = *sh, ""
		} else if v.drag && v.strip != nil && v.duration > 0 && time.Since(a.scrub.from) > 400*time.Millisecond { // (one the engine can't open: the filmstrip's)
			if near := v.strip.pix[clampI(int(v.pos/v.duration*10), 0, 9)].Load(); near != nil {
				f = *near
			}
		}
		if v.drag {
			hint = fmtTime(v.pos)
		}
	}
	if p.audioFail {
		hint = "Audio unavailable"
	}
	// the card's picture until the clip's own is there, however long that takes; then one becomes the other
	card := 0.0
	if !v.clips {
		v.box = video
		if v.thumb == nil && v.born == 0 {
			for _, it := range u.eng.st.Lib().Items {
				if it.P == v.path {
					v.thumb = u.eng.st.Thumb(it.X)
					break
				}
			}
		}
		switch th := v.thumb; {
		case th == nil:
		case f.W == 0 && p.err == "":
			f = Frame{W: th.W, H: th.H, Pix: th.Pix}
			if card = 1; time.Since(p.began) < 1200*time.Millisecond {
				hint = ""
			}
		case f.W > 0:
			if v.born == 0 {
				v.born = u.t
			}
			if card = 1 - smooth5(clampF((u.t-v.born)/.16, 0, 1)); card <= 0 {
				v.thumb = nil
			} else {
				u.busy = true
			}
		}
	}
	// the picture alone, without a recording's bars: the theme is what's round it
	bars := v.bars
	v.view = rect{}
	sw, sh := f.W, f.H // (the bars are in the clip's own pixels)
	if alt != nil && v.src[0] > 0 {
		sw, sh = v.src[0], v.src[1]
	} else if f.W > 0 && len(f.Pix) != f.W*f.H*3/2 {
		bars = bars488{}
	}
	if f.W > 0 {
		v.view = fit488(video, bars, sw, sh)
	}
	part := part488(bars, &v.zoom, max(1, sw), max(1, sh))
	// the whole picture's place, of which the view shows a part: overlays go by it
	whole := rect{v.view.x - part.x*v.view.w/part.w, v.view.y - part.y*v.view.h/part.h, v.view.w / part.w, v.view.h / part.h}
	if !v.clips && u.rec {
		u.heroTo(v.path, v.view, card < 1 && f.W > 0)
	}
	layers := v.clips && a.layers.on(v.path)
	g := &v.display
	if u.rec && !u.warming {
		ready := false
		if theWin != nil && theWin.ui == u && !g.failed && u.hero == nil && u.pfx == nil {
			ready = g.prepared(theWin.hwnd, max(2, int(video.w)), max(2, int(video.h)), a.wake482())
		}
		if ready && hint == "" && f.W > 0 && !v.drag && !layers && alt == nil && !u.covered488(v.view) && u.pfx == nil && u.hero == nil && card == 0 && u.intro == nil && !u.modal.animating && !u.cfgComp && !u.eng.hidden.Load() && !g.failed {
			g.part = part
			if !g.draw(theWin.hwnd, v.view, p, f) {
				g.close()
				g.failed = true
			}
			if g.missed {
				u.busy = true
			}
		} else {
			g.leave()
		}
	}
	seq := f.Seq
	if g.visible {
		seq = 0
	}
	u.mark("watch:video", video, newH().s(v.path, hint).f(float64(seq), video.w, video.h, b2f(g.visible), card, v.view.w, v.view.h, v.zoom.z, v.zoom.x, v.zoom.y).h)
	u.addHit("watch:video", video, true, "")
	if layers && u.rec && f.W > 0 {
		a.watchLayers(c, whole, &f)
	}
	if !c.NoDraw {
		u.piece(c, video)
		if f.W == 0 {
			rrFill(c, video.x, video.y, video.w, video.h, 16*s, ink(10), nil, 0)
		}
		if g.visible { // The child swap chain owns the image.
		} else if f.W > 0 && len(f.Pix) == f.W*f.H*3/2 {
			// (pixel for pixel what the GPU shows, in the same place: nothing moves when one takes over from the other)
			dw, dh := int(math.Round(v.view.w)), int(math.Round(v.view.h))
			if rgb := partNV12(f.Pix, f.W, f.H, part, dw, dh); rgb != nil {
				blitBGRA(c, rgb, dw, dh, int(math.Round(v.view.x+(v.view.w-float64(dw))/2)), int(math.Round(v.view.y+(v.view.h-float64(dh))/2)), nil)
			}
		} else if f.W > 0 {
			old := c.clip
			c.setClip(max(v.view.x, float64(old[0])), max(v.view.y, float64(old[1])), min(v.view.x+v.view.w, float64(old[2])), min(v.view.y+v.view.h, float64(old[3])))
			if c.clip[2] > c.clip[0] && c.clip[3] > c.clip[1] {
				blitScaledFast(c, &glassPiece{w: f.W, h: f.H, px: f.Pix}, whole.x, whole.y, whole.w, whole.h, 1)
			}
			c.clip = old
		}
		if th := v.thumb; th != nil && card > 0 && card < 1 {
			at := fit488(video, bars488{}, th.W, th.H)
			blitScaledFast(c, &glassPiece{w: th.W, h: th.H, px: th.Pix}, at.x, at.y, at.w, at.h, card)
		}
		if layers && f.W > 0 {
			a.watchLayers(c, whole, &f)
		}
		if hint != "" {
			col := textC()
			if f.W > 0 {
				col = c8(255, 255, 255, 240)
			}
			u.textC(c, video, hint, 14, col, true)
		}
	}
	p.mu.Unlock()
	if u.clicked == "watch:video" && !v.zoom.moved {
		a.toggleWatch()
	}
}

// watchLayers: the clip's overlays, over the part of the picture that's shown
func (a *appUI) watchLayers(c *mCanvas, whole rect, f *Frame) {
	u, v := a.u, &a.watch
	oc, oh := c.clip, u.hclip
	c.setClip(max(v.view.x, float64(oc[0])), max(v.view.y, float64(oc[1])), min(v.view.x+v.view.w, float64(oc[2])), min(v.view.y+v.view.h, float64(oc[3])))
	hc := v.view
	u.hclip = &hc
	a.layers.paint(a, c, "v0", whole, f)
	c.clip, u.hclip = oc, oh
}

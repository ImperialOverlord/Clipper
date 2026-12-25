package main

// The pages. Every control that changes something in Clipper is a mirror of the engine's own control (by its id):
// it shows the engine's value and a change runs the engine's own handler, so behaviour is exactly the classic one.

import (
	"math"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
	"unicode/utf16"
	"unsafe"
)

type appUI struct {
	qual                       qualityCtl
	masterDirty                bool   // the master volume was moved: saved when the slider is let go
	lastScreen                 *Frame // 1.48: the screen view's last picture - held through a capture restart (a game switch)
	lastScreenAt               time.Time
	watch                      watch482
	trim                       *trimJob482
	layers                     sceneEditor
	scr                        screen488 // 1.48: Show screen on the GPU
	cuts                       cutSession
	uploadSerial               uint64
	liveItem                   int
	lastLiveSeq, ignoreLiveSeq uint32
	inspPage                   int    // the switches under Blur: 0 general, 1 Clipper
	v0Seq                      uint32 // the editor's picture, held while the config window previews (view)
	v0Held                     bool
	pvSolo                     bool    // told the engine the config window previews (syncLive)
	capOn                      bool    // Home: the screen view is on (Clipping only)
	pvTyping                   bool    // a preview frame rate of your own is being typed
	capSent                    int     // what the engine was told about it (-1: tell again)
	coSent                     float64 // Clipping only, as the engine was told (-1: tell again)
	shareMB                    int
	limitShare                 bool
	exportMore                 bool                // the Export panel's lesser switches are showing
	custMb                     float64             // the Custom size shown (follows the slider while it's dragged)
	segs                       map[string]*navDock // slideSeg's pills
	lastSwitch                 float64             // when the page last changed
	clipPlay                   clipsPlay488
	clipRate                   float64 // Clips: the playback speed (0: 1)
	rateSent                   float64
	rateHello                  int
	trimHeld                   int // a trim handle is dragged: 1 the start, 2 the end
	trimLo, trimHi             float64
	trimID                     int
	trimUntil                  time.Time // ... or was just set: shown until the engine has it
	pairZoom                   zoom488   // the original and its blur preview, zoomed as one
	liveZoom                   zoom488   // the live picture of a blur (the Live and Clips pages), and where it's shown
	liveBase                   rect
	pairPath                   string
	pairView                   [2]rect
	pairHold                   bool
	u                          *UI
	preview                    bool    // the second view (blur preview) is open
	seekT                      float64 // the playhead while the user drags it (shown at once)
	seekHeld                   bool
	seekSent                   time.Time
	// the smooth progress bar
	sbItem int

	lastLiveMs    int
	libSel        map[int]bool
	libMq, clipMq marquee
	clipGlow      listGlow // the highlight on the queue's row under the pointer
	askLive       bool
	drag          trackDrag
	hellos        int
	addAt         float64 // when clips were last brought in (dropped, Add to clip list): the clips page follows once they arrive
	qLen          int
	engPage       int // the engine's page last seen (it goes to the clips page itself when Open puts a clip in the editor)
	libAnchor     int
	secs          map[string]*tsec
	secDelta      float64
	nav           navDock
	secScroll     string
	secView       rect
	wantScroll    float64
	wantScrollID  string
	phPos, phT    float64
	wallPrev      []float32
	wallPrevKey   string
	cfg           *cfgWin // the config window
	progs         map[string]*progSm
}

func newAppUI(u *UI) *appUI {
	a := &appUI{u: u, capSent: -1, coSent: -1, lastLiveMs: -2, libSel: map[int]bool{}, drag: trackDrag{from: -1}, secs: map[string]*tsec{}}
	if v := os.Getenv("INSPPAGE"); v == "1" { // (harness: the second page of switches)
		a.inspPage = 1
	}
	return a
}

func amp(s string) string { return strings.ReplaceAll(s, "&&", "&") }

// stem: a file's name without folder or extension (Windows or / separators)
func stem(p string) string {
	if i := strings.LastIndexAny(p, `\/`); i >= 0 {
		p = p[i+1:]
	}
	return strings.TrimSuffix(p, filepath.Ext(p))
}

// ---- mirrors of the engine's controls
func (a *appUI) ctl(id int) Ctl {
	c, _ := a.u.eng.st.Ctl(id)
	if a.noBlur(id) {
		c.E = 0
	}
	return c
}

const noBlurTip = "This feature is not supported with your GPU."

// noBlur: a control that only blurs, on a PC whose GPU can't
func (a *appUI) noBlur(id int) bool {
	switch id {
	case IDE_BLUR, IDE_QUEUE, IDE_PREVIEW, IDC_CFGSEL, IDC_AUTOCFG, IDC_AUTO, IDC_SBQUAL, IDC_WATCH, IDC_WATCHDIR, IDC_WATCHBR:
		return a.u.blurOff()
	case IDC_BLEND: // (while something runs it's the Cancel button, for a plain export too)
		c, _ := a.u.eng.st.Ctl(id)
		return c.T != "Cancel" && a.u.blurOff()
	}
	return false
}
func (u *UI) blurOff() bool { return u.eng.st.Misc().NoBlur == 1 }

func (u *UI) blurTip(tip string) string {
	if u.blurOff() {
		return noBlurTip
	}
	return tip
}

// tipOf: what hovering a control says
func (a *appUI) tipOf(id int) string {
	if a.noBlur(id) {
		return noBlurTip
	}
	return a.u.eng.st.Tip(id)
}
func (a *appUI) cBtn(c *mCanvas, id int, r rect, style int, label string) {
	k := a.ctl(id)
	if label == "" {
		label = amp(k.T)
	}
	if k.C == "k" { // the engine's control is an on/off setting: it's a switch
		a.cToggle(c, id, r, label)
		return
	}
	if a.u.btn(c, "c"+itoa(id), r, label, style, k.E != 0, a.tipOf(id)) {
		if (id == IDE_BLUR || id == IDE_TRIMONLY || id == IDC_BLEND && k.T != "Cancel") && a.u.set.InlineLive == "" {
			a.askLive = true
			a.u.changed = true
		}
		if id == IDL_ADD {
			a.addAt = a.u.t
		}
		a.u.eng.Click(id)
	}
}
func (a *appUI) cToggle(c *mCanvas, id int, r rect, label string) {
	k := a.ctl(id)
	if label == "" {
		label = amp(k.T)
	}
	if a.u.toggle(c, "c"+itoa(id), r, label, k.K == 1, k.E != 0, a.tipOf(id)) {
		a.u.eng.SetCheck(id, k.K != 1)
	}
}
func (a *appUI) cCombo(c *mCanvas, id int, r rect) {
	k := a.ctl(id)
	opts, sel := k.O, k.S
	if k.Ed == 1 && sel < 0 && strings.TrimSpace(k.T) != "" { // a typed value (Resolution "2560x1080"): shown, and kept in the list
		sel = -1
		for i, o := range opts {
			if strings.EqualFold(o, k.T) {
				sel = i
			}
		}
		if sel < 0 {
			opts = append(append([]string(nil), opts...), k.T)
			sel = len(opts) - 1
		}
	}
	n := len(k.O)
	a.u.dropdown(c, "c"+itoa(id), r, opts, sel, k.E != 0 && len(opts) > 0, a.tipOf(id), func(i int) {
		if i >= n {
			a.u.eng.Set(id, "="+opts[i])
		} else {
			a.u.eng.Set(id, strconv.Itoa(i))
		}
	})
}
func (a *appUI) cEdit(c *mCanvas, id int, r rect) {
	k := a.ctl(id)
	a.u.textBox(c, "c"+itoa(id), r, k.T, k.N == 1, k.E != 0, a.u.eng.st.Tip(id), func(s string) {
		if s != k.T {
			a.u.eng.Set(id, s)
		}
	})
}
func (a *appUI) cHotkey(c *mCanvas, id int, r rect) {
	k := a.ctl(id)
	a.u.hotkeyBox(c, "c"+itoa(id), r, k.P, k.E != 0, a.u.eng.st.Tip(id), func(code int) { a.u.eng.Set(id, strconv.Itoa(code)) })
}

// a label in front of a control: returns the control's rect
func (a *appUI) field(c *mCanvas, id string, x, y, w float64, label string, lw float64) rect {
	u := a.u
	h := 34 * u.s
	u.mark("lbl:"+id, rect{x, y, lw, h}, newH().s(label).f(lw).h)
	if !c.NoDraw {
		u.textFit(c, x, y+h/2, lw-8*u.s, label, 13, muted(), false)
	}
	return rect{x + lw, y, w - lw, h}
}

func (a *appUI) section(c *mCanvas, id string, x, y, w float64, title string) float64 {
	u := a.u
	u.mark("sec:"+id, rect{x, y, w, 26 * u.s}, newH().s(title).f(w).h)
	if !c.NoDraw {
		// the same header everywhere: a title in the text colour (as the folders' titles), a hairline under it
		u.textAt(c, x, y+11*u.s, title, 13.5, textC(), true)
		c.fill([][]mPt{roundRect(x, y+23*u.s, w, 1, 0)}, solid(ink(16)))
	}
	return 32 * u.s
}

// ---- the whole window
func (a *appUI) draw(c *mCanvas) {
	u := a.u
	if u.setup > 0 && u.rec && !u.warming {
		return
	}
	s := u.s
	W, H := float64(u.W), float64(u.H)
	if u.set.ClipOnly && (u.page == pageLive || u.page == pageHome) {
		u.page = pageClips
	}
	if u.rec && u.setup == 0 && u.dialog == nil && !u.warming && u.set.InlineLive == "" && !u.set.ClipOnly && !a.cfgOpen() {
		if _, ok := a.running(); ok {
			a.askLive = true
		}
	}
	a.syncLive()
	up, why := u.eng.st.Up()
	// header
	hh := 60 * s
	a.header(c, rect{0, 0, W, hh})
	foot := 30 * s
	noFoot := !u.statusVisible() // the Live page can use the whole height
	if noFoot {
		foot = 8 * s
	}
	body := rect{16 * s, hh + 4*s, W - 32*s, H - hh - foot - 8*s}
	// (page changes are mixed in when the window is shown: see startPageFx)
	if !up {
		a.engineDown(c, body, why)
	} else {
		switch u.page {
		case pageClips:
			if u.set.ClipOnly {
				a.home(c, body)
			} else {
				a.clips(c, body)
			}
		case pageHome:
			a.home(c, body)
		case pageLive:
			a.live(c, body)
		case pageLibrary:
			a.library(c, body)
		case pageRecording:
			a.recording(c, body)
		case pageThemes:
			a.themesPage(c, body)
		case pageSettings:
			a.settings(c, body)
		}
	}
	if !noFoot {
		a.footer(c, rect{16 * s, H - foot, W - 32*s, foot})
	}
}

func (a *appUI) goPage(p int) {
	u := a.u
	if p == u.page {
		return
	}
	for _, st := range a.secs { // every folder starts shut on a page you come to: open the one you want
		*st = tsec{}
	}
	a.wantScrollID = ""
	// 1.48: a switch while the last one is still coming in (spam clicks) shows the page at once - no animation to wait
	// for - and whatever only the page you leave needed is let go (see unloadPage488)
	if u.wipe != nil { // (a theme still wiping in: finished at once, so the page's entrance runs on the new theme alone)
		u.wipe = nil
		u.full = true
	}
	u.startPageFx() // every switch gets its entrance, however fast: a new one simply starts over the last
	a.lastSwitch = u.t
	a.unloadPage488(p)
	if a.watch.path != "" {
		a.closeWatch()
	}
	u.page = p
	u.set.Page = p
	u.save()
	u.closePopup()
	u.commitEdit()
	if p == pageLibrary {
		u.eng.Send("page", "1")
	} else {
		u.eng.Send("page", "0")
		u.eng.st.dropThumbs()
	}
	u.changed = true
}

var pageNames = []string{"Clips", "Live", "Library", "Recording", "Themes", "Settings", "Home"}

func (a *appUI) header(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	misc := u.eng.st.Misc()
	// title
	u.mark("title", rect{r.x, r.y, 140 * s, r.h}, newH().f(T.text.R).h)
	if !c.NoDraw {
		u.textAt(c, r.x+22*s, r.cy(), "Clipper", 19, textC(), true)
	}
	bar := a.navDock(c, r)
	// the window's own buttons, in the top right corner (the app draws its title bar)
	rx := a.windowButtons(c, r) - 14*s
	// right: replay buffer, save clip, record, and the light
	light := rect{rx - 18*s, r.cy() - 9*s, 18 * s, 18 * s}
	a.recLight(c, light, misc)
	rx -= 34 * s

	buffer := func() {
		width := math.Min(150*s, rx-bar.x-bar.w-8*s)
		label := "Replay buffer"
		if width < 145*s {
			label = "Buffer"
		}
		if width < 106*s {
			label = ""
		}
		if u.toggle(c, "hdr:buf", rect{rx - width, r.cy() - 15*s, width, 30 * s}, label, misc.Clip == 1, true, "Replay buffer · "+u.eng.st.Tip(IDC_CLIPONOFF)) {
			u.eng.Click(IDC_CLIPONOFF)
		}
	}
	if u.onHome() {
		buffer()
		return
	}
	recW, clipW := 104*s, 112*s
	if rx-bar.x-bar.w < 396*s {
		recW, clipW = 76*s, 90*s
	}
	recR := rect{rx - recW, r.cy() - 17*s, recW, 34 * s}
	recLbl := "Record"
	if misc.Pending == 1 {
		recLbl = "Starting…"
	}
	st := stGlass
	if misc.Rec == 1 {
		recLbl, st = "Stop", stDanger
	}
	if u.btn(c, "hdr:rec", recR, recLbl, st, true, a.recordTip(misc)) {
		u.eng.Click(IDC_RECORD)
	}
	rx -= recW + 8*s
	clipR := rect{rx - clipW, r.cy() - 17*s, clipW, 34 * s}
	if u.btn(c, "hdr:clip", clipR, "Save clip", stPrimary, a.ctl(IDC_CLIP).E != 0, u.eng.st.Tip(IDC_CLIP)) {
		u.eng.Click(IDC_CLIP)
	}
	rx -= clipW + 14*s
	buffer()
}

// the recording light: a slow red pulse while recording, a steady soft green while the replay buffer runs, dim otherwise
func (a *appUI) recLight(c *mCanvas, r rect, m Misc) {
	u := a.u
	s := u.s
	var col mCol
	pulse := 0.0
	switch {
	case m.Rec == 1:
		col = c8(255, 59, 48, 255)
		pulse = .5 + .5*math.Sin(u.t*2*math.Pi/1.6) // one breath every 1.6 s
		u.ambient = true
	case m.Clip == 1 && m.Starting == 1:
		col = c8(255, 180, 50, 255)
	case m.Clip == 1:
		col = c8(64, 214, 140, 255)
	default:
		col = withA(T.text, .35)
	}
	tip := amp(a.ctl(IDC_RECSTATE).T)
	if tip == "" {
		tip = map[bool]string{true: "Recording", false: "Not recording"}[m.Rec == 1]
	}
	u.mark("light", rect{r.x - 14*s, r.y - 14*s, r.w + 28*s, r.h + 28*s}, newH().f(col.R, col.A, math.Round(pulse*40)).h)
	u.addHit("light", r, false, tip)
	if c.NoDraw {
		return
	}
	cx, cy := r.x+r.w/2, r.y+r.h/2
	if m.Rec == 1 {
		for i := 4; i >= 1; i-- {
			rr := (5 + float64(i)*3*pulse + 2) * s
			c.fill([][]mPt{circlePoly(cx, cy, rr)}, solid(withA(col, .07*float64(5-i)*(.4+.6*pulse))))
		}
	}
	// a flat status dot (no glossy highlight), with a hairline ring so it reads on any backdrop
	c.fill([][]mPt{circlePoly(cx, cy, 5*s)}, solid(withA(col, math.Max(col.A, .6+.4*pulse))))
	c.outline(circlePoly(cx, cy, 5*s), true, math.Max(1, s), false, solid(ink(10)))
}

func (u *UI) statusVisible() bool {
	return u.set.ShowStatus && (u.page != pageLive || u.set.LiveStatus)
}

func (a *appUI) footer(c *mCanvas, r rect) {
	u := a.u
	st := amp(u.eng.st.Misc().Status)
	if u.eng.sendErrorUntil.Load() > time.Now().UnixMilli() {
		st = "Engine command failed. Check recording and clip status before trying again."
	}
	u.mark("footer", r, newH().s(st).f(r.w).h)
	u.addHit("footer", r, false, st)
	if !c.NoDraw {
		u.textFit(c, r.x+6*u.s, r.cy(), r.w-12*u.s, st, 12, muted(), false)
	}
}

func (a *appUI) engineDown(c *mCanvas, r rect, why string) {
	u := a.u
	u.mark("down", r, newH().s(why).h)
	if c.NoDraw {
		return
	}
	cr := rect{r.x + r.w/2 - 260*u.s, r.y + r.h/2 - 80*u.s, 520 * u.s, 160 * u.s}
	u.card(c, cr.x, cr.y, cr.w, cr.h, 20*u.s, 22, false)
	msg := "Starting Clipper's engine..."
	if why != "" {
		msg = why
	}
	y := cr.y + 40*u.s
	for _, l := range u.wrap(msg, 14, cr.w-60*u.s, false) {
		u.textC(c, rect{cr.x, y - 10*u.s, cr.w, 20 * u.s}, l, 14, textC(), false)
		y += 22 * u.s
	}
}

// ================================================================== Clips
func (a *appUI) clips(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	q := u.eng.st.Queue()
	ed := u.eng.st.Ed()
	listW := clampF(r.w*.22, 240*s, 360*s)
	inspW := clampF(r.w*.24, 270*s, 360*s)
	if r.w < 1050*s {
		listW, inspW = 220*s, 260*s
	}
	gap := 14 * s
	lr := rect{r.x, r.y, listW, r.h}
	ir := rect{r.x + r.w - inspW, r.y, inspW, r.h}
	mr := rect{lr.x + lr.w + gap, r.y, ir.x - gap - (lr.x + lr.w + gap), r.h}
	a.clipList(c, lr, q, ed)
	a.editor(c, mr, ed, q)
	a.inspector(c, ir, ed, q)
}

var stateCols = func(st int) mCol {
	switch st {
	case 0:
		return T.amber
	case 1:
		return accentOne()
	case 2:
		return T.green
	case 3:
		return T.danger
	case 4:
		return withA(T.text, .4)
	}
	return withA(T.text, .25)
}

func (a *appUI) clipList(c *mCanvas, r rect, q QState, ed EdState) {
	u := a.u
	s := u.s
	u.mark("listcard", r, newH().f(r.w, r.h).h)
	if !c.NoDraw {
		u.noPiece++ // its rows rise one by one instead
		u.card(c, r.x, r.y, r.w, r.h, 20*s, 11, false)
		u.noPiece--
	}
	title := "Clips"
	if len(q.Items) > 0 {
		title += "  " + itoa(len(q.Items))
	}
	u.mark("listtitle", rect{r.x, r.y, r.w, 50 * s}, newH().s(title).h)
	if !c.NoDraw {
		u.textAt(c, r.x+18*s, r.y+26*s, title, 15, textC(), true)
	}
	a.cBtn(c, IDC_ADDFILES, rect{r.x + r.w - 84*s, r.y + 12*s, 70 * s, 28 * s}, stGlass, "Add...")
	sel := map[int]bool{}
	for _, id := range q.Sel {
		sel[id] = true
	}
	// the buttons under the list: only what can be done now
	type actBtn struct {
		draw func(r rect)
		h    float64
	}
	var acts [][]actBtn
	btn := func(id, style int, label string, h float64) actBtn {
		return actBtn{func(r rect) { a.cBtn(c, id, r, style, label) }, h}
	}
	if bt := a.ctl(IDC_BLEND); bt.T == "Cancel" { // a blur running: Cancel (thrown away) | Keep progress (finished as far as it got)
		acts = append(acts, []actBtn{btn(IDC_BLEND, stGlass, "Cancel", 34), btn(IDC_BLENDKEEP, stPrimary, "Keep progress", 34)})
	} else if bt.E != 0 || a.noBlur(IDC_BLEND) { // (a GPU that can't blur: greyed out, and it says why)
		acts = append(acts, []actBtn{btn(IDC_BLEND, stPrimary, "", 34)})
	}
	if len(q.Sel) > 0 {
		acts = append(acts, []actBtn{btn(IDC_COPYRES, stGlass, "Copy file", 32), {func(r rect) { u.linkButton(c, "share:clip", r, selectedClip(q)) }, 32}},
			[]actBtn{btn(IDC_OPEN, stGlass, "", 32), btn(IDC_RESOLVE, stGlass, "To DaVinci", 32)})
	} else {
		acts = append(acts, []actBtn{btn(IDC_OPEN, stGlass, "", 32)})
	}
	var tidy []actBtn
	if len(q.Sel) > 0 {
		tidy = append(tidy, btn(IDC_QREMOVE, stQuiet, "Remove", 30))
	}
	if a.ctl(IDC_QCLEAR).E != 0 {
		tidy = append(tidy, btn(IDC_QCLEAR, stQuiet, "Clear done", 30))
	}
	if len(tidy) > 0 {
		acts = append(acts, tidy)
	}
	actH := 0.0
	for _, row := range acts {
		actH += row[0].h + 7
	}
	actH = u.ease("clips:acts", actH, 22) * s
	listR := rect{r.x + 8*s, r.y + 50*s, r.w - 16*s, r.h - 50*s - actH - 8*s}
	listR.h = math.Max(1, listR.h-a.sequence(c, listR, ed, q))
	rowH := 56 * s
	u.capturePanel(c, listR)
	u.scrollArea(c, "clips", listR, func(c *mCanvas, oy float64) float64 {
		if len(q.Items) == 0 {
			u.mark("clips:empty", listR, newH().h)
			if !c.NoDraw {
				y := listR.y + 30*s
				for _, l := range u.wrap("No clips yet. Save a clip (or drop videos on this window) and it shows up here.", 13, listR.w-30*s, false) {
					u.textC(c, rect{listR.x, y, listR.w, 18 * s}, l, 13, muted(), false)
					y += 20 * s
				}
			}
			return 0
		}
		row := func(i int) (int, rect) {
			return q.Items[i].ID, rect{listR.x, listR.y + oy + float64(i)*rowH, listR.w - 8*s, rowH - 4*s}
		}
		a.clipMq.selectItems(u, "clips", "q:", "qsel", listR, oy, sel, len(q.Items), row)
		if n := len(q.Items); u.rec { // the highlight glides to the row under the pointer
			at := func(i int) rect { return rect{listR.x, float64(i) * rowH, listR.w - 8*s, rowH - 4*s} }
			on := u.rowAt("clips", n, func(i int) rect { _, r := row(i); return r })
			for i, it := range q.Items {
				if u.hovered("q:" + itoa(it.ID)) {
					on = i
				}
			}
			u.glide(&a.clipGlow, "clips", n, at, on, func(i int) (float64, rect) { return u.anim["q:"+itoa(q.Items[i].ID)+"#s"], at(i) })
		}
		if g := &a.clipGlow; g.alpha > .004 {
			gr := rect{listR.x, listR.y + oy + g.y, listR.w - 8*s, rowH - 4*s}
			u.mark("clips:glow", gr, newH().f(g.alpha).h)
			if !c.NoDraw {
				c.fill([][]mPt{roundRect(gr.x, gr.y, gr.w, gr.h, 14*s)}, solid(ink(14*g.alpha)))
			}
		}
		for i, it := range q.Items {
			_, rr := row(i)
			if rr.y+rr.h < listR.y-rowH || rr.y > listR.y+listR.h+rowH {
				continue
			}
			a.clipRow(c, rr, it, sel[it.ID], q)
		}
		return float64(len(q.Items)) * rowH
	})
	a.clipMq.draw(u, c, "clips", listR)
	by := r.y + r.h - actH - 1*s
	oc := c.clip // (a row more or less: they slide into place inside the card)
	c.setClip(math.Max(r.x, float64(oc[0])), math.Max(by-4*s, float64(oc[1])), math.Min(r.x+r.w, float64(oc[2])), math.Min(r.y+r.h-4*s, float64(oc[3])))
	for _, row := range acts {
		bw := (r.w - 16*s - 8*s*float64(len(row)-1)) / float64(len(row))
		for i, b := range row {
			b.draw(rect{r.x + 8*s + float64(i)*(bw+8*s), by, bw, b.h * s})
		}
		by += (row[0].h + 7) * s
	}
	c.clip = oc
}

func (a *appUI) clipRow(c *mCanvas, r rect, it QItem, sel bool, q QState) {
	u := a.u
	s := u.s
	id := "q:" + itoa(it.ID)
	u.piece(c, r)
	sk := u.ease(id+"#s", b2f(sel), 16)
	name := stem(it.Path)
	sub := it.Note
	if eta := a.estimate(it); eta != "" {
		sub = eta + "  ·  " + sub
	}
	if sub == "" {
		sub = map[int]string{0: "Waiting in the queue", 1: "Working...", 2: "Done", 3: "Failed", 4: "Cancelled", 5: ""}[it.St]
	}
	px, bar := a.smoothProg(id, it.Prog, it.St == 1)
	u.mark(id, r, newH().s(name, sub).f(sk, float64(it.St), px, b2f(bar), r.w, b2f(bar)*u.t).h)
	u.addHit(id, r, true, "")
	if u.clicked == id || u.dbl == id {
		ids := []string{itoa(it.ID)}
		if u.ev != nil && u.ev.mods&1 != 0 { // Ctrl: add to / take from the picked ones
			ids = nil
			for _, k := range q.Sel {
				if k != it.ID {
					ids = append(ids, itoa(k))
				}
			}
			if !sel {
				ids = append(ids, itoa(it.ID))
			}
		}
		u.eng.Send(append([]string{"qsel"}, ids...)...)
	}
	if u.rclicked == id {
		if !sel {
			u.eng.Send("qsel", itoa(it.ID))
		}
		a.openContext(it, u.mx, u.my)
		u.changed = true
	}
	if c.NoDraw {
		return
	}
	if sk > .01 {
		c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, 14*s)}, solid(withA(u.accent, .22*sk)))
	}
	col := stateCols(it.St)
	c.fill([][]mPt{roundRect(r.x+8*s, r.y+12*s, 4*s, r.h-24*s, 2*s)}, solid(col))
	u.textFit(c, r.x+20*s, r.y+r.h*.36, r.w-28*s, name, 13, textC(), sk > .5)
	if bar && !u.set.NumericProg {
		bw := r.w - 28*s
		by := r.y + r.h*.72
		u.progressTrack(c, rect{r.x + 20*s, by - 2*s, bw, 4 * s}, px, true)
	} else {
		u.textFit(c, r.x+20*s, r.y+r.h*.72, r.w-28*s, sub, 11.5, muted(), false)
	}
}

// the clip's right-click menu (the classic window's: Open file, Open export, Show in folder, Copy file)
// openContext: the clip's right-click menu (a glass menu at the pointer)
func (a *appUI) openContext(it QItem, x, y float64) {
	opts := []string{"Open file", "Show in folder", "Copy file"}
	acts := []string{"open", "show", "copy"}
	if it.St == 2 && it.Out != "" {
		opts = []string{"Open file", "Open export", "Show in folder", "Copy file"}
		acts = []string{"open", "out", "show", "copy"}
	}
	if sharePath(it) != "" {
		opts = append(opts, "Create link")
		acts = append(acts, "share")
	}
	id := it.ID
	a.u.openPopup(&popup{id: "ctx", at: mPt{x, y}, opts: opts, sel: -1, speed: 1, pick: func(i int) {
		if i < 0 || i >= len(acts) {
			return
		}
		if acts[i] == "share" {
			a.u.eng.shareAt(sharePath(it), "share:clip")
			return
		}
		if acts[i] == "show" {
			allowFgHook()
		}
		a.u.eng.Send("qact", itoa(id), acts[i])
	}})
}

// the open clip: one view (two once the blur preview is asked for), the timeline and the transport
func (a *appUI) editor(c *mCanvas, r rect, ed EdState, q QState) {
	u := a.u
	s := u.s
	tlH := 120 * s
	trH := 48 * s
	if transport2(r.w, s) {
		trH = 88 * s
	}
	vr := rect{r.x, r.y, r.w, r.h - tlH - trH - 16*s}
	if ed.A == 0 {
		a.preview = false
	}
	a.layers.toolbar(a, c, &vr, ed)
	if a.pairPath != ed.Path {
		a.pairPath, a.pairZoom = ed.Path, zoom488{}
	}
	a.pairView = [2]rect{}
	if a.clipsView(c, vr, ed) {
	} else if a.capOn {
		a.view(c, "screen48", vr, 2, "", "", false)
	} else if a.inlineLive() {
		a.live(c, vr)
	} else if it, run := a.running(); run && it.Blur == 0 && u.set.InlineLive == "yes" {
		a.view(c, "v0", rect{vr.x, vr.y, vr.w, vr.h - 34*s}, 0, "Exporting "+itoa(int(it.Prog*100))+"%", ed.H0, false)
		a.scanBar(c, rect{vr.x, vr.y + vr.h - 26*s, vr.w, 22 * s}, it.ID, it.Prog, true)
	} else if (a.preview || u.set.ShowPreview && ed.A == 1) && !u.blurOff() && !a.cfgPreview() { // (the config window's preview has the blurred picture then)
		// side by side when wide, stacked when tall
		if vr.w/vr.h > 1.9 {
			w := (vr.w - 12*s) / 2
			a.view(c, "v0", rect{vr.x, vr.y, w, vr.h}, 0, "Original", ed.H0, false)
			a.view(c, "v1", rect{vr.x + w + 12*s, vr.y, w, vr.h}, 1, "Blurred preview", ed.H1, true)
		} else {
			h := (vr.h - 12*s) / 2
			a.view(c, "v0", rect{vr.x, vr.y, vr.w, h}, 0, "Original", ed.H0, false)
			a.view(c, "v1", rect{vr.x, vr.y + h + 12*s, vr.w, h}, 1, "Blurred preview", ed.H1, true)
		}
	} else {
		a.view(c, "v0", vr, 0, "", ed.H0, false)
	}
	tl := rect{r.x, vr.y + vr.h + 10*s, r.w, tlH}
	a.timeline(c, tl, ed)
	a.transport(c, rect{r.x, tl.y + tl.h + 8*s, r.w, trH}, ed)
}

// view: a picture from the engine, fitted, on a dark card (with its caption and the engine's hint when it has none)
func (a *appUI) view(c *mCanvas, id string, r rect, slot int, caption, hint string, closable bool) {
	u := a.u
	s := u.s
	// 1.48: the screen view fills its card edge to edge (no dark ring round it), on the GPU when it can be
	screen := id == "screen48" || id == "home:view"
	card := r
	if screen {
		in := 6 * s
		r = rect{r.x + in, r.y + in, r.w - 2*in, r.h - 2*in}
	}
	gpu := screen && a.gpuScreen(id, r)
	inset := 4 * s
	if screen {
		inset = 0
	}
	// 1.48: the screen view asks for its picture only when it's really drawn - the pages warmed up out of sight asked at
	// their own sizes, and the engine's pictures then came alternately at two sizes: the preview flicked between a too big
	// and a too small (and older) picture. A picture over a second old (from before a pause) is never shown.
	var f *Frame
	zoom := 1.0
	if slot != 2 && !u.warming {
		if u.rec && slot == 0 && a.pairZoom.step(math.Min(u.dt, .05)) {
			u.busy = true
		}
		zoom = a.pairZoom.level()
	}
	if !(screen && u.warming) {
		k := math.Min(zoom, math.Max(1, 1920/math.Max(1, r.w))) // (zoomed in: as sharp as the engine's picture is)
		f = u.eng.Frame(slot, int((r.w-inset)*k), int((r.h-inset)*k))
	}
	if screen && !u.warming {
		if !gpu {
			f = a.catchUp488(f)
		}
		// capture restarting (another game, the buffer turned on or off): the last picture stays meanwhile
		if f != nil {
			a.lastScreen, a.lastScreenAt = f, time.Now()
		} else if a.lastScreen != nil && time.Since(a.lastScreenAt) < 5*time.Second {
			f = a.lastScreen
		}
		if f == nil && !gpu && hint == "" {
			hint = "Starting the preview…"
		}
	}
	var seq uint32
	if f != nil && !gpu {
		seq = f.Seq
	}
	if screen && u.rec && a.capOn {
		live := seq
		if gpu {
			live = a.screenSeq488()
		}
		a.screenWatch488(live)
	}
	// the config window's preview playing: the editor's own picture (under the window) stands still - it was repainted
	// with every new frame, and the window's glass made afresh over it each time (both at the video's rate: low fps)
	if a.cfgPreview() && slot == 0 && a.v0Held {
		seq = a.v0Seq
	} else if slot == 0 {
		a.v0Seq, a.v0Held = seq, true
	}
	u.mark(id, card, newH().f(float64(seq), r.w, r.h, b2f(gpu), zoom, a.pairZoom.x, a.pairZoom.y).s(caption, hint).h)
	pic := f != nil && f.W > 0 && f.H > 0 && (hint == "" || slot == 2)
	// 1.48: where the picture is really shown - fitted when it was made for another size (the engine's view picture comes
	// at the nearest size it makes, not the view's). Its outline, the opaque area and the overlays all follow this, not
	// the picture's own pixel size: going by that put overlays and their handles in the wrong place (over the Layers
	// switches, unclickable) and left a strip of an old picture beside the view.
	var disp rect
	if pic {
		disp = frameRect488(r, f, a.layers.anim || screen)
	}
	big := pic && slot != 2 && (zoom > 1.001 || f.W > int(r.w)+1 || f.H > int(r.h)+1)
	base := disp
	if big { // the part of it that's zoomed into, cut at the picture's own place
		base = frameRect488(r, f, true)
		disp = rect{base.x - a.pairZoom.x*base.w*zoom, base.y - a.pairZoom.y*base.h*zoom, base.w * zoom, base.h * zoom}
	}
	if pic && slot != 2 && u.rec && !u.warming {
		if a.pairView[slot] = base; zoom > 1.001 {
			u.addHit(id+":pan", base, true, "")
			a.pairPan(id + ":pan")
		}
	}
	cut := func(draw func()) {
		if !big {
			draw()
			return
		}
		oc, oh := c.clip, u.hclip
		c.setClip(math.Max(base.x, float64(oc[0])), math.Max(base.y, float64(oc[1])), math.Min(base.x+base.w, float64(oc[2])), math.Min(base.y+base.h, float64(oc[3])))
		hc := base
		u.hclip = &hc
		if c.clip[2] > c.clip[0] && c.clip[3] > c.clip[1] || u.rec {
			draw()
		}
		c.clip, u.hclip = oc, oh
	}
	if u.rec && !u.warming && pic && !gpu {
		if screen { // (only the picture itself is opaque: round it the card shows)
			px, py := disp.x, disp.y
			top := math.Max(py, r.y+18*s)
			if o := (rect{px + 1, top, disp.w - 2, math.Min(py+disp.h, r.y+r.h-18*s) - top}); o.w > 0 && o.h > 0 {
				u.opaque = append(u.opaque, o)
			}
		} else {
			u.opaque = append(u.opaque, rect{r.x + 1, r.y + 18*s, r.w - 2, r.h - 36*s})
		}
	}
	if u.rec && pic {
		cut(func() { a.layers.paint(a, c, id, disp, f) })
	}
	if closable {
		cr := rect{r.x + r.w - 40*s, r.y + 10*s, 30 * s, 30 * s}
		if u.btn(c, id+":x", cr, "×", stQuiet, true, "Close the preview view") {
			a.preview = false
			u.set.ShowPreview = false
			u.save()
			u.changed = true
		}
	}
	if c.NoDraw {
		return
	}
	// draw the card first, then the picture, then the close button again on top
	// 1.48: a screen view whose picture fits it exactly redraws the window's background and the card only round the picture
	// (its ring and rounded corners): under the picture they were redrawn 60 times a second for nothing - most of each frame
	only := (*rect)(nil)
	if screen && pic && !gpu && !a.layers.anim && f.W <= int(r.w)+1 && f.H <= int(r.h)+1 && (f.W >= int(r.w)-1 || f.H >= int(r.h)-1) {
		only = &rect{math.Floor(r.x + (r.w-float64(f.W))/2), math.Floor(r.y + (r.h-float64(f.H))/2), float64(f.W), float64(f.H)}
	}
	around := func(draw func()) {
		if only == nil {
			draw()
			return
		}
		saved := c.clip
		rad := 18*s + 2
		p := *only
		for _, b := range []rect{
			{card.x - 9*s, card.y - 7*s, card.w + 18*s, p.y + rad - (card.y - 7*s)},
			{card.x - 9*s, p.y + p.h - rad, card.w + 18*s, card.y + card.h + 21*s - (p.y + p.h - rad)},
			{card.x - 9*s, p.y + rad, p.x + rad - (card.x - 9*s), p.h - 2*rad},
			{p.x + p.w - rad, p.y + rad, card.x + card.w + 9*s - (p.x + p.w - rad), p.h - 2*rad},
		} {
			c.clip = [4]int{max(saved[0], int(math.Floor(b.x))), max(saved[1], int(math.Floor(b.y))), min(saved[2], int(math.Ceil(b.x+b.w))), min(saved[3], int(math.Ceil(b.y+b.h)))}
			if c.clip[0] < c.clip[2] && c.clip[1] < c.clip[3] {
				draw()
			}
		}
		c.clip = saved
	}
	around(func() { u.piece(c, card) })
	var fr *rect
	hintCol := c8(255, 255, 255, 190)
	cardFor := func() {
		if a.layers.anim { // (resizing every frame: a plain card, rebuilt glass each frame dropped frames)
			rrFill(c, card.x, card.y, card.w, card.h, 18*s, ink(14), nil, 0)
		} else {
			u.card(c, card.x, card.y, card.w, card.h, 18*s, 11, false)
		}
	}
	if gpu { // the GPU surface shows the picture: the card round it
		cardFor()
	} else if pic {
		x0 := int(r.x + (r.w-float64(f.W))/2)
		y0 := int(r.y + (r.h-float64(f.H))/2)
		fr = &rect{base.x, base.y, base.w, base.h}
		if screen {
			around(cardFor)
		} else {
			fillRRectOpaqueBut(c, r, 18*s, 0, 0, 0, fr) // black only round the picture
		}
		if big {
			cut(func() { blitScaledFast(c, &glassPiece{w: f.W, h: f.H, px: f.Pix}, disp.x, disp.y, disp.w, disp.h, 1) })
		} else if (a.layers.anim || screen) && (f.W > int(r.w)+1 || f.H > int(r.h)+1 || f.W < int(r.w)-1 && f.H < int(r.h)-1) {
			// (the view resizes every frame of the Layers animation, and a picture made for another size is never drawn at its own
			// size: it's fitted to the view now, not a frame later)
			blitScaledFast(c, &glassPiece{w: f.W, h: f.H, px: f.Pix}, disp.x, disp.y, disp.w, disp.h, 1)
		} else {
			blitBGRA(c, f.Pix, f.W, f.H, x0, y0, roundedMask(r, 18*s))
		}
		if !u.rec {
			cut(func() { a.layers.paint(a, c, id, disp, f) }) // (fitted or not: the overlays on the picture as it's shown)
		}
	} else { // nothing to show: the theme's own card, not a black hole
		cardFor()
		hintCol = muted()
	}
	if caption != "" {
		w := u.tw(caption, 12, true) + 20*s
		c.fill([][]mPt{roundRect(r.x+12*s, r.y+12*s, w, 26*s, 13*s)}, solid(withA(c8(0, 0, 0, 255), .45)))
		u.textAt(c, r.x+22*s, r.y+25*s, caption, 12, c8(255, 255, 255, 230), true)
	}
	if hint != "" && (f == nil || slot != 2) {
		lines := u.wrap(hint, 14, math.Min(r.w-60*s, 520*s), false)
		y := r.y + r.h/2 - float64(len(lines))*11*s
		for _, l := range lines {
			u.textC(c, rect{r.x, y, r.w, 22 * s}, l, 14, hintCol, false)
			y += 22 * s
		}
	}
	if closable {
		cr := rect{r.x + r.w - 40*s, r.y + 10*s, 30 * s, 30 * s}
		u.btn(c, id+":x", cr, "×", stQuiet, true, "Close the preview view")
	}
}

// roundedMask: a corner test for blits into a rounded card
func roundedMask(r rect, rad float64) func(x, y int) bool {
	return func(x, y int) bool {
		fx, fy := float64(x)+.5, float64(y)+.5
		dx := math.Max(math.Max(r.x+rad-fx, fx-(r.x+r.w-rad)), 0)
		dy := math.Max(math.Max(r.y+rad-fy, fy-(r.y+r.h-rad)), 0)
		return dx*dx+dy*dy <= rad*rad
	}
}

func blitBGRA(c *mCanvas, px []byte, w, h, x0, y0 int, inside func(x, y int) bool) {
	ya, yb := max(y0, c.clip[1]), min(y0+h, c.clip[3])
	xa, xb := max(x0, c.clip[0]), min(x0+w, c.clip[2])
	if xa >= xb {
		return
	}
	for y := ya; y < yb; y++ {
		so := ((y-y0)*w + xa - x0) * 4
		do := ((y-c.OY)*c.W + xa - c.OX) * 4
		if inside == nil || (inside(xa, y) && inside(xb-1, y)) {
			copy(c.Pix[do:do+(xb-xa)*4], px[so:so+(xb-xa)*4])
			continue
		}
		for x := xa; x < xb; x++ {
			if inside(x, y) {
				copy(c.Pix[do:do+4], px[so:so+4])
			}
			so += 4
			do += 4
		}
	}
}

func fmtTime(t float64) string {
	if t < 0 {
		t = 0
	}
	m := int(t) / 60
	sec := t - float64(m*60)
	ss := fmtF(sec, 2)
	if sec < 10 {
		ss = "0" + ss
	}
	return itoa(m) + ":" + ss
}

// the timeline: the clip's waveform per track (dim when left out), the trim, the preview's range and the playhead.
// Click or drag anywhere on it to move the playhead.
func (a *appUI) timeline(c *mCanvas, r rect, ed EdState) { a.timelineAt(c, r, ed, "timeline") }

// timelineAt: the timeline with its own id (the config window has one too: no card under it there, it's on its glass)
func (a *appUI) timelineAt(c *mCanvas, r rect, ed EdState, id string) {
	u := a.u
	s := u.s
	wv := u.eng.st.Wave()
	dur := math.Max(ed.Dur, 0.001)
	inner := rect{r.x + 14*s, r.y + 26*s, r.w - 28*s, r.h - 38*s}
	pos := 0.0
	if ed.R > 0 {
		pos = float64(ed.Pos) / ed.R
	}
	// playing: the engine reports the playhead 30 times a second; between reports it runs on at the clip's speed,
	// so it moves at the display's rate with the video
	if ed.Play == 1 {
		if pos != a.phPos {
			a.phPos, a.phT = pos, u.t
		}
		sp := a.clipSpeed()
		pos = math.Min(a.phPos+(u.t-a.phT)*sp, math.Min(a.phPos+.1*math.Max(1, sp), ed.Dur))
		u.busy = true
	} else {
		a.phPos = -1
	}
	main := id == "timeline"
	solo := main && a.clipsSolo(ed)
	if solo {
		pos = a.clipsPos()
	}
	if a.seekHeld {
		pos = a.seekT
	}
	active := ed.A == 1 && ed.N > 0
	edge := main && (u.pressed(id+":edge0") || u.pressed(id+":edge1"))
	if active && u.rec && u.ev != nil && (u.pressed(id) || edge) && (u.ev.k == evDown || u.ev.k == evMove) {
		if !a.seekHeld && solo {
			a.clipsGrab()
		}
		if edge {
			lo, hi := a.trimOf(ed)
			if a.trimHeld == 0 {
				a.trimLo, a.trimHi, a.trimHeld = lo, hi, 1+int(b2f(u.pressed(id+":edge1")))
			}
			t, gap := math.Round(clampF((u.mx-inner.x)/inner.w, 0, 1)*dur*ed.R)/ed.R, math.Min(dur, .1)
			if a.trimHeld == 1 {
				a.trimLo = clampF(t, 0, a.trimHi-gap)
				a.seekT = a.trimLo
			} else {
				a.trimHi = clampF(t, a.trimLo+gap, dur)
				a.seekT = math.Max(a.trimLo, a.trimHi-1/ed.R)
			}
		} else {
			a.seekT = clampF((u.mx-inner.x)/inner.w, 0, 1) * dur
		}
		a.seekHeld = true
		if time.Since(a.seekSent) > 12*time.Millisecond || u.ev.k == evDown {
			u.eng.Send("seek", fmtF(a.seekT, 4))
			a.seekSent = time.Now()
		}
		pos = a.seekT
	}
	if a.seekHeld && !u.down && u.rec {
		u.eng.Send("seek", fmtF(a.seekT, 4))
		a.seekHeld = false
		if a.trimHeld != 0 {
			lo, hi := a.trimLo, a.trimHi
			a.trimHeld = 0
			a.setTrim(ed, lo, hi)
		}
		if solo {
			a.clipsDrop(a.seekT, ed.R)
		}
	}
	in, out := ed.In, ed.Out
	if main && active {
		in, out = a.trimOf(ed)
		if in <= .0001 && out >= ed.Dur-.0001 {
			in, out = -1, -1
		}
	}
	h := newH().f(pos, in, out, dur, ed.PV0, ed.PV1, r.w, r.h, float64(wv.ID), float64(len(wv.Tr)))
	for _, t := range ed.Tr {
		h.f(float64(t.M))
	}
	film := rect{inner.x, inner.y, inner.w, math.Round(inner.h * .46)}
	stripH, strip := uint64(0), false
	if main && active {
		stripH, strip = a.clipsStrip(nil, film, ed.Path)
		h.f(float64(stripH&0xffffff), a.clipsZoom())
	}
	u.mark(id, r, h.h)
	u.addHit(id, inner, active, "")
	knob := func(i int) float64 { // the trim's handles: at the clip's ends until it's trimmed
		t := []float64{0, dur}[i]
		if i == 0 && in > 0 {
			t = in
		} else if i == 1 && out >= 0 {
			t = out
		}
		return inner.x + clampF(t/dur, 0, 1)*inner.w
	}
	if main && active && a.ctl(IDE_IN).E != 0 {
		x0, x1 := knob(0), knob(1)
		push := math.Max(0, 9*s-(x1-x0)/2) // (close together: side by side)
		u.addHit(id+":edge0", rect{x0 - 9*s - push, inner.y - 4*s, 18 * s, inner.h + 8*s}, true, "")
		u.addHit(id+":edge1", rect{x1 - 9*s + push, inner.y - 4*s, 18 * s, inner.h + 8*s}, true, "")
	}
	if c.NoDraw {
		return
	}
	if id == "timeline" {
		u.card(c, r.x, r.y, r.w, r.h, 18*s, 11, false)
	} else {
		c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, 16*s)}, solid(withA(c8(0, 0, 0, 255), .28)))
	}
	label := fmtTime(pos) + " / " + fmtTime(ed.Dur)
	zoom := a.pairZoom.level()
	if solo {
		zoom = a.clipsZoom()
	}
	if main && zoom > 1.01 {
		label += "     ·     " + fmtF(zoom, 1) + "× zoom"
	}
	if !active {
		label = "No clip open"
	}
	u.textAt(c, r.x+16*s, r.y+14*s, label, 12, muted(), true)
	if in >= 0 || out >= 0 {
		a0, b0 := math.Max(0, in), out
		if b0 < 0 {
			b0 = ed.Dur
		}
		t := "Keeping " + fmtTime(a0) + " - " + fmtTime(b0)
		u.textAt(c, r.x+r.w-16*s-u.tw(t, 12, false), r.y+14*s, t, 12, T.green, false)
	}
	c.fill([][]mPt{roundRect(inner.x, inner.y, inner.w, inner.h, 10*s)}, solid(ink(10)))
	if !active {
		return
	}
	// the filmstrip over the waveform
	full := inner
	if strip {
		oc := c.clip
		a.clipsStrip(c, film, ed.Path)
		c.clip = oc
		inner = rect{full.x, film.y + film.h + 4*s, full.w, full.h - film.h - 4*s}
	}
	// waveform: tracks stacked, each mirrored around its middle
	n := len(wv.Tr)
	if wv.ID == ed.ID && n > 0 && wv.Per > 0 {
		// drawn once into a layer of its own (the playhead moves over it every frame while playing)
		a0 := accentAt(0)
		wkey := "wave|" + itoa(wv.ID) + "|" + ftoa(dur) + "|" + itoa(len(wv.Tr[0])) + "|" + hexOf(a0.R, a0.G, a0.B)
		for _, t := range ed.Tr {
			wkey += itoa(t.M)
		}
		u.layer(c, wkey, inner.x, inner.y, inner.w, inner.h, 0, func(c *mCanvas, x0, y0 float64) {
			a.drawWave(c, rect{x0, y0, inner.w, inner.h}, wv, ed, dur)
		})
	} else {
		lbl := "Loading the waveform..."
		if ed.WL == 0 && n == 0 {
			lbl = ""
		}
		u.textC(c, inner, lbl, 12, muted(), false)
	}
	inner = full
	tx := func(t float64) float64 { return inner.x + clampF(t/dur, 0, 1)*inner.w }
	// the blur preview's range
	if ed.PV1 > ed.PV0 {
		c.fill([][]mPt{{{tx(ed.PV0), inner.y}, {tx(ed.PV1), inner.y}, {tx(ed.PV1), inner.y + inner.h}, {tx(ed.PV0), inner.y + inner.h}}}, solid(withA(u.accent, .16)))
	}
	// outside the trim: darkened
	if main { // with the Library's handles
		x0, x1 := knob(0), knob(1)
		for _, b := range []rect{{inner.x, inner.y, x0 - inner.x, inner.h}, {x1, inner.y, inner.x + inner.w - x1, inner.h}} {
			if b.w > 0 {
				rrFill(c, b.x, b.y, b.w, b.h, 0, c8(0, 0, 0, 150), nil, 0)
			}
		}
		c.outline(roundRect(x0, inner.y, x1-x0, inner.h, 4*s), true, 2*s, false, solid(u.accent))
		for _, x := range []float64{x0, x1} {
			rrFill(c, x-5*s, inner.y-2*s, 10*s, inner.h+4*s, 5*s, u.accent, nil, 0)
			rrFill(c, x-s, inner.cy()-7*s, 2*s, 14*s, s, onAcc(.7), nil, 0)
		}
		in, out = -1, -1
	}
	if in > 0 {
		c.fill([][]mPt{{{inner.x, inner.y}, {tx(in), inner.y}, {tx(in), inner.y + inner.h}, {inner.x, inner.y + inner.h}}}, solid(withA(c8(0, 0, 0, 255), .45)))
		c.fill([][]mPt{roundRect(tx(in)-1.5*s, inner.y-4*s, 3*s, inner.h+8*s, 1.5*s)}, solid(T.green))
	}
	if out >= 0 {
		c.fill([][]mPt{{{tx(out), inner.y}, {inner.x + inner.w, inner.y}, {inner.x + inner.w, inner.y + inner.h}, {tx(out), inner.y + inner.h}}}, solid(withA(c8(0, 0, 0, 255), .45)))
		c.fill([][]mPt{roundRect(tx(out)-1.5*s, inner.y-4*s, 3*s, inner.h+8*s, 1.5*s)}, solid(T.green))
	}
	// the playhead
	px := tx(pos)
	c.fill([][]mPt{roundRect(px-1*s, inner.y-6*s, 2*s, inner.h+12*s, 1*s)}, solid(textC()))
	c.fill([][]mPt{circlePoly(px, inner.y-6*s, 5*s)}, solid(u.accent))
}

// transport2: too narrow for one row of buttons that can be read; playback on the first, the trim and the preview on the second
func transport2(w, s float64) bool { return w < 510*s }

// transport: the Library player's controls for the open clip, and what the editor adds to them
func (a *appUI) transport(c *mCanvas, r rect, ed EdState) {
	u := a.u
	s := u.s
	open := ed.A == 1 && ed.N > 0
	solo := a.clipsSolo(ed)
	playing := ed.Play != 0
	if solo {
		playing = a.clipsPlaying()
	}
	if u.rec && !u.warming { // the engine plays the blur preview's views at the same speed
		if h := u.eng.st.Hellos(); h != a.rateHello || a.rateSent != a.clipSpeed() {
			a.rateHello, a.rateSent = h, a.clipSpeed()
			u.eng.Send("speed", fmtF(a.rateSent, 3))
		}
		a.saveMaster488()
	}
	gap := 8 * s
	y, h := r.y+6*s, 36*s
	wPlay, wMute, wVol, wSpeed, wIn, wOut, wClear, wPrev := 84*s, 84*s, 132*s, 292*s, 86*s, 80*s, 92*s, 138*s
	names := []string{"Set start", "Set end", "Clear trim", "Preview blur"}
	sum := func() float64 {
		t, n := 0.0, -1.0
		for _, w := range []float64{wPlay, wMute, wVol, wSpeed, wIn, wOut, wClear, wPrev} {
			if t += w; w > 0 {
				n++
			}
		}
		return t + n*gap
	}
	wide := true
	if sum() > r.w {
		wide, wSpeed = false, 86*s
	}
	if sum() > r.w {
		wVol = 0
	}
	if sum() > r.w {
		names = []string{"Start", "End", "Clear", "Preview"}
		wPlay, wMute, wSpeed, wIn, wOut, wClear, wPrev = 66*s, 66*s, 78*s, 58*s, 52*s, 60*s, 82*s
	}
	two := transport2(r.w, s)
	if two {
		y -= 2 * s
		wPlay, wMute = 74*s, 80*s
		if wVol = r.w - wPlay - wMute - wSpeed - 3*gap; wVol < 80*s {
			wVol = 0
		}
		k := (r.w - 3*gap) / (wIn + wOut + wClear + wPrev)
		wIn, wOut, wClear, wPrev = wIn*k, wOut*k, wClear*k, wPrev*k
	}
	x := r.x
	at := func(w float64) rect { b := rect{x, y, w, h}; x += w + gap; return b }
	if u.btn(c, "clips:play", at(wPlay), map[bool]string{true: "Pause", false: "Play"}[playing], stGlass, open, "Play or pause · Space") {
		a.clipDo("play", 0, ed)
	}
	if u.btn(c, "clips:mute", at(wMute), map[bool]string{true: "Unmute", false: "Mute"}[a.clipsMuted()], stGlass, solo, "Toggle audio · M") {
		a.clipsMute()
	}
	if wVol > 0 {
		b := at(wVol)
		vol := u.set.MasterVol
		u.mark("clips:volicon", rect{b.x, b.y, 24 * s, b.h}, newH().b(solo).h)
		drawGlyph(c, "speaker", b.x+11*s, b.cy(), 17*s, withA(textC(), map[bool]float64{true: .8, false: .35}[solo]), s)
		u.slider(c, "clips:master", rect{b.x + 22*s, b.y + 4*s, b.w - 22*s, 28 * s}, float64(vol), 0, 200, solo, "Master volume, for every clip · "+itoa(vol)+"%", a.setMaster488)
	}
	b := at(wSpeed)
	b.y, b.h = b.y+2*s, 32*s
	a.speedBar488(c, b, wide, a.clipSpeed(), a.setClipSpeed)
	can := a.ctl(IDE_IN).E != 0 && open
	if two {
		x, y = r.x, y+42*s
	} else {
		x = math.Max(x, r.x+r.w-wIn-wOut-wClear-wPrev-3*gap) // (the trim and the preview at the right)
	}
	if u.btn(c, "clips:in", at(wIn), names[0], stGlass, can, "The kept part starts at this frame · I") {
		a.trimAt(ed, false)
	}
	if u.btn(c, "clips:out", at(wOut), names[1], stGlass, can, "The kept part ends with this frame · O") {
		a.trimAt(ed, true)
	}
	lo, hi := a.trimOf(ed)
	if u.btn(c, "clips:clear", at(wClear), names[2], stQuiet, can && (lo > 0 || hi < ed.Dur), "Keep the whole clip") {
		a.setTrim(ed, 0, ed.Dur)
	}
	pv := a.ctl(IDE_PREVIEW)
	lbl := names[3]
	if ed.Rend == 1 {
		lbl = "Rendering " + itoa(ed.PP) + "%"
		if wPrev < 120*s {
			lbl = itoa(ed.PP) + "%"
		}
	}
	st := stGlass
	if a.preview {
		st = stOn
	}
	if u.btn(c, "tpv", at(wPrev), lbl, st, pv.E != 0 || a.preview, a.tipOf(IDE_PREVIEW)) {
		a.clipDo("preview", 0, ed)
	}
}

func (a *appUI) clipSpeed() float64 {
	if a.clipRate <= 0 {
		return 1
	}
	return a.clipRate
}
func (a *appUI) setClipSpeed(x float64) {
	a.clipRate = x
	if a.watch.clips {
		a.clipsSpeed(x)
	}
	a.u.changed = true
}

// clipDo: a playback command for the open clip, to whichever plays it: the app's own player, or the engine (the blur
// preview's two views). step: n frames; skip: n seconds; seek: to n seconds.
func (a *appUI) clipDo(what string, n float64, ed EdState) {
	u := a.u
	if ed.A != 1 || ed.R <= 0 {
		return
	}
	u.changed = true
	solo := a.clipsSolo(ed) && a.watch.clips
	switch what {
	case "play":
		if solo {
			a.clipsToggle()
		} else {
			u.eng.Send("play")
		}
	case "step":
		if solo {
			a.clipsStep(int(n))
		} else {
			u.eng.Send("step", itoa(int(n)))
		}
	case "skip":
		if solo {
			a.clipsSeek(a.clipsPos()+n, ed.R, a.clipsPlaying())
		} else {
			u.eng.Send("step", itoa(int(math.Round(n*ed.R))))
		}
	case "seek":
		if solo {
			a.clipsSeek(n, ed.R, a.clipsPlaying())
		} else {
			u.eng.Send("seek", fmtF(n, 4))
		}
	case "preview":
		if u.blurOff() {
			u.say(noBlurTip)
			return
		}
		if solo {
			a.clipsSync()
		}
		a.preview = true // the second view opens only when asked for
		u.eng.Send("preview")
	}
}

// pairPan: the zoomed original and preview follow the pointer, together
func (a *appUI) pairPan(id string) {
	u, z := a.u, &a.pairZoom
	if !u.pressed(id) {
		if strings.HasPrefix(id, "v0") || !u.down {
			z.grab = z.grab && u.down
		}
		return
	}
	v := a.pairView[0]
	if strings.HasPrefix(id, "v1") {
		v = a.pairView[1]
	}
	a.zoomPan(z, id, v)
}

// zoomPan: a zoomed picture (shown in v) follows the pointer while it's held
func (a *appUI) zoomPan(z *zoom488, id string, v rect) {
	u := a.u
	if !u.pressed(id) {
		z.grab = false
		return
	}
	if !z.grab {
		z.grab, z.gx, z.gy = true, u.mx, u.my
		return
	}
	if dx, dy := u.mx-z.gx, u.my-z.gy; v.w > 0 && v.h > 0 && (dx != 0 || dy != 0) {
		z.drag(dx/v.w, dy/v.h)
		z.gx, z.gy = u.mx, u.my
		u.changed = true
	}
}

// liveWheel: the wheel over a blur's live picture zooms into the spot under the pointer (true: used)
func (a *appUI) liveWheel(e event) bool {
	u, v := a.u, a.liveBase
	if v.w <= 0 || !v.has(e.x, e.y) || !(u.page == pageLive || a.inlineLive()) || u.ui.cfgOpen() || u.dialog != nil {
		return false
	}
	a.liveZoom.wheel(e.d, (e.x-v.x)/v.w, (e.y-v.y)/v.h)
	u.mx, u.my = e.x, e.y
	u.busy, u.changed = true, true
	return true
}

// pairWheel: the wheel over the original or its blur preview zooms both into the same spot (true: used)
func (a *appUI) pairWheel(e event) bool {
	u := a.u
	if u.page != pageClips || a.watch.clips || u.ui.cfgOpen() || u.dialog != nil {
		return false
	}
	for _, v := range a.pairView {
		if v.w > 0 && v.has(e.x, e.y) {
			a.pairZoom.wheel(e.d, (e.x-v.x)/v.w, (e.y-v.y)/v.h)
			u.mx, u.my = e.x, e.y
			u.busy, u.changed = true, true
			return true
		}
	}
	return false
}

// the inspector: blur settings, audio tracks and the export, in one scrolling column
func (a *appUI) inspector(c *mCanvas, r rect, ed EdState, q QState) {
	u := a.u
	s := u.s
	u.mark("insp", r, newH().f(r.w, r.h).h)
	if !c.NoDraw {
		u.card(c, r.x, r.y, r.w, r.h, 20*s, 11, false)
	}
	actH := 132 * s
	sr := rect{r.x + 6*s, r.y + 10*s, r.w - 12*s, r.h - actH - 16*s}
	u.scrollArea(c, "insp", sr, func(c *mCanvas, oy float64) float64 {
		x, w := sr.x+12*s, sr.w-24*s
		y := sr.y + oy + 6*s
		enabled := ed.A == 1
		for _, it := range q.Items {
			if it.ID == ed.ID && it.St == 1 {
				enabled = false
			}
		}
		y += a.section(c, "blur", x, y, w, "Blur")
		a.configs(c, rect{x, y, w, 34 * s})
		y += 42 * s
		if u.btn(c, "editcfg", rect{x, y, w, 32 * s}, "Edit config", stGlass, !u.blurOff(), u.blurTip("Every setting of the selected Blur config, saved as you change it (with a blur preview when a clip is open)")) {
			a.openConfig()
		}
		y += 42 * s
		// the switches (Auto config covers Dynamic config; Smart Blur covers the camera model, never showing blocks, frame timing and the sharp HUD
		// in their automatic modes: no switches of their own)
		for _, id := range []int{IDC_AUTOCFG, IDC_AUTO} { // (drag lock and the pixel debug view: in the config; AV1: under Export)
			a.cToggle(c, id, rect{x, y, w, 32 * s}, "")
			y += 36 * s
		}
		y += a.qualityFold(c, x, y, w)
		if ed.A == 1 && len(ed.Tr) > 0 {
			y += a.section(c, "audio", x, y, w, "Audio tracks")
			for i, t := range ed.Tr {
				name := t.Name
				if name == "" {
					name = "Track " + itoa(i+1)
				}
				y += a.trackSlider(c, x, y, w, ed, i, t, name, enabled)
			}
			y += 8 * s
		}
		y += a.section(c, "export", x, y, w, "Export")
		u.placeholder = ed.Suggested
		if ed.A == 0 {
			u.placeholder = "Output filename"
		}
		u.textBox(c, "filename:"+itoa(ed.ID), rect{x, y, w, 34 * s}, ed.CustomName, false, enabled, "Output filename for this clip. Clear to restore automatic naming. The export format sets the extension.", func(v string) {
			v = strings.TrimSpace(v)
			if v != "" && (!filepath.IsLocal(v) || strings.ContainsAny(v, "<>:\"/\\|?*") || strings.HasSuffix(v, ".") || len(utf16.Encode([]rune(v))) > 200) {
				u.say("Choose a valid filename of up to 200 characters")
				return
			}
			if v != ed.CustomName {
				a.rememberClip(ed)
				u.eng.Send("filename", itoa(ed.ID), "="+v)
			}
		})
		u.placeholder = ""
		y += 42 * s
		a.cCombo(c, IDC_OUTPRESET, rect{x, y, w, 34 * s})
		y += 42 * s
		y += a.customSize(c, x, y, w)
		ft := a.ctl(IDE_FTON)
		a.cToggle(c, IDE_FTON, rect{x, y, 128 * s, 30 * s}, "File type")
		k := a.ctl(IDE_FTYPE)
		u.dropdown(c, "c"+itoa(IDE_FTYPE), rect{x + 136*s, y - 2*s, w - 136*s, 34 * s}, k.O, k.S, ft.K == 1 && len(k.O) > 0, u.eng.st.Tip(IDE_FTYPE),
			func(i int) { u.eng.Set(IDE_FTYPE, strconv.Itoa(i)) })
		y += 40 * s
		for _, id := range []int{IDE_K4, IDE_COPY} {
			a.cToggle(c, id, rect{x, y, w, 30 * s}, "")
			y += 34 * s
		}
		if u.toggle(c, "share:auto", rect{x, y, w, 30 * s}, "Auto-create link", u.set.AutoLink, true, u.shareInfo()) {
			u.set.AutoLink = !u.set.AutoLink
			u.eng.links.auto.Store(u.set.AutoLink)
			u.save()
		}
		y += 34 * s
		y += a.moreExport(c, x, y, w)
		exportPath := ""
		for _, item := range q.Items {
			if item.ID == ed.ID && item.St == 2 {
				exportPath = item.Out
				break
			}
		}
		if u.linkButton(c, "share:export", rect{x, y, w, 32 * s}, exportPath) {
			y += 38 * s
		}
		u.eng.links.mu.Lock()
		auto, pct := u.eng.links.current != "" && u.eng.links.automatic, u.eng.links.percent
		last, rate := u.eng.links.last, u.eng.links.rate
		u.eng.links.mu.Unlock()
		if auto {
			u.uploadBar(c, "share:auto", rect{x, y, w, 8 * s}, pct)
			y += 10 * s
		}
		hint := u.shareInfo()
		if auto {
			if pct == 100 {
				hint = "Upload sent. Waiting for the host to return the link…"
			} else {
				hint = "Uploading " + itoa(pct) + "%" + rate + " · " + hint
			}
		}
		if auto || u.set.AutoLink {
			y += a.hintLine(c, "share:notice", x, y, w, hint)
		}
		if last != "" {
			if u.btn(c, "share:last", rect{x, y, w, 30 * s}, "Copy last link", stGlass, true, last) {
				if copyShareLink(u.eng.links.hwnd.Load(), last) {
					u.say("Link copied")
				} else {
					u.say("Clipboard busy")
				}
			}
			y += 34 * s
		}
		if ed.Msg != "" {
			y += 6 * s
			y += a.hintLine(c, "edmsg", x, y, w, ed.Msg)
		}
		return y - (sr.y + oy) + 10*s
	})
	// the actions stay in view
	ay := r.y + r.h - actH
	x, w := r.x+16*s, r.w-32*s
	a.cBtn(c, IDE_BLUR, rect{x, ay, w, 40 * s}, stPrimary, "Blur now")
	ay += 48 * s
	bw := (w - 8*s) / 2
	a.cBtn(c, IDE_QUEUE, rect{x, ay, bw, 34 * s}, stGlass, "")
	a.cBtn(c, IDE_TRIMONLY, rect{x + bw + 8*s, ay, bw, 34 * s}, stGlass, "Export only")
}

// moreExport: the switches that are set once and left alone, folded away; how many are on shows while they are
func (a *appUI) moreExport(c *mCanvas, x, y, w float64) float64 {
	u, s := a.u, a.u.s
	ids := []int{IDC_AV1, IDC_NOWDATE, IDC_DELORIG}
	on := int(b2f(u.set.SequenceQueue && !u.blurOff()))
	for _, id := range ids {
		on += int(b2f(a.ctl(id).K == 1))
	}
	label := "More options"
	if a.exportMore {
		label = "Fewer options"
	} else if on > 0 {
		label += "  ·  " + itoa(on) + " on"
	}
	if u.btn(c, "export:more", rect{x, y, w, 30 * s}, label, stQuiet, true, "AV1, file dates, deleting the original, joining a queue into one video") {
		a.exportMore = !a.exportMore
		u.changed = true
	}
	top := y
	y += 36 * s
	k := u.tween("export:more:open", b2f(a.exportMore), 240, curveCubic)
	if k < .002 {
		return y - top
	}
	full := float64(len(ids)+1) * 34 * s
	h := full * k
	u.mark("export:more:rows", rect{x, y, w, h}, newH().f(k).h)
	oc, alpha := c.clip, c.Alpha
	c.setClip(math.Max(x-12*s, float64(oc[0])), math.Max(y, float64(oc[1])), math.Min(x+w+12*s, float64(oc[2])), math.Min(y+h, float64(oc[3])))
	c.Alpha *= k
	ry := y - (1-k)*20*s
	for _, id := range ids {
		a.cToggle(c, id, rect{x, ry, w, 30 * s}, "")
		ry += 34 * s
	}
	if u.toggle(c, "export:sequence", rect{x, ry, w, 30 * s}, "Sequence queue", u.set.SequenceQueue, !u.blurOff(), u.blurTip("Join completed Blend queue exports in order beside the first export. Keep each individual file.")) {
		u.set.SequenceQueue = !u.set.SequenceQueue
		u.eng.Send("sequencequeue", itoa(int(b2f(u.set.SequenceQueue))))
		u.save()
	}
	c.clip, c.Alpha = oc, alpha
	return y - top + h
}

func (a *appUI) hintLine(c *mCanvas, id string, x, y, w float64, text string) float64 {
	return a.u.para(c, id, x, y, w, text, 12, muted()) + 6*a.u.s
}

// ================================================================== Live
func (a *appUI) running() (QItem, bool) {
	for _, it := range a.u.eng.st.Queue().Items {
		if it.St == 1 {
			return it, true
		}
	}
	return QItem{}, false
}

func (a *appUI) inlineLive() bool {
	u := a.u
	if a.capOn || u.page != pageClips || u.set.ClipOnly || u.set.InlineLive != "yes" || u.set.LiveMs < 0 {
		return false
	}
	it, ok := a.running()
	return ok && it.Blur != 0
}

// Subscribe only while a live view is visible.
func (a *appUI) syncLive() {
	if a.u.warming {
		return
	}
	if h := a.u.eng.st.Hellos(); h != a.hellos || a.u.reshown { // a (re)started engine, or back from the tray: tell it the page and the live rate again
		a.hellos = h
		a.u.eng.Send("sequencequeue", itoa(int(b2f(a.u.set.SequenceQueue))))
		a.liveItem, a.lastLiveSeq, a.ignoreLiveSeq = 0, 0, 0
		a.capSent = -1
		a.coSent = -1
		a.u.reshown = false
		a.lastLiveMs = -2
		if a.u.page == pageLibrary {
			a.u.eng.Send("page", "1")
		}
	}
	// clips brought in (dropped on the window, Add to clip list): once they're in the list, show them on the clips page
	if n := len(a.u.eng.st.Queue().Items); n != a.qLen {
		if n > a.qLen && a.addAt > 0 && a.u.t-a.addAt < 20 && a.u.page != pageClips {
			a.goPage(pageClips)
		}
		if n > a.qLen {
			a.addAt = 0
		}
		a.qLen = n
	}
	// Open (or a double-click) in the library puts the clip in the editor and the engine switches to its clips page:
	// follow it there
	if ep := a.u.eng.st.Misc().Page; ep != a.engPage {
		if a.engPage == 1 && ep == 0 && a.u.page == pageLibrary {
			a.goPage(pageClips)
		}
		a.engPage = ep
	}
	if solo := a.cfgPreview(); solo != a.pvSolo { // the config window's preview: the engine plays and sends only its picture
		a.pvSolo = solo
		a.u.eng.Send("pvsolo", map[bool]string{true: "1", false: "0"}[solo])
	}
	// the screen view (Clipping only's Home): the engine copies the captured picture only while it's shown
	cw := 0
	if (a.u.page == pageClips || a.u.page == pageHome) && a.capOn {
		cw = 1
	}
	if cw != a.capSent {
		a.capSent = cw
		if cw == 1 {
			a.u.eng.ringSkip488() // (never a picture from the last time)
		}
		a.u.eng.Send("capview", itoa(cw))
	}
	if co := b2f(a.u.set.ClipOnly); co != a.coSent {
		a.coSent = co
		a.u.eng.Send("cliponly", itoa(int(co)))
	}
	want := -1
	if (a.u.page == pageLive && !a.u.set.ClipOnly) || a.inlineLive() {
		want = a.u.set.LiveMs
	}
	if want != a.lastLiveMs {
		a.lastLiveMs = want
		a.u.eng.Send("live", itoa(want))
	}
}

func (a *appUI) live(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	it, run := a.running()
	barH := 40 * s
	if u.set.Glass.InlineBar {
		barH = 0
	}
	if u.page == pageLive { // (above the picture, never over it; the Clips page has its own beside Layers)
		w := math.Min(158*s, r.w)
		a.liveRate(c, rect{r.x + r.w - w, r.y, w, 30 * s}, false)
		r.y += 44 * s
		r.h = math.Max(1, r.h-44*s)
	}
	vr := rect{r.x, r.y, r.w, r.h - barH}
	name := ""
	if run {
		name = stem(it.Path)
	}
	hint := ""
	if !run {
		hint = "Nothing is blending right now. Start a blur on the Clips page and its output shows here as it's made."
	} else if u.set.LiveMs < 0 {
		hint = "The live view is off. Turn it on with the list above."
	}
	var f *Frame
	if !u.warming { // (out of sight it would change the size the live picture is made at)
		if u.rec && a.liveZoom.step(math.Min(u.dt, .05)) {
			u.busy = true
		}
		k := 1.0
		if a.liveZoom.level() > 1.001 { // (zoomed in: made larger once, not again at every step of the way)
			k = math.Max(1, 1920/math.Max(1, vr.w))
		}
		f = u.eng.Frame(2, int((vr.w-4*s)*k), int((vr.h-4*s)*k))
	}
	if u.rec && !u.warming {
		if !run || a.liveItem != it.ID {
			a.ignoreLiveSeq = a.lastLiveSeq
			a.liveItem = it.ID
			a.liveZoom = zoom488{}
		}
		if f != nil {
			a.lastLiveSeq = f.Seq
		}
	}
	if !run || u.set.LiveMs < 0 || f != nil && a.ignoreLiveSeq != 0 && f.Seq == a.ignoreLiveSeq {
		f = nil
	}
	if hint == "" && f == nil {
		hint = "Waiting for the first frame..."
	}
	if hint != "" && run && f != nil && u.set.LiveMs >= 0 {
		hint = ""
	}
	if run && it.Blur == 0 {
		f, hint = nil, "Exporting without blur…"
	}
	if run && strings.HasPrefix(it.Note, "Blur done") { // the blur is finished, the file is being written: the view goes blank and says so
		f, hint = nil, "Blur done - exporting..."
	}
	if eta := a.estimate(it); run && eta != "" {
		name = eta + "  ·  " + name
	}
	if z := a.liveZoom.level(); f != nil && z > 1.01 {
		name = fmtF(z, 1) + "× zoom  ·  " + name
	}
	if u.rec && !u.warming {
		a.liveBase = rect{}
		if f != nil && hint == "" && f.W > 0 && f.H > 0 {
			a.liveBase = frameRect488(vr, f, true)
			if a.liveZoom.level() > 1.001 {
				u.addHit("live:pan", a.liveBase, true, "")
				a.zoomPan(&a.liveZoom, "live:pan", a.liveBase)
			}
		}
	}
	a.liveView(c, vr, f, name, hint)
	// the bar (or the numbers, as the classic window shows them)
	p := 0.0
	if run {
		p = clampF(it.Prog, 0, 1)
	}
	br := rect{r.x + 4*s, r.y + r.h - 26*s, r.w - 8*s, 22 * s}
	if u.set.Glass.InlineBar {
		br = rect{vr.x + 24*s, vr.y + vr.h - 40*s, vr.w - 48*s, 22 * s}
	}
	if u.set.NumericProg {
		txt := "Idle"
		if run {
			txt = itoa(int(math.Floor(p*100))) + "%  " + it.Note
		}
		u.mark("livenum", br, newH().s(txt).h)
		if !c.NoDraw {
			u.textC(c, br, txt, 14, textC(), true)
		}
	} else {
		a.scanBar(c, br, it.ID, p, run)
	}
}

// previewRate: how many pictures a second Show screen shows: as many as the monitor Clipper is on, or a number
func (a *appUI) previewRate(c *mCanvas, r rect) {
	u := a.u
	set := func(n int) {
		u.set.PreviewFPS = n
		u.save()
		u.changed = true
	}
	if a.pvTyping && u.edit != nil && u.edit.id != "pvfps" { // (typing somewhere else by now)
		a.pvTyping = false
	}
	if a.pvTyping {
		u.textBox(c, "pvfps", r, itoa(u.set.PreviewFPS), true, true, "Frames per second (1 to 1000), then Enter", func(v string) {
			a.pvTyping = false
			if n, _ := strconv.Atoi(strings.TrimSpace(v)); n > 0 {
				set(min(n, 1000))
			}
		})
		if a.pvTyping && u.edit == nil && u.rec {
			a.pvTyping = false
		}
		return
	}
	hz := itoa((a.monitorRate488() + 500) / 1000)
	match := "Match monitor (" + hz + ")"
	if r.w < 150*u.s {
		match = "Match (" + hz + ")"
	}
	opts, vals, sel := []string{match}, []int{0}, 0
	for _, n := range []int{30, 60, 120, 144, 240, 360} {
		if v := u.set.PreviewFPS; v > 0 && v < n && v > vals[len(vals)-1] { // (a number of your own, in its place)
			opts, vals = append(opts, itoa(v)+" fps"), append(vals, v)
		}
		opts, vals = append(opts, itoa(n)+" fps"), append(vals, n)
	}
	if v := u.set.PreviewFPS; v > 360 {
		opts, vals = append(opts, itoa(v)+" fps"), append(vals, v)
	}
	for i, v := range vals {
		if v == u.set.PreviewFPS {
			sel = i
		}
	}
	u.dropdown(c, "pvrate", r, append(opts, "Custom…"), sel, true, "The preview's frame rate. It never goes above the refresh rate of the monitor Clipper is on or the frame rate you record at, and doesn't change what's recorded.", func(i int) {
		if i < len(vals) {
			set(vals[i])
			return
		}
		a.pvTyping = true
		text := []rune(itoa(max(u.set.PreviewFPS, 60)))
		u.edit = &textEdit{id: "pvfps", text: text, caret: len(text), numeric: true, commit: func(v string) {
			a.pvTyping = false
			if n, _ := strconv.Atoi(strings.TrimSpace(v)); n > 0 {
				set(min(n, 1000))
			}
		}}
		u.changed = true
	})
}

// liveRate: how often the live picture of a blur is shown. inline: the Clips page's own (off there leaves the Live page on).
func (a *appUI) liveRate(c *mCanvas, r rect, inline bool) {
	u := a.u
	opts, vals := []string{"Off", "Every 1 s", "Every 0.5 s", "Every frame"}, []int{-1, 1000, 500, 0}
	id, tip := "liverate", "How often the live view shows the newest frame. Frames are copied only when shown and never saved to disk."
	if inline {
		id, tip = "liverate:clips", "Shows a blur here while it's made, this often. Off: the clip stays."
		opts = []string{"Live view off", "Live, every 1 s", "Live, every 0.5 s", "Live, every frame"}
		if r.w < 140*u.s { // (a small window)
			opts = []string{"Live: off", "Live: 1 s", "Live: 0.5 s", "Live: full"}
		}
	}
	sel := 1
	for i, v := range vals {
		if v == u.set.LiveMs {
			sel = i
		}
	}
	if inline && u.set.InlineLive != "yes" {
		sel = 0
	}
	u.dropdown(c, id, r, opts, sel, true, tip, func(i int) {
		if inline {
			u.set.InlineLive = map[bool]string{true: "no", false: "yes"}[i == 0]
			if i == 0 {
				u.save()
				u.changed = true
				return
			}
		}
		u.set.LiveMs = vals[i]
		u.save()
		u.changed = true
	})
}

func (a *appUI) liveView(c *mCanvas, r rect, f *Frame, name, hint string) {
	u := a.u
	s := u.s
	var seq uint32
	if f != nil {
		seq = f.Seq
	}
	z := &a.liveZoom
	zoom := z.level()
	u.mark("live", r, newH().f(float64(seq), r.w, r.h, zoom, z.x, z.y).s(name, hint).h)
	if c.NoDraw {
		return
	}
	u.piece(c, r)
	liveCol := c8(255, 255, 255, 200)
	if f != nil {
		fillRRectOpaque(c, r, 20*s, 0, 0, 0)
	} else { // nothing yet: the theme's own card
		u.card(c, r.x, r.y, r.w, r.h, 20*s, 11, false)
		liveCol = muted()
	}
	if f != nil && hint == "" && (zoom > 1.001 || f.W > int(r.w)+1 || f.H > int(r.h)+1) {
		// zoomed in: that part of it, cut at the picture's own place
		b := frameRect488(r, f, true)
		old := c.clip
		c.setClip(math.Max(b.x, float64(old[0])), math.Max(b.y, float64(old[1])), math.Min(b.x+b.w, float64(old[2])), math.Min(b.y+b.h, float64(old[3])))
		blitScaledFast(c, &glassPiece{w: f.W, h: f.H, px: f.Pix}, b.x-z.x*b.w*zoom, b.y-z.y*b.h*zoom, b.w*zoom, b.h*zoom, 1)
		c.clip = old
	} else if f != nil && hint == "" {
		x0 := int(r.x + (r.w-float64(f.W))/2)
		y0 := int(r.y + (r.h-float64(f.H))/2)
		blitBGRA(c, f.Pix, f.W, f.H, x0, y0, roundedMask(r, 20*s))
	} else if f != nil { // the last frame, dimmed, behind the message
		x0 := int(r.x + (r.w-float64(f.W))/2)
		y0 := int(r.y + (r.h-float64(f.H))/2)
		blitBGRA(c, f.Pix, f.W, f.H, x0, y0, roundedMask(r, 20*s))
		c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, 20*s)}, solid(withA(c8(0, 0, 0, 255), .6)))
	}
	if name != "" {
		w := math.Min(u.tw(name, 12, true)+24*s, r.w-28*s)
		c.fill([][]mPt{roundRect(r.x+14*s, r.y+14*s, w, 28*s, 14*s)}, solid(withA(c8(0, 0, 0, 255), .45)))
		u.textFit(c, r.x+26*s, r.y+28*s, w-24*s, name, 12, c8(255, 255, 255, 235), true)
	}
	if hint != "" {
		lines := u.wrap(hint, 15, math.Min(r.w-80*s, 560*s), false)
		y := r.y + r.h/2 - float64(len(lines))*12*s
		for _, l := range lines {
			u.textC(c, rect{r.x, y, r.w, 24 * s}, l, 15, liveCol, false)
			y += 24 * s
		}
	}
}

// smoothProg: a progress bar's position that moves every frame. The engine reports progress a few times a second, in
// steps; drawn as reported the bar jumps. This follows the measured rate (from the last second and a bit of reports),
// eases onto the reported value, never runs backwards, and when the work ends runs on to the end with a spring
// (bar stays true until it's there). key: whose bar it is.
type progSm struct {
	x, v  float64
	smp   [][2]float64
	frame uint64
	on    bool
}

func (a *appUI) smoothProg(key string, p float64, run bool) (float64, bool) {
	u := a.u
	if a.progs == nil {
		a.progs = map[string]*progSm{}
	}
	g := a.progs[key]
	if g == nil {
		if !run {
			return 0, false
		}
		g = &progSm{}
		a.progs[key] = g
	}
	p = clampF(p, 0, 1)
	if !u.rec || g.frame == u.frameNo { // (moved once a frame, in the layout pass)
		return g.x, g.on
	}
	g.frame = u.frameNo
	dt := math.Min(.1, u.dt)
	now := u.t
	if run {
		if !g.on || len(g.smp) > 0 && p < g.smp[len(g.smp)-1][1] {
			g.x, g.v, g.smp = p, 0, nil
		}
		g.on = true
		if len(g.smp) == 0 || p > g.smp[len(g.smp)-1][1] {
			g.smp = append(g.smp, [2]float64{now, p})
		}
		for len(g.smp) > 2 && g.smp[1][0] < now-1.5 {
			g.smp = g.smp[1:]
		}
		t1, f1 := g.smp[len(g.smp)-1][0], g.smp[len(g.smp)-1][1]
		t0, f0 := g.smp[0][0], g.smp[0][1]
		rate := 0.0
		if t1 > t0 {
			rate = (f1 - f0) / (t1 - t0)
		}
		// Stop extrapolating when an upload or encoder stalls.
		age := now - t1
		rate *= math.Exp(-math.Max(0, age-.15) * 5)
		want := math.Max(0, rate+4*(f1-g.x))
		g.v += (want - g.v) * (1 - math.Exp(-dt/.18))
		ceiling := math.Min(1, f1+math.Min(.007, rate*.2))
		g.x = math.Max(g.x, math.Min(ceiling, g.x+math.Max(0, g.v)*dt))
		u.busy = true
		return g.x, true
	}
	if g.on && g.x < 1 { // done: on to the end
		w := 14.0
		steps := int(math.Ceil(dt / (1.0 / 480)))
		for i := 0; i < steps; i++ {
			h := dt / float64(steps)
			acc := w*w*(1-g.x) - 2*w*g.v
			g.v = math.Max(0, g.v+acc*h)
			g.x = math.Min(1, g.x+g.v*h)
		}
		if g.x > .996 {
			g.x = 1
		}
		u.busy = true
		return g.x, true
	}
	delete(a.progs, key)
	return 1, false
}

// scanBar: progress bar - it follows the real rate of progress, never jumps or runs backwards, and
// finishes with a spring
func (a *appUI) scanBar(c *mCanvas, r rect, item int, p float64, run bool) {
	u := a.u
	s := u.s
	if u.rec && run && a.sbItem != item {
		a.sbItem = item
		delete(a.progs, "scanbar")
	}
	pos, on := a.smoothProg("scanbar", p, run)
	phase := 0.0
	if on {
		phase = u.t
	}
	u.mark("scanbar", r, newH().f(pos, phase, b2f(on)).h)
	u.progressTrack(c, rect{r.x + 1, r.cy() - 4*s, r.w - 2, 8 * s}, pos, on)
}
func (u *UI) progressTrack(c *mCanvas, track rect, x float64, run bool) {
	if c.NoDraw || track.w <= 0 {
		return
	}
	phase, s, hgt := u.t, u.s, track.h
	c.fill([][]mPt{roundRect(track.x, track.y, track.w, track.h, hgt/2)}, solid(ink(20)))
	if !run && (x <= 0 || x >= 1) {
		return
	}
	fw := math.Max(hgt, track.w*x)
	fill := rect{track.x, track.y, fw, hgt}
	c.fill([][]mPt{roundRect(fill.x, fill.y, fill.w, fill.h, hgt/2)}, linear(mPt{track.x, 0}, mPt{track.x + track.w, 0}, accentAt(0), accentAt(1)))
	sx := fill.x + math.Mod(phase*.9, 1)*(fill.w+60*s) - 60*s
	oc := c.clip
	c.setClip(math.Max(fill.x, float64(oc[0])), math.Max(fill.y, float64(oc[1])), math.Min(fill.x+fill.w, float64(oc[2])), math.Min(fill.y+fill.h, float64(oc[3])))
	c.fill([][]mPt{roundRect(sx, fill.y, 30*s, fill.h, hgt/2)}, linear(mPt{sx, 0}, mPt{sx + 30*s, 0}, withA(c8(255, 255, 255, 255), 0), withA(c8(255, 255, 255, 255), .43)))
	c.fill([][]mPt{roundRect(sx+30*s, fill.y, 30*s, fill.h, hgt/2)}, linear(mPt{sx + 30*s, 0}, mPt{sx + 60*s, 0}, withA(c8(255, 255, 255, 255), .43), withA(c8(255, 255, 255, 255), 0)))
	c.clip = oc
}

// ================================================================== Library
func (a *appUI) library(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	if a.watch.path != "" && !a.watch.clips {
		a.watchDraw(c, r)
		return
	}
	toolbar := u.libraryToolbar(c, r)
	lib, games := u.clips488()
	// what can be done with a clip shows once one is picked
	selected := selectedLibrary(lib)
	renaming := u.edit != nil && u.edit.id == "library:name"
	bar := u.ease("lib:bar", b2f(selected != "" || renaming), 20)
	// the grid
	gr := rect{r.x, r.y + toolbar, r.w, r.h - toolbar - 52*s*bar}
	u.mark("libcard", gr, newH().f(gr.w, gr.h).h)
	if !c.NoDraw {
		u.noPiece++
		u.card(c, gr.x, gr.y, gr.w, gr.h, 20*s, 11, false)
		u.noPiece--
	}
	cw := 220 * s
	cols := max(1, int((gr.w-24*s)/(cw+14*s)))
	edge := 5 * s // (room for a card's background and its selection)
	cw = (gr.w - 24*s - 2*edge - float64(cols-1)*14*s) / float64(cols)
	ch := cw*9/16 + 58*s
	inner := rect{gr.x + 12*s, gr.y + 12*s, gr.w - 24*s, gr.h - 24*s}
	sel := map[int]bool{}
	for _, it := range lib.Items {
		if it.Sel == 1 {
			sel[it.X] = true
		}
	}
	u.capturePanel(c, inner)
	u.scrollArea(c, "lib", inner, func(c *mCanvas, oy float64) float64 {
		card := func(i int) (int, rect) {
			return lib.Items[i].X, rect{inner.x + edge + float64(i%cols)*(cw+14*s), inner.y + edge + oy + float64(i/cols)*(ch+14*s), cw, ch}
		}
		a.libMq.selectItems(u, "lib", "lib:", "lsel", inner, oy, sel, len(lib.Items), card)
		if len(lib.Items) == 0 {
			if u.rec && !u.warming {
				u.requestThumbs(nil, lib.Gen)
			}
			u.mark("lib:empty", inner, newH().h)
			if !c.NoDraw {
				u.textC(c, rect{inner.x, inner.y + 40*s, inner.w, 20 * s}, "No clips here yet. Check the folder and search above.", 13, muted(), false)
			}
			return 0
		}
		first := max(0, int(math.Floor((-oy-ch)/(ch+14*s)))*cols)
		last := min(len(lib.Items), first+256)
		var wanted []int
		for i := first; i < last; i++ {
			it := lib.Items[i]
			_, rr := card(i)
			if rr.y+rr.h < inner.y-ch || rr.y > inner.y+inner.h+ch {
				continue
			}
			wanted = append(wanted, it.X)
			tint := ""
			if !u.set.PlainCards {
				tint, _ = u.gameColor488(games[i].color)
			}
			a.libCard(c, rr, it, sel[it.X], lib, games[i], tint)
		}
		if u.rec && !u.warming {
			u.requestThumbs(wanted, lib.Gen)
		}
		return float64((len(lib.Items)+cols-1)/cols)*(ch+14*s) + edge
	})
	a.libMq.draw(u, c, "lib", inner)
	// actions
	if bar < .02 {
		return
	}
	defer func(old float64) { c.Alpha = old }(c.Alpha)
	c.Alpha *= bar
	ay := r.y + r.h - 44*s + (1-bar)*24*s
	acts := []struct {
		id int
		l  string
		st int
	}{{-1, "Watch", stPrimary}, {-2, "Rename", stGlass}, {IDL_OPEN, "Edit", stGlass}, {IDL_ADD, "Add to clip list", stGlass}, {IDL_COPY, "Copy", stGlass}, {0, "Create link", stGlass}, {IDL_SHOW, "Show in folder", stGlass}, {IDL_RESOLVE, "To DaVinci", stGlass}, {IDL_DELETE, "Delete...", stDanger}}
	if u.set.ClipOnly {
		acts = append(acts[:2:2], acts[4:]...)
	}
	if renaming {
		u.textBox(c, "library:name", rect{r.x, ay, r.w, 36 * s}, stem(selected), false, true, "Enter saves · Escape cancels", nil)
		return
	}
	bw := math.Min(170*s, (r.w-float64(len(acts)-1)*8*s)/float64(len(acts)))
	for i, b := range acts {
		if b.id < 0 {
			if u.btn(c, "library:"+b.l, rect{r.x + float64(i)*(bw+8*s), ay, bw, 36 * s}, b.l, b.st, selected != "", "Watch or rename a selected video") {
				if b.id == -1 {
					a.openWatch(selected)
				} else {
					a.beginRename(selected)
				}
			}
			continue
		}
		if b.id == 0 {
			u.linkButton(c, "share:library", rect{r.x + float64(i)*(bw+8*s), ay, bw, 36 * s}, selectedLibrary(lib))
			continue
		}
		a.cBtn(c, b.id, rect{r.x + float64(i)*(bw+8*s), ay, bw, 36 * s}, b.st, b.l)
	}
}

func (a *appUI) libCard(c *mCanvas, r rect, it LibItem, sel bool, lib LibState, game clipGame488, tint string) {
	u := a.u
	s := u.s
	id := "lib:" + itoa(it.X)
	u.piece(c, r)
	hv := u.ease(id+"#h", b2f(u.hovered(id)), 18)
	sk := u.ease(id+"#s", b2f(sel), 16)
	th := u.eng.st.Thumb(it.X)
	name := stem(it.P)
	sub := ""
	if it.D > 0 {
		sub = fmtTime(it.D) + "  ·  "
	}
	sub += fmtSize(it.Z) + "  ·  " + time.Unix(it.M, 0).Format("Jan 2, 15:04")
	u.mark(id, rect{r.x - 5*s, r.y - 5*s, r.w + 10*s, r.h + 10*s}, newH().s(name, sub, tint).f(hv, sk, b2f(th != nil), r.w).h)
	u.addHit(id, r, true, "") // (no path popping up over the clips)
	if u.clicked == id {
		ids := []string{itoa(it.X)}
		if u.ev != nil && u.ev.mods&1 != 0 {
			ids = nil
			for _, o := range lib.Items {
				if o.Sel == 1 && o.X != it.X {
					ids = append(ids, itoa(o.X))
				}
			}
			if !sel {
				ids = append(ids, itoa(it.X))
			}
		}
		u.eng.Send(append([]string{"lsel"}, ids...)...)
	}
	if u.dbl == id {
		u.eng.Send("lsel", itoa(it.X))
		a.openWatch(it.P)
	}
	if u.rclicked == id { // right-click: on a selected card the menu acts on all selected ones, else this one alone
		if !sel {
			u.eng.Send("lsel", itoa(it.X))
		}
		a.libContext(u.mx, u.my, it.P, game)
		u.changed = true
	}
	if c.NoDraw {
		return
	}
	if tint != "" { // its game's colour, faintly
		w, h := r.w+8*s, r.h+8*s
		u.layer(c, "tint|"+tint, r.x-4*s, r.y-4*s, w, h, 2, func(c *mCanvas, x, y float64) {
			col := hx(tint)
			c.fill([][]mPt{roundRect(x, y, w, h, 16*s)}, linear(mPt{x, y}, mPt{x, y + h}, withA(col, .13), withA(col, .24)))
			c.outline(roundRect(x+.5, y+.5, w-1, h-1, 16*s), true, 1, false, solid(withA(col, .22)))
		})
	}
	if sk > .01 || hv > .01 {
		c.fill([][]mPt{roundRect(r.x-4*s, r.y-4*s, r.w+8*s, r.h+8*s, 16*s)}, solid(mixC(ink(14*hv), withA(u.accent, .26), sk)))
	}
	ir := rect{r.x, r.y, r.w, r.w * 9 / 16}
	c.fill([][]mPt{roundRect(ir.x, ir.y, ir.w, ir.h, 12*s)}, solid(c8(0, 0, 0, 255)))
	if th != nil {
		k := math.Min(ir.w/float64(th.W), ir.h/float64(th.H))
		dw, dh := int(float64(th.W)*k), int(float64(th.H)*k)
		px := scaleBGRA(th.Pix, th.W, th.H, dw, dh)
		blitBGRA(c, px, dw, dh, int(ir.x+(ir.w-float64(dw))/2), int(ir.y+(ir.h-float64(dh))/2), roundedMask(ir, 12*s))
	}
	u.textFit(c, r.x+2*s, ir.y+ir.h+18*s, r.w-4*s, name, 13, textC(), sk > .5)
	u.textFit(c, r.x+2*s, ir.y+ir.h+38*s, r.w-4*s, sub, 11.5, muted(), false)
}

// libContext: the library's right-click menu (the same glass menu as the clip list's); both deletes ask first
func (a *appUI) libContext(x, y float64, path string, game clipGame488) {
	opts := []string{"Watch", "Show in folder", "Copy", "Move to Recycle Bin...", "Delete permanently..."}
	ids := []int{IDL_OPEN, IDL_SHOW, IDL_COPY, IDL_DELETE, IDL_DELNOW}
	opts = append(opts, "Create link", "Rename")
	if !a.u.set.ClipOnly {
		opts = append(opts, "Edit in Clips")
	}
	color := -1
	if !a.u.set.PlainCards {
		color = len(opts)
		opts = append(opts, "Color for "+game.label+"…")
	}
	a.u.openPopup(&popup{id: "libctx", at: mPt{x, y}, opts: opts, sel: -1, speed: 1, pick: func(i int) {
		if i == color && i >= 0 {
			hex, _ := a.u.gameColor488(game.color)
			a.u.openPicker("lib:color", rect{x, y, 1, 1}, hex, func(h string) { a.u.setGameColor488(game.color, h) })
			return
		}
		switch i {
		case 0:
			a.openWatch(path)
			return
		case len(ids) + 1:
			a.beginRename(path)
			return
		case len(ids) + 2:
			a.u.eng.Click(IDL_OPEN)
			return
		}
		if i == len(ids) {
			a.u.eng.shareSized486(path, "share:library", a.shareLimit486())
			return
		}
		if i >= 0 && i < len(ids) {
			a.u.eng.Click(ids[i])
		}
	}})
}

var scaleCache = map[string][]byte{}

func scaleBGRA(px []byte, w, h, dw, dh int) []byte {
	key := itoa(int(uintptrOf(px))) + ":" + itoa(dw) + "x" + itoa(dh)
	if b, ok := scaleCache[key]; ok {
		return b
	}
	out := make([]byte, dw*dh*4)
	for y := 0; y < dh; y++ {
		sy := min(h-1, y*h/max(1, dh))
		for x := 0; x < dw; x++ {
			sx := min(w-1, x*w/max(1, dw))
			copy(out[(y*dw+x)*4:(y*dw+x)*4+4], px[(sy*w+sx)*4:(sy*w+sx)*4+4])
		}
	}
	remaining := 8 << 20 // (1.48: half: the pictures it holds are quick to make again)
	for _, v := range scaleCache {
		remaining -= len(v)
	}
	if len(out) > remaining {
		clear(scaleCache)
	}
	if len(out) <= 8<<20 {
		scaleCache[key] = out
	}
	return out
}

func fmtSize(b int64) string {
	switch {
	case b >= 1<<30:
		return fmtF(float64(b)/(1<<30), 2) + " GB"
	case b >= 1<<20:
		return fmtF(float64(b)/(1<<20), 1) + " MB"
	}
	return fmtF(float64(b)/(1<<10), 0) + " KB"
}

// ================================================================== Recording
// recCard: a card whose height is its content's (measured in the layout pass, used when painting)
func (a *appUI) recCard(c *mCanvas, id string, r rect, alpha float64, title string, body func(c *mCanvas, x, y, w float64) float64) float64 {
	u := a.u
	s := u.s
	key := "card#" + id
	h := u.anim[key]
	// Layout has already measured these cards. During scrolling most are
	// outside the exposed strip, including their shadows and toggle glows.
	if u.page == pageSettings && !u.warming && !u.rec && !u.pieceRec && h > 0 && (r.y+h+40*s < float64(c.clip[1]) || r.y-40*s >= float64(c.clip[3])) {
		return h
	}
	if h == 0 {
		h = 400 * s
	}
	cr := rect{r.x, r.y, r.w, h}
	u.mark("card:"+id, cr, newH().f(cr.w, cr.h).s(title).h)
	if !c.NoDraw {
		u.card(c, cr.x, cr.y, cr.w, cr.h, 20*s, alpha, false)
		u.textAt(c, cr.x+20*s, cr.y+26*s, title, 15, textC(), true)
	}
	bh := body(c, cr.x+20*s, cr.y+52*s, cr.w-40*s)
	nh := bh + 66*s
	if (u.rec || u.warming) && math.Abs(nh-h) > .5 {
		u.anim[key] = nh
		u.changed = true
		u.warmAgain = true
	}
	return nh
}

// ================================================================== Themes
func (a *appUI) themesPage(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	a.secScroll, a.secView = "themes", r
	a.followScroll()
	u.scrollArea(c, "themes", r, func(c *mCanvas, oy float64) float64 {
		y := r.y + oy
		u.mark("th:title", rect{r.x, y, r.w, 30 * s}, newH().h)
		if !c.NoDraw {
			u.textAt(c, r.x+4*s, y+14*s, "Theme", 17, textC(), true)
		}
		y += 36 * s
		cw := 220 * s
		cols := max(1, int((r.w+14*s)/(cw+14*s)))
		cw = (r.w - float64(cols-1)*14*s) / float64(cols)
		chh := 128 * s
		n := 0
		cell := func() rect {
			col, row := n%cols, n/cols
			n++
			return rect{r.x + float64(col)*(cw+14*s), y + float64(row)*(chh+14*s), cw, chh}
		}
		for _, k := range themeOrder {
			a.themeCard(c, cell(), themes[k])
		}
		for i := range u.set.Custom {
			a.customCard(c, cell(), &u.set.Custom[i])
		}
		a.newThemeCard(c, cell())
		y += float64((n+cols-1)/cols)*(chh+14*s) + 10*s
		if ct := u.custom(u.set.Theme); ct != nil {
			y += a.customEditor(c, rect{r.x, y, r.w, 0}, ct)
		}
		y += a.glassSettings(c, rect{r.x, y, r.w, 0})
		return y - (r.y + oy) + 20*s
	})
}

func (a *appUI) themeCard(c *mCanvas, r rect, t *Theme) {
	u := a.u
	s := u.s
	id := "theme:" + t.key
	u.piece(c, r)
	hv := u.ease(id+"#h", b2f(u.hovered(id)), 18)
	on := u.set.Theme == t.key
	u.mark(id, r, newH().f(hv).b(on).s(t.key).h)
	u.addHit(id, r, true, t.blurb)
	if u.clicked == id && !on {
		u.switchTheme(t.key)
	}
	if c.NoDraw {
		return
	}
	// a little picture of the theme: its backdrop, a card and an accent pill (drawn once, kept)
	u.layer(c, "tcard|"+t.key+"|"+ftoa(r.w)+"x"+ftoa(r.h), r.x, r.y, r.w, r.h, 0, func(c *mCanvas, x0, y0 float64) {
		r := rect{x0, y0, r.w, r.h}
		c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, 16*s)}, linear(mPt{r.x, r.y}, mPt{r.x, r.y + r.h}, t.bg[0].col, t.bg[len(t.bg)-1].col))
		for _, b := range t.blobs {
			c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, 16*s)}, radial(mPt{r.x + b.fx*r.w, r.y + b.fy*r.h}, b.fr*r.w, b.col, withA(b.col, 0)))
		}
		cardC := mCol{255, 255, 255, .16}
		if t.surfBase >= 0 {
			cardC = withA(t.surface, clampF(t.surfBase, 0, 255)/255)
		}
		c.fill([][]mPt{roundRect(r.x+14*s, r.y+14*s, r.w-28*s, 44*s, 10*s)}, solid(cardC))
		pc0, pc1 := t.brand, t.brand
		if len(t.primary) > 0 {
			pc0, pc1 = t.primary[0].col, t.primary[len(t.primary)-1].col
		}
		c.fill([][]mPt{roundRect(r.x+24*s, r.y+26*s, 70*s, 20*s, 10*s)}, linear(mPt{r.x + 24*s, 0}, mPt{r.x + 94*s, 0}, pc0, pc1))
		c.fill([][]mPt{roundRect(r.x+104*s, r.y+31*s, r.w-142*s, 10*s, 5*s)}, solid(withA(t.text, .35)))
		c.text(u.font(true), 14*s, r.x+16*s, r.y+r.h-36*s, t.name, t.text)
		c.text(u.fontR, 11.5*s, r.x+16*s, r.y+r.h-16*s, fitText(u.fontR, 11.5*s, t.blurb, r.w-32*s), withA(t.text, t.mutedA/255))
	})
	if on || hv > .01 {
		c.outline(roundRect(r.x+1, r.y+1, r.w-2, r.h-2, 16*s), true, (1.5+1.5*b2f(on))*s, false, solid(withA(u.accent, math.Max(b2f(on), hv*.6))))
	}
}

// every liquid glass setting
func (a *appUI) glassSettings(c *mCanvas, r rect) float64 {
	u := a.u
	s := u.s
	g := &u.set.Glass
	cols := 2
	if r.w < 900*s {
		cols = 1
	}
	changed := func() { u.save(); u.applyTheme(); u.changed = true }
	type sl struct {
		id, l, tip string
		v          *float64
		lo, hi     float64
		fmtv       func(float64) string
	}
	pct := func(v float64) string { return itoa(int(math.Round(v*100))) + "%" }
	px := func(v float64) string { return itoa(int(math.Round(v))) + " px" }
	x1 := func(v float64) string { return fmtF(v, 2) + "×" }
	// a signed number from -100 to +100 (0 is the own default), easy to read back and remember
	signed := func(v float64) string {
		n := int(math.Round(v * 100))
		if n > 0 {
			return "+" + itoa(n)
		}
		return itoa(n)
	}
	clar, mot := signed, func(v float64) string {
		if v <= -0.99 {
			return "-100 (instant)"
		}
		return signed(v)
	}
	sliders := []sl{
		{"clarity", "Clear ↔ Tinted", "-100 is the clearest glass, +100 the most tinted, 0 the default.", &g.Clarity, -1, 1, clar},
		{"glassBlur", "Glass blur", "How much the glass blurs what's behind it.", &g.GlassBlur, 0, 60, px},
		{"highlights", "Highlights", "The rim light and gloss on every glass surface.", &g.Highlights, 0, 2, x1},
		{"refraction", "Refraction", "How much the glass bends what's behind it near its edges.", &g.Refraction, 0, 2, x1},
		{"glass", "Panel opacity", "How solid cards and panels are.", &g.Glass, 0, 1, pct},
		{"motion", "Animation speed", "-100 is instant, 0 normal, +100 twice as long.", &g.Motion, -1, 1, mot},
		{"blur", "Wallpaper blur", "How much your wallpaper is blurred.", &g.Blur, 0, 100, px},
		{"dim", "Backdrop dim", "Extra darkening of the backdrop.", &g.Dim, 0, 1, pct},
		{"tintAmt", "Backdrop tint", "How strong the tint colour is over the backdrop.", &g.TintAmt, 0, 1, pct},
		{"grain", "Film grain", "Grain over the backdrop; hides banding.", &g.Grain, 0, .15, pct},
	}
	body := func(c *mCanvas, x, y, w float64) float64 {
		y0 := y
		y += a.wallpaperZone(c, x, y, w, changed)
		colW := (w - float64(cols-1)*24*s) / float64(cols)
		for i, sv := range sliders {
			cx := x + float64(i%cols)*(colW+24*s)
			cy := y + float64(i/cols)*58*s
			v := *sv.v
			lbl := sv.l
			val := sv.fmtv(v)
			u.mark("gsl:"+sv.id, rect{cx, cy, colW, 22 * s}, newH().s(lbl, val).f(colW).h)
			u.addHit("gsl:"+sv.id+":l", rect{cx, cy, colW, 22 * s}, false, sv.tip)
			if !c.NoDraw {
				u.textAt(c, cx, cy+10*s, lbl, 13, textC(), false)
				u.textAt(c, cx+colW-u.tw(val, 12, true), cy+10*s, val, 12, muted(), true)
			}
			ptr := sv.v
			u.slider(c, "gs:"+sv.id, rect{cx - 8*s, cy + 22*s, colW + 16*s, 28 * s}, v, sv.lo, sv.hi, true, sv.tip, func(nv float64) {
				*ptr = nv
				changed()
			})
		}
		y += float64((len(sliders)+cols-1)/cols) * 58 * s
		y += 6 * s
		type tg struct {
			id, l, tip string
			v          *bool
		}
		toggles := []tg{
			{"specular", "Specular rim light", "Bright rim light and gloss on every glass surface.", &g.Specular},
			{"zoom", "Page intros", "A page's cards rise into place as it opens.", &g.Zoom},
			{"inlineBar", "Progress bar inside the live view", "The live view's progress bar sits in the picture instead of under it.", &g.InlineBar},
			{"accentAuto", "Accent from the theme or wallpaper", "With a wallpaper: its dominant colour. Off: the custom accent below.", &g.AccentAuto},
		}
		for i, t := range toggles {
			cx := x + float64(i%cols)*(colW+24*s)
			cy := y + float64(i/cols)*36*s
			ptr := t.v
			if u.toggle(c, "gt:"+t.id, rect{cx, cy, colW, 30 * s}, t.l, *t.v, true, t.tip) {
				*ptr = !*ptr
				changed()
			}
		}
		y += float64((len(toggles)+cols-1)/cols)*36*s + 6*s
		// colours
		lw := 150 * s
		fr := a.field(c, "tint", x, y, math.Min(w, 420*s), "Backdrop tint colour", lw)
		u.textBox(c, "g:tint", rect{fr.x + 40*s, fr.y, fr.w - 40*s, fr.h}, g.Tint, false, true, "A colour as #rrggbb", func(v string) {
			if len(strings.TrimPrefix(v, "#")) == 6 {
				g.Tint = "#" + strings.TrimPrefix(v, "#")
				changed()
			}
		})
		a.swatch(c, "sw:tint", rect{fr.x, fr.y + 3*s, 28 * s, 28 * s}, hx(g.Tint), func(v string) { g.Tint = v; changed() })
		y += 42 * s
		fr = a.field(c, "acc", x, y, math.Min(w, 420*s), "Custom accent", lw)
		u.textBox(c, "g:acc", rect{fr.x + 40*s, fr.y, fr.w - 40*s, fr.h}, g.AccentCustom, false, !g.AccentAuto, "A colour as #rrggbb (used when Accent from the theme is off)", func(v string) {
			if len(strings.TrimPrefix(v, "#")) == 6 {
				g.AccentCustom = "#" + strings.TrimPrefix(v, "#")
				changed()
			}
		})
		a.swatch(c, "sw:acc", rect{fr.x, fr.y + 3*s, 28 * s, 28 * s}, hx(g.AccentCustom), func(v string) { g.AccentCustom = v; g.AccentAuto = false; changed() })
		y += 48 * s
		if u.btn(c, "g:reset", rect{x, y, 180 * s, 34 * s}, "Reset glass", stQuiet, true, "Back to the defaults") {
			*g = defaultGlass()
			changed()
		}
		name := u.themeName(u.set.Theme)
		if u.btn(c, "g:savetheme", rect{x + 192*s, y, 180 * s, 34 * s}, "Save to theme", stPrimary, true,
			"Remember these glass settings for "+name+" only. Themes you never save to all share one set.") {
			u.saveGlassToTheme()
		}
		if !isCustom(u.set.Theme) && u.ownGlass(u.set.Theme) {
			if u.btn(c, "g:shared", rect{x + 384*s, y, 200 * s, 34 * s}, "Use shared glass", stQuiet, true,
				name+" goes back to the glass settings every other theme shares") {
				u.useSharedGlass()
			}
			u.mark("g:ownnote", rect{x + 596*s, y, w - 596*s, 34 * s}, newH().s(name).h)
			if !c.NoDraw {
				u.textFit(c, x+596*s, y+17*s, w-596*s, name+" has its own glass settings", 12, muted(), false)
			}
		}
		y += 42 * s
		return y - y0
	}
	// one big folder, shut until it's opened
	gh := u.anim["glass#h"]
	if gh == 0 {
		gh = 900 * s
	}
	row := tweakRow{id: "glassbody", h: gh, body: func(c *mCanvas, x, y, w float64) float64 {
		h := body(c, x, y+8*s, w) + 16*s
		if (u.rec || u.warming) && math.Abs(h-gh) > .5 {
			u.anim["glass#h"] = h
			u.changed = true
			u.warmAgain = true
		}
		return h
	}}
	if _, ok := a.secs["glass"]; !ok {
		a.secs["glass"] = &tsec{open: false, el: 0}
	}
	return a.tweakSection(c, "glass", r.x, r.y, r.w, "sparkle", "Liquid glass", "Wallpaper, glass, motion and accent", []tweakRow{row})
}

func (a *appUI) swatch(c *mCanvas, id string, r rect, col mCol, set func(hex string)) {
	a.u.mark(id, r, newH().f(col.R, col.G, col.B).h)
	if set != nil {
		a.u.addHit(id, r, true, "Pick a colour")
		if a.u.clicked == id {
			a.u.openPicker(id, r, hexOf(col.R, col.G, col.B), set)
		}
	}
	if !c.NoDraw {
		a.u.layer(c, "swatch|"+hexOf(col.R, col.G, col.B), r.x, r.y, r.w, r.h, 1, func(c *mCanvas, x, y float64) {
			c.fill([][]mPt{roundRect(x, y, r.w, r.h, 8*a.u.s)}, solid(withA(col, 1)))
			c.outline(roundRect(x+.5, y+.5, r.w-1, r.h-1, 8*a.u.s), true, 1, false, solid(ink(60)))
		})
	}
}

// ================================================================== Settings
// The app itself: how it starts, alerts, looks, shortcuts, links and updates. What belongs to one page is set there (the
// live view's rate on Clips and Live, everything about recording and folders on Recording); a search here leads to it.
func (a *appUI) settings(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	tog := func(id string, x, y, w float64, label string, on bool, tip string, flip func()) float64 {
		if u.toggle(c, id, rect{x, y, w, 30 * s}, label, on, true, tip) {
			flip()
			u.save()
			u.changed = true
		}
		return 36 * s
	}
	type card struct {
		col       int // its column on a wide window
		id, title string
		body      func(c *mCanvas, x, y, w float64) float64
	}
	cards := []card{
		{0, "set:app", "Startup and tray", func(c *mCanvas, x, y, w float64) float64 {
			y0 := y
			auto := u.autoStart != nil && u.autoStart()
			y += tog("set:auto", x, y, w, "Start Clipper with Windows", auto, "Clipper starts when you sign in, so the replay buffer and hotkeys are ready.", func() {
				if u.setAutoStart != nil {
					u.setAutoStart(!auto, u.set.StartShown)
				}
			})
			if auto {
				y += tog("set:shown", x, y, w, "Open the window when it starts with Windows", u.set.StartShown, "Off: it starts quietly in the tray.", func() {
					u.set.StartShown = !u.set.StartShown
					if u.setAutoStart != nil {
						u.setAutoStart(true, u.set.StartShown)
					}
				})
			}
			y += tog("set:tray", x, y, w, "Closing the window keeps Clipper in the tray", !u.set.CloseExits, "Off: the close button quits Clipper (recording and the replay buffer stop).", func() {
				u.set.CloseExits = !u.set.CloseExits
			})
			return y - y0
		}},
		{1, "set:feedback", "Sounds and alerts", u.feedbackControls},
		{0, "set:home", "Interface", func(c *mCanvas, x, y, w float64) float64 {
			y0 := y
			if !u.set.ClipOnly {
				y += tog("set:showhome", x, y, w, "Home page", !u.set.HideHome, "A Home tab beside Clips: the replay buffer, save, record, the screen and the essentials on one page.", func() {
					u.set.HideHome = !u.set.HideHome
					if u.set.HideHome && u.page == pageHome {
						a.goPage(pageClips)
					}
				})
			}
			if !u.set.HideHome {
				y += tog("set:homeclean", x, y, w, "Recording and audio panels on Home", u.set.HomeFull, "Off: a clean Home. The same settings are always on the Recording page.", func() {
					u.set.HomeFull = !u.set.HomeFull
				})
			}
			y += tog("set:discord", x, y, w, "Show Clipper on Discord", !u.set.NoPresence, presenceTip488(), func() { u.set.NoPresence = !u.set.NoPresence })
			y += tog("set:status", x, y, w, "Status line at the bottom", u.set.ShowStatus, "The engine's latest message, on every page.", func() {
				u.set.ShowStatus = !u.set.ShowStatus
				if u.set.ShowStatus {
					u.set.LiveStatus = true
				}
			})
			if !u.set.ClipOnly {
				y += tog("set:num", x, y, w, "Show progress as numbers", u.set.NumericProg, "Off: the smooth progress bar.", func() { u.set.NumericProg = !u.set.NumericProg })
				y += tog("set:pv", x, y, w, "Always show the blur preview beside the clip", u.set.ShowPreview, "Off: it opens when you press Preview blur.", func() { u.set.ShowPreview = !u.set.ShowPreview })
			}
			return y - y0
		}},
		{1, "set:bindings", "Keyboard shortcuts", u.shortcutControls},
		{1, "set:share", "Sharing links", func(c *mCanvas, x, y, w float64) float64 {
			y0 := y
			y += tog("set:legacy", x, y, w, "Use Catbox and Pomf instead of SAVEDLY", u.set.LegacyLinks, "SAVEDLY uploads in parallel above 90 MiB and removes inactive files after 7 days. Applies to manual and automatic uploads.", func() {
				u.set.LegacyLinks = !u.set.LegacyLinks
				u.eng.links.legacy.Store(u.set.LegacyLinks)
			})
			if u.set.LegacyLinks {
				y += tog("set:pomf", x, y, w, "Use Pomf for clips of 200 MB or less too", u.set.PomfAll, "Try this if Catbox is slow. All Create link uploads will go to Pomf. Links are public.", func() {
					u.set.PomfAll = !u.set.PomfAll
					u.eng.links.pomfAll.Store(u.set.PomfAll)
				})
			}
			return y - y0
		}},
		{0, "set:engine", "Updates and files", func(c *mCanvas, x, y, w float64) float64 {
			y0 := y
			if u.btn(c, "set:update", rect{x, y, w, 36 * s}, "Check for updates", stGlass, !updBusy.Load(), "Gets the newest Clipper release from GitHub. If it's newer, it's downloaded next to this one, Clipper closes and opens it, and you can have the old version deleted. Settings are kept.") {
				checkUpdate(u)
			}
			y += 44 * s
			bw := (w - 8*s) / 2
			if u.btn(c, "set:folder", rect{x, y, bw, 36 * s}, "Settings folder", stGlass, true, "Opens the folder with your settings, logs and custom themes: "+filepath.Dir(settingsPath())) && u.openFolder != nil {
				u.openFolder(filepath.Dir(settingsPath()))
			}
			if u.btn(c, "set:restart", rect{x + bw + 8*s, y, bw, 36 * s}, "Restart engine", stGlass, true, "Stops and restarts the part of Clipper that records, blends and exports (a recording in progress is saved first).") {
				u.eng.Send("quit")
			}
			y += 44 * s
			if !u.set.ClipOnly {
				a.cBtn(c, IDL_CLEARWAVS, rect{x, y, w, 36 * s}, stGlass, "Clear DaVinci's WAVs")
				y += 44 * s
			}
			if m := updMsg(); m != "" {
				y += a.hintLine(c, "set:updmsg", x, y, w, m)
			}
			return y - y0
		}},
	}
	searching := u.tools.query != ""
	shown := cards[:0:0]
	var cols [2]bool
	for _, k := range cards {
		if !searching || u.matchesSetting(k.id, k.title) {
			shown = append(shown, k)
			cols[k.col] = true
		}
	}
	// two columns when there's room and both have something in them; else one, in the middle
	wide := math.Min(r.w, 1080*s)
	two := !searching && wide >= 860*s
	w := wide
	if !two {
		w = math.Min(r.w, 720*s)
	}
	cr := rect{r.x + (r.w-w)/2, r.y, w, 0}
	r = u.settingsSearch(c, r, w)
	u.scrollArea(c, "settings", r, func(c *mCanvas, oy float64) float64 {
		y0 := r.y + oy
		at := [2]float64{y0, y0}
		cw := w
		if two && cols[0] && cols[1] {
			cw = (w - 14*s) / 2
		} else if two {
			cw = math.Min(w, 720*s)
		}
		for _, k := range shown {
			col, x := 0, cr.x+(w-cw)/2
			if two && cols[0] && cols[1] {
				col, x = k.col, cr.x+float64(k.col)*(cw+14*s)
			}
			at[col] += a.recCard(c, k.id, rect{x, at[col], cw, 0}, 13, k.title, k.body) + 14*s
		}
		y := math.Max(at[0], at[1])
		if searching {
			y += a.recordingMatches(c, rect{cr.x, y, w, 0})
			if strings.Contains("run simple setup guide start", strings.ToLower(strings.TrimSpace(u.tools.query))) {
				if u.btn(c, "set:guide", rect{cr.x, y, w, 40 * s}, "Simple setup", stGlass, u.eng.st.Misc().Rec == 0, "Walk through capture, audio, shortcuts and save alerts.") {
					u.openSetup()
				}
				y += 52 * s
			}
		}
		if y-y0 <= 6*s {
			y += u.para(c, "search:none", cr.x, y, w, "No matching settings. Try a shorter search.", 14, muted())
		}
		return y - y0
	})
}

// recordingMatches: a Settings search finds the Recording page's folders too - one button each opens it there
var recWords488 = []struct{ id, title, words string }{
	{"capture", "Capture", "monitor capture method screen resolution fps frame rate clip length seconds cursor mouse buffer temp file disk replay"},
	{"encode", "Encoding", "codec hevc h264 h.264 rate control quality cq bitrate mbps preset audio format flac pcm 444 i444 yuv chroma colour color"},
	{"audio", "Audio tracks and capture mixer", "audio tracks devices microphone mic speakers headphones mono volume gain mixer levels capture mix one track replay clips"},
	{"keys", "Hotkeys and replay shortcuts", "hotkeys hotkey shortcut keys save clip record davinci replay length lengths extension extend multiple"},
	{"folders", "Folders", "save folder location watch watched auto blur explorer menu path blurred output export render custom"},
	{"games", "Games", "game games profile profiles apps per game fps quality bitrate length organize folders roblox steam scan"},
}

func (a *appUI) recordingMatches(c *mCanvas, r rect) float64 {
	u := a.u
	s := u.s
	var hits []int
	for i, rw := range recWords488 {
		ok := true
		text := strings.ToLower(rw.title + " " + rw.words)
		for _, word := range strings.Fields(strings.ToLower(u.tools.query)) {
			ok = ok && strings.Contains(text, word)
		}
		if ok {
			hits = append(hits, i)
		}
	}
	if len(hits) == 0 {
		return 0
	}
	return a.recCard(c, "rec:found", r, 13, "On the Recording page", func(c *mCanvas, x, y, w float64) float64 {
		y0 := y
		for _, i := range hits {
			rw := recWords488[i]
			if u.btn(c, "rec:found:"+rw.id, rect{x, y, w, 36 * s}, rw.title+"  →", stGlass, true, "Open Recording at "+rw.title) {
				for _, sid := range []string{"capture", "encode", "audio", "keys", "folders", "games"} {
					a.sec(sid).open = sid == rw.id
				}
				st := a.sec(rw.id)
				st.opening, st.anim, st.el = false, false, 99999
				u.page = pageRecording
				u.changed, u.full = true, true
			}
			y += 44 * s
		}
		return y - y0
	}) + 14*s
}

// ================================================================== keys
func (a *appUI) key(e event) {
	u := a.u
	if u.page == pageClips && !u.onHome() && a.qualityKey(e) {
		return
	}
	if u.page == pageLibrary && !a.watch.clips && a.watchKey(e) {
		return
	}
	e, ok := u.translateKey(e)
	if !ok {
		return
	}
	if u.page == pageClips && !u.set.ClipOnly && e.mods == 1 && (e.vk == 'Z' || e.vk == 'Y') {
		a.restoreEdit(e.vk == 'Y')
		return
	}
	ctrl, shift := e.mods&1 != 0, e.mods&2 != 0
	if ctrl && e.vk >= '1' && e.vk <= '6' {
		if ids, _, _, _ := a.navPages(); int(e.vk-'1') < len(ids) {
			a.goPage(ids[int(e.vk-'1')])
		}
		return
	}
	if u.onHome() { // Home: nothing to edit (Space, arrows... belong to the editor)
		return
	}
	switch u.page {
	case pageClips:
		ed := u.eng.st.Ed()
		jump := func(d float64) { // an arrow: a frame; with Shift a second, with Ctrl ten
			switch {
			case shift:
				a.clipDo("skip", d, ed)
			case ctrl:
				a.clipDo("skip", d*10, ed)
			default:
				a.clipDo("step", d, ed)
			}
		}
		switch e.vk {
		case 0x20:
			a.clipDo("play", 0, ed)
		case 0x25:
			jump(-1)
		case 0x27:
			jump(1)
		case 'Q', 'E':
			if !ctrl {
				a.clipDo("step", map[uintptr]float64{'Q': -1, 'E': 1}[e.vk], ed)
			}
		case 0xDB, 0xDD:
			a.setClipSpeed(speeds488[clampI(speedIndex488(a.clipSpeed())+map[uintptr]int{0xDB: -1, 0xDD: 1}[e.vk], 0, len(speeds488)-1)])
		case 'M':
			if a.watch.clips {
				a.clipsMute()
			}
		case 0x24:
			a.clipDo("seek", 0, ed)
		case 0x23:
			a.clipDo("seek", ed.Dur, ed)
		case 'I':
			a.trimAt(ed, false)
		case 'O':
			a.trimAt(ed, true)
		case 'P':
			a.clipDo("preview", 0, ed)
		case 'A':
			if !ctrl && u.blurOff() {
				u.say(noBlurTip)
			} else if !ctrl {
				u.eng.Send("queue")
			}
		case 0x2E:
			u.eng.Click(IDC_QREMOVE)
		case 'C':
			if ctrl {
				u.eng.Click(IDC_COPYRES)
			}
		}
	case pageLibrary:
		switch e.vk {
		case 0x74:
			u.eng.Click(IDL_REFRESH)
		case 0x0D:
			a.openWatch(selectedLibrary(first488(u.clips488())))
		case 0x71:
			a.beginRename(selectedLibrary(first488(u.clips488())))
		case 0x2E:
			u.eng.Click(IDL_DELETE)
		}
	}
	u.changed = true
}

// ---- the recorded audio tracks: a list that starts empty with a + in the middle; + opens the devices, a pick
// becomes a track and the + moves below it. Drag a track to reorder: it follows the pointer and the others slide
// out of its way at the display's rate.
type trackDrag struct {
	from     int     // the row held (-1: none)
	on       bool    // moved far enough to be a drag
	grab     float64 // pointer offset inside the row
	startY   float64
	y        float64  // the held row's top, following the pointer
	order    []string // after a drop: the order shown until the engine's list catches up
	orderFor []string
	until    time.Time
}

type trackRow struct {
	name, info, key string
	mono            bool
	idx             int // in the engine's list
}

func parseTracks(lines []string) []trackRow {
	var rows []trackRow
	seen := map[string]int{}
	for i, l := range lines {
		if j := strings.Index(l, ": "); j >= 0 && strings.HasPrefix(l, "Track ") {
			l = l[j+2:]
		}
		name, info := l, ""
		cut := len(name)
		for _, sep := range []string{"  [mono]", "   -  ", "  (", "  <--"} {
			if k := strings.Index(name, sep); k >= 0 && k < cut {
				cut = k
			}
		}
		name, info = l[:cut], strings.TrimSpace(strings.ReplaceAll(l[cut:], "[mono]", ""))
		info = strings.TrimSpace(strings.TrimPrefix(info, "-"))
		seen[name]++
		rows = append(rows, trackRow{name: name, info: info, mono: strings.Contains(l, "[mono]"), idx: i, key: name + "#" + itoa(seen[name])})
	}
	return rows
}

func (a *appUI) audioTracks(c *mCanvas, x, y, w float64) float64 {
	u := a.u
	s := u.s
	k := a.ctl(IDC_TRACKS)
	devs := a.ctl(IDC_DEVS)
	rows := parseTracks(k.O)
	d := &a.drag
	if d.order != nil && (time.Now().After(d.until) || strings.Join(k.O, "\n") != strings.Join(d.orderFor, "\n")) {
		d.order = nil // the engine has the new order
	}
	if d.order != nil { // show the dropped order at once
		byKey := map[string]trackRow{}
		for _, r := range rows {
			byKey[r.key] = r
		}
		var re []trackRow
		for _, k := range d.order {
			if r, ok := byKey[k]; ok {
				re = append(re, r)
			}
		}
		if len(re) == len(rows) {
			rows = re
		}
	}
	rowH, gap := 54*s, 8*s
	compact := u.onHome() && u.setup == 0
	if compact {
		rowH = 92 * s
	}
	top := y
	n := len(rows)
	// the drag
	if d.from >= n {
		d.from, d.on = -1, false
	}
	to := -1
	if u.rec && u.ev != nil && d.from >= 0 && u.down {
		if !d.on && math.Abs(u.my-d.startY) > 4*s {
			d.on = true
		}
	}
	if d.from >= 0 && d.on {
		d.y = clampF(u.my-d.grab, top-rowH*.3, top+float64(n-1)*(rowH+gap)+rowH*.3)
		to = clampI(int(math.Round((d.y-top)/(rowH+gap))), 0, n-1)
		u.busy = true
	}
	if u.rec && d.from >= 0 && !u.down { // dropped
		if d.on && to >= 0 && to != d.from {
			from := rows[d.from].idx
			moved := append([]trackRow{}, rows...)
			r := moved[d.from]
			moved = append(moved[:d.from], moved[d.from+1:]...)
			moved = append(moved[:to], append([]trackRow{r}, moved[to:]...)...)
			d.order = nil
			for _, m := range moved {
				d.order = append(d.order, m.key)
			}
			d.orderFor, d.until = append([]string(nil), k.O...), time.Now().Add(2*time.Second)
			u.eng.Send("trkmove", itoa(from), itoa(to))
		}
		d.from, d.on = -1, false
		u.changed = true
	}
	// where each row sits (the held one excluded; the rest make room at its place)
	slot := func(j int) int {
		if d.from < 0 || !d.on {
			return j
		}
		p := j
		if j > d.from {
			p--
		}
		if p >= to {
			p++
		}
		return p
	}
	for j, r := range rows {
		id := "rtrk:" + r.key
		ty := float64(slot(j)) * (rowH + gap)
		ry := top + u.ease(id+"#y", ty, 24) // eased inside the list (scrolling moves the list, not the rows in it)
		held := d.from == j && d.on
		if held {
			ry = d.y
			u.anim[id+"#y"] = d.y - top
		}
		lift := u.ease(id+"#lift", b2f(held), 20)
		rr := rect{x, ry, w, rowH}
		hv := u.ease(id+"#h", b2f(u.hovered(id) || held), 18)
		u.mark(id, rect{rr.x - 12*s, rr.y - 12*s, rr.w + 24*s, rr.h + 24*s}, newH().s(r.name, r.info).f(ry, hv, lift).b(r.mono).h)
		u.addHit(id, rr, true, "Drag to change the track order. Track 1 is what most players play.")
		if u.rec && u.ev != nil && u.ev.k == evDown && u.act == id {
			d.from, d.on, d.grab, d.startY = j, false, u.my-ry, u.my
		}
		if !c.NoDraw && !held {
			a.trackRowDraw(c, rr, r, j, hv, lift)
		}
		if !held {
			u.meter(c, r, rr, id)
		}
		// its own controls (on top of the row)
		if vw := u.trackVol488(rr.w); vw > 0 {
			key := "vol:" + r.key
			bx := rr.x + rr.w - 176*s - 64*s
			u.slider(c, key+":slider", rect{bx - 10*s - vw, rr.y + (rowH-34*s)/2, vw, 34 * s}, float64(u.gainFor(r.key)), 0, 300, !d.on, volTip488, func(v float64) { u.setGain(r.key, int(math.Round(v))) })
			u.textBox(c, key, rect{bx, rr.y + (rowH-32*s)/2, 46 * s, 32 * s}, itoa(u.gainFor(r.key)), true, !d.on, volTip488, func(v string) {
				n, err := strconv.Atoi(v)
				if err != nil || n < 0 || n > 300 {
					u.say("Choose 0 to 300 percent")
					return
				}
				u.setGain(r.key, n)
			})
			if !c.NoDraw {
				u.textAt(c, bx+50*s, rr.cy(), "%", 12, muted(), false)
			}
		}
		mr := rect{rr.x + rr.w - 166*s, rr.y + (rowH-30*s)/2, 116 * s, 30 * s}
		if compact {
			mr = rect{rr.x + 12*s, rr.y + 54*s, rr.w - 24*s, 30 * s}
		}
		if u.toggle(c, "rtm:"+r.key, mr, "Mono", r.mono, !d.on, "Record this track in mono: the same sound in both ears.") {
			v := "1"
			if r.mono {
				v = "0"
			}
			u.eng.Send("trkmono", itoa(r.idx), v)
		}
		xr := rect{rr.x + rr.w - 44*s, rr.y + 11*s, 32 * s, 32 * s}
		if u.btn(c, "rtx:"+r.key, xr, "×", stQuiet, !d.on, "Remove this track") {
			u.eng.Send("trkdel", itoa(r.idx))
		}
	}
	// the held row on top of everything, lifted
	if d.from >= 0 && d.on && !c.NoDraw {
		r := rows[d.from]
		rr := rect{x, d.y, w, rowH}
		a.trackRowDraw(c, rr, r, d.from, 1, u.ease("rtrk:"+r.key+"#lift", 1, 20))
	}
	y = top + float64(n)*(rowH+gap)
	// the +: in the middle of the empty list, below the last track otherwise
	py := y
	if n == 0 {
		py = top + 26*s
	}
	pr := rect{x + w/2 - 22*s, py, 44 * s, 44 * s}
	if u.btn(c, "rt:add", pr, "+", stPrimary, devs.E != 0 && len(devs.O) > 0 && !d.on, "Add a track: pick an audio device (an output records what it plays, an input is a mic)") {
		u.openPopup(&popup{id: "rt:add", r: rect{x, pr.y, w, pr.h}, opts: devs.O, sel: -1, speed: 2.2, pick: func(i int) { u.eng.Send("trkadd", itoa(i)) }})
		u.changed = true
	}
	if n == 0 {
		u.mark("rt:empty", rect{x, top + 76*s, w, 20 * s}, newH().h)
		if !c.NoDraw {
			u.textC(c, rect{x, top + 76*s, w, 20 * s}, "No devices selected", 12, muted(), false)
		}
		return 110 * s
	}
	return y - top + 52*s
}

const volTip488 = "Capture volume of this device, for clips and recordings: 100 leaves it as it is, 0 mutes it, up to 300."

// trackVol488: how wide a track row's volume slider is; 0: it has none (on Home and in Simple setup)
func (u *UI) trackVol488(w float64) float64 {
	if u.setup > 0 || u.onHome() {
		return 0
	}
	return clampF((w-240*u.s)*.32, 90*u.s, 280*u.s)
}

// trackText488: the room its name and level have
func (u *UI) trackText488(w float64) float64 {
	if u.setup == 0 && u.onHome() {
		return w - 118*u.s
	}
	if v := u.trackVol488(w); v > 0 {
		return w - 66*u.s - 176*u.s - 64*u.s - 24*u.s - v
	}
	return w - 242*u.s
}

func (a *appUI) trackRowDraw(c *mCanvas, rr rect, r trackRow, j int, hv, lift float64) {
	u := a.u
	s := u.s
	if lift > .01 { // a soft shadow under a held row
		for i := 1; i <= 3; i++ {
			g := float64(i) * 4 * s * lift
			c.fill([][]mPt{roundRect(rr.x-g/2, rr.y+g, rr.w+g, rr.h+g/2, 14*s+g)}, solid(withA(T.shadow, .07*lift*T.shadowK)))
		}
	}
	u.paintGlass(c, rr.x, rr.y, rr.w, rr.h, 14*s, mixC(surface(16), surface(30), math.Max(hv, lift)), .22, .10)
	if u.onHome() && u.setup == 0 {
		rr.h = 54 * s
	}
	// the handle: two columns of dots
	for i := 0; i < 3; i++ {
		for k := 0; k < 2; k++ {
			c.dot(rr.x+14*s+float64(k)*6*s, rr.cy()-6*s+float64(i)*6*s, 1.6*s, muted())
		}
	}
	// the track's number in an accent disc
	cx := rr.x + 44*s
	c.fill([][]mPt{circlePoly(cx, rr.cy(), 12*s)}, solid(ink(40*(1-accK))))
	c.fill([][]mPt{circlePoly(cx, rr.cy(), 12*s)}, linear(mPt{cx - 12*s, 0}, mPt{cx + 12*s, 0}, accA(0, 1), accA(1, 1)))
	u.textC(c, rect{cx - 12*s, rr.cy() - 12*s, 24 * s, 24 * s}, itoa(j+1), 12, onAcc(1), true)
	tx := rr.x + 66*s
	tw := u.trackText488(rr.w)
	name := r.name
	kind := ""
	if strings.HasPrefix(name, "[") {
		if e := strings.Index(name, "]"); e > 0 {
			kind, name = name[1:e], strings.TrimSpace(name[e+1:])
		}
	}
	if r.info == "" && kind == "" {
		u.textFit(c, tx, rr.cy(), tw, name, 13, textC(), true)
		return
	}
	u.textFit(c, tx, rr.y+rr.h*.36, tw, name, 13, textC(), true)
	sub := kind
	if r.info != "" {
		if sub != "" {
			sub += "  ·  "
		}
		sub += r.info
	}
	u.textFit(c, tx, rr.y+rr.h*.70, tw, sub, 11.5, muted(), false)
}

// fillRRectOpaque: an opaque rounded rectangle written row by row (the corners antialiased), much faster than the
// general filler for the big dark video cards
func fillRRectOpaque(c *mCanvas, r rect, rad float64, R, G, B byte) {
	fillRRectOpaqueBut(c, r, rad, R, G, B, nil)
}

// fillRRectOpaqueBut: the same, leaving out a rectangle that's about to be covered anyway
func fillRRectOpaqueBut(c *mCanvas, r rect, rad float64, R, G, B byte, skip *rect) {
	y0, y1 := max(int(math.Floor(r.y)), c.clip[1]), min(int(math.Ceil(r.y+r.h)), c.clip[3])
	px := uint32(0xFF000000) | uint32(R)<<16 | uint32(G)<<8 | uint32(B)
	for y := y0; y < y1; y++ {
		fy := float64(y) + .5
		inset := 0.0
		if d := r.y + rad - fy; d > 0 {
			inset = rad - math.Sqrt(math.Max(0, rad*rad-d*d))
		} else if d := fy - (r.y + r.h - rad); d > 0 {
			inset = rad - math.Sqrt(math.Max(0, rad*rad-d*d))
		}
		xa, xb := r.x+inset, r.x+r.w-inset
		ia, ib := max(int(math.Ceil(xa)), c.clip[0]), min(int(math.Floor(xb)), c.clip[2])
		row := unsafe.Slice((*uint32)(unsafe.Pointer(&c.Pix[((y-c.OY)*c.W-c.OX)*4])), c.W)
		sa, sb := ib, ib
		if skip != nil && float64(y) >= skip.y && float64(y) < skip.y+skip.h {
			sa, sb = max(ia, int(skip.x)), min(ib, int(skip.x+skip.w))
			if sb < sa {
				sa, sb = ib, ib
			}
		}
		for x := ia; x < sa; x++ {
			row[x] = px
		}
		for x := sb; x < ib; x++ {
			row[x] = px
		}
		edge := func(x int, cov float64) { // the partly covered pixel at each end
			if x < c.clip[0] || x >= c.clip[2] || cov <= 0 {
				return
			}
			i := ((y-c.OY)*c.W + x - c.OX) * 4
			blendPx(c.Pix[i:i+4:i+4], mCol{float64(R), float64(G), float64(B), 1}, float32(math.Min(1, cov)))
		}
		edge(int(math.Floor(xa)), math.Ceil(xa)-xa)
		edge(int(math.Floor(xb)), xb-math.Floor(xb))
	}
}

// wallpaperZone: the "Choose a wallpaper / or drop an image here" card (your image in it, when there is
// one) and Remove wallpaper
func (a *appUI) wallpaperZone(c *mCanvas, x, y, w float64, changed func()) float64 {
	u := a.u
	s := u.s
	g := &u.set.Glass
	y0 := y
	zh := 132 * s
	zr := rect{x, y, w, zh}
	id := "wallzone"
	hv := u.ease(id+"#h", b2f(u.hovered(id)), 18)
	wi := loadWall(g.Wallpaper)
	u.mark(id, zr, newH().f(hv, zr.w).s(g.Wallpaper).h)
	u.addHit(id, zr, true, "Choose an image (PNG, JPG or GIF), or drop one anywhere on this window")
	if u.clicked == id {
		if p := pickImageFile(); p != "" {
			a.useWallpaper(p)
		}
	}
	if !c.NoDraw {
		c.fill([][]mPt{roundRect(zr.x, zr.y, zr.w, zr.h, 16*s)}, solid(withA(c8(255, 255, 255, 255), .04)))
		if wi != nil { // the image, covering the card (smoothly scaled once per size)
			pw, ph := int(math.Ceil(zr.w)), int(math.Ceil(zr.h))
			if a.wallPrev == nil || a.wallPrevKey != wi.path+itoa(pw)+"x"+itoa(ph) {
				a.wallPrev, a.wallPrevKey = wallSample(wi, pw, ph, pw, ph, 1, 0), wi.path+itoa(pw)+"x"+itoa(ph)
			}
			wp := a.wallPrev
			c.fill([][]mPt{roundRect(zr.x, zr.y, zr.w, zr.h, 16*s)}, fnPaint(func(px, py float64) mCol {
				o := (clampI(int(py-zr.y), 0, ph-1)*pw + clampI(int(px-zr.x), 0, pw-1)) * 3
				return mCol{float64(wp[o]), float64(wp[o+1]), float64(wp[o+2]), 1}
			}))
		}
		c.outline(roundRect(zr.x+.75*s, zr.y+.75*s, zr.w-1.5*s, zr.h-1.5*s, 16*s), true, 1.5*s, false, solid(mixC(withA(c8(255, 255, 255, 255), .14), withA(u.accent, .9), hv)))
		t1, t2 := "Choose a wallpaper", "or drop an image here"
		pw := math.Max(u.tw(t1, 13, true), u.tw(t2, 11, false)) + 28*s
		pr := rect{zr.cx() - pw/2, zr.cy() - 22*s, pw, 44 * s}
		c.fill([][]mPt{roundRect(pr.x, pr.y, pr.w, pr.h, 22*s)}, solid(withA(c8(10, 10, 16, 255), .5)))
		u.textC(c, rect{pr.x, pr.y + 3*s, pr.w, 22 * s}, t1, 13, c8(241, 241, 241, 255), true)
		u.textC(c, rect{pr.x, pr.y + 21*s, pr.w, 18 * s}, t2, 11, c8(241, 241, 241, 150), false)
	}
	y += zh + 8*s
	if g.Wallpaper != "" {
		if u.btn(c, "wall:rm", rect{x, y, 190 * s, 32 * s}, "Remove wallpaper", stQuiet, true, "Back to the theme's own backdrop") {
			os.Remove(g.Wallpaper)
			g.Wallpaper = ""
			loadWall("")
			changed()
		}
		y += 40 * s
	}
	return y - y0 + 10*s
}

// useWallpaper: an image becomes the wallpaper (the accent follows it while "Accent from the theme" is on)
func (a *appUI) useWallpaper(p string) {
	u := a.u
	var dst string
	var err error
	if ct := u.custom(u.set.Theme); ct != nil { // a custom theme's own copy
		dst, err = copyWallpaper(p, ct.ID)
		wall = nil
	} else {
		dst, err = setWallpaper(p)
	}
	if err != nil || loadWall(dst) == nil {
		u.say("Couldn't use that image as the wallpaper.")
		return
	}
	u.set.Glass.Wallpaper = dst
	u.set.Glass.AccentAuto = true // the "From wallpaper": the bar, the buttons and the glass take its colour
	u.save()
	u.applyTheme()
	u.changed = true
}

// drawWave: the clip's waveform, its tracks stacked, each mirrored round its middle (dim when left out)
func (a *appUI) drawWave(c *mCanvas, inner rect, wv Wave, ed EdState, dur float64) {
	u := a.u
	s := u.s
	n := len(wv.Tr)
	th := inner.h / float64(n)
	for ti, env := range wv.Tr {
		muted := ti < len(ed.Tr) && ed.Tr[ti].M == 1
		col := withA(mixC(accentAt(0), accentAt(1), float64(ti)/math.Max(1, float64(n-1))), .85)
		if muted {
			col = withA(T.text, .18)
		}
		mid := inner.y + th*(float64(ti)+.5)
		cols := int(inner.w / (2 * s))
		var top, bot []mPt
		for k := 0; k <= cols; k++ {
			t0 := float64(k) / float64(cols) * dur
			t1 := float64(k+1) / float64(cols) * dur
			i0, i1 := int(t0*float64(wv.Per)), int(t1*float64(wv.Per))+1
			pk := float32(0)
			for i := max(0, i0); i < min(len(env), i1); i++ {
				if env[i] > pk {
					pk = env[i]
				}
			}
			amp := math.Sqrt(float64(pk)) * (th/2 - 2*s)
			x := inner.x + float64(k)/float64(cols)*inner.w
			top = append(top, mPt{x, mid - amp - .5})
			bot = append(bot, mPt{x, mid + amp + .5})
		}
		poly := append([]mPt{}, top...)
		for i := len(bot) - 1; i >= 0; i-- {
			poly = append(poly, bot[i])
		}
		c.fill([][]mPt{poly}, solid(col))
	}
}

// windowButtons: minimize, maximize / restore and close, as Windows 11 draws them (46 x 32, close turns red);
// returns where they start
func (a *appUI) windowButtons(c *mCanvas, r rect) float64 {
	u := a.u
	s := u.s
	bw, bh := 46*s, 32*s
	x := r.x + r.w - 3*bw
	maxed := u.isMax != nil && u.isMax()
	for i, id := range []string{"win:min", "win:max", "win:close"} {
		br := rect{x + float64(i)*bw, r.y, bw, bh}
		hv := u.ease(id+"#h", b2f(u.hovered(id)), 24)
		pr := b2f(u.pressed(id) && u.hovered(id))
		u.mark(id, br, newH().f(hv, pr).b(maxed).h)
		u.addHit(id, br, false, "")
		if u.clicked == id {
			switch {
			case i == 0 && u.winMin != nil:
				u.winMin()
			case i == 1 && u.winMax != nil:
				u.winMax()
			case i == 2 && u.winClose != nil:
				u.winClose()
			}
		}
		if c.NoDraw {
			continue
		}
		col := textC()
		if i == 2 && hv > .01 {
			c.fill([][]mPt{roundRect(br.x, br.y, br.w, br.h, 0)}, solid(withA(c8(196, 43, 28, 255), hv*(1-.15*pr))))
			col = mixC(col, c8(255, 255, 255, 255), hv)
		} else if hv > .01 {
			c.fill([][]mPt{roundRect(br.x, br.y, br.w, br.h, 0)}, solid(ink((14+10*pr)*hv)))
		}
		cx, cy := br.cx(), br.cy()
		k := 5 * s
		lw := math.Max(1, s)
		switch i {
		case 0:
			c.stroke([]mPt{{cx - k, cy}, {cx + k, cy}}, false, lw, solid(col))
		case 1:
			if maxed {
				c.outline(roundRect(cx-k, cy-k+2*s, 2*k-2*s, 2*k-2*s, 1.5*s), true, lw, false, solid(col))
				c.stroke([]mPt{{cx - k + 2*s, cy - k}, {cx + k - 1.5*s, cy - k}, {cx + k, cy - k + 1.5*s}, {cx + k, cy + k - 2*s}}, false, lw, solid(col))
			} else {
				c.outline(roundRect(cx-k, cy-k, 2*k, 2*k, 1.5*s), true, lw, false, solid(col))
			}
		case 2:
			c.stroke([]mPt{{cx - k, cy - k}, {cx + k, cy + k}}, false, lw, solid(col))
			c.stroke([]mPt{{cx - k, cy + k}, {cx + k, cy - k}}, false, lw, solid(col))
		}
	}
	return x
}

// customSize: under the size list, when Custom size is picked: a slider (1 MB .. 1 GB, even steps per doubling) and a box to
// type the size; it slides open and shut. Returns the room it takes.
func (a *appUI) customSize(c *mCanvas, x, y, w float64) float64 {
	u := a.u
	open := a.ctl(IDC_OUTPRESET).S == 5
	k := u.tween("cust#open", b2f(open), 260, curveCubic)
	if k < .002 {
		return 0
	}
	eng := 25.0
	if v, err := strconv.Atoi(strings.TrimSpace(a.ctl(IDC_CUSTOMMB).T)); err == nil && v > 0 {
		eng = float64(v)
	}
	if !u.pressed("cust:sl") || a.custMb <= 0 {
		a.custMb = eng
	}
	return a.sizeRow486(c, x, y, w, "cust", a.custMb, open, k, 4000, func(n int) { a.custMb = float64(n); u.eng.Set(IDC_CUSTOMMB, itoa(n)) })
}
func (a *appUI) shareLimit486() int {
	if !a.limitShare {
		return 0
	}
	return a.shareMB
}

// shareSize486: a switch in sw; the size in a row of its own (at) while it's on. Returns that row's height
func (a *appUI) shareSize486(c *mCanvas, sw, at rect) float64 {
	u := a.u
	if a.shareMB == 0 {
		a.shareMB = 25
	}
	if u.toggle(c, "share:size:on", sw, "Custom share size", a.limitShare, true, "Links are made with a 60 FPS copy that fits this size") {
		a.limitShare = !a.limitShare
		u.changed = true
	}
	k := u.tween("share:size:open", b2f(a.limitShare), 260, curveCubic)
	if k <= .002 {
		return 0
	}
	return a.sizeRow486(c, at.x, at.y, at.w, "share:size", float64(a.shareMB), a.limitShare, k, 1000, func(n int) { a.shareMB = n; u.changed = true })
}
func (a *appUI) sizeRow486(c *mCanvas, x, y, w float64, id string, value float64, open bool, k float64, maximum int, set func(int)) float64 {
	u, s := a.u, a.u.s
	rowH := 34 * s
	h := (rowH + 8*s) * k
	const lo, hi = 1.0, 1000.0
	toK := func(mb float64) float64 { return math.Log(clampF(mb, lo, hi)/lo) / math.Log(hi/lo) }
	toMb := func(k float64) float64 { return math.Round(lo * math.Pow(hi/lo, clampF(k, 0, 1))) }
	u.mark(id, rect{x, y, w, h}, newH().f(k).h)
	oc := c.clip
	c.setClip(math.Max(x-20*s, float64(oc[0])), math.Max(y, float64(oc[1])), math.Min(x+w+20*s, float64(oc[2])), math.Min(y+h, float64(oc[3])))
	old := c.Alpha
	c.Alpha = old * k
	ry := y - (1-k)*rowH*.5 // (it slides down into place as it opens)
	bw := 84 * s
	u.slider(c, id+":sl", rect{x, ry, w - bw - 8*s, rowH}, toK(value), 0, 1, open && k > .5, "Drag for the size the exports are made to fit", func(v float64) {
		mb := toMb(v)
		if mb != value {
			value = mb
			set(int(mb))
		}
	})
	u.textBox(c, id+":tb", rect{x + w - bw, ry, bw - 30*s, rowH}, itoa(int(value)), true, open && k > .5, "Type the size in MB", func(v string) {
		if n, err := strconv.Atoi(strings.TrimSpace(v)); err == nil && n >= 1 {
			set(min(n, maximum))
		}
	})
	if !c.NoDraw {
		u.textAt(c, x+w-28*s, ry+rowH/2, "MB", 12.5, muted(), true)
	}
	c.Alpha = old
	c.clip = oc
	return h
}

func (a *appUI) recordTip(m Misc) string {
	if m.Pending == 1 && m.Rec != 1 {
		return "Starting recording. Press again to cancel."
	}
	return a.u.eng.st.Tip(IDC_RECORD)
}

// homeRate: the recording rate beside Record - a button like its neighbours, the number typed right in it
func (a *appUI) homeRate(c *mCanvas, r rect) {
	u, k := a.u, a.ctl(IDC_FPS)
	id := "c" + itoa(IDC_FPS)
	if u.edit != nil && u.edit.id == id {
		u.boxSuffix = " FPS"
		a.cEdit(c, IDC_FPS, r)
		u.boxSuffix = ""
	} else if u.btn(c, id, r, k.T+" FPS", stGlass, k.E != 0, "Recording frame rate. Click to type another.") {
		n := len([]rune(k.T))
		u.edit = &textEdit{id: id, text: []rune(k.T), caret: n, numeric: true, commit: func(v string) {
			if v != k.T {
				u.eng.Set(IDC_FPS, v)
			}
		}}
		u.changed = true
	}
}

// Use the same settings, device picker and capture stream as Recording.
func (a *appUI) home(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	misc := u.eng.st.Misc()
	gap := 14 * s
	side := clampF(r.w*.225, 207*s, 330*s)
	screenY := r.y + (10+52+60)*s
	left := rect{r.x, screenY, side, math.Max(1, r.y+r.h-screenY)}
	right := rect{r.x + r.w - side, screenY, side, left.h}
	if u.set.HomeFull { // 1.48: Clean Home leaves just the state, the three actions and the screen
		u.scrollArea(c, "home:settings", left, func(c *mCanvas, oy float64) float64 {
			y := left.y + oy
			return 16*s + a.recCard(c, "home:settings", rect{left.x, y, side, 0}, 13, "Recording", func(c *mCanvas, x, y, w float64) float64 {
				top := y
				for _, field := range []struct {
					id    int
					title string
				}{{IDC_FPS, "Recording FPS"}, {IDC_LEN, "Clip length (seconds)"}} {
					y += a.hintLine(c, "home:field"+itoa(field.id), x, y, w, field.title)
					a.cEdit(c, field.id, rect{x, y, w, 34 * s})
					y += 44 * s
				}
				if misc.Rec == 1 {
					y += a.hintLine(c, "home:stop", x, y, w, "Changes are used when the recording stops.")
				}
				y += a.section(c, "home:folder", x, y+6*s, w, "Save folder") + 6*s
				y += a.hintLine(c, "home:dir", x, y, w, a.ctl(IDC_DIR).T)
				a.cBtn(c, IDC_BROWSE, rect{x, y, w, 34 * s}, stGlass, "Choose folder…")
				return y - top + 40*s
			})
		})
		u.scrollArea(c, "home:devices", right, func(c *mCanvas, oy float64) float64 {
			return 16*s + a.recCard(c, "home:devices", rect{right.x, right.y + oy, side, 0}, 13, "Audio devices", func(c *mCanvas, x, y, w float64) float64 {
				top := y
				y += a.hintLine(c, "home:audioHelp", x, y, w, "Press + to add speakers or headphones for game sound. Add a microphone for your voice.")
				y += a.audioTracks(c, x, y+6*s, w) + 6*s
				return y - top
			})
		})
		r.x += side + gap
		r.w -= 2 * (side + gap)
	}
	w := math.Min(r.w, 1100*s)
	x := r.x + (r.w-w)/2
	y := r.y + 10*s
	// the buffer, in one line
	st := amp(a.ctl(IDC_RECSTATE).T)
	if st == "" {
		st = map[bool]string{true: "Replay buffer on", false: "Replay buffer off"}[misc.Clip == 1]
	}
	u.mark("home:st", rect{x, y, w, 40 * s}, newH().s(st).h)
	if !c.NoDraw {
		width := math.Min(w, u.tw(st, 17, true))
		u.textFit(c, x+(w-width)/2, y+20*s, w, st, 17, textC(), true)
	}
	y += 52 * s
	// the actions, and the rate it records at (with Home's panels open it's in the Recording one)
	fw := 0.
	if !u.set.HomeFull {
		fw = 112 * s
	}
	bw := math.Min(200*s, (w-12*s-fw)/2)
	bx := x + (w-2*bw-12*s-fw)/2
	if fw > 0 {
		a.homeRate(c, rect{bx + 2*bw + 24*s, y, fw - 12*s, 44 * s})
	}
	if u.btn(c, "home:clip", rect{bx, y, bw, 44 * s}, "Save clip", stPrimary, a.ctl(IDC_CLIP).E != 0, u.eng.st.Tip(IDC_CLIP)) {
		u.eng.Click(IDC_CLIP)
	}
	recLbl, recSt := "Record", stGlass
	if misc.Pending == 1 {
		recLbl = "Starting…"
	}
	if misc.Rec == 1 {
		recLbl, recSt = "Stop recording", stDanger
	}
	if u.btn(c, "home:rec", rect{bx + bw + 12*s, y, bw, 44 * s}, recLbl, recSt, true, a.recordTip(misc)) {
		u.eng.Click(IDC_RECORD)
	}
	y = screenY
	// 1.48: the screen with Clips' own overlay toolbar (Show screen, Add overlay, Layers): the live screen viewer,
	// with the buffer on or off, and the same live layers; the running game's own settings in a card under it
	cardH := a.gameCardH488()
	below := 0.0
	if cardH > 0 {
		below = cardH + 12*s
	}
	vr := rect{x, y, w, r.y + r.h - y - 4*s - below}
	a.layers.toolbar(a, c, &vr, EdState{})
	if vr.h > 9*w/16 {
		vr.h = 9 * w / 16
	}
	if cardH > 0 {
		defer a.gameCard488(c, x, vr.y+vr.h+12*s, w)
	}
	if a.capOn {
		a.view(c, "screen48", vr, 2, "", "", false)
	} else {
		u.mark("home:off", vr, newH().f(vr.w, vr.h).h)
		if !c.NoDraw {
			if a.layers.anim {
				rrFill(c, vr.x, vr.y, vr.w, vr.h, 18*s, ink(14), nil, 0)
			} else {
				u.card(c, vr.x, vr.y, vr.w, vr.h, 18*s, 11, false)
			}
			u.textC(c, rect{vr.x, vr.y + vr.h/2 - 12*s, vr.w, 24 * s}, "Press Show screen to preview capture.", 14, muted(), false)
		}
	}
}

// frameRect488: where a view shows a picture - at its own size, centred, when it fits the view (within a pixel), or
// fitted (scaled) when fit is set and it was made for another size. The view's drawing and everything on the picture
// (overlays, their handles, the opaque area) use this one rectangle.
func frameRect488(r rect, f *Frame, fit bool) rect {
	fw, fh := float64(f.W), float64(f.H)
	if fit && (f.W > int(r.w)+1 || f.H > int(r.h)+1 || f.W < int(r.w)-1 && f.H < int(r.h)-1) {
		k := math.Min(r.w/fw, r.h/fh)
		pw, ph := fw*k, fh*k
		return rect{r.x + (r.w-pw)/2, r.y + (r.h-ph)/2, pw, ph}
	}
	return rect{float64(int(r.x + (r.w-fw)/2)), float64(int(r.y + (r.h-fh)/2)), fw, fh}
}

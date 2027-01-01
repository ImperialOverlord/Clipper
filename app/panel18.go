package main

// The Clips page: the clips along the top, the open one large under them with its timeline, and at the right everything that's done with it,
// from top to bottom: how it's blurred, its sound, the file that's made, and the buttons that do it.

import (
	"math"
	"path/filepath"
	"strconv"
	"strings"
	"unicode/utf16"
)

// pageW18: how wide the pages of settings get (Recording, Themes, Settings), in the middle of a wide window
const pageW18 = 1528

// panelW18: the panel at the right, as wide on Clips as on Home
func panelW18(w, s float64) float64 { return clampF(w*.24, 264*s, 360*s) }

func (a *appUI) clips(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	q := u.eng.st.Queue()
	ed := u.eng.st.Ed()
	gap := 14 * s
	iw := panelW18(r.w, s)
	sh := stripH18 * s
	if r.h < 640*s { // (a low window: the picture needs the room)
		sh = 66 * s
	}
	lw := r.w - iw - gap
	a.clipStrip(c, rect{r.x, r.y, lw, sh}, q, ed)
	a.editor(c, rect{r.x, r.y + sh + gap, lw, r.h - sh - gap}, ed, q)
	a.inspector(c, rect{r.x + r.w - iw, r.y, iw, r.h}, ed, q)
}

// ---- folds: what's set once in a while, put away under a line that says what it's set to. The app remembers which ones you keep open
func (a *appUI) foldOpen(id string) bool {
	if on, ok := a.u.set.Folds[id]; ok {
		return on
	}
	return id == "sound"
}

func (a *appUI) foldFlip(id string) {
	f := map[string]bool{}
	for k, v := range a.u.set.Folds {
		f[k] = v
	}
	f[id] = !a.foldOpen(id)
	a.u.set.Folds = f
	a.u.save()
	a.u.changed = true
}

// fold18: one of them, in the panel's list: the Recording page's folders (tweakSection), as they look there. hit: the name of its line (what's pressed). Returns how tall it is now, the gap under it too
func (a *appUI) fold18(c *mCanvas, id, hit, glyph, title, sub, tip string, x, y, w float64, open bool, flip func(), body func(x, y, w float64) float64) float64 {
	u, s := a.u, a.u.s
	key := "fold:" + id
	head := 58 * s
	h := math.Max(head, u.anim[key+"#tall"])
	t := u.tween(key+"#k", b2f(open), 240, curveCubic)
	if !c.NoDraw {
		u.noPiece++ // (its height is another one in every frame it opens)
		u.card(c, x, y, w, h, 20*s, 18, false)
		u.noPiece--
		drawGlyph(c, glyph, x+27*s, y+head/2, 20*s, T.brandSoft, s)
		tx := x + 50*s
		tw := x + w - 42*s - tx
		u.textFit(c, tx, y+21*s, tw, title, 15, textC(), true)
		u.textFit(c, tx, y+40*s, tw, sub, 12, withA(muted(), muted().A*.7), false)
		chevron18(c, x+w-24*s, y+head/2, 5*s, t, 1.6*s, solid(withA(T.text, .7)))
		if t > .01 {
			c.fill([][]mPt{roundRect(x+14*s, y+head, w-28*s, math.Max(1, math.Round(s)), 0)}, solid(withA(c8(255, 255, 255, 255), .07*T.inkK*t)))
		}
	}
	u.addHit(hit, rect{x, y, w, head}, true, tip)
	if u.clicked == hit {
		flip()
		u.changed = true
		if !open {
			a.foldWant = id
		}
	}
	if u.rec {
		a.folding = a.folding || t != b2f(open)
	}
	now := head + u.unfold(c, key, open, x+14*s, y+head, w-28*s, func(y float64) float64 { return 10*s + body(x+14*s, y+10*s, w-28*s) + 10*s })
	if u.rec {
		u.anim[key+"#tall"] = now
		if full := u.anim["unfold:"+key]; a.foldWant == id && open && t > 0 && full > 0 { // (it comes into view as it opens)
			a.foldWant = ""
			a.showWhole("insp", a.inspView, y, head+full)
		}
	}
	u.mark(key, rect{x, y, w, now}, newH().s(title, sub).f(t, now, w).h)
	return now + 10*s
}

func (a *appUI) inspector(c *mCanvas, r rect, ed EdState, q QState) {
	u := a.u
	s := u.s
	u.mark("insp", r, newH().f(r.w, r.h).h)
	if !c.NoDraw {
		u.card(c, r.x, r.y, r.w, r.h, 20*s, 11, false)
	}
	queue := a.queueRowK()
	actH := (42+8+34+8+50+14)*s + 42*s*queue
	sr := rect{r.x + 6*s, r.y + 10*s, r.w - 12*s, r.h - actH - 18*s}
	a.inspView = sr
	if a.wantScrollID == "insp" {
		a.followScroll()
	}
	if u.rec {
		a.folding = false
	}
	u.bleed, u.glowIn = 6*s, &r // (a switch's glow reaches the panel's edge)
	defer func() { u.glowIn = nil }()
	u.scrollArea(c, "insp", sr, func(c *mCanvas, oy float64) float64 {
		x, w := sr.x+10*s, sr.w-20*s
		y := sr.y + oy + 6*s
		enabled := ed.A == 1
		for _, it := range q.Items {
			if it.ID == ed.ID && it.St == 1 {
				enabled = false
			}
		}
		y += a.section(c, "blur", x+2*s, y, w-4*s, "Blur")
		a.configs(c, rect{x, y, w, 34 * s})
		y += 42 * s
		if u.btn(c, "editcfg", rect{x, y, w, 32 * s}, "Edit config", stGlass, true, "Every setting of the selected Blur config, saved as you change it (with a blur preview when a clip is open)") {
			a.openConfig()
		}
		y += 42 * s
		// the switches (Auto config covers Dynamic config; Smart Blur covers the camera model, never showing blocks, frame timing and the sharp HUD
		// in their automatic modes: no switches of their own)
		for _, id := range []int{IDC_AUTOCFG, IDC_AUTO} { // (drag lock and the pixel debug view: in the config; AV1: under More options)
			a.cToggle(c, id, rect{x, y, w, 32 * s}, "")
			y += 36 * s
		}
		y += a.qualityFold(c, x, y, w)
		a.cToggle(c, IDC_TURBO, rect{x, y, w, 32 * s}, "")
		y += 44 * s
		y += a.soundFold(c, x, y, w, ed, enabled)
		y += a.fileFold(c, x, y, w, ed, enabled)
		y += a.moreFold(c, x, y, w)
		y += a.sequenceFold(c, x, y, w, ed, q)
		return y + a.panelNotes(c, x, y+4*s, w, ed) - (sr.y + oy) + 10*s
	})
	// what's done with it stays in view: the queue or the blur that runs, then making one, then giving it to someone
	x, w := r.x+16*s, r.w-32*s
	y := r.y + r.h - actH
	a.queueRow(c, rect{x, y, w, 34 * s}, queue)
	y += 42 * s * queue
	a.cBtn(c, IDE_BLUR, rect{x, y, w, 42 * s}, stPrimary, "Blur now")
	y += 50 * s
	bw := (w - 8*s) / 2
	a.cBtn(c, IDE_QUEUE, rect{x, y, bw, 34 * s}, stGlass, "")
	a.cBtn(c, IDE_TRIMONLY, rect{x + bw + 8*s, y, bw, 34 * s}, stGlass, "Export only")
	y += 42 * s
	a.shareTiles(c, rect{x, y, w, 50 * s}, q)
}

func (a *appUI) soundFold(c *mCanvas, x, y, w float64, ed EdState, enabled bool) float64 {
	s := a.u.s
	if ed.A != 1 || len(ed.Tr) == 0 {
		return 0
	}
	off := 0
	for _, t := range ed.Tr {
		off += int(b2f(t.M != 0))
	}
	sub := itoa(len(ed.Tr)) + map[bool]string{true: " track", false: " tracks"}[len(ed.Tr) == 1]
	if off > 0 {
		sub += "  ·  " + itoa(off) + " off"
	}
	return a.fold18(c, "sound", "fold:sound", "speaker", "Sound", sub, "How loud each audio track is in the video that's made", x, y, w, a.foldOpen("sound"), func() { a.foldFlip("sound") }, func(x, y, w float64) float64 {
		top := y
		for i, t := range ed.Tr {
			name := t.Name
			if name == "" {
				name = "Track " + itoa(i+1)
			}
			y += a.trackSlider(c, x, y, w, ed, i, t, name, enabled)
		}
		return y - top + 2*s
	})
}

// fileFold: the video file that's made: its name, size and type
func (a *appUI) fileFold(c *mCanvas, x, y, w float64, ed EdState, enabled bool) float64 {
	u, s := a.u, a.u.s
	pick := func(id int) string {
		if k := a.ctl(id); k.S >= 0 && k.S < len(k.O) {
			return k.O[k.S]
		}
		return ""
	}
	var say []string
	if v := pick(IDC_OUTPRESET); v != "" {
		say = append(say, v)
	}
	if v := pick(IDE_FTYPE); v != "" && a.ctl(IDE_FTON).K == 1 {
		say = append(say, v)
	}
	if a.ctl(IDE_K4).K == 1 {
		say = append(say, "4K")
	}
	if a.ctl(IDE_COPY).K == 1 {
		say = append(say, "copied")
	}
	return a.fold18(c, "file", "fold:file", "film", "File", strings.Join(say, "  ·  "), "Its name, size and type, and what's done with it once it's made", x, y, w, a.foldOpen("file"), func() { a.foldFlip("file") }, func(x, y, w float64) float64 {
		top := y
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
		u.dropdown(c, "c"+itoa(IDE_FTYPE), rect{x + 134*s, y - 2*s, w - 134*s, 34 * s}, k.O, k.S, ft.K == 1 && len(k.O) > 0, u.eng.st.Tip(IDE_FTYPE),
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
		return y - top + 32*s
	})
}

// moreFold: the switches that are set once and left alone; how many are on shows while they're put away
func (a *appUI) moreFold(c *mCanvas, x, y, w float64) float64 {
	u, s := a.u, a.u.s
	ids := []int{IDC_AV1, IDC_NOWDATE, IDC_DELORIG}
	on := int(b2f(u.set.SequenceQueue)) + int(b2f(a.chainOn()))
	for _, id := range ids {
		on += int(b2f(a.ctl(id).K == 1))
	}
	sub := "Config chain, AV1, dates, originals"
	if on > 0 {
		sub = itoa(on) + " on"
	}
	top := y
	return a.fold18(c, "more", "export:more", "sliders", "More options", sub, "Several configs in a row, AV1, file dates, deleting the original, joining a queue into one video", x, y, w, a.foldOpen("more"), func() { a.foldFlip("more") }, func(x, y, w float64) float64 {
		y0, still := y, !a.folding
		now, whole := a.chainRows(c, x, y, w)
		a.folding = a.folding || u.rec && a.chain.moving
		y += now
		rest := float64(len(ids)+1)*34*s + 8*s
		if was := a.chainWide; u.rec && whole > was+1 && was > 0 && still { // (a config added: it comes into view)
			a.showWhole("insp", a.inspView, top, 46*s+whole+rest)
		}
		if u.rec {
			a.chainWide = whole
		}
		for _, id := range ids {
			a.cToggle(c, id, rect{x, y, w, 30 * s}, "")
			y += 34 * s
		}
		if u.toggle(c, "export:sequence", rect{x, y, w, 30 * s}, "Sequence queue", u.set.SequenceQueue, true, "Join completed Blur queue exports in order beside the first export. Keep each individual file.") {
			u.set.SequenceQueue = !u.set.SequenceQueue
			u.eng.Send("sequencequeue", itoa(int(b2f(u.set.SequenceQueue))))
			u.save()
		}
		return y - y0 + 34*s
	})
}

func (a *appUI) sequenceFold(c *mCanvas, x, y, w float64, ed EdState, q QState) float64 {
	sub := "Join clips into one video"
	if n := len(a.cuts.order); n > 0 {
		sub = itoa(n) + map[bool]string{true: " clip", false: " clips"}[n == 1]
	}
	return a.fold18(c, "sequence", "cut:show", "grid", "Sequence", sub, "Arrange two or more clips into one video", x, y, w, a.cuts.expanded, func() { a.cuts.expanded = !a.cuts.expanded }, func(x, y, w float64) float64 {
		return a.sequenceRows(c, x, y, w, ed, q)
	})
}

// panelNotes: what there is to say: a link on its way or made, and the engine's word about the clip
func (a *appUI) panelNotes(c *mCanvas, x, y, w float64, ed EdState) float64 {
	u, s := a.u, a.u.s
	top := y
	v := &u.eng.links
	v.mu.Lock()
	auto, pct, last, rate := v.current != "" && v.automatic, v.percent, v.last, v.rate
	v.mu.Unlock()
	if auto {
		u.uploadBar(c, "share:auto", rect{x, y, w, 8 * s}, pct)
		y += 10 * s
	}
	if auto || u.set.AutoLink {
		hint := u.shareInfo()
		if auto && pct == 100 {
			hint = "Upload sent. Waiting for the host to return the link…"
		} else if auto {
			hint = "Uploading " + itoa(pct) + "%" + rate + " · " + hint
		}
		y += a.hintLine(c, "share:notice", x, y, w, hint)
	}
	if last != "" {
		if u.btn(c, "share:last", rect{x, y, w, 30 * s}, "Copy last link", stGlass, true, last) {
			if copyShareLink(v.hwnd.Load(), last) {
				u.say("Link copied")
			} else {
				u.say("Clipboard busy")
			}
		}
		y += 38 * s
	}
	it, runs := a.running()
	if over := strings.Contains(ed.Msg, " - its card shows"); ed.Msg != "" && !strings.HasPrefix(ed.Msg, "Opened ") && (!over || runs && it.ID == ed.ID) { // (what's said of a blur goes with it)
		y += a.hintLine(c, "edmsg", x, y, w, ed.Msg)
	}
	return y - top
}

// shareTiles: the picked clip (its blurred video once there is one), given to someone or taken somewhere
func (a *appUI) shareTiles(c *mCanvas, r rect, q QState) {
	u, s := a.u, a.u.s
	gap := 7 * s
	w := (r.w - 3*gap) / 4
	at := func(i int) rect { return rect{r.x + float64(i)*(w+gap), r.y, w, r.h} }
	for i, t := range []struct {
		id           int
		glyph, label string
	}{{IDC_COPYRES, "copy", "Copy"}, {0, "link", "Link"}, {IDC_OPEN, "folder", "Folder"}, {IDC_RESOLVE, "send", "DaVinci"}} {
		if t.id == 0 {
			path := selectedClip(q)
			l := u.linkState("share:clip", path)
			label := t.label
			if l.label != "Create link" {
				label = l.label
			}
			if u.tile18(c, "share:clip", at(i), t.glyph, label, l.can, l.tip) {
				u.eng.shareSized486(path, "share:clip", a.shareLimit486())
			}
			if l.show {
				u.uploadBar(c, "share:clip", at(i), l.pct)
			}
			continue
		}
		on := a.ctl(t.id).E != 0 && (t.id == IDC_OPEN || len(q.Sel) > 0) // (the folder opens without a clip picked too)
		if u.tile18(c, "c"+itoa(t.id), at(i), t.glyph, t.label, on, u.eng.st.Tip(t.id)) {
			u.eng.Click(t.id)
		}
	}
}

// tile18: a small square button: a picture and a word under it
func (u *UI) tile18(c *mCanvas, id string, r rect, glyph, label string, enabled bool, tip string) bool {
	s := u.s
	hv := u.ease(id+"#h", b2f(enabled && u.hovered(id)), 18)
	pr := u.ease(id+"#p", b2f(enabled && u.pressed(id)), 30)
	en := u.ease(id+"#e", b2f(enabled), 10)
	fx := u.fxOf(id, 950)
	if enabled && u.pressedNow(id) && !u.overlayGrab {
		fx.trigger(u.mx, u.my, u.t)
	}
	h := newH().s(label, glyph).f(hv, pr, en, r.w)
	fx.hash(u, h)
	u.mark(id, r, h.h)
	u.addHit(id, r, enabled, tip)
	if !c.NoDraw {
		old := c.Alpha
		c.Alpha = old * (.4 + .6*en)
		k := 1 - .04*pr
		b := rect{r.cx() - r.w*k/2, r.cy() - r.h*k/2, r.w * k, r.h * k}
		shape := roundRect(b.x, b.y, b.w, b.h, 13*s)
		c.fill([][]mPt{shape}, solid(ink(10+14*hv)))
		c.outline(roundRect(b.x+.5, b.y+.5, b.w-1, b.h-1, 13*s), true, 1, false, solid(ink(14+12*hv)))
		if fx.live(u) {
			fx.paint(u, c, [][]mPt{shape}, b, tc(160, 192, 255, 255))
		}
		drawGlyph(c, glyph, b.cx(), b.y+b.h*.36, 17*s, withA(textC(), .78+.22*hv), s)
		u.textC(c, rect{b.x, b.y + b.h*.58, b.w, b.h * .34}, u.fit(label, 11, b.w-6*s, false), 11, textC(), false)
		c.Alpha = old
	}
	return enabled && u.clicked == id
}

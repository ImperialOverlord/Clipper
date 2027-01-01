package main

// The Recording page: folders with a glyph, a title, a subtitle, an "x of y on"
// count and a chevron. Pressing a folder's head opens or closes it: its rows unroll one after another (26 ms apart,
// 180 ms each, ease in-out cubic), each band growing down from a hairline and fading in; a press mid-way turns it
// round from where it is. The page itself cascades in like (: 70 ms apart, 420 ms each).

import (
	"math"
	"strings"
)

type tsec struct {
	open    bool
	el      float64 // ms into the unroll (0: shut, total: open)
	anim    bool
	opening bool
	f       uint64
	// Folders unroll pictures of the rows (grabbed as the folder starts to move), not the live rows: nothing in them
	// is redrawn while it moves
	snap         []byte
	snapW, snapH int
	snapX, snapY int
	rowTop       []float64 // each row's top in the picture
	snapOff      int       // (of a tall folder) the rows' picture starts this far down
	seen         float64   // how much of the rows can be on screen while it moves: only that unrolls (motion18.go)
	was          float64   // its height a frame ago, and where its rows were
	rowWas       []float64
}

type tweakRow struct {
	id    string
	glyph string
	label string
	tip   string
	h     float64                  // 0: 48
	ctl   func(c *mCanvas, r rect) // the control, right-aligned in r
	body  func(c *mCanvas, x, y, w float64) float64
	tog   int // a switch's engine id (counted in "x of y on")
}

const twStepMs, twRowMs = 26.0, 180.0

// rowMs: how long a row takes to unroll: longer the taller it is (the games' list is one row, far taller than the window: it was there, or
// gone, in a couple of frames)
func rowMs(h, s float64) float64 { return twRowMs + math.Min(220, .3*math.Max(0, h/s-60)) }

func (a *appUI) sec(id string) *tsec {
	t := a.secs[id]
	if t == nil {
		t = &tsec{open: false, el: 0} // folders start shut (Tweaks)
		a.secs[id] = t
	}
	return t
}

// tweakSection: draws one folder at (x, y), width w; returns its height
func (a *appUI) tweakSection(c *mCanvas, id string, x, y, w float64, glyph, title, sub string, rows []tweakRow) float64 {
	u := a.u
	s := u.s
	st := a.sec(id)
	n := len(rows)
	sep := math.Max(1, math.Round(s))
	hs, full := make([]float64, n), 0.0
	for i, r := range rows {
		if hs[i] = r.h; r.h == 0 {
			hs[i] = 48 * s
		}
		full += hs[i] + sep
	}
	headH := 58 * s
	if st.seen <= 0 {
		st.seen = full
	}
	total := func() float64 { // (of what's seen of it)
		t, y := 0., 0.
		for i, h := range hs {
			if m := math.Min(h, st.seen-y); m > 0 {
				t = math.Max(t, float64(i)*twStepMs+rowMs(m, s))
			}
			y += h + sep
		}
		return math.Max(t, twRowMs)
	}
	if !st.anim {
		st.el = 0
		if st.open {
			st.el = total()
		}
	}
	all := total()
	if st.el > all {
		st.el = all
		if !st.open {
			st.el = 0
		}
	}
	// the head opens / closes it on the press ()
	head := rect{x + 8*s, y + 6*s, w - 16*s, headH}
	hid := "sec:" + id
	if u.pressedNow(hid) {
		st.open = !st.open
		st.opening = st.open
		if st.open && a.secView.h > 0 { // bring the whole folder into view (its top first, when it's taller)
			a.showWhole(a.secScroll, a.secView, y, 6*s+headH+12*s+4*s+full)
		}
		if !st.anim {
			st.anim = true
			// what's past the window's edge is there, or gone, at once: nobody sees it, and it took all the time
			st.seen = full
			if v := a.secView; v.h > 0 {
				st.seen = math.Min(full, v.h)
				if !st.open {
					st.seen = clampF(v.y+v.h-(y+6*s+headH), 60*s, full)
				}
			}
			all = total()
			if st.open {
				st.el = 0
			} else {
				st.el = all
			}
			st.was = 0
		}
		st.f = u.frameNo
	}
	if st.anim && u.rec && st.f != u.frameNo {
		st.f = u.frameNo
		k := speedOf(u.set.Glass.Motion)
		if k <= .001 {
			st.anim = false
		} else {
			dt := math.Min(.034, u.dt) * 1000 / k
			if st.opening {
				st.el += dt
			} else {
				st.el -= dt
			}
		}
		if st.opening && st.el >= all || !st.opening && st.el <= 0 || !st.anim {
			st.anim = false
			if st.el = 0; st.open {
				st.el = all
			}
		}
	}
	if st.anim {
		u.busy = true
	}
	// rows: their bands (a hairline, then the row) as they unroll
	type band struct {
		y0, y1, op float64
	}
	bands := make([]band, n)
	yy, yPrev, at := 0.0, 0.0, 0.0
	for i, h := range hs {
		m := h + sep
		if st.anim {
			m = clampF(st.seen-at, 0, m)
		}
		at += h + sep
		p := 1.0
		if st.anim || !st.open {
			p = clampF((st.el-float64(i)*twStepMs)/rowMs(math.Min(h, m), s), 0, 1)
		}
		e := easeCurve(curveIOCubic, p)
		yy += m * e
		y1 := math.Floor(yy + .5)
		if y1 > yPrev {
			bands[i] = band{yPrev, y1, math.Min(1, e*3)}
		} else {
			bands[i] = band{yPrev, yPrev, 0}
		}
		yPrev = math.Max(yPrev, y1)
	}
	H := 6*s + headH + yPrev + 12*s
	if yPrev > 0 {
		H += 4 * s
	}
	// what's in it and what's under it go down, or up, with it (motion18.go)
	if st.anim && u.rec && a.secView.h > 0 {
		if top, bt := y+6*s+headH, a.secView.y+a.secView.h; st.was > 0 {
			dt := math.Max(u.dt, .001)
			for i, b := range bands { // (a row goes where the ones over it leave it; the first one stays)
				if i < len(st.rowWas) && b.y1 > b.y0 && top+b.y0 < bt {
					u.moves(rect{x + 8*s, top + b.y0, w - 16*s, math.Min(b.y1-b.y0, bt-top-b.y0)}, 0, (b.y0-st.rowWas[i])/dt)
				}
			}
			u.moves(rect{x, top + yPrev + 12*s, w, bt - (top + yPrev + 12*s)}, 0, (H-st.was)/dt)
		}
		st.was, st.rowWas = H, st.rowWas[:0]
		for _, b := range bands {
			st.rowWas = append(st.rowWas, b.y0)
		}
	}
	// where it will end: what follows is cached at its settled place, so it isn't redrawn as this moves
	fullH := 6*s + headH + 12*s + 4*s + full
	endH := 6*s + headH + 12*s
	if st.open {
		endH = fullH
	}
	a.secDelta = endH - H
	// count: switches on
	on, tot := 0, 0
	for _, r := range rows {
		if r.tog != 0 {
			tot++
			if a.ctl(r.tog).K == 1 {
				on++
			}
		}
	}
	count := ""
	if tot > 0 {
		count = itoa(on) + " of " + itoa(tot) + " on"
	}
	turn := u.ease(hid+"#turn", b2f(st.open), 13)
	u.mark("secbox:"+id, rect{x, y, w, H}, newH().f(w, H, st.el, turn).s(count).h)
	u.addHit(hid, rect{x + 6*s, y + 2*s, w - 12*s, headH + 10*s}, true, "") // the whole top of the card opens it
	if !c.NoDraw {
		if st.anim {
			u.cardRefH = fullH - 13*s
		}
		u.card(c, x+6*s, y+4*s, w-12*s, H-13*s, 20*s, 18, false)
		u.cardRefH = 0
		if !st.open && !st.anim && fullH > 700*s+13*s && u.noPiece == 0 { // (a tall folder's body is made before it's opened, not as it opens)
			oc := c.clip
			c.clip = [4]int{}
			u.noPiece++
			u.card(c, x+6*s, y+4*s, w-12*s, fullH-13*s, 20*s, 18, false)
			u.noPiece--
			c.clip = oc
		}
		gx := head.x + 16*s + 13*s
		drawGlyph(c, glyph, gx, head.cy(), 20*s, T.brandSoft, s)
		tx := head.x + 16*s + 26*s + 14*s
		u.textAt(c, tx, head.y+21*s, title, 15, textC(), true)
		cx := head.x + head.w - 16*s - 8*s
		u.textFit(c, tx, head.y+40*s, cx-tx-18*s, sub, 12, withA(muted(), muted().A*.7), false)
		chevron18(c, cx, head.cy(), 5*s, turn, 1.6*s, solid(withA(T.text, .7)))
	}
	// the rows
	top := y + 6*s + headH
	bx, bw := x+8*s, w-16*s
	if !st.anim {
		st.snap = nil
	} else if st.snap == nil && !c.NoDraw && !u.warming {
		a.snapRows(c, st, rows, x, y, w, top, bx, bw, sep, fullH)
	}
	if st.anim && st.snap != nil && !c.NoDraw {
		for i := range rows {
			b := bands[i]
			if b.y1 <= b.y0 {
				continue
			}
			c.fill([][]mPt{roundRect(bx+14*s, top+b.y0, bw-28*s, math.Min(sep, b.y1-b.y0), 0)}, solid(withA(c8(255, 255, 255, 255), .07*T.inkK)))
			n := int(math.Round(b.y1 - b.y0 - sep))
			if n <= 0 {
				continue
			}
			sy := int(math.Round(st.rowTop[i])) - st.snapOff
			dy := 0
			if sy < 0 { // (above the picture)
				dy, n, sy = -sy, n+sy, 0
			}
			n = min(n, st.snapH-sy)
			if n <= 0 {
				continue
			}
			q := glassPiece{st.snapX, int(math.Round(top+b.y0+sep)) + dy, st.snapW, n, st.snap[sy*st.snapW*4 : (sy+n)*st.snapW*4]}
			oa := c.Alpha
			c.Alpha = oa * b.op
			u.blitPiece(c, &q)
			c.Alpha = oa
		}
		return H
	}
	if st.anim { // (the layout pass while it moves: nothing in the rows can be used)
		return H
	}
	for i, r := range rows {
		b := bands[i]
		if b.y1 <= b.y0 {
			continue
		}
		h := r.h
		if h == 0 {
			h = 48 * s
		}
		ry := top + b.y0 + sep
		full := b.y1-b.y0 >= h+sep-.5 && b.op >= 1
		oc, oh, oa := c.clip, u.hclip, c.Alpha
		if !full {
			c.setClip(math.Max(bx, float64(oc[0])), math.Max(top+b.y0, float64(oc[1])), math.Min(bx+bw, float64(oc[2])), math.Min(top+b.y1, float64(oc[3])))
			hc := rect{bx, top + b.y0, bw, b.y1 - b.y0}
			if oh != nil {
				hc = clipRect(hc, *oh)
			}
			u.hclip = &hc
			c.Alpha = oa * b.op
		}
		if !c.NoDraw && c.clip[2] > c.clip[0] && c.clip[3] > c.clip[1] {
			c.fill([][]mPt{roundRect(bx+14*s, top+b.y0, bw-28*s, math.Min(sep, b.y1-b.y0), 0)}, solid(withA(c8(255, 255, 255, 255), .07*T.inkK)))
		}
		if !full {
			u.revealing++
		}
		a.tweakRowDraw(c, r, rect{bx, ry, bw, h})
		if !full {
			u.revealing--
		}
		c.clip, u.hclip, c.Alpha = oc, oh, oa
	}
	return H
}

// snapRows: the folder's rows, drawn as they'd be open, into a picture of their own (over the backdrop and the
// folder's own glass, so they look exactly as they will)
func (a *appUI) snapRows(c *mCanvas, st *tsec, rows []tweakRow, x, y, w, top, bx, bw, sep, fullH float64) {
	u := a.u
	s := u.s
	M := int(math.Ceil(48 * s)) // room above and below, so the glass in the first and last rows reads a whole picture
	X0, Y0 := int(math.Floor(bx)), int(math.Floor(top))-M
	total := 0.0
	st.rowTop = st.rowTop[:0]
	for _, r := range rows {
		h := r.h
		if h == 0 {
			h = 48 * s
		}
		st.rowTop = append(st.rowTop, total+sep+(top-float64(Y0)))
		total += h + sep
	}
	W, H := int(math.Ceil(bw))+2, int(math.Ceil(total))+2+2*M
	// a tall folder: only what can come into view while it moves (what's on screen and a bit around it), never
	// its whole length - drawing sixty games' rows for a fifth of a second of motion was the hitch on opening it
	st.snapOff = 0
	if v := a.secView; v.h > 0 && H > int(1.6*v.h) {
		first := clampI(int(v.y-.2*v.h)-Y0, 0, H-1)
		H = min(H-first, int(1.5*v.h))
		st.snapOff = first
		Y0 += first
	}
	buf := make([]byte, W*H*4)
	// the backdrop under it (the window's, where it's on screen), then the folder's body at its full size
	for j := 0; j < H; j++ {
		wy := Y0 + j
		o := j * W * 4
		if wy >= 0 && wy < u.H && len(u.bg) == u.W*u.H*4 {
			x0 := clampI(X0, 0, u.W)
			x1 := clampI(X0+W, 0, u.W)
			copy(buf[o+(x0-X0)*4:o+(x1-X0)*4], u.bg[(wy*u.W+x0)*4:(wy*u.W+x1)*4])
		} else {
			for i := 0; i < W; i++ {
				buf[o+i*4], buf[o+i*4+1], buf[o+i*4+2], buf[o+i*4+3] = byte(T.base.B), byte(T.base.G), byte(T.base.R), 255
			}
		}
	}
	sc := &mCanvas{W: W, H: H, Pix: buf, Alpha: 1, OX: X0, OY: Y0}
	sc.clip = [4]int{X0, Y0, X0 + W, Y0 + H}
	sc.base = sc.clip
	rec, warming, pclip, hc := u.rec, u.warming, u.paintClip, u.hclip
	u.rec, u.warming, u.paintClip, u.hclip = false, true, sc.clip, nil
	u.noBudget++
	defer func() { u.rec, u.warming, u.paintClip, u.hclip = rec, warming, pclip, hc; u.noBudget-- }()
	u.noPiece++
	u.card(sc, x+6*s, y+4*s, w-12*s, fullH-13*s, 20*s, 18, false)
	u.noPiece--
	yy := top
	for _, r := range rows {
		h := r.h
		if h == 0 {
			h = 48 * s
		}
		a.tweakRowDraw(sc, r, rect{bx, yy + sep, bw, h})
		yy += h + sep
	}
	for i := 3; i < len(buf); i += 4 { // an opaque picture
		buf[i] = 255
	}
	st.snap, st.snapW, st.snapH, st.snapX, st.snapY = buf, W, H, X0, Y0
}

func (a *appUI) tweakRowDraw(c *mCanvas, r tweakRow, rr rect) {
	u := a.u
	s := u.s
	u.mark("row:"+r.id, rr, newH().s(r.label).f(rr.w).h)
	if r.body != nil {
		r.body(c, rr.x+22*s, rr.y+4*s, rr.w-44*s)
		return
	}
	if !c.NoDraw {
		if r.glyph != "" {
			drawGlyph(c, r.glyph, rr.x+22*s+13*s, rr.cy(), 16*s, withA(T.text, .72), s)
		}
		u.textFit(c, rr.x+22*s+26*s+14*s, rr.cy(), rr.w*.45, r.label, 13, textC(), false)
	}
	if r.tip != "" {
		u.addHit("rowtip:"+r.id, rect{rr.x, rr.y, rr.w * .5, rr.h}, false, r.tip)
	}
	if r.ctl != nil {
		cw := math.Min(360*s, rr.w*.48)
		r.ctl(c, rect{rr.x + rr.w - 22*s - cw, rr.y + (rr.h-34*s)/2, cw, 34 * s})
	}
}

// recordingNow18: what a folder's settings are at the moment, under its name: seen without opening it ("": what's in it, as it says itself)
func (a *appUI) recordingNow18(id string) string {
	val := func(id int) string { return strings.TrimSpace(a.ctl(id).T) }
	pick := func(id int) string {
		if k := a.ctl(id); k.S >= 0 && k.S < len(k.O) {
			return strings.TrimSpace(k.O[k.S])
		}
		return ""
	}
	var parts []string
	add := func(v, before, after string) {
		if v != "" && v != "0" {
			parts = append(parts, before+v+after)
		}
	}
	switch id {
	case "capture":
		add(pick(IDC_MON), "", "")
		add(pick(IDC_CAPMETHOD), "", "")
	case "encode":
		add(pick(IDC_CODEC), "", "")
		add(pick(IDC_RC), "", "")
		add(pick(IDC_AFMT), "", "")
	case "keys":
		add(val(IDC_HK), "Save clip: ", "")
		add(val(IDC_RECKEY), "Record: ", "")
	case "folders":
		return val(IDC_DIR)
	case "games":
		if n := len(a.u.set.Profiles); n == 1 {
			return a.u.set.Profiles[0].Folder
		} else if n > 1 {
			return itoa(n) + " games, each with its folder and its own recording settings"
		}
	}
	return strings.Join(parts, "   ·   ")
}

// ---- the page
func (a *appUI) recording(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	area := r
	combo := func(id int) func(c *mCanvas, r rect) { return func(c *mCanvas, r rect) { a.cCombo(c, id, r) } }
	edit := func(id int) func(c *mCanvas, r rect) { return func(c *mCanvas, r rect) { a.cEdit(c, id, r) } }
	hotkey := func(id int) func(c *mCanvas, r rect) { return func(c *mCanvas, r rect) { a.cHotkey(c, id, r) } }
	sw := func(id int) func(c *mCanvas, r rect) {
		return func(c *mCanvas, r rect) {
			k := a.ctl(id)
			if u.toggle(c, "c"+itoa(id), rect{r.x + r.w - 52*s, r.y, 52 * s, r.h}, "", k.K == 1, k.E != 0, a.u.eng.st.Tip(id)) {
				set := func() { u.eng.SetCheck(id, k.K != 1) }
				if a.blurs(id, k) {
					a.blurAsk(set)
				} else {
					set()
				}
			}
		}
	}
	folder := func(edit, browse int) func(c *mCanvas, r rect) {
		return func(c *mCanvas, r rect) {
			a.cEdit(c, edit, rect{r.x, r.y, r.w - 46*s, r.h})
			a.cBtn(c, browse, rect{r.x + r.w - 40*s, r.y, 40 * s, r.h}, stGlass, "…")
		}
	}
	tip := func(id int) string { return a.u.eng.st.Tip(id) }
	lbl := func(id int, def string) string {
		if t := amp(a.ctl(id).T); t != "" {
			return t
		}
		return def
	}
	capture := []tweakRow{
		{id: "mon", glyph: "monitor", label: "Monitor", ctl: combo(IDC_MON), tip: tip(IDC_MON)},
		{id: "cap", glyph: "capture", label: "Capture method", ctl: combo(IDC_CAPMETHOD), tip: tip(IDC_CAPMETHOD)},
		{id: "cur", glyph: "cursor", label: lbl(IDC_CURSOR, "Show mouse cursor"), ctl: sw(IDC_CURSOR), tog: IDC_CURSOR, tip: tip(IDC_CURSOR)},
		{id: "disk", glyph: "disk", label: lbl(IDC_DISK, "Temp-file buffer"), ctl: sw(IDC_DISK), tog: IDC_DISK, tip: tip(IDC_DISK)},
	}
	enc := []tweakRow{
		{id: "codec", glyph: "film", label: "Codec", ctl: combo(IDC_CODEC), tip: tip(IDC_CODEC)},
		{id: "rc", glyph: "sliders", label: "Rate control", ctl: combo(IDC_RC), tip: tip(IDC_RC)},
	}
	// Quality (small files) is constant quality: its level is at the top of the page (recBasics) and the bitrate here is its cap. CBR has the
	// bitrate alone, up there
	if a.ctl(IDC_RC).S != 1 {
		enc = append(enc, tweakRow{id: "br", glyph: "gauge", label: "Max bitrate (Mbps)", ctl: edit(IDC_BR), tip: tip(IDC_BR)})
	}
	enc = append(enc, tweakRow{id: "preset", glyph: "bolt", label: "Preset", ctl: combo(IDC_PRESET), tip: tip(IDC_PRESET)},
		tweakRow{id: "y444", glyph: "sparkle", label: "Full colour (4:4:4)", tip: "Keeps every pixel's colour - sharp coloured text and UI. NVIDIA (GTX 16 / RTX and newer); others record 4:2:0. Trims stay 4:4:4; blurred and size-limited videos come out 4:2:0. Files are larger and some players can't open them.",
			ctl: func(c *mCanvas, r rect) {
				if u.toggle(c, "rec:y444", rect{r.x + r.w - 52*s, r.y, 52 * s, r.h}, "", u.set.Yuv444, true, "Record 4:4:4 (applies when the buffer restarts)") {
					u.set.Yuv444 = !u.set.Yuv444
					u.save()
					u.eng.Send("yuv444", itoa(int(b2f(u.set.Yuv444))))
				}
			}},
		tweakRow{id: "afmt", glyph: "music", label: "Audio format", ctl: combo(IDC_AFMT), tip: tip(IDC_AFMT)},
		a.bodyRow488("hw", func(c *mCanvas, x, y, w float64) float64 {
			return u.para(c, "hw", x, y, w, amp(a.ctl(IDC_HWINFO).T), 12, muted())
		}))
	keys := []tweakRow{
		{id: "hk", glyph: "key", label: "Save clip", ctl: hotkey(IDC_HK), tip: tip(IDC_HK)},
		{id: "reck", glyph: "key", label: "Record", ctl: hotkey(IDC_RECKEY), tip: tip(IDC_RECKEY)},
		{id: "resk", glyph: "key", label: "To DaVinci", ctl: hotkey(IDC_RESKEY), tip: tip(IDC_RESKEY)},
		a.bodyRow488("replay", u.replayControls), // (extra replay lengths: were in Settings)
	}
	folders := []tweakRow{
		{id: "dir", glyph: "folder", label: "Save folder", ctl: folder(IDC_DIR, IDC_BROWSE), tip: tip(IDC_DIR)},

		{id: "exp", glyph: "menu", label: "Explorer menu", ctl: func(c *mCanvas, r rect) { a.cBtn(c, IDC_EXPLORER, r, stGlass, "") }, tip: tip(IDC_EXPLORER)},
	}
	if u.set.ClipOnly {
		folders = folders[:1]
	}
	if !u.set.ClipOnly { // (Clipping only: nothing is blurred, so no folder to blur from)
		folders = append(folders[:1:1], append([]tweakRow{
			{id: "watch", glyph: "eye", label: "Auto-blur new clips in a folder", ctl: sw(IDC_WATCH), tog: IDC_WATCH, tip: tip(IDC_WATCH)},
			{id: "wdir", glyph: "folder", label: "Folder to watch", ctl: folder(IDC_WATCHDIR, IDC_WATCHBR), tip: tip(IDC_WATCHDIR)},
		}, folders[1:]...)...)
		if a.ctl(IDC_WATCH).K != 1 { // (asked for once it's on)
			folders = append(folders[:2:2], folders[3:]...)
		}
		folders = append(folders, a.bodyRow488("blurdir", u.outputControls))
	}
	// two columns when there's room, each wide enough for the games' table
	w, colGap := math.Min(area.w, 1180*s), 0.0
	if area.w >= 1300*s {
		w, colGap = math.Min(area.w, pageW18*s+12*s), 2*s
	}
	colW := w
	if colGap > 0 {
		colW = (w - colGap) / 2
	}
	trkH := u.anim["trk#h"]
	trkBody := func(c *mCanvas, x, y, w float64) float64 {
		return a.audioTracks(c, x, y+6*s, w) + 16*s
	}
	if trkH == 0 { // never measured: measure it now, without drawing (a guess drawn first, then the real height, jumped the
		// folder's contents on the first open)
		mc := *c
		mc.NoDraw = true
		trkH = trkBody(&mc, 0, 0, colW-60*s)
		u.anim["trk#h"] = trkH
	}
	audio := []tweakRow{{id: "trk", h: trkH, body: func(c *mCanvas, x, y, w float64) float64 {
		h := trkBody(c, x, y, w)
		if (u.rec || u.warming) && math.Abs(h-trkH) > .5 {
			u.anim["trk#h"] = h
			u.changed = true
			u.warmAgain = true
		}
		return h
	}}, a.bodyRow488("mix", func(c *mCanvas, x, y, w float64) float64 { return u.clipMixControl(c, x, y, w, "audio:mix") })}
	a.secScroll, a.secView = "rec", area
	a.followScroll()
	u.scrollArea(c, "rec", area, func(c *mCanvas, oy float64) float64 {
		x := area.x + (area.w-w)/2
		y := area.y + oy
		y0 := y
		y += a.recBasics(c, rect{x + 6*s, y, w - 12*s, 0}) + 9*s
		// (each column has its own way down, and its own folders on the move)
		at, gd, gds := [2]float64{y, y}, u.glassDY, [2]float64{}
		for _, sc := range []struct {
			id, glyph, title, sub string
			rows                  []tweakRow
			col                   int // its column, where there are two
		}{
			{"capture", "monitor", "Capture", "What's recorded, and how", capture, 0},
			{"encode", "film", "Encoding", "Codec, rate control, 4:4:4 colour and the audio format", enc, 0},
			{"audio", "speaker", "Audio tracks", "Each device is its own track (drag to reorder) and its capture volume", audio, 1},
			{"keys", "key", "Hotkeys", "Save a clip, record, send to DaVinci and extra replay lengths", keys, 1},
			{"folders", "folder", "Folders", map[bool]string{true: "Where your clips are saved", false: "Save folder, blurred videos and automatic blending"}[u.set.ClipOnly], folders, 0},
			{"games", "gauge", "Games", "Every detected game, its folder and its own recording settings", []tweakRow{a.bodyRow488("games", u.gameTable)}, 1},
		} {
			if now := a.recordingNow18(sc.id); now != "" {
				sc.sub = now
			}
			col := sc.col
			if colGap == 0 {
				col = 0
			}
			u.glassDY = gd + gds[col]
			at[col] += a.tweakSection(c, sc.id, x+float64(col)*(colW+colGap), at[col], colW, sc.glyph, sc.title, sc.sub, sc.rows)
			gds[col] += a.secDelta // the folders below are cached where they'll settle
		}
		u.glassDY = gd
		return math.Max(at[0], at[1]) - y0 + 10*s
	})
}

// recBasics: what's changed most, always out: the size and rate of what's recorded, how long a clip is, how good it looks, and what that comes to
func (a *appUI) recBasics(c *mCanvas, r rect) float64 {
	u, s := a.u, a.u.s
	type field struct {
		name string
		id   int
		ctl  func(c *mCanvas, id int, r rect)
	}
	list := []field{{"Resolution", IDC_RES, a.cCombo}, {"Frame rate (FPS)", IDC_FPS, a.cEdit}, {"Clip length (seconds)", IDC_LEN, a.cEdit}, {"Quality (CQ, lower is better)", IDC_CQ, a.cEdit}}
	if a.ctl(IDC_RC).S == 1 {
		list[3] = field{"Bitrate (Mbps)", IDC_BR, a.cEdit}
	}
	cols := 4
	if r.w < 760*s {
		cols = 2
	}
	pad, gap := 20*s, 14*s
	h := 52*s + math.Ceil(float64(len(list))/float64(cols))*64*s + 8*s
	u.mark("rec:basics", rect{r.x, r.y, r.w, h}, newH().f(r.w, h).h)
	if !c.NoDraw {
		u.card(c, r.x, r.y, r.w, h, 20*s, 18, false)
		u.textAt(c, r.x+pad, r.y+25*s, "Basics", 15, textC(), true)
	}
	tw := u.tw("Basics", 15, true) + 16*s
	say, note := u.estimate(), "Changes are used at once."
	if m := u.eng.st.Misc(); m.Rec == 1 || m.Pending == 1 {
		note = "Changes are used when the recording stops."
	}
	nw := u.tw(note, 12, false)
	u.mark("rec:estimate", rect{r.x + pad + tw, r.y + 12*s, r.w - 2*pad - tw, 26 * s}, newH().s(say, note).h)
	if !c.NoDraw {
		u.textFit(c, r.x+pad+tw, r.y+26*s, r.w-2*pad-tw-nw-16*s, say, 12, muted(), false)
		u.textAt(c, r.x+r.w-pad-nw, r.y+26*s, note, 12, muted(), false)
	}
	fw := (r.w - 2*pad - float64(cols-1)*gap) / float64(cols)
	for i, f := range list {
		fr := rect{r.x + pad + float64(i%cols)*(fw+gap), r.y + 48*s + float64(i/cols)*64*s, fw, 34 * s}
		u.mark("rec:basics:"+itoa(i), rect{fr.x, fr.y, fw, 18 * s}, newH().s(f.name).f(fw).h)
		if !c.NoDraw {
			u.textFit(c, fr.x+2*s, fr.y+8*s, fw-4*s, f.name, 12, muted(), false)
		}
		fr.y += 20 * s
		f.ctl(c, f.id, fr)
	}
	return h
}

// drawGlyph: small line icons standing in for Segoe glyphs (size: the icon's box)
func drawGlyph(c *mCanvas, name string, cx, cy, size float64, col mCol, s float64) {
	if c.NoDraw {
		return
	}
	k := size / 20
	lw := math.Max(1.2*s, 1.5*k)
	P := func(x, y float64) mPt { return mPt{cx + x*k, cy + y*k} }
	line := func(pts ...mPt) { c.stroke(pts, false, lw, solid(col)) }
	box := func(x, y, w, h, r float64) {
		c.outline(roundRect(cx+x*k, cy+y*k, w*k, h*k, r*k), true, lw, false, solid(col))
	}
	circ := func(x, y, r float64) { c.outline(circlePoly(cx+x*k, cy+y*k, r*k), true, lw, false, solid(col)) }
	dot := func(x, y, r float64) { c.fill([][]mPt{circlePoly(cx+x*k, cy+y*k, r*k)}, solid(col)) }
	switch name {
	case "monitor":
		box(-9, -7, 18, 12, 2)
		line(P(-4, 8), P(4, 8))
		line(P(0, 5), P(0, 8))
	case "capture":
		line(P(-9, -4), P(-9, -8), P(-5, -8))
		line(P(5, -8), P(9, -8), P(9, -4))
		line(P(9, 4), P(9, 8), P(5, 8))
		line(P(-5, 8), P(-9, 8), P(-9, 4))
		dot(0, 0, 3)
	case "resize":
		box(-9, -7, 18, 14, 2)
		line(P(-4, 3), P(-4, -3), P(2, -3))
		line(P(-4, -3), P(4, 3))
	case "gauge":
		c.stroke(arcPts(cx, cy+3*k, 9*k, math.Pi, 2*math.Pi), false, lw, solid(col))
		line(P(0, 3), P(5, -3))
		dot(0, 3, 1.6)
	case "clock":
		circ(0, 0, 9)
		line(P(0, -5), P(0, 0), P(4, 3))
	case "cursor":
		c.fill([][]mPt{{P(-5, -9), P(6, 2), P(1, 2), P(4, 8), P(2, 9), P(-1, 3), P(-5, 7)}}, solid(withA(col, col.A*.9)))
	case "disk":
		box(-9, -6, 18, 12, 2.5)
		dot(5, 0, 1.6)
		line(P(-6, 0), P(1, 0))
	case "play":
		c.fill([][]mPt{{P(-5, -7), P(8, 0), P(-5, 7)}}, solid(col))
	case "copy":
		box(-3, -3, 11, 12, 2.5)
		line(P(-5.5, 4), P(-6, 4), P(-8, 2), P(-8, -7), P(-6, -9), P(1, -9), P(3, -7), P(3, -5.5))
	case "link":
		c.stroke(append(arcPts(cx-4*k, cy+4*k, 4.6*k, math.Pi*.25, math.Pi*1.25), P(0, -3)), false, lw, solid(col))
		c.stroke(append(arcPts(cx+4*k, cy-4*k, 4.6*k, -math.Pi*.75, math.Pi*.25), P(0, 3)), false, lw, solid(col))
	case "send":
		line(P(-9, 0), P(7, 0))
		line(P(1, -6), P(7, 0), P(1, 6))
		line(P(9.5, -8), P(9.5, 8))
	case "more":
		dot(-6.5, 0, 1.9)
		dot(0, 0, 1.9)
		dot(6.5, 0, 1.9)
	case "film":
		box(-9, -7, 18, 14, 2)
		line(P(-5, -7), P(-5, 7))
		line(P(5, -7), P(5, 7))
		line(P(-9, 0), P(-5, 0))
		line(P(5, 0), P(9, 0))
	case "sliders":
		line(P(-9, -5), P(9, -5))
		line(P(-9, 5), P(9, 5))
		dot(-3, -5, 2.6)
		dot(4, 5, 2.6)
	case "sparkle":
		c.fill([][]mPt{{P(0, -9), P(2, -2), P(9, 0), P(2, 2), P(0, 9), P(-2, 2), P(-9, 0), P(-2, -2)}}, solid(col))
	case "bolt":
		c.fill([][]mPt{{P(2, -10), P(-6, 2), P(-1, 2), P(-3, 10), P(6, -2), P(1, -2)}}, solid(col))
	case "music":
		line(P(-3, 6), P(-3, -7), P(7, -9), P(7, 4))
		dot(-5.5, 6, 3)
		dot(4.5, 4, 3)
	case "key":
		box(-10, -6, 20, 12, 3)
		for _, x := range []float64{-6, -2, 2, 6} {
			dot(x, -2, 1.1)
		}
		line(P(-4, 3), P(4, 3))
	case "folder":
		c.outline([]mPt{P(-9, -6), P(-3, -6), P(-1, -4), P(9, -4), P(9, 7), P(-9, 7)}, true, lw, false, solid(col))
	case "eye":
		c.outline(append(arcPts(cx, cy+7*k, 12*k, math.Pi*1.18, math.Pi*1.82), arcPts(cx, cy-7*k, 12*k, math.Pi*.18, math.Pi*.82)...), true, lw, false, solid(col))
		dot(0, 0, 2.6)
	case "menu":
		box(-9, -8, 18, 16, 2)
		line(P(-5, -3), P(5, -3))
		line(P(-5, 1), P(5, 1))
		line(P(-5, 5), P(2, 5))
	case "speaker":
		c.fill([][]mPt{{P(-9, -3), P(-5, -3), P(0, -8), P(0, 8), P(-5, 3), P(-9, 3)}}, solid(col))
		c.stroke(arcPts(cx+1*k, cy, 5*k, -math.Pi/3.2, math.Pi/3.2), false, lw, solid(col))
		c.stroke(arcPts(cx+1*k, cy, 9*k, -math.Pi/3.2, math.Pi/3.2), false, lw, solid(col))
	case "live":
		dot(0, 0, 2.6)
		c.stroke(arcPts(cx, cy, 6*k, -math.Pi/4, math.Pi/4), false, lw, solid(col))
		c.stroke(arcPts(cx, cy, 6*k, math.Pi*3/4, math.Pi*5/4), false, lw, solid(col))
		c.stroke(arcPts(cx, cy, 9.5*k, -math.Pi/4, math.Pi/4), false, lw, solid(col))
		c.stroke(arcPts(cx, cy, 9.5*k, math.Pi*3/4, math.Pi*5/4), false, lw, solid(col))
	case "grid":
		box(-8.5, -8.5, 7.5, 7.5, 2)
		box(1, -8.5, 7.5, 7.5, 2)
		box(-8.5, 1, 7.5, 7.5, 2)
		box(1, 1, 7.5, 7.5, 2)
	case "record":
		circ(0, 0, 8.5)
		dot(0, 0, 4)
	case "palette":
		c.outline(append(arcPts(cx, cy, 9*k, math.Pi*.62, math.Pi*2.35), P(3, 6), P(1, 8.6)), true, lw, false, solid(col))
		dot(-4, -3, 1.5)
		dot(1, -5.5, 1.5)
		dot(5, -2.5, 1.5)
	case "gear":
		var pts []mPt
		for i := 0; i < 48; i++ {
			a := float64(i)/48*2*math.Pi + navRot
			rr := 8.6
			if (i/3)%2 == 1 {
				rr = 6.6
			}
			pts = append(pts, P(rr*math.Cos(a), rr*math.Sin(a)))
		}
		c.outline(pts, true, lw, false, solid(col))
		circ(0, 0, 2.8)
	case "dropper": // the eyedropper (lucide pipette)
		line(P(-9, 9), P(-8, 8), P(-5, 8), P(3, 0))
		line(P(-8, 8), P(-8, 5), P(0, -3))
		c.outline([]mPt{P(3, -4), P(6, -7), P(8.5, -7), P(9, -6.5), P(9, -4), P(6, -1), P(7, 0), P(5, 2), P(-2, -5), P(0, -7)}, true, lw, false, solid(col))
	default:
		dot(0, 0, 3)
	}
}

// chevron18: an arrow that points down (0) or up (1), or is on its way
func chevron18(c *mCanvas, cx, cy, r, up, w float64, p mPaint) {
	d := r / 2 * (1 - 2*up)
	c.stroke([]mPt{{cx - r, cy - d}, {cx, cy + d}, {cx + r, cy - d}}, false, w, p)
}

// showWhole: something that opens at y in a scrolled area comes into view, fullH tall once it's open (its top first, when it's taller)
func (a *appUI) showWhole(id string, view rect, y, fullH float64) {
	sc := a.u.scroll[id]
	if sc == nil || view.h <= 0 {
		return
	}
	m := 10 * a.u.s
	top := y - view.y + sc.pos
	want := sc.target
	switch {
	case fullH > view.h-2*m:
		want = top - m
	case top+fullH > sc.target+view.h-m:
		want = top + fullH - view.h + m
	case top < sc.target:
		want = top - m
	}
	a.wantScroll, a.wantScrollID = math.Max(0, want), id
}

// followScroll: while a folder opens, keep steering its page toward showing it (the page only gets tall enough as
// the folder unrolls, so the goal is set again every frame until it's reached)
func (a *appUI) followScroll() {
	u := a.u
	if a.wantScrollID == "" || !u.rec {
		return
	}
	sc := u.scroll[a.wantScrollID]
	if sc == nil {
		a.wantScrollID = ""
		return
	}
	busy := a.folding
	for _, st := range a.secs {
		busy = busy || st.anim
	}
	sc.target = math.Min(a.wantScroll, sc.max)
	u.busy = true
	if !busy && math.Abs(sc.target-a.wantScroll) < 1 || !busy && sc.target >= sc.max {
		a.wantScrollID = ""
	}
}

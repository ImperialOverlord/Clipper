package main

// The clip strip at the top of the Clips page: the clips you've saved or brought in, newest first, as a row of cards with a picture each.

import (
	"math"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"time"
)

const stripW18, stripH18 = 280.0, 82.0 // a card's width, the strip's height
const shotW18 = 208                    // the widest a clip's picture is kept

type clipStrip18 struct {
	sel   marquee
	glow  listGlow // the highlight on the card under the pointer
	open  int      // the open clip last seen: it's brought into view when it changes
	pill  navDock  // the page tabs' pill, on the picked card
	at    rect     // ... where that is now
	want  int      // the card just clicked: the pill sets off at once, not when the engine has opened the clip
	wantT float64
	asked string // the pictures asked for, and of which engine
	pics  map[int]*stripPic
}

type stripPic struct {
	of *Thumb
	glassPiece
}

var clipDate18 = regexp.MustCompile(`^(.*?)[ _-]*(\d{4})-(\d\d)-(\d\d)[_ ](\d\d)-(\d\d)-(\d\d)[ _-]*(.*)$`)

// clipName18: a clip's file name in words. Names Clipper made are mostly a date: it's said the way people do ("Dec 9, 22:10"), after the game's
// name when it has one. Names you gave are left alone
func clipName18(name string) (title, when string) {
	m := clipDate18.FindStringSubmatch(name)
	if m == nil {
		return name, ""
	}
	n := [6]int{}
	for i := range n {
		n[i], _ = strconv.Atoi(m[i+2])
	}
	t := time.Date(n[0], time.Month(n[1]), n[2], n[3], n[4], n[5], 0, time.UTC)
	if t.Month() != time.Month(n[1]) || t.Day() != n[2] || t.Hour() != n[3] || t.Minute() != n[4] { // (numbers that are no date)
		return name, ""
	}
	when = t.Format("Jan 2, 15:04")
	switch who := strings.TrimSpace(m[1]); strings.ToLower(who) {
	case "", "recording", "clip", "replay":
		title = when
		when = ""
	default:
		title = who
	}
	if m[8] != "" {
		title += " " + m[8]
	}
	return title, when
}

// shot: a clip's picture, asked for once it's in view
func (st *EngineState) shot(id int) *Thumb {
	st.mu.Lock()
	defer st.mu.Unlock()
	return st.shots[id]
}

// askShots: the pictures of these clips are wanted; the ones of clips no longer in the list go
func (a *appUI) askShots(ids []int, q QState) {
	st := a.u.eng.st
	st.mu.Lock()
	for id := range st.shots {
		if !slices.ContainsFunc(q.Items, func(it QItem) bool { return it.ID == id }) {
			delete(st.shots, id)
			delete(a.strip.pics, id)
		}
	}
	args := []string{"shots"}
	for _, id := range ids {
		if st.shots[id] == nil {
			args = append(args, itoa(id))
		}
	}
	key := itoa(st.hellos)
	st.mu.Unlock()
	for _, id := range ids { // (by what's in view, not by what's still missing: those on their way aren't asked for again)
		key += "," + itoa(id)
	}
	if key != a.strip.asked {
		a.strip.asked = key
		if len(args) > 1 {
			a.u.eng.Send(args...)
		}
	}
}

func (a *appUI) clipStrip(c *mCanvas, r rect, q QState, ed EdState) {
	u := a.u
	s := u.s
	st := &a.strip
	tidy := u.ease("strip:tidy", b2f(a.ctl(IDC_QCLEAR).E != 0), 16)
	u.mark("listcard", r, newH().f(r.w, r.h, tidy).h)
	if !c.NoDraw {
		u.noPiece++ // its cards come in one by one instead
		u.card(c, r.x, r.y, r.w, r.h, 20*s, 11, false)
		u.noPiece--
	}
	// at its left: what it is, and bringing more in
	title := "Clips"
	if len(q.Items) > 0 {
		title += "  " + itoa(len(q.Items))
	}
	side := 92 * s
	u.mark("listtitle", rect{r.x, r.y, side + 14*s, r.h / 2}, newH().s(title).h)
	if !c.NoDraw {
		u.textFit(c, r.x+18*s, r.y+r.h/2-17*s, side-8*s, title, 15, textC(), true)
	}
	a.cBtn(c, IDC_ADDFILES, rect{r.x + 14*s, r.y + r.h/2 - 2*s, side - 20*s, 28 * s}, stGlass, "Add…")
	// at its right: what's done with can go
	area := rect{r.x + side + 8*s, r.y + 8*s, r.w - side - 20*s - 112*s*tidy, r.h - 16*s}
	if tidy > .02 {
		old := c.Alpha
		c.Alpha *= tidy
		a.cBtn(c, IDC_QCLEAR, rect{r.x + r.w - 112*s*tidy - 2*s, r.cy() - 15*s, 102 * s, 30 * s}, stQuiet, "Clear done")
		c.Alpha = old
	}
	if area.w < 40*s {
		return
	}
	n := len(q.Items)
	u.capturePanel(c, area)
	if n == 0 {
		u.mark("clips:empty", area, newH().f(area.w).h)
		if !c.NoDraw {
			lines := u.wrap("Clips you save show up here, and videos you drop on this window. Older clips are in the Library.", 13, area.w-20*s, false)
			y := area.cy() - float64(len(lines)-1)*10*s
			for _, l := range lines {
				u.textFit(c, area.x+8*s, y, area.w-16*s, l, 13, muted(), false)
				y += 20 * s
			}
		}
		if u.rec && !u.warming {
			a.askShots(nil, q)
		}
		return
	}
	sel := map[int]bool{}
	for _, id := range q.Sel {
		sel[id] = true
	}
	cw := stripW18 * s
	if float64(n)*(cw+8*s)-8*s > area.w { // (more than fit: as many whole ones as there's room for)
		cols := math.Ceil(area.w / (cw + 8*s))
		cw = (area.w - (cols-1)*8*s) / cols
	}
	step := cw + 8*s
	item := func(i int) QItem { return q.Items[n-1-i] } // newest first
	u.scrollRow(c, "clips", area, func(c *mCanvas, ox float64) float64 {
		at := func(i int) rect { return rect{area.x + ox + float64(i)*step, area.y, cw, area.h} }
		st.sel.sideways = true
		st.sel.selectItems(u, "clips", "q:", "qsel", area, ox, sel, n, func(i int) (int, rect) { return q.Items[i].ID, at(n - 1 - i) })
		if u.rec { // the highlight glides to the card under the pointer
			on := -1
			for i := range n {
				if id := item(i).ID; id != st.pill.page && (u.hovered("q:"+itoa(id)) || u.hovered("qx:"+itoa(id)) || sel[id] && u.hovered("c"+itoa(IDC_QREMOVE))) { // (the picked one has its pill)
					on = i
				}
			}
			line := func(i int) rect { return rect{0, float64(i) * step, area.h, cw} } // (the lists' highlight, lying on its side)
			u.glide(&st.glow, "clips", n, line, on, func(i int) (float64, rect) { return u.anim["q:"+itoa(item(i).ID)+"#s"], line(i) })
		}
		if g := &st.glow; g.alpha > .004 {
			gr := rect{area.x + ox + g.y, area.y, cw, area.h}
			u.mark("clips:glow", gr, newH().f(g.alpha, gr.x).h)
			if !c.NoDraw {
				c.fill([][]mPt{roundRect(gr.x, gr.y, gr.w, gr.h, 14*s)}, solid(ink(14*g.alpha)))
			}
		}
		// the picked card's pill: the page tabs' own, on its way from the last one
		cur := 0
		if sel[ed.ID] {
			cur = ed.ID
		} else if len(q.Sel) > 0 {
			cur = q.Sel[0]
		}
		if st.want != 0 && (cur == st.want || u.t-st.wantT > 3) {
			st.want = 0
		} else if st.want != 0 {
			cur = st.want
		}
		st.at = rect{}
		if i := slices.IndexFunc(q.Items, func(it QItem) bool { return it.ID == cur }); i >= 0 {
			base := at(n - 1 - i)
			base.x = u.slideTo("q:x:"+itoa(cur), "", float64(n-1-i)*step, false)
			l, rr := st.pill.travel(u, cur, base)
			st.at = pillAt(area.x+ox+l, area.x+ox+rr, base, 3*s, s)
			hv := u.ease("clips:pill#h", b2f(u.hovered("q:"+itoa(cur))), 16)
			u.mark("clips:pill", rect{st.at.x - 3*s, st.at.y - 2*s, st.at.w + 6*s, st.at.h + 7*s}, newH().f(st.at.x, st.at.w, hv).h)
			if !c.NoDraw {
				pillFill(c, st.at, 14*s, s, hv)
			}
		} else {
			st.pill = navDock{}
		}
		var seen []int
		for i := range n {
			it, rr := item(i), at(i)
			rr.x = area.x + ox + u.slideTo("q:x:"+itoa(it.ID), "", float64(i)*step, false)
			if rr.x+rr.w < area.x || rr.x > area.x+area.w {
				continue
			}
			seen = append(seen, it.ID)
			a.clipCard(c, rr, it, sel[it.ID], q)
		}
		if u.rec && !u.warming {
			a.askShots(seen, q)
		}
		return float64(n)*step - 8*s
	})
	st.sel.draw(u, c, "clips", area)
	if u.rec && !u.warming && ed.ID != st.open { // another clip open: its card comes into view
		st.open = ed.ID
		for i := range n {
			if sc := u.scroll["clips"]; item(i).ID == ed.ID {
				x := float64(i) * step
				sc.target = clampF(clampF(sc.target, x+cw-area.w, x), 0, sc.max)
				u.busy = u.busy || sc.target != sc.pos
			}
		}
	}
}

func (a *appUI) clipCard(c *mCanvas, r rect, it QItem, sel bool, q QState) {
	u := a.u
	s := u.s
	id := "q:" + itoa(it.ID)
	u.piece(c, r)
	sk := u.ease(id+"#s", b2f(sel), 16)
	in := u.ease(id+"#in", 1, 12)
	name, when := clipName18(stem(it.Path))
	sub := strings.TrimPrefix(it.Note, "Blurred: ") // (its green dot says so)
	if eta := a.estimate(it); eta != "" {
		sub = eta + "  ·  " + sub
	}
	if sub == "" {
		sub = map[int]string{0: "In the queue", 1: "Working…", 2: "Done", 3: "Failed", 4: "Cancelled"}[it.St]
	}
	if sub == "" {
		sub = when
	}
	px, bar := a.smoothProg(id, it.Prog, it.St == 1)
	th := u.eng.st.shot(it.ID)
	shown := u.ease(id+"#th", b2f(th != nil), 9)
	// out of the list (the file stays): on the picked card, and on the one under the pointer
	xid, over := "qx:"+itoa(it.ID), u.hovered(id)
	if sel {
		xid = "c" + itoa(IDC_QREMOVE)
	}
	over = over || u.hovered(xid)
	xk := u.ease(id+"#x", b2f(sel || over), 16)
	pill := a.strip.at
	u.mark(id, r, newH().s(name, sub).f(pill.x-r.x, pill.w, sk, in, xk, float64(it.St), px, b2f(bar), r.w, shown, r.x, b2f(bar)*u.t).h)
	u.addHit(id, r, true, stem(it.Path))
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
		if len(ids) == 1 && ids[0] == itoa(it.ID) {
			a.strip.want, a.strip.wantT = it.ID, u.t
			u.changed = true
		}
	}
	if u.rclicked == id {
		if !sel {
			u.eng.Send("qsel", itoa(it.ID))
		}
		a.openContext(it, u.mx, u.my)
		u.changed = true
	}
	xr := rect{r.x + r.w - 27*s, r.y + 5*s, 22 * s, 22 * s}
	old := c.Alpha
	c.Alpha = old * in
	defer func() { c.Alpha = old }()
	if !c.NoDraw {
		if sk > .01 && len(q.Sel) > 1 { // (picked along with the one the pill is on)
			c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, 14*s)}, solid(withA(u.accent, .22*sk)))
		}
		ph := r.h - 10*s
		pr := rect{math.Round(r.x + 5*s), math.Round(r.y + 5*s), math.Round(ph * 16 / 9), math.Round(ph)}
		a.clipShot(c, pr, it.ID, th, shown)
		x := pr.x + pr.w + 10*s
		w := r.x + r.w - x - 8*s
		words := func(col, dim mCol, over bool) { // (over: where the pill is, in the letters of a picked tab)
			y, x, w := r.y+r.h*.70, x, w
			u.textFit(c, x, r.y+r.h*.34, w-20*s*xk, name, 13, col, true)
			if bar && !u.set.NumericProg {
				if track := (rect{x, y - 2*s, w, 4 * s}); over {
					c.fill([][]mPt{roundRect(track.x, track.y, track.w, track.h, 2*s)}, solid(withA(col, .18)))
					c.fill([][]mPt{roundRect(track.x, track.y, math.Max(track.h, track.w*px), track.h, 2*s)}, solid(col))
				} else {
					u.progressTrack(c, track, px, true)
				}
				return
			}
			if it.St < 5 {
				c.fill([][]mPt{circlePoly(x+3.5*s, y, 3.5*s)}, solid(stateCols(it.St)))
				x, w = x+13*s, w-13*s
			}
			u.textFit(c, x, y, w, sub, 11.5, dim, false)
		}
		if pill.x > r.x || pill.x+pill.w < r.x+r.w {
			words(textC(), muted(), false)
		}
		c.within(pill, func() { words(onAcc(.92), withA(onAcc(.92), .62), true) })
	}
	if xk > .02 {
		can := !sel || a.ctl(IDC_QREMOVE).E != 0
		u.addHitIf(can, xid, xr, true, "Take it out of this list. The file stays.")
		hx := u.ease(xid+"#h", b2f(can && u.hovered(xid)), 16)
		u.mark(xid, xr, newH().f(xk, hx, pill.x-r.x, pill.w, b2f(can)).h)
		if !c.NoDraw {
			cross := func(col mCol) {
				k := 3.6 * s
				c.fill([][]mPt{circlePoly(xr.cx(), xr.cy(), 10*s)}, solid(withA(col, .16*hx*xk)))
				for _, d := range []float64{-k, k} {
					c.stroke([]mPt{{xr.cx() - d, xr.cy() - k}, {xr.cx() + d, xr.cy() + k}}, false, 1.5*s, solid(withA(col, (.55+.45*hx)*xk*(.4+.6*b2f(can)))))
				}
			}
			cross(textC())
			c.within(pill, func() { cross(onAcc(.92)) })
		}
		if u.clicked == xid {
			if !sel {
				u.eng.Send("qsel", itoa(it.ID))
			}
			u.eng.Click(IDC_QREMOVE)
		}
	}
}

// clipShot: a clip's picture, its whole frame on black; an empty card with a film glyph until it's there
func (a *appUI) clipShot(c *mCanvas, r rect, id int, th *Thumb, shown float64) {
	s, rad := a.u.s, 9*a.u.s
	old := c.Alpha
	if shown < .996 || th == nil {
		c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, rad)}, solid(ink(14)))
		drawGlyph(c, "film", r.cx(), r.cy(), 18*s, withA(textC(), .22*(1-shown)), s)
	}
	if th == nil || shown < .004 {
		return
	}
	w, h := int(r.w), int(r.h)
	p := a.strip.pics[id]
	if p == nil || p.of != th || p.w != w || p.h != h {
		// made once: the whole frame on black, its corners rounded (premultiplied, as everything that's kept is)
		edge := &mCanvas{W: w, H: h, Pix: make([]byte, w*h*4), Alpha: 1, base: [4]int{0, 0, w, h}}
		edge.resetClip()
		edge.fill([][]mPt{roundRect(0, 0, float64(w), float64(h), rad)}, solid(c8(255, 255, 255, 255)))
		k := math.Min(float64(w)/float64(th.W), float64(h)/float64(th.H))
		pw, ph := max(1, int(math.Round(float64(th.W)*k))), max(1, int(math.Round(float64(th.H)*k)))
		if w-pw <= 1 { // (a hair off 16:9 is filled, not framed)
			pw = w
		}
		if h-ph <= 1 {
			ph = h
		}
		small := make([]byte, pw*ph*4)
		shrink48(small, pw, ph, th.Pix, th.W, th.H)
		x0, y0 := (w-pw)/2, (h-ph)/2
		for y := range h {
			for x := range w {
				o := edge.Pix[(y*w+x)*4:][:4]
				var q [3]byte
				if sx, sy := x-x0, y-y0; sx >= 0 && sy >= 0 && sx < pw && sy < ph {
					copy(q[:], small[(sy*pw+sx)*4:])
				}
				for i, v := range q {
					o[i] = byte(int(v) * int(o[3]) / 255)
				}
			}
		}
		p = &stripPic{th, glassPiece{w: w, h: h, px: edge.Pix}}
		if a.strip.pics == nil {
			a.strip.pics = map[int]*stripPic{}
		}
		a.strip.pics[id] = p
	}
	c.Alpha = old * shown
	q := p.glassPiece
	q.x0, q.y0 = int(r.x), int(r.y)
	a.u.blitPiece(c, &q)
	c.outline(roundRect(r.x+.5, r.y+.5, r.w-1, r.h-1, rad), true, 1, false, solid(ink(20)))
	c.Alpha = old
}

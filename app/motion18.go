package main

import (
	"math"
	"sync"
	"time"
)

// Motion: what moves inside a page - a list that's scrolled, what a folder pushes down, a wheel's numbers - is blurred along its way, by as
// much as it travels while a shutter would be open, as the page switch is (switchfx.go). It follows the real speed, so it comes with the
// movement, turns with it and is gone when it stands still; nothing waits for it. The page itself is painted sharp as ever (u.back): the
// blur is only in what's shown.

// shutter18: how long the shutter is open. Shorter than the page switch's 1/48 s: a list is read while it's scrolled
const shutter18 = 1.0 / 80

// mover18: a part of the window and how fast what's in it moves (px/s)
type mover18 struct {
	r      rect
	vx, vy float64
}

// moves: this part of the window is on its way (said while the page is laid out, for this frame)
func (u *UI) moves(r rect, vx, vy float64) {
	if !u.rec || math.Max(math.Abs(vx), math.Abs(vy))*shutter18 < 1.02 {
		return
	}
	if u.hclip != nil { // (as much of it as shows)
		x0, y0 := math.Max(r.x, u.hclip.x), math.Max(r.y, u.hclip.y)
		r = rect{x0, y0, math.Min(r.x+r.w, u.hclip.x+u.hclip.w) - x0, math.Min(r.y+r.h, u.hclip.y+u.hclip.h) - y0}
	}
	r = clipRect(rect{math.Floor(r.x), math.Floor(r.y), math.Ceil(r.w), math.Ceil(r.h)}, rect{0, 0, float64(u.W), float64(u.H)})
	if r.w < 2 || r.h < 2 {
		return
	}
	for i := range u.movers {
		if o := &u.movers[i]; o.r == r { // (a list that's scrolled while a folder in it opens: together)
			o.vx, o.vy = o.vx+vx, o.vy+vy
			return
		}
	}
	u.movers = append(u.movers, mover18{r, vx, vy})
}

// smearOut: the parts that move, blurred, into the shown frame; the ones that did last time and don't now are sharp again. Returns what
// changed in all
func (u *UI) smearOut(win, c *mCanvas, dirty, was []rect) []rect {
	u.smeared = u.smeared[:0]
	for _, m := range u.movers {
		u.smeared = append(u.smeared, m.r)
	}
	for _, r := range was {
		still := false
		for _, o := range u.smeared {
			still = still || o == r
		}
		if !still {
			u.copyRegions(win, c, []rect{r})
			dirty = append(dirty, r)
		}
	}
	if u.smearMs > 5 && u.dt > 0 {
		u.smearSlow = true
	}
	t := time.Now()
	for _, m := range u.movers {
		if u.smearSlow { // (a slow PC: sharp, rather than late)
			u.copyRegions(win, c, []rect{m.r})
		} else {
			u.smearRect(win, c, m)
		}
		dirty = append(dirty, m.r)
		u.busy = true
	}
	if ms := float64(time.Since(t).Microseconds()) / 1000; len(u.movers) == 0 {
		u.smearMs, u.smearSlow = 0, false
	} else {
		u.smearMs = .8*u.smearMs + .2*ms
	}
	return dirty
}

// smearHead: (while a page gives way to the next) what moves in the top bar, which isn't part of that
func (u *UI) smearHead(win, c *mCanvas) {
	for _, m := range u.movers {
		if m.r.y+m.r.h <= 60*u.s+1 {
			u.smearRect(win, c, m)
		}
	}
}

func (u *UI) smearRect(win, c *mCanvas, m mover18) {
	x0, y0, x1, y1 := int(m.r.x), int(m.r.y), int(m.r.x+m.r.w), int(m.r.y+m.r.h)
	most := 90 * u.s
	bx, by := math.Min(math.Abs(m.vx)*shutter18, most), math.Min(math.Abs(m.vy)*shutter18, most)
	src, dst := px488(c.Pix, 0, u.W*u.H), px488(win.Pix, 0, u.W*u.H)
	bg := px488(u.bg, 0, u.W*u.H)
	// the backdrop doesn't move: what's on it is taken off, blurred and put back. Where the backdrop is the same all along the way it's
	// the same with or without that
	if by >= bx {
		if u.flatRows {
			boxCols(dst, src, u.W, x0, y0, x1, y1, by)
			return
		}
		l := u.motionLayer()
		l.lift(src, bg, u.W, x0, y0, x1, y1, true)
		swEach(u.W, y0, y1, func(y int, _ *[4][]uint32) { copy(dst[y*u.W+x0:y*u.W+x1], bg[y*u.W+x0:y*u.W+x1]) })
		t := u.motionLayer2()
		boxCols(t, l.px, u.W, x0, y0, x1, y1, by)
		swEach(u.W, y0, y1, func(y int, _ *[4][]uint32) { overRow(dst[y*u.W+x0:y*u.W+x1], t[y*u.W+x0:y*u.W+x1], 256) })
		return
	}
	l := u.motionLayer()
	l.lift(src, bg, u.W, x0, y0, x1, y1, true)
	swEach(u.W, y0, y1, func(y int, t *[4][]uint32) {
		d := dst[y*u.W+x0 : y*u.W+x1]
		copy(d, bg[y*u.W+x0:y*u.W+x1])
		boxRow(t[0][:x1-x0], l.px[y*u.W+x0:y*u.W+x1], 0, bx)
		overRow(d, t[0][:x1-x0], 256)
	})
}

// (kept while things move, given back with the page switch's: trimmed when the window's hidden)
func (u *UI) motionLayer() *swLayer {
	u.mlay.fit(u.W, u.H)
	return &u.mlay
}
func (u *UI) motionLayer2() []uint32 {
	if len(u.mlay2) != u.W*u.H {
		u.mlay2 = make([]uint32, u.W*u.H)
	}
	return u.mlay2
}

var colSums = sync.Pool{New: func() any { return new([]uint64) }}

// colState18: the weights cols4 (blit488_amd64.s) goes by, each for its eight words
type colState18 struct{ fl, fr, rec, half [8]uint16 }

// boxCols: every pixel of the part [x0, x1) x [y0, y1) becomes the mean of the w above and below it (fractions counted; past the part's
// ends its last row goes on). A row at a time with a sum kept for each column, so it costs the same however far it's blurred
func boxCols(dst, src []uint32, W, x0, y0, x1, y1 int, w float64) {
	const even, half = 0x0000FFFF0000FFFF, 0x0080008000800080
	w = math.Min(w, 255)
	n := x1 - x0
	parallelRows(y0, y1, func(a, b int) {
		sp := colSums.Get().(*[]uint64)
		if cap(*sp) < n {
			*sp = make([]uint64, n)
		}
		sum := (*sp)[:n]
		clear(sum)
		row := func(y int) []uint32 { y = clampI(y, y0, y1-1); return src[y*W+x0 : y*W+x1] }
		p := float64(a) + .5 - w/2
		i := int(math.Floor(p))
		j := int(math.Floor(p + w))
		fl := uint64((1-(p-float64(i)))*256 + .5)
		fr := uint64((p+w-float64(j))*256 + .5)
		rec := uint64(65536 / w)
		for k := i + 1; k < j; k++ {
			for x, v := range row(k) {
				sum[x] += spread64(v)
			}
		}
		var k colState18
		for c := range k.fl {
			k.fl[c], k.fr[c], k.rec[c], k.half[c] = uint16(fl), uint16(fr), uint16(min(65535, math.Round(65536/w))), uint16(w/2+.5)
		}
		four := many488(n)
		for y := a; y < b; y++ {
			l, r, nl, d := row(i), row(j), row(i+1), dst[y*W+x0:y*W+x1]
			l, r, nl = l[:n], r[:n], nl[:n]
			if four > 0 {
				cols4(&d[0], &sum[0], &l[0], &r[0], &nl[0], four, &k)
			}
			for x := four; x < n; x++ {
				s := sum[x]
				q := spread64(r[x])
				v := s + ((spread64(l[x])*fl+half)>>8)&0x00FF00FF00FF00FF + ((q*fr+half)>>8)&0x00FF00FF00FF00FF
				e := (v&even*rec + 0x0000800000008000) >> 16
				o := (v>>16&even*rec + 0x0000800000008000) >> 16
				d[x] = uint32(e&0xFF | o&0xFF<<8 | e>>32&0xFF<<16 | o>>32&0xFF<<24)
				sum[x] = s + q - spread64(nl[x])
			}
			i, j = i+1, j+1
		}
		colSums.Put(sp)
	})
}

// smearFill: a rounded box of one colour, blurred along its way up or down (v px/s) by as much as it travels while the shutter's open: a
// highlight that glides from row to row
func (u *UI) smearFill(c *mCanvas, r rect, rad float64, col mCol, v float64) {
	b := math.Min(math.Abs(v)*shutter18, 2.2*r.h)
	if b < 1.5 {
		c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, rad)}, solid(col))
		return
	}
	// lit fully where the box is all the while it's open, and less towards the ends of its way
	y0, y1 := r.y-b/2, r.y+r.h+b/2
	in, top := b, 1.
	if b > r.h {
		in, top = r.h, r.h/b
	}
	full, none := withA(col, col.A*top), withA(col, 0)
	shape := roundRect(r.x, y0, r.w, y1-y0, rad)
	oc := c.clip
	part := func(a, z float64, p mPaint) {
		c.setClip(float64(oc[0]), math.Max(a, float64(oc[1])), float64(oc[2]), math.Min(z, float64(oc[3])))
		if c.clip[3] > c.clip[1] && c.clip[2] > c.clip[0] {
			c.fill([][]mPt{shape}, p)
		}
		c.clip = oc
	}
	m0, m1 := math.Round(y0+in), math.Round(y1-in)
	part(math.Floor(y0), m0, linear(mPt{0, y0}, mPt{0, y0 + in}, none, full))
	part(m0, m1, solid(full))
	part(m1, math.Ceil(y1), linear(mPt{0, y1 - in}, mPt{0, y1}, full, none))
}

// slide18: something that stands for a value, on its way to where that is now
type slide18 struct {
	of        string
	v, off    float64
	seen, ran uint64
}

func (u *UI) dragged(id string) bool { return u.pressed(id) && u.ev != nil && u.ev.k == evMove }

// slideTo: where a knob, a trim's end or a marker is shown: under the pointer while it's held, and a short slide to anywhere else its value
// goes (a click on the track, a key, a reset). What it stands for (of) changed, or it wasn't on screen: there at once
func (u *UI) slideTo(key, of string, v float64, held bool) float64 {
	g := u.slides[key]
	if g == nil {
		g = &slide18{of: of, v: v, seen: u.frameNo}
		u.slides[key] = g
	}
	if !u.rec || u.warming {
		return v + g.off
	}
	if g.of != of || g.seen+2 < u.frameNo {
		g.of, g.v, g.off = of, v, 0
	}
	g.seen = u.frameNo
	if g.v != v {
		if !held {
			g.off += g.v - v
		}
		g.v = v
	}
	if g.off != 0 {
		if k := speedOf(u.set.Glass.Motion); k <= .001 || math.Abs(g.off) < .0008 {
			g.off = 0
		} else if g.ran != u.frameNo {
			g.ran = u.frameNo
			g.off *= math.Exp(-26 / k * u.dt)
		}
		u.busy = true
	}
	return v + g.off
}

// evenClock18: pictures are shown at the monitor's refreshes, but the moment one is begun at wavers by a part of a refresh: taken as it is, what
// moves went now a little too far and now too short. While one picture follows another the clock goes on by whole refreshes instead
type evenClock18 struct{ off float64 }

// step: raw: seconds since the last picture was begun; refresh: what that one's wait was for (0: for nothing in particular)
func (e *evenClock18) step(raw, refresh float64) float64 {
	if refresh <= 0 || raw > 12*refresh {
		e.off = 0
		return raw
	}
	n := math.Max(1, math.Round((raw+e.off)/refresh))
	e.off = clampF((e.off+raw-n*refresh)*.97, -refresh, refresh)
	return n * refresh
}

// split18: the blur preview comes in beside the clip (or under it) from the edge, and goes out there; the clip makes room for it
type split18 struct {
	k, was float64
	w, h   float64 // the size both end at
	tall   bool
}

func (p *split18) on() bool { return p.k > 0 && p.k < 1 }

// splitAt: how far it has come (0: the clip alone)
func (a *appUI) splitAt(vr rect, open bool) float64 {
	p := &a.split
	if a.u.rec {
		p.was = p.k
	}
	p.k = clampF(a.u.tween("pv:split", b2f(open), 260, curveCubic), 0, 1)
	if p.tall = vr.w/vr.h <= 1.9; p.tall { // (side by side when wide, stacked when tall)
		p.w, p.h = vr.w, (vr.h-12*a.u.s)/2
	} else {
		p.w, p.h = (vr.w-12*a.u.s)/2, vr.h
	}
	if !open && p.on() {
		p.w, p.h = vr.w, vr.h
	}
	return p.k
}

func (a *appUI) splitView(c *mCanvas, vr rect, ed EdState, k float64) {
	u, p := a.u, &a.split
	gap := 12 * u.s
	one, full := rect{vr.x, vr.y, vr.w, vr.h}, rect{vr.x, vr.y, (vr.w - gap) / 2, vr.h}
	if p.tall {
		full = rect{vr.x, vr.y, vr.w, (vr.h - gap) / 2}
	}
	two, v := full, (p.k-p.was)/math.Max(u.dt, 1./1000)
	if p.tall {
		one.h -= (vr.h - full.h) * k
		two.y = vr.y + one.h + gap*k
	} else {
		one.w -= (vr.w - full.w) * k
		two.x = vr.x + one.w + gap*k
	}
	a.view(c, "v0", one, 0, "Original", ed.H0, false)
	if !p.on() {
		a.view(c, "v1", two, 1, "Blurred preview", ed.H1, true)
		return
	}
	oc, oh := c.clip, u.hclip
	c.setClip(math.Max(vr.x, float64(oc[0])), math.Max(vr.y, float64(oc[1])), math.Min(vr.x+vr.w, float64(oc[2])), math.Min(vr.y+vr.h, float64(oc[3])))
	u.hclip = &vr
	a.view(c, "v1", two, 1, "Blurred preview", ed.H1, true)
	if p.tall {
		u.moves(two, 0, -v*(vr.h-full.h-gap))
	} else {
		u.moves(two, -v*(vr.w-full.w-gap), 0)
	}
	c.clip, u.hclip = oc, oh
}

// unfold: rows that are there only while something is on: they unroll where they belong and roll up again, and what's under them makes way.
// draw paints them from y down and says how tall they are. Returns how much room they take now
func (u *UI) unfold(c *mCanvas, key string, open bool, x, y, w float64, draw func(y float64) float64) float64 {
	key = "unfold:" + key
	t := clampF(u.tween(key, b2f(open), 240, curveCubic), 0, 1)
	if t <= 0 || t >= 1 {
		if u.rec {
			delete(u.anim, key+"#was")
		}
		if t <= 0 {
			return 0
		}
		return draw(y)
	}
	s := u.s
	full := u.anim[key] // (as tall as they were a frame ago; the first time nothing of them shows yet anyway)
	oc, oh, oa := c.clip, u.hclip, c.Alpha
	band := rect{x - 12*s, y - 4*s, w + 24*s, full*t + 4*s}
	c.setClip(math.Max(band.x, float64(oc[0])), math.Max(band.y, float64(oc[1])), math.Min(band.x+band.w, float64(oc[2])), math.Min(band.y+band.h, float64(oc[3])))
	hc := band
	if oh != nil {
		hc = clipRect(hc, *oh)
	}
	if !open { // (on their way out: nothing to press)
		hc = rect{}
	}
	u.hclip, c.Alpha = &hc, oa*clampF(t*1.6, 0, 1)
	u.mark(key, band, newH().f(t, full).h)
	u.revealing++
	if u.rec || c.clip[2] > c.clip[0] && c.clip[3] > c.clip[1] {
		full = draw(y)
	}
	u.revealing--
	c.clip, u.hclip, c.Alpha = oc, oh, oa
	if u.rec {
		was, ok := u.anim[key+"#was"]
		u.anim[key], u.anim[key+"#was"] = full, full*t
		end := float64(u.H)
		if oh != nil {
			end = oh.y + oh.h
		}
		if ok && end > y+full*t { // (what's under them, on its way)
			u.moves(rect{x - 12*s, y + full*t, w + 24*s, end - y - full*t}, 0, (full*t-was)/math.Max(u.dt, .001))
		}
	}
	return full * t
}

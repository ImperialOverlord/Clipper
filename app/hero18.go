package main

import (
	"math"
	"unsafe"
)

// A clip opened from the Library grows out of its card into the player while the rest of the page gives way to the player's; closed, it goes
// back the same way into the card of the clip that's open by then. The next and the previous clip come in from their side. What travels is
// a picture (the card's, or the frame that was showing), over the window as it was and the window as it will be: nothing waits for the
// video, and nothing is ever black in between. Where it goes can still change on the way (the clip's own shape is only known once it's been
// read): it bends over to there, it never jumps.

type hero18 struct {
	kind     byte // 'o' opens, 'c' closes, 's' the next or the previous one
	t0       float64
	old      []byte     // the window as it was
	pic      glassPiece // what travels
	from, to rect       // to: where it goes (told by whoever draws it there: heroTo)
	known    bool       // to is known
	path     string
	dir      float64
	box      rect    // ('s') where the pictures are
	live     float64 // when the player had a picture of its own (<0: not yet)
	was      rect    // where it was drawn last
	off      rect    // how far from "to" it's still headed since that changed, and when that was
	offT     float64
	hidA     [2]float64 // how much of the card is out of sight above and below its list, where it starts
	hidB     [2]float64 // ... and where it ends
	half     [2]glassPiece
	soft     []byte // (the picture, blurred along its way)
	cut      []byte // (the page's own picture there, taken over at the end)
}

const heroMs, heroStepMs = 380.0, 300.0

// heroStart: from what's on screen now. false: no animations, or nothing to show
func (u *UI) heroStart(kind byte, path string, pic glassPiece, from rect) bool {
	if speedOf(u.set.Glass.Motion) <= .001 || u.sw().Kind == "none" || u.win == nil || len(u.win.Pix) != u.W*u.H*4 || pic.w < 2 || pic.h < 2 || from.w < 2 || from.h < 2 {
		return false
	}
	u.hero = &hero18{kind: kind, t0: -1, old: append([]byte(nil), u.win.Pix...), pic: pic, from: from, to: from, path: path, live: -1}
	u.full, u.changed = true, true
	return true
}

// heroOpen: a card's picture sets off for the player
func (a *appUI) heroOpen(path string) bool {
	u := a.u
	f, ok := a.libMv.faces[path]
	if !ok || f.th == nil || a.libMv.cardW < 2 {
		return false
	}
	at := thumbAt18(f, a.libMv.cardW, u.s)
	if !u.heroStart('o', path, glassPiece{w: f.th.W, h: f.th.H, px: f.th.Pix}, at) {
		return false
	}
	u.hero.hidA = a.libMv.hidden(at)
	return true
}

// hidden: how much of r is above and below what the list shows (0..1 of its height)
func (m *libMoves) hidden(r rect) [2]float64 {
	if m.view.h < 1 || r.h < 1 {
		return [2]float64{}
	}
	return [2]float64{clampF((m.view.y-r.y)/r.h, 0, 1), clampF((r.y+r.h-m.view.y-m.view.h)/r.h, 0, 1)}
}

// thumbAt18: where a card's picture is
func thumbAt18(f libFace, w, s float64) rect {
	ir := rect{f.x, f.y, w, w * 9 / 16}
	if f.th == nil || f.th.W < 1 || f.th.H < 1 {
		return ir
	}
	k := math.Min(ir.w/float64(f.th.W), ir.h/float64(f.th.H))
	dw, dh := float64(f.th.W)*k, float64(f.th.H)*k
	return rect{ir.x + (ir.w-dw)/2, ir.y + (ir.h-dh)/2, dw, dh}
}

// heroTo: (while the page's laid out) where what travels belongs. live: the player shows the clip itself there by now
func (u *UI) heroTo(path string, r rect, live bool) {
	h := u.hero
	if h == nil || h.path != path || r.w < 2 || r.h < 2 {
		return
	}
	if h.known && h.t0 >= 0 && h.kind != 's' && (math.Abs(r.x-h.to.x)+math.Abs(r.y-h.to.y)+math.Abs(r.w-h.to.w)+math.Abs(r.h-h.to.h)) > .5 {
		was := h.headed(u.t)
		h.off, h.offT = rect{was.x - r.x, was.y - r.y, was.w - r.w, was.h - r.h}, u.t
	}
	h.to, h.known = r, true
	if live && h.live < 0 {
		h.live = u.t
	}
}

func glide18(t float64) float64 { return 1 - math.Pow(1-clampF(t, 0, 1), 3.4) }

// headed: where it's going right now
func (h *hero18) headed(now float64) rect {
	k := 0.
	if h.offT != 0 {
		k = 1 - smooth5(clampF((now-h.offT)/heroBend, 0, 1))
	}
	return rect{h.to.x + h.off.x*k, h.to.y + h.off.y*k, h.to.w + h.off.w*k, h.to.h + h.off.h*k}
}

const heroBend = .26

// composeHero: the shown frame while one is on its way (false: it has arrived)
func (u *UI) composeHero(win *mCanvas) bool {
	h := u.hero
	if h.t0 < 0 {
		h.t0 = u.t - math.Min(u.dt, 1.0/60) // (the first frame has moved already)
		h.was = h.from
	}
	ms := heroMs
	if h.kind == 's' {
		ms = heroStepMs
	}
	pace := speedOf(u.set.Glass.Motion)
	t := (u.t - h.t0) * 1000 / (ms * pace)
	if t >= 1 && (h.offT == 0 || u.t-h.offT >= heroBend) || len(h.old) != len(win.Pix) || len(u.bg) != len(win.Pix) {
		u.hero = nil
		copy(win.Pix, u.back.Pix)
		return false
	}
	t = math.Min(t, 1)
	if h.kind == 's' {
		u.heroSlide(win, t)
		return true
	}
	e := glide18(t)
	to := h.headed(u.t)
	if h.kind == 'c' && !h.known { // (its card isn't on screen, or it's gone: it draws back a little and fades)
		to = rect{h.from.x + h.from.w*.06, h.from.y + h.from.h*.06, h.from.w * .88, h.from.h * .88}
	}
	mix := func(a, b float64) float64 { return a + (b-a)*e }
	r := rect{mix(h.from.x, to.x), mix(h.from.y, to.y), mix(h.from.w, to.w), mix(h.from.h, to.h)}
	alpha := 1.0
	if h.kind == 'c' {
		alpha = 1 - smooth5(clampF((t-.6)/.4, 0, 1))
		if !h.known {
			alpha = 1 - smooth5(clampF(t*1.4, 0, 1))
		}
	}
	rad := mix(12*u.s, 0)
	if h.kind == 'c' {
		rad = mix(0, 12*u.s)
	}
	show := r // (a card that's half out of its list comes out from behind the list's edge, and goes back there)
	show.y += r.h * mix(h.hidA[0], h.hidB[0])
	show.h -= r.h * (mix(h.hidA[0], h.hidB[0]) + mix(h.hidA[1], h.hidB[1]))
	// the page that was goes, then the one that comes is there: everything but the picture stands still. Not where the picture covers it
	top, bt := int(60*u.s), u.H
	if u.statusVisible() {
		bt -= int(30 * u.s)
	}
	W := u.W
	head, out, in := ga256(smooth5(clampF(t*2, 0, 1))), ga256(smooth5(clampF(t*2.6, 0, 1))), ga256(smooth5(clampF((t-.1)*1.6, 0, 1)))
	cx0, cx1 := clampI(int(math.Ceil(show.x+rad))+1, 0, W), clampI(int(math.Floor(show.x+show.w-rad))-1, 0, W)
	cy0, cy1 := int(math.Ceil(show.y+rad))+1, int(math.Floor(show.y+show.h-rad))-1
	if alpha < 1 || cx1 <= cx0 {
		cy1 = cy0
	}
	new_, was := px488(u.back.Pix, 0, W*u.H), px488(h.old, 0, W*u.H)
	bg, dst := px488(u.bg, 0, W*u.H), px488(win.Pix, 0, W*u.H)
	// the picture is in one place only: where it set off from in the page that goes, and where it will be in the player that comes, there's the
	// backdrop until it has gone by or arrived
	hole := func(r rect, on bool) [4]int {
		if !on {
			return [4]int{}
		}
		return [4]int{clampI(int(r.x), 0, W), int(r.y), clampI(int(math.Ceil(r.x+r.w)), 0, W), int(math.Ceil(r.y + r.h))}
	}
	seen := h.from // (what its list shows of it)
	seen.y += seen.h * h.hidA[0]
	seen.h *= 1 - h.hidA[0] - h.hidA[1]
	left, comes := hole(seen, true), hole(h.to, h.kind == 'o' && h.known)
	parallelRows(0, u.H, func(ya, yb int) {
		for y := ya; y < yb; y++ {
			part := func(a, b int) {
				for a < b {
					from, to, end := was, new_, b
					for i, q := range [2][4]int{left, comes} {
						switch {
						case y < q[1] || y >= q[3] || a >= q[2] || y < top || y >= bt:
						case a < q[0]:
							end = min(end, q[0])
						default:
							if end = min(end, q[2]); i == 0 {
								from = bg
							} else {
								to = bg
							}
						}
					}
					i, j := y*W+a, y*W+end
					switch a = end; {
					case y < top || y >= bt:
						mixRow(dst[i:j], from[i:j], to[i:j], head)
					case in == 0:
						mixRow(dst[i:j], from[i:j], bg[i:j], out)
					case out >= 256:
						mixRow(dst[i:j], bg[i:j], to[i:j], in)
					default:
						mixRow(dst[i:j], from[i:j], bg[i:j], out)
						mixRow(dst[i:j], dst[i:j], to[i:j], in)
					}
				}
			}
			if y >= cy0 && y < cy1 {
				part(0, cx0)
				part(cx1, W)
			} else {
				part(0, W)
			}
		}
	})
	// the picture, over both; what the player shows by itself takes over in it
	win.resetClip()
	dt := math.Max(u.dt, .001)
	vx, vy := (r.cx()-h.was.cx())/dt*shutter18, (r.cy()-h.was.cy())/dt*shutter18
	h.was = r
	u.heroPicture(win, h.sized(r.w, math.Min(math.Abs(vx), 60*u.s)*float64(h.pic.w)/r.w, math.Min(math.Abs(vy), 60*u.s)*float64(h.pic.h)/r.h), r, show, rad, alpha)
	if h.kind == 'o' && h.live >= 0 {
		if k := smooth5(clampF((u.t-h.live)/.14, 0, 1)); k > .004 {
			if p := cutPiece18(u.back, h.to, h.cut); p != nil {
				h.cut = p.px
				u.heroPicture(win, p, r, show, rad, k)
			}
		}
	}
	return true
}

func pix488(px []uint32) []byte {
	if len(px) == 0 {
		return nil
	}
	return unsafe.Slice((*byte)(unsafe.Pointer(&px[0])), 4*len(px))
}

// sized: the picture for showing it w wide, blurred along its way by bx or by of its own pixels: from a half or a quarter of its size where
// that's all that shows
func (h *hero18) sized(w, bx, by float64) *glassPiece {
	p := &h.pic
	for i := range h.half {
		b := math.Max(bx, by)
		if p.w < 64 || float64(p.w) < w*1.9 && (b < 9 || float64(p.w) < w*.7) {
			break
		}
		q := &h.half[i]
		if q.w == 0 {
			var s softPic
			shrink2(px488(p.px, 0, p.w*p.h), p.w, p.h, &s)
			*q = glassPiece{w: s.w, h: s.h, px: pix488(s.px)}
		}
		p, bx, by = q, bx/2, by/2
	}
	if math.Max(bx, by) < 1.02 {
		return p
	}
	if len(h.soft) != len(p.px) {
		h.soft = make([]byte, len(p.px))
	}
	q := &glassPiece{w: p.w, h: p.h, px: h.soft}
	src, dst := px488(p.px, 0, p.w*p.h), px488(q.px, 0, p.w*p.h)
	if by >= bx {
		boxCols(dst, src, p.w, 0, 0, p.w, p.h, by)
		return q
	}
	parallelRows(0, p.h, func(a, b int) {
		for y := a; y < b; y++ {
			boxRowIn18(dst[y*p.w:(y+1)*p.w], src[y*p.w:(y+1)*p.w], bx)
		}
	})
	return q
}

// heroPicture: p drawn over r, as much of it as shows, its corners rounded, at opacity a
func (u *UI) heroPicture(win *mCanvas, p *glassPiece, r, show rect, rad, a float64) {
	if a <= .004 {
		return
	}
	oc := win.clip
	defer func() { win.clip = oc }()
	cut := func(r rect) {
		win.setClip(math.Max(r.x, float64(oc[0])), math.Max(r.y, float64(oc[1])), math.Min(r.x+r.w, float64(oc[2])), math.Min(r.y+r.h, float64(oc[3])))
	}
	if cut(show); win.clip[2] <= win.clip[0] || win.clip[3] <= win.clip[1] {
		return
	}
	x0, y0, x1, y1 := max(0, int(math.Floor(r.x))), max(win.clip[1], int(math.Floor(r.y))), min(win.W, int(math.Ceil(r.x+r.w))), min(win.clip[3], int(math.Ceil(r.y+r.h)))
	n := int(math.Ceil(rad))
	type spot struct {
		o int
		c uint32
		k uint32
	}
	var corners []spot // (what was there, put back round the corner)
	for y := y0; y < y1; y++ {
		if y == y0+n && y1-n > y {
			y = y1 - n
		}
		row := px488(win.Pix, y*win.W*4, win.W)
		dy := math.Max(rad-(float64(y)+.5-r.y), rad-(r.y+r.h-float64(y)-.5))
		for i := 0; i < 2*n; i++ {
			x := x0 + i
			if i >= n {
				x = x1 - 2*n + i
			}
			if x < x0 || x >= x1 {
				continue
			}
			dx := math.Max(rad-(float64(x)+.5-r.x), rad-(r.x+r.w-float64(x)-.5))
			if dx > 0 && dy > 0 {
				if k := clampF(rad+.5-math.Hypot(dx, dy), 0, 1); k < 1 {
					corners = append(corners, spot{y*win.W + x, row[x], ga256(1 - k)})
				}
			}
		}
	}
	q := r // (another shape than the picture's, a recording without its black bars: its middle, never stretched)
	if k := math.Max(r.w/float64(p.w), r.h/float64(p.h)); math.Abs(r.w*float64(p.h)/(r.h*float64(p.w))-1) > .015 {
		q.w, q.h = k*float64(p.w), k*float64(p.h)
		q.x, q.y = r.cx()-q.w/2, r.cy()-q.h/2
		cut(clipRect(r, show))
	}
	blitScaledFast(win, p, q.x, q.y, q.w, q.h, a)
	px := px488(win.Pix, 0, win.W*win.H)
	for _, s := range corners {
		px[s.o] = mix32(px[s.o], s.c, s.k)
	}
}

// heroSlide: the next clip comes in from its side as the last one goes out the other
func (u *UI) heroSlide(win *mCanvas, t float64) {
	h := u.hero
	e := glide18(t)
	W := u.W
	copy(win.Pix, u.back.Pix)
	b := clipRect(rect{math.Floor(h.box.x), math.Floor(h.box.y), math.Ceil(h.box.w), math.Ceil(h.box.h)}, rect{0, 0, float64(u.W), float64(u.H)})
	x0, y0, x1, y1 := int(b.x), int(b.y), int(b.x+b.w), int(b.y+b.h)
	n := x1 - x0
	if n < 8 || y1-y0 < 8 {
		return
	}
	far := b.w * .55
	speed := far * 3.4 * math.Pow(1-t, 2.4) / (heroStepMs / 1000 * speedOf(u.set.Glass.Motion))
	blur := math.Min(speed*shutter18, 120*u.s)
	out, in := -h.dir*far*e, h.dir*far*(1-e)
	aOut, aIn := ga256(1-smooth5(clampF(t*1.8, 0, 1))), ga256(smooth5(clampF(t*2.2, 0, 1)))
	fr, to := h.from, h.to
	swEach(W, y0, y1, func(y int, s *[4][]uint32) {
		d := px488(win.Pix, (y*W+x0)*4, n)
		copy(s[3][:n], px488(u.back.Pix, (y*W+x0)*4, n)) // (the new picture, before the row's cleared)
		copy(d, px488(u.bg, (y*W+x0)*4, n))
		row := func(src []uint32, r rect, at float64, ga uint32) {
			if float64(y)+.5 < r.y || float64(y)+.5 > r.y+r.h || ga == 0 {
				return
			}
			l := s[0][:n]
			clear(l)
			a, z := clampI(int(math.Round(r.x))-x0, 0, n), clampI(int(math.Round(r.x+r.w))-x0, 0, n)
			for i := a; i < z; i++ {
				l[i] = src[i] | 0xFF000000
			}
			q := s[1][:n]
			boxRow(q, l, -at, math.Max(1.001, blur))
			overRow(d, q, ga)
		}
		if y < h.pic.h && x1 <= h.pic.w { // (the old one: a picture of the whole window's size)
			row(px488(h.pic.px, (y*h.pic.w+x0)*4, n), fr, out, aOut)
		}
		if h.known {
			row(s[3][:n], to, in, aIn)
		}
	})
}

// cutPiece18: a part of the page as a picture of its own (into buf where that's big enough)
func cutPiece18(c *mCanvas, r rect, buf ...[]byte) *glassPiece {
	x0, y0, x1, y1 := max(0, int(math.Round(r.x))), max(0, int(math.Round(r.y))), min(c.W, int(math.Round(r.x+r.w))), min(c.H, int(math.Round(r.y+r.h)))
	if x1-x0 < 2 || y1-y0 < 2 {
		return nil
	}
	p, n := &glassPiece{w: x1 - x0, h: y1 - y0}, (x1-x0)*(y1-y0)*4
	if len(buf) > 0 && cap(buf[0]) >= n {
		p.px = buf[0][:n]
	} else {
		p.px = make([]byte, n)
	}
	for y := y0; y < y1; y++ {
		copy(p.px[(y-y0)*p.w*4:], c.Pix[(y*c.W+x0)*4:(y*c.W+x1)*4])
	}
	return p
}

// boxRowIn18: a row blurred by w along itself, its ends going on past it (boxRow has nothing there)
func boxRowIn18(dst, src []uint32, w float64) {
	n, pad := len(src), int(math.Ceil(w/2))+1
	l := make([]uint32, n+2*pad)
	copy(l[pad:], src)
	for i := 0; i < pad; i++ {
		l[i], l[pad+n+i] = src[0], src[n-1]
	}
	q := make([]uint32, n+2*pad)
	boxRow(q, l, 0, w)
	copy(dst, q[pad:pad+n])
}

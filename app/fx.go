package main

// effects: colour remaps per theme, the click ripple (the ripple that starts where you
// click), IntroRipple (the window's entrance), PageCascadeIntro / (a page's cards rising into place)
// and the GlassMenu open / close.

import (
	"math"
	"unsafe"
)

// ---- colours: Clipper draws in Liquid Blue's colours and each theme remaps the ones it changes
type remapC struct {
	c mCol
	k float64
}

var themeRemap = map[string]map[[3]int]remapC{}
var themeFlash = map[string][2]any{}

func init() {
	rm := func(theme string, kv ...any) {
		m := map[[3]int]remapC{}
		for i := 0; i+2 < len(kv); i += 3 {
			k := kv[i].([3]int)
			v := kv[i+1].([3]int)
			m[k] = remapC{c8(v[0], v[1], v[2], 255), kv[i+2].(float64)}
		}
		themeRemap[theme] = m
	}
	type t3 = [3]int
	rm("minimal_light", t3{160, 192, 255}, t3{139, 124, 246}, 1.0, t3{150, 200, 255}, t3{139, 124, 246}, 1.0, t3{205, 188, 255}, t3{176, 132, 236}, 1.0,
		t3{170, 200, 255}, t3{124, 108, 242}, 0.9, t3{16, 19, 42}, t3{250, 246, 253}, 1.0, t3{150, 185, 255}, t3{176, 150, 245}, 1.0,
		t3{190, 212, 255}, t3{196, 170, 250}, 1.0, t3{34, 40, 68}, t3{255, 255, 255}, 1.0)
	rm("minimal_dark", t3{160, 192, 255}, t3{182, 166, 255}, 1.0, t3{150, 200, 255}, t3{182, 166, 255}, 1.0, t3{205, 188, 255}, t3{241, 160, 210}, 1.0,
		t3{170, 200, 255}, t3{176, 160, 255}, 1.0, t3{16, 19, 42}, t3{24, 26, 62}, 1.0, t3{150, 185, 255}, t3{180, 160, 250}, 1.0,
		t3{190, 212, 255}, t3{210, 190, 255}, 1.0, t3{34, 40, 68}, t3{40, 44, 96}, 1.0)
	rm("blush_glass", t3{160, 192, 255}, t3{255, 255, 255}, 1.0, t3{150, 200, 255}, t3{255, 255, 255}, 1.0, t3{205, 188, 255}, t3{245, 191, 157}, 1.0,
		t3{170, 200, 255}, t3{255, 255, 255}, 1.0, t3{16, 19, 42}, t3{246, 160, 160}, 1.0, t3{150, 185, 255}, t3{255, 255, 255}, 1.0,
		t3{190, 212, 255}, t3{251, 204, 163}, 1.0, t3{34, 40, 68}, t3{252, 226, 226}, 1.0)
	rm("minimalist_red", t3{160, 192, 255}, t3{232, 71, 59}, 1.0, t3{150, 200, 255}, t3{232, 71, 59}, 1.0, t3{205, 188, 255}, t3{255, 196, 188}, 1.0,
		t3{170, 200, 255}, t3{232, 71, 59}, 1.0, t3{16, 19, 42}, t3{16, 6, 5}, 1.0, t3{150, 185, 255}, t3{232, 71, 59}, 1.0,
		t3{190, 212, 255}, t3{255, 196, 188}, 1.0, t3{34, 40, 68}, t3{28, 12, 11}, 1.0)
	rm("charcoal_orange", t3{160, 192, 255}, t3{255, 176, 64}, 1.0, t3{150, 200, 255}, t3{255, 176, 64}, 1.0, t3{205, 188, 255}, t3{255, 214, 153}, 1.0,
		t3{170, 200, 255}, t3{255, 176, 64}, 1.0, t3{16, 19, 42}, t3{64, 70, 79}, 1.0, t3{150, 185, 255}, t3{255, 176, 64}, 1.0,
		t3{190, 212, 255}, t3{255, 214, 153}, 1.0, t3{34, 40, 68}, t3{38, 38, 40}, 1.0)
	rm("prism_glow", t3{160, 192, 255}, t3{255, 211, 239}, 1.0, t3{150, 200, 255}, t3{159, 216, 255}, 1.0, t3{205, 188, 255}, t3{201, 168, 255}, 1.0,
		t3{170, 200, 255}, t3{255, 255, 255}, 1.0, t3{16, 19, 42}, t3{70, 58, 92}, 1.0, t3{150, 185, 255}, t3{159, 216, 255}, 1.0,
		t3{190, 212, 255}, t3{240, 232, 255}, 1.0, t3{34, 40, 68}, t3{80, 68, 104}, 1.0)
	rm("amoled_dark", t3{160, 192, 255}, t3{142, 162, 255}, 1.0, t3{150, 200, 255}, t3{142, 162, 255}, 1.0, t3{205, 188, 255}, t3{201, 184, 255}, 1.0,
		t3{170, 200, 255}, t3{170, 185, 255}, 1.0, t3{16, 19, 42}, t3{0, 0, 0}, 1.0, t3{150, 185, 255}, t3{142, 162, 255}, 1.0,
		t3{190, 212, 255}, t3{200, 208, 255}, 1.0, t3{34, 40, 68}, t3{14, 14, 16}, 1.0)
	rm("pure_white", t3{160, 192, 255}, t3{47, 107, 255}, 1.0, t3{150, 200, 255}, t3{47, 107, 255}, 1.0, t3{205, 188, 255}, t3{122, 92, 255}, 1.0,
		t3{170, 200, 255}, t3{47, 107, 255}, 0.9, t3{16, 19, 42}, t3{255, 255, 255}, 1.0, t3{150, 185, 255}, t3{90, 140, 255}, 1.0,
		t3{190, 212, 255}, t3{120, 160, 255}, 1.0, t3{34, 40, 68}, t3{255, 255, 255}, 1.0)
	themeFlash["amoled_dark"] = [2]any{c8(255, 255, 255, 255), 0.8}
	themeFlash["pure_white"] = [2]any{c8(47, 107, 255, 255), 0.45}
	themeFlash["liquid_blue"] = [2]any{c8(255, 255, 255, 255), 1.0}
	themeFlash["minimal_light"] = [2]any{c8(124, 108, 242, 255), 0.45}
	themeFlash["minimal_dark"] = [2]any{c8(255, 255, 255, 255), 0.75}
	themeFlash["blush_glass"] = [2]any{c8(255, 255, 255, 255), 1.0}
	themeFlash["minimalist_red"] = [2]any{c8(255, 214, 208, 255), 0.8}
	themeFlash["charcoal_orange"] = [2]any{c8(255, 226, 180, 255), 0.8}
	themeFlash["prism_glow"] = [2]any{c8(255, 255, 255, 255), 1.0}
}

// tc: a Liquid Blue colour (alpha 0..255) in the active theme
func tc(r, g, b int, a float64) mCol {
	if m, ok := themeRemap[T.key][[3]int{r, g, b}]; ok {
		return withA(m.c, clampF(a*m.k, 0, 255)/255)
	}
	switch {
	case r == 150 && g == 230 && b == 195:
		return withA(T.ripple, clampF(a, 0, 255)/255)
	case r == 170 && g == 240 && b == 210:
		return withA(T.glowC, clampF(a*T.glowC.A, 0, 255)/255)
	}
	return c8(r, g, b, int(clampF(a, 0, 255)))
}

// flashC: the bright core of ripples and reveal rings
func flashC(a float64) mCol {
	f, ok := themeFlash[T.key]
	if !ok {
		return withA(c8(255, 255, 255, 255), clampF(a, 0, 255)/255)
	}
	return withA(f[0].(mCol), clampF(a*f[1].(float64), 0, 255)/255)
}

func easeOutCubic(t float64) float64 { t = clampF(t, 0, 1); return 1 - (1-t)*(1-t)*(1-t) }

// over: paint colour b (straight alpha) over a (premultiplied accumulator)
type pm struct{ r, g, b, a float64 }

func (p *pm) over(c mCol) {
	if c.A <= 0 {
		return
	}
	k := 1 - c.A
	p.r = c.R*c.A + p.r*k
	p.g = c.G*c.A + p.g*k
	p.b = c.B*c.A + p.b*k
	p.a = c.A + p.a*k
}
func (p *pm) col() mCol {
	if p.a <= 1e-6 {
		return mCol{}
	}
	return mCol{p.r / p.a, p.g / p.a, p.b / p.a, math.Min(1, p.a)}
}

// grad3: a three-stop gradient value at t (straight colours, as Qt interpolates them)
func grad3(t float64, s0 float64, c0 mCol, s1 float64, c1 mCol, s2 float64, c2 mCol) mCol {
	switch {
	case t <= s0:
		return c0
	case t < s1:
		return mixC(c0, c1, (t-s0)/math.Max(1e-9, s1-s0))
	case t < s2:
		return mixC(c1, c2, (t-s1)/math.Max(1e-9, s2-s1))
	}
	return c2
}

// ringCov: how much of a ring of radius r and pen width w covers a pixel at distance d
func ringCov(d, r, w float64) float64 { return clampF(w/2-math.Abs(d-r)+.5, 0, 1) }

// ---- ClickFX: every press sends a ripple from where it landed across the element (950 ms): a soft radial wash,
// a bright gradient ring that thins as it grows, a second lavender ring a little later, and a quick flash at
// the press. glow() is (1 - t)^2 of the newest: buttons and switches light up with it.
type fxRipple struct{ x, y, t0 float64 }
type clickFx struct {
	rs  []fxRipple
	dur float64 // seconds
}

func (u *UI) fxOf(id string, ms float64) *clickFx {
	f := u.fxs[id]
	if f == nil {
		f = &clickFx{dur: ms / 1000}
		u.fxs[id] = f
	}
	f.dur = ms / 1000
	return f
}

func (f *clickFx) trigger(x, y, now float64) { f.rs = append(f.rs, fxRipple{x, y, now}) }

// live: drops finished ripples; true while one is playing
func (f *clickFx) live(u *UI) bool {
	d := f.dur * speedOf(u.set.Glass.Motion)
	n := f.rs[:0]
	for _, r := range f.rs {
		if u.t-r.t0 < d {
			n = append(n, r)
		}
	}
	f.rs = n
	if len(n) > 0 {
		u.busy = true
	}
	return len(n) > 0
}

func (f *clickFx) progress(u *UI, r fxRipple) float64 {
	d := math.Max(1e-6, f.dur*speedOf(u.set.Glass.Motion))
	return clampF((u.t-r.t0)/d, 0, 1)
}

func (f *clickFx) glow(u *UI) float64 {
	g := 0.0
	for _, r := range f.rs {
		t := f.progress(u, r)
		g = math.Max(g, (1-t)*(1-t))
	}
	return g
}

// hash: for the dirty tracking (changes every frame while a ripple plays)
func (f *clickFx) hash(u *UI, h *hasher) {
	for _, r := range f.rs {
		h.f(f.progress(u, r)*1000, r.x, r.y)
	}
}

// paint: the ripples, clipped to shape (bounds: its box); col is the element's ripple colour (already themed)
func (f *clickFx) paint(u *UI, c *mCanvas, shape [][]mPt, b rect, col mCol) {
	if c.NoDraw || len(f.rs) == 0 {
		return
	}
	s := u.s
	type rp struct {
		ox, oy, t, e, env, rad, ringR, pw, reach2 float64
		t2, env2, r2                              float64
		tf, fr                                    float64
		f150, f235, f110, fFlash, f0              mCol
	}
	var ps []rp
	for _, r := range f.rs {
		t := f.progress(u, r)
		if t >= 1 {
			continue
		}
		reach := 0.0
		for _, p := range [][2]float64{{b.x, b.y}, {b.x + b.w, b.y}, {b.x, b.y + b.h}, {b.x + b.w, b.y + b.h}} {
			reach = math.Max(reach, math.Hypot(r.x-p[0], r.y-p[1]))
		}
		e := easeOutCubic(t)
		q := rp{ox: r.x, oy: r.y, t: t, e: e, env: math.Pow(1-t, 1.6)}
		q.rad = 6*s + e*reach*1.08
		q.ringR = q.rad * .94
		q.pw = (0.8 + 3.0*(1-e)) * s
		q.t2 = math.Max(0, (t-.14)/.86)
		if q.t2 > 0 {
			e2 := easeOutCubic(q.t2)
			q.env2 = (1 - q.t2) * (1 - q.t2) * .65
			q.r2 = 4*s + e2*reach*.82
		}
		q.tf = math.Min(1, t/.30)
		q.fr = 5*s + q.tf*18*s
		q.f150, q.f235, q.f110 = flashC(150*q.env), flashC(235*q.env), flashC(110*q.env)
		q.fFlash, q.f0 = flashC(230*(1-q.tf)*(1-q.tf)), flashC(0)
		extent := math.Max(q.rad, q.ringR+q.pw)
		if q.t2 > 0 {
			extent = math.Max(extent, q.r2+2*s)
		}
		q.reach2 = extent * extent
		ps = append(ps, q)
	}
	if len(ps) == 0 {
		return
	}
	lav := tc(205, 188, 255, 255)
	c.fill(shape, fnPaint(func(x, y float64) mCol {
		var acc pm
		for i := range ps {
			q := &ps[i]
			dx, dy := x-q.ox, y-q.oy
			if dx*dx+dy*dy > q.reach2 {
				continue
			}
			d := math.Sqrt(dx*dx + dy*dy)
			if d < q.rad { // the wash: flash at the middle, the colour by 45%, gone at the edge
				acc.over(grad3(d/q.rad, 0, q.f150, .45, withA(col, 95*q.env/255*col.A), 1, withA(col, 0)))
			}
			if cv := ringCov(d, q.ringR, q.pw); cv > 0 { // the bright ring (a diagonal gradient along it)
				lt := clampF((dx+q.ringR+dy+q.ringR)/(4*q.ringR), 0, 1)
				rc := grad3(lt, 0, q.f235, .5, withA(col, 60*q.env/255*col.A), 1, q.f110)
				rc.A *= cv
				acc.over(rc)
			}
			if q.t2 > 0 {
				if cv := ringCov(d, q.r2, 1.4*s); cv > 0 {
					acc.over(withA(lav, lav.A*150*q.env2/255*cv))
				}
			}
			if q.tf < 1 && d < q.fr {
				acc.over(grad3(d/q.fr, 0, q.fFlash, 1, q.f0, 2, q.f0))
			}
		}
		return acc.col()
	}))
}

// ---- IntroRipple: the window's entrance (1350 ms). From the pointer, a veil in the theme's deep colour opens
// out across the window with a soft lit edge, four rings ride the edge, and a flash marks where it began.
type introFx struct {
	t0, ox, oy float64
	ready      bool    // the page behind is drawn (its glass and cards built): the ripple's clock runs from then
	w0         float64 // when it started waiting
}

func (u *UI) startIntro(x, y float64) {
	if speedOf(u.set.Glass.Motion) <= .001 {
		return
	}
	u.intro = &introFx{t0: u.t, ox: x, oy: y, w0: u.t}
	u.busy = true
}

func (u *UI) composeIntro(win *mCanvas) bool {
	p := u.intro
	// the first frames build the page (glass, cards, the engine's first state): the ripple waits on its first frame - the
	// window veiled - until that's done (at most 1.2 s), then runs at full frame rate from the start
	if !p.ready {
		up, _ := u.eng.st.Up()
		if (u.frameNo >= 3 && len(u.redo) == 0 && up && u.dt < .025) || u.t-p.w0 > 1.2 {
			p.ready, p.t0 = true, u.t
		} else {
			p.t0 = u.t
		}
	}
	t := (u.t - p.t0) / (1.35 * speedOf(u.set.Glass.Motion))
	if t >= 1 {
		u.intro = nil
		return false
	}
	W, H := u.W, u.H
	if len(win.Pix) != len(u.back.Pix) {
		return false
	}
	copy(win.Pix, u.back.Pix)
	s := u.s
	o := mPt{clampF(p.ox, 0, float64(W)), clampF(p.oy, 0, float64(H))}
	reach := 0.0
	for _, c := range [][2]float64{{0, 0}, {float64(W), 0}, {0, float64(H)}, {float64(W), float64(H)}} {
		reach = math.Max(reach, math.Hypot(o.X-c[0], o.Y-c[1]))
	}
	e := 1 - math.Pow(1-t, 2.6)
	R := 8*s + e*reach*1.25
	feather := (110 + 160*e) * s
	inner := math.Max(0, R-feather)
	fade := 1.0
	if t >= .8 {
		fade = math.Max(0, (1-t)/.2)
	}
	va := 238 * fade
	env := math.Pow(1-t, 1.1)
	veil := tc(16, 19, 42, va)
	sh0, sh1 := tc(150, 185, 255, 0), tc(190, 212, 255, 90*env)
	R50 := R + 50*s
	in2, out2 := inner*inner, R50*R50
	vA := uint32(veil.A * 256)
	vpk := uint32(veil.B) | uint32(veil.G)<<8 | uint32(veil.R)<<16 | 0xFF000000
	parallelRows(0, H, func(y0, y1 int) {
		for y := y0; y < y1; y++ {
			row := unsafe.Slice((*uint32)(unsafe.Pointer(&win.Pix[y*W*4])), W)
			dy := float64(y) + .5 - o.Y
			for x := 0; x < W; x++ {
				dx := float64(x) + .5 - o.X
				d2 := dx*dx + dy*dy
				if d2 <= in2 {
					continue
				}
				if d2 >= out2 && d2 >= R*R { // fully veiled: one colour at one alpha
					if vA != 0 {
						row[x] = mix32(row[x], vpk, vA)
					}
					continue
				}
				d := math.Sqrt(d2)
				var acc pm
				if d > inner { // the veil: clear inside, the deep colour from inner out to R
					a := 1.0
					if d < R {
						a = (d - inner) / math.Max(1e-6, R-inner)
					}
					acc.over(withA(veil, veil.A*a))
				}
				if d < R50 && d > R-70*s { // the lit edge
					st := (R - 70*s) / R50
					acc.over(grad3(d/R50, st, sh0, R/R50, sh1, 1, withA(sh0, 0)))
				}
				col := acc.col()
				if col.A <= 0 {
					continue
				}
				k := col.A
				px := row[x]
				b0, g0, r0 := float64(px&255), float64(px>>8&255), float64(px>>16&255)
				row[x] = uint32(b0+(col.B-b0)*k) | uint32(g0+(col.G-g0)*k)<<8 | uint32(r0+(col.R-r0)*k)<<16 | 0xFF000000
			}
		}
	})
	win.resetClip()
	// the rings on the edge, and the flash where it started
	for _, rg := range [][3]float64{{1.0, 235, 3.2*(1-e) + 1.2}, {0.80, 150, 2.0}, {0.60, 90, 1.4}, {0.42, 55, 1.0}} {
		rr := R * rg[0]
		if rr < 2*s {
			continue
		}
		ca := rg[1]
		x0, y0 := o.X-rr, o.Y-rr
		c0, c1, c2 := flashC(ca*env), tc(160, 192, 255, ca*.3*env), tc(205, 188, 255, ca*.5*env)
		win.outline(circlePoly(o.X, o.Y, rr), true, rg[2]*s, false, fnPaint(func(x, y float64) mCol {
			return grad3(((x-x0)+(y-y0))/(4*rr), 0, c0, .5, c1, 1, c2)
		}))
	}
	if t < .25 {
		tf := t / .25
		fr := (10 + tf*46) * s
		k := (1 - tf) * (1 - tf)
		win.fill([][]mPt{circlePoly(o.X, o.Y, fr)}, radial(o, fr, flashC(230*k), flashC(0)))
	}
	return true
}

// ---- PageCascadeIntro /: when a page opens, its cards (and a list's rows, one by one) rise 22 px
// into place and fade in, each a little after the one before (32 ms apart, 70 ms on Recording; 420 ms each).
// Whatever isn't a card fades in with the first.
type piece struct {
	r     rect
	order int
}

// Capture the empty list panel before any row paints. Its tint and
// texture must remain behind delayed rows throughout the page cascade.
func (u *UI) capturePanel(c *mCanvas, r rect) {
	if !u.pieceRec || u.warming || u.pfx == nil || c.NoDraw {
		return
	}
	x, y := max(0, int(r.x)), max(0, int(r.y))
	w, h := min(c.W, int(math.Ceil(r.x+r.w)))-x, min(c.H, int(math.Ceil(r.y+r.h)))-y
	if w <= 0 || h <= 0 {
		return
	}
	b := &glassPiece{x, y, w, h, make([]byte, w*h*4)}
	for row := 0; row < h; row++ {
		off := ((y+row)*c.W + x) * 4
		copy(b.px[row*w*4:], c.Pix[off:off+w*4])
	}
	u.pfx.panel = b
}

type pageIntro struct {
	panel   *glassPiece
	t0      float64
	stagger float64 // ms
	pieces  []piece
	mask    []byte // 1 where a piece is
	top, bt int    // the page's rows (the header and footer stay live)
	total   float64
}

const cascadeCardMs, cascadeRise = 420.0, 22.0

// piece: one part of the page that rises on its own (recorded while a page's first frame is painted)
func (u *UI) piece(c *mCanvas, r rect) {
	if !u.pieceRec || u.noPiece > 0 || u.warming || c.NoDraw {
		return
	}
	// with the glass's rim light, outline and the edge of its shadow, which lie just outside the box (left out,
	// they showed before the card came in)
	m := 6 * u.s
	r = rect{r.x - m, r.y - m, r.w + 2*m, r.h + 2*m}
	x0, y0 := math.Max(r.x, float64(c.clip[0])), math.Max(r.y, float64(c.clip[1]))
	x1, y1 := math.Min(r.x+r.w, float64(c.clip[2])), math.Min(r.y+r.h, float64(c.clip[3]))
	if x1-x0 < 2 || y1-y0 < 2 {
		return
	}
	u.pieces = append(u.pieces, piece{rect{x0, y0, x1 - x0, y1 - y0}, len(u.pieces)})
}

func (u *UI) startPageFx() {
	if speedOf(u.set.Glass.Motion) <= .001 || !u.set.Glass.Zoom || u.win == nil {
		u.pfx = nil
		return
	}
	u.pfx = &pageIntro{t0: -1}
	u.pieceRec = true
	u.pieces = nil
	u.full = true
}

// beginPageFx: called once the new page's first frame is painted (its pieces are known)
func (u *UI) beginPageFx() {
	p := u.pfx
	u.pieceRec = false
	p.pieces = u.pieces
	u.pieces = nil
	p.stagger = 32
	if u.page == pageRecording {
		p.stagger = 70
	}
	p.top, p.bt = int(60*u.s), u.H
	// A hidden footer gives the preview these rows. Fade them with the page.
	if u.statusVisible() {
		p.bt -= int(30 * u.s)
	}
	p.t0 = u.t
	W := u.W
	if cap(p.mask) >= W*u.H {
		p.mask = p.mask[:W*u.H]
		clear(p.mask)
	} else {
		p.mask = make([]byte, W*u.H)
	}
	last := 0
	for _, pc := range p.pieces {
		x0, y0 := max(0, int(pc.r.x)), max(p.top, int(pc.r.y))
		x1, y1 := min(W, int(math.Ceil(pc.r.x+pc.r.w))), min(p.bt, int(math.Ceil(pc.r.y+pc.r.h)))
		for y := y0; y < y1; y++ {
			m := p.mask[y*W+x0 : y*W+max(x0, x1)]
			for i := range m {
				m[i] = 1
			}
		}
		last = max(last, pc.order)
	}
	p.total = float64(last)*p.stagger + cascadeCardMs
}

func (u *UI) composePage(win *mCanvas) {
	p := u.pfx
	if p.t0 < 0 {
		u.beginPageFx()
	}
	k := speedOf(u.set.Glass.Motion)
	el := (u.t - p.t0) * 1000 / math.Max(k, 1e-6)
	if el >= p.total || len(u.bg) != len(u.back.Pix) {
		u.pfx = nil
		copy(win.Pix, u.back.Pix)
		return
	}
	W, H := u.W, u.H
	back, bg, out := u.back.Pix, u.bg, win.Pix
	copy(out[:p.top*W*4], back[:p.top*W*4]) // the header and footer are live
	copy(out[p.bt*W*4:], back[p.bt*W*4:])
	eRest := easeOutCubic(el / cascadeCardMs)
	kr := uint32(eRest * 256)
	parallelRows(p.top, p.bt, func(y0, y1 int) {
		for y := y0; y < y1; y++ {
			o := y * W
			src := unsafe.Slice((*uint32)(unsafe.Pointer(&back[o*4])), W)
			bk := unsafe.Slice((*uint32)(unsafe.Pointer(&bg[o*4])), W)
			d := unsafe.Slice((*uint32)(unsafe.Pointer(&out[o*4])), W)
			m := p.mask[o : o+W]
			copy(d, bk)
			if b := p.panel; b != nil && y >= b.y0 && y < b.y0+b.h {
				pix := unsafe.Slice((*uint32)(unsafe.Pointer(&b.px[(y-b.y0)*b.w*4])), b.w)
				for j, v := range pix {
					x := b.x0 + j
					if m[x] != 0 {
						d[x] = mix32(bk[x], v, kr)
					}
				}
			}
			for x := 0; x < W; x++ {
				if m[x] == 0 {
					d[x] = mix32(bk[x], src[x], kr)
				}
			}
		}
	})
	s := u.s
	for _, pc := range p.pieces {
		t := (el - float64(pc.order)*p.stagger) / cascadeCardMs
		if t <= 0 {
			continue
		}
		e := easeOutCubic(t)
		dy := int(math.Round((1 - e) * cascadeRise * s))
		ka := uint32(e * 256)
		x0, x1 := max(0, int(pc.r.x)), min(W, int(math.Ceil(pc.r.x+pc.r.w)))
		sy0, sy1 := max(p.top, int(pc.r.y)), min(p.bt, int(math.Ceil(pc.r.y+pc.r.h)))
		if x1 <= x0 {
			continue
		}
		for sy := sy0; sy < sy1; sy++ {
			y := sy + dy
			if b := p.panel; b != nil && x0 >= b.x0 && x1 <= b.x0+b.w && sy0 >= b.y0 && sy1 <= b.y0+b.h && y >= b.y0+b.h {
				break
			}
			if y < p.top || y >= p.bt {
				continue
			}
			src := unsafe.Slice((*uint32)(unsafe.Pointer(&back[(sy*W+x0)*4])), x1-x0)
			d := unsafe.Slice((*uint32)(unsafe.Pointer(&out[(y*W+x0)*4])), x1-x0)
			if ka >= 256 {
				copy(d, src)
				continue
			}
			for i := range d {
				d[i] = mix32(d[i], src[i], ka)
			}
		}
	}
	_ = H
}

// mix32: a -> b by k/256, two channels at a time
func mix32(a, b, k uint32) uint32 {
	ki := 256 - k
	rb := ((a&0x00FF00FF)*ki + (b&0x00FF00FF)*k) >> 8 & 0x00FF00FF
	ga := ((a>>8&0x00FF00FF)*ki + (b>>8&0x00FF00FF)*k) & 0xFF00FF00
	return rb | ga
}

// fadeText: when the text changes the new text fades in over 340 ms (OutCubic)
func (u *UI) fadeText(id, text string) float64 {
	if u.strs["fl:"+id] != text {
		if u.rec {
			if _, seen := u.strs["fl:"+id]; seen {
				u.anim["fl#"+id] = u.t
			} else {
				u.anim["fl#"+id] = -1e9
			}
			u.strs["fl:"+id] = text
		}
	}
	t := (u.t - u.anim["fl#"+id]) / math.Max(1e-6, .34*speedOf(u.set.Glass.Motion))
	if t < 1 {
		u.busy = true
	}
	return easeOutCubic(t)
}

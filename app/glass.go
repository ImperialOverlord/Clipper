package main

// Liquid glass: GPU-assisted frost with SIMD fallback, a lens shader
// (GL_FS_GLASS: a rounded box whose rim bends what's behind it towards the edge, (1 - depth/band)^2.2, with the
// three colours bent slightly apart, the sharp picture along the rim fading into the frost inside, saturation and
// brightness), its CSS material on top (GLASS_BG: pointer light, gloss, tint) and its rim light (RIM) and drop
// shadow (DROP). The settings are in Themes > Liquid glass.
//
// What's behind a piece of glass is whatever has already been drawn there in this frame, read straight from the
// frame, so glass over a card, a list or a video bends and frosts that. A finished piece is cached until what's
// behind it, its size or the settings change, so a still window costs nothing.

import (
	"math"
	"sync/atomic"
	"time"
)

// GlassSettings: the defaults, all of them (Themes > Liquid glass).
type GlassSettings struct {
	Blur         float64 `json:"blur"`         // px of blur in the backdrop
	Dim          float64 `json:"dim"`          // extra darkening of the backdrop (0-1)
	Tint         string  `json:"tint"`         // tint laid over the backdrop
	TintAmt      float64 `json:"tintAmt"`      // how strong that tint is (0-1)
	Glass        float64 `json:"glass"`        // panel opacity (0-1)
	Grain        float64 `json:"grain"`        // film grain over the backdrop (0-0.15)
	AccentAuto   bool    `json:"accentAuto"`   // accent from the theme
	AccentCustom string  `json:"accentCustom"` // else this one
	Clarity      float64 `json:"clarity"`      // -1 clearer ... 0 default ... +1 more tinted
	GlassBlur    float64 `json:"glassBlur"`    // how much glass blurs what's behind it (px)
	Specular     bool    `json:"specular"`     // rim light and gloss
	Highlights   float64 `json:"highlights"`   // their strength 0..2
	Refraction   float64 `json:"refraction"`   // how much the rim bends what's behind 0..2
	Zoom         bool    `json:"zoom"`         // zoom transitions (page changes, views opening)
	InlineBar    bool    `json:"inlineBar"`    // the live view's progress bar inside the view instead of under it
	Motion       float64 `json:"motion"`       // animation speed -1 instant ... 0 normal ... +1 twice as long
	Wallpaper    string  `json:"wallpaper"`    // an image of your own behind everything ("" none)
}

// the defaults: clear glass (-90), a light 2 px blur, the highlights and refraction, 20% panels
func defaultGlass() GlassSettings {
	return GlassSettings{Blur: 0, Dim: 0, Tint: "#ffffff", TintAmt: 0, Glass: 0, Grain: 0, AccentAuto: true, AccentCustom: "#ffffff",
		Clarity: -0.9, GlassBlur: 2, Specular: true, Highlights: 0, Refraction: 1, Zoom: true, InlineBar: true, Motion: 0}
}

// speedOf: the motion setting -> a duration multiplier (0 instant, 1 normal, 2 twice as long)
func speedOf(m float64) float64 {
	if m <= -0.99 {
		return 0
	}
	if m < 0 {
		return 1 + m
	}
	return 1 + m
}

// glassVars: the glassVars() - what the clarity slider does to the material
type glassVars struct {
	fill, deep, fillA, float, sat float64
	gt                            mCol // glass tint colour (the accent as coloured glass) and its strength in A
	hl, lensK, blur, ca           float64
	specTop, specDiag, specBot    float64
	specGlow, specCaustic         float64
}

func (g GlassSettings) vars(accent mCol) glassVars {
	c := clampF(g.Clarity, -1, 1)
	t := (c + 1) / 2
	var v glassVars
	if c < 0 {
		v.fill = 0.09 + c*0.06
	} else {
		v.fill = 0.09 + c*0.02
	}
	if c > 0 {
		v.deep = c * 0.62
	}
	v.fillA = 0.2 + 0.66*t
	v.float = math.Min(0.95, v.fillA*0.8+0.3)
	v.sat = (150 + 50*(1-t)) / 100
	m := math.Min(accent.R, math.Min(accent.G, accent.B)) / 255
	a := 1 - m
	if a >= 0.004 {
		v.gt = mCol{clampF((accent.R-m*255)/a, 0, 255), clampF((accent.G-m*255)/a, 0, 255), clampF((accent.B-m*255)/a, 0, 255), a}
	}
	if g.Specular {
		v.hl = clampF(g.Highlights, 0, 2)
	}
	w := func(x float64) float64 { return math.Min(1, x*v.hl) }
	v.specTop, v.specDiag, v.specBot, v.specGlow, v.specCaustic = w(0.44), w(0.16), w(0.10), w(0.22), w(0.08)
	v.lensK = clampF(g.Refraction, 0, 2)
	v.blur = math.Max(0, g.GlassBlur)
	v.ca = 0.06 * math.Min(1, v.lensK)
	return v
}

// ---- the shader's maths (soft corners, so the bend never shows a crease)
func splus(x, w float64) float64 { return math.Max(x, 0) + w*math.Log1p(math.Exp(-math.Abs(x)/w)) }
func smax2(a, b, w float64) float64 {
	m := math.Max(a, b)
	return m + w*math.Log(math.Exp((a-m)/w)+math.Exp((b-m)/w))
}

// Common soft normal and lens strength for static glass and moving window edges.
func glassNormal(p0, p1, hbx, hby, rad, sw, bd float64) (nx, ny, k float64) {
	qx, qy := math.Abs(p0)-hbx+rad, math.Abs(p1)-hby+rad
	ux, uy := splus(qx, sw), splus(qy, sw)
	sgx, sgy := p0/math.Sqrt(p0*p0+sw*sw), p1/math.Sqrt(p1*p1+sw*sw)
	ul := math.Max(math.Hypot(ux, uy), 1e-6)
	inner := -splus(-smax2(qx, qy, sw), sw)
	ds := math.Hypot(ux, uy) + inner - rad
	return sgx * ux / ul, sgy * uy / ul, clampF(1+ds/bd, 0, 1)
}
func sdBox(px, py, hbx, hby, rad float64) float64 {
	qx, qy := math.Abs(px)-hbx+rad, math.Abs(py)-hby+rad
	return math.Hypot(math.Max(qx, 0), math.Max(qy, 0)) + math.Min(math.Max(qx, qy), 0) - rad
}

// glassPiece: a rendered piece of glass, premultiplied BGRA over its box (x0, y0, w, h)
type glassPiece struct {
	x0, y0, w, h int
	px           []byte // premultiplied BGRA
}

type glassKey struct {
	x, y, w, h, r int
	style         int
	hov, prs      int // quantized
	gen           uint64
}

// Budget backing storage, including excess slice capacity. Oversize
// surfaces remain valid for their current draw but are never retained.
func pieceSize(p *glassPiece) int { return cap(p.px) + 256 }
func retainPiece[K comparable, V any](cache map[K]V, key K, v V, budget int, size func(V) int) {
	need := size(v)
	if need > budget {
		return
	}
	delete(cache, key)
	for _, old := range cache {
		need += size(old)
	}
	if need > budget || len(cache) >= 1024 {
		for k, old := range cache {
			need -= size(old)
			delete(cache, k)
			if need <= budget*7/8 && len(cache) < 900 {
				break
			}
		}
	}
	cache[key] = v
}

var glassCache = map[glassKey]*glassPiece{}

var scrSharp, scrFrost, scrTmp []float32

type sampleX struct {
	left, right int
	frac        float32
}

var scrCols []sampleX

// scratchF: a reused buffer of n floats (its old contents are left: every user writes all of it)
func scratchF(b *[]float32, n int) []float32 {
	if cap(*b) < n {
		*b = make([]float32, n+n/4)
	}
	return (*b)[:n]
}

func gauss13(img []float32, w, h int, sigma float64) {
	// wider than 13 taps reach (3 sigma at 4 texels): a few narrower passes, which add up to the same gaussian
	if k := min(4, int(math.Ceil(sigma*sigma/16))); k > 1 {
		for i := 0; i < k; i++ {
			gauss13once(img, w, h, sigma/math.Sqrt(float64(k)))
		}
		return
	}
	gauss13once(img, w, h, sigma)
}

func gauss13once(img []float32, w, h int, sigma float64) {
	sigma = math.Max(.35, sigma)
	// one texel apart, always: spaced wider, the taps skipped over detail and left a grid of dots (callers shrink
	// the picture so sigma stays within about 4 texels, where 13 taps reach 3 sigma)
	step := 1.0
	// taps out to 3 sigma (all 13 for a wide blur; a narrow one needs far fewer)
	n := min(13, int(math.Ceil(3*sigma/step))+1)
	var wt [13]float32
	sum := 0.0
	ws := make([]float64, 13)
	for i := 0; i < n; i++ {
		x := float64(i) * step
		ws[i] = math.Exp(-x * x / (2 * sigma * sigma))
		if i > 0 {
			sum += 2 * ws[i]
		} else {
			sum += ws[i]
		}
	}
	for i := range wt {
		wt[i] = float32(ws[i] / sum)
	}
	if gpuFrost(img, w, h, n, wt) {
		return
	}
	tmp := scratchF(&scrTmp, len(img))
	// The tap step is exactly one texel. Preserve centre, left, right
	// accumulation order and edge replication without fractional lookups.
	pass := func(src, dst []float32, vertical bool) {
		parallelRows(0, h, func(lo, hi int) {
			for y := lo; y < hi; y++ {
				// Only the interior has an unclamped, constant stride.
				start, end, stride := n-1, w-(n-1), 3
				if vertical {
					start, end, stride = 0, w, 3*w
					if y < n-1 || y > h-n {
						end = 0
					}
				}
				count := (end - start) / 4 * 4
				for x := 0; x < w; {
					o := (y*w + x) * 3
					if x == start && count > 0 && gaussianSpan(&src[o], &dst[o], &wt[0], stride, n, count) {
						x += count
						continue
					}
					a, b, c := src[o]*wt[0], src[o+1]*wt[0], src[o+2]*wt[0]
					for k := 1; k < n; k++ {
						i, j := (y*w+max(0, x-k))*3, (y*w+min(w-1, x+k))*3
						if vertical {
							i, j = (max(0, y-k)*w+x)*3, (min(h-1, y+k)*w+x)*3
						}
						v := wt[k]
						a += src[i] * v
						b += src[i+1] * v
						c += src[i+2] * v
						a += src[j] * v
						b += src[j+1] * v
						c += src[j+2] * v
					}
					dst[o], dst[o+1], dst[o+2] = a, b, c
					x++
				}
			}
		})
	}
	pass(img, tmp, false)
	pass(tmp, img, true)
}

func blur3(img []float32, w, h int, r int) {
	if r < 1 {
		return
	}
	tmp := make([]float32, len(img))
	for p := 0; p < 3; p++ {
		boxBlur(img, tmp, w, h, r, true)
		boxBlur(tmp, img, w, h, r, false)
	}
}

// Include the lens displacement and blur kernel in the pixels a glass
// surface depends on, including changes just outside its visible rim.
func glassReadPad(pull, blurPx float64) int {
	return int(math.Ceil(pull+2+1.2*blurPx)) + 2
}

// A scrolling field moves relative to the page backdrop. Keep one
// sample per field instead of caching each position it travels through.
type fieldGlass struct {
	sampledBackdrop
	box   rect
	key   glassKey
	piece *glassPiece
}

// drawGlass: liquid glass over (x, y, w, h) with corner radius r. tint: the element's own fill colour and alpha
// (white .09 for a plain button, the accent for a primary one); hov / prs 0..1; (lx, ly) the pointer inside it.
func (u *UI) drawGlass(c *mCanvas, x, y, w, h, r float64, tint mCol, style int, hov, prs, lx, ly float64) {
	u.drawGlassSource(c, nil, x, y, w, h, r, tint, style, hov, prs, lx, ly)
}

// glassLook: the newest glass of each size and kind, wherever it was
var glassLook = map[glassKey]*glassPiece{}

// glassEdge: glass cut off by the edge of a scroll view, by the part of the picture round it that it was made from
type edgeKey struct {
	glassKey
	read [4]int
}

var glassEdge = map[edgeKey]*glassPiece{}

func lookKey(k glassKey) glassKey { k.x, k.y, k.hov, k.gen = 0, 0, 0, 0; return k }

// glassShadow: DROP: an outline, a near shadow and a soft one below (cached: a shadow looks the same anywhere)
func (u *UI) glassShadow(c *mCanvas, x, y, w, h, r float64) {
	s := u.s
	sk := u.shadowK()
	pad := 24 * s
	u.layer(c, "gshadow|"+ftoa(math.Round(r))+"|"+ftoa(sk), x, y, w, h, pad, func(c *mCanvas, x, y float64) {
		c.fill([][]mPt{roundRect(x-.5*s, y-.5*s, w+s, h+s, r+.5*s)}, solid(withA(c8(0, 0, 0, 255), .32*sk)))
		for _, l := range [][3]float64{{1, 2, .18}, {8, 22, .45}} {
			k := l[2] * sk
			sp := -10 * s
			if l[0] == 1 {
				sp = 0
			}
			for i := 0; i < 4; i++ { // a blurred shadow as a few growing, fading rounded boxes
				g := (l[1]*s/2)*float64(i)/3 + sp*.5
				a := k * (1 - float64(i)/4) * .35
				c.fill([][]mPt{roundRect(x-g, y+l[0]*s-g, w+2*g, h+2*g, r+math.Max(0, g))}, solid(withA(c8(0, 0, 0, 255), a)))
			}
		}
	})
}

func (u *UI) drawGlassSource(c *mCanvas, live *fieldGlass, x, y, w, h, r float64, tint mCol, style int, hov, prs, lx, ly float64) {
	if c.NoDraw || w < 4 || h < 4 {
		return
	}
	s := u.s
	gv := u.gv
	// on a panel that's glass itself (a dialog, the config window) what's behind a control is that panel: the page's colours come through it
	// already, and drawn out a second time they were loud patches of blue and orange in some buttons and none in others
	on, look := u.onPanel, style
	if on.w > 0 && style != stFloat {
		gv.sat, gv.blur = 1, math.Max(2.5*gv.blur, 14)
		look += 100
	} else {
		on = rect{}
	}
	shadows := func() { u.glassShadow(c, x, y, w, h, r) }
	keyFor := func(x, y, w, h float64) glassKey {
		return glassKey{int(x), int(math.Floor(y) + u.glassDY), int(w), int(h), int(r), look, int(tint.A*64) + int(tint.R)<<8 + int(tint.G)<<16 + int(tint.B)<<24, u.page, u.staticGen} // (what's behind differs per page)
	}
	if u.flatGlass > 0 && style != stFloat {
		u.layer(c, "flat|"+ftoa(r)+"|"+ftoa(tint.A)+ftoa(tint.R)+ftoa(tint.G)+ftoa(tint.B)+"|"+ftoa(gv.hl)+ftoa(gv.specTop)+ftoa(gv.specBot), x, y, w, h, 2, func(c *mCanvas, x, y float64) {
			if h > 100*s || tint.A > .3 {
				u.quickGlass(c, x, y, w, h, r, tint)
				return
			}
			c.fill([][]mPt{roundRect(x, y, w, h, r)}, solid(surface(14))) // (as the text boxes beside it)
			c.fill([][]mPt{roundRect(x, y, w, h, r)}, solid(tint))
			c.outline(roundRect(x+.5, y+.5, w-1, h-1, r), true, 1, false, solid(ink(30)))
		})
		if hov > .01 {
			c.fill([][]mPt{roundRect(x, y, w, h, r)}, solid(withA(c8(255, 255, 255, 255), .08*hov)))
		}
		return
	}
	key := keyFor(x, y, w, h)
	pointerLit := hov > 0.02
	// the pointer's light is drawn over the cached glass, so hovering never re-renders the glass itself
	light := func() { // hover and press are drawn over the cached glass: a hover never re-renders it
		if prs > .01 {
			c.fill([][]mPt{roundRect(x, y, w, h, r)}, solid(withA(c8(0, 0, 0, 255), .10*prs)))
		}
		if hov > .01 {
			c.fill([][]mPt{roundRect(x, y, w, h, r)}, solid(withA(c8(255, 255, 255, 255), .06*hov)))
		}
		if !pointerLit || gv.hl <= 0 {
			return
		}
		rr := .58 * math.Max(1.2*w, 1.5*h)
		a := math.Min(1, hov*0.26*gv.hl*1.6)
		c.fill([][]mPt{roundRect(x, y, w, h, r)}, radial(mPt{x + lx, y + ly}, rr, withA(c8(255, 255, 255, 255), a), withA(c8(255, 255, 255, 255), 0)))
	}
	if g := u.gsq; g.w > 0 && (g.w != w || g.h != h) { // squished: the full-size glass, drawn smaller
		if pc, ok := glassCache[keyFor(g.x, g.y, g.w, g.h)]; ok {
			shadows()
			q := *pc
			q.x0, q.y0 = int(math.Floor(g.x)), int(math.Floor(g.y))
			u.blitPieceScaled(c, &q, x, y, w, h)
			light()
			return
		}
	}
	pcached := glassCache[key]
	if live != nil {
		if x+w+24*s < float64(c.clip[0]) || y+h+24*s < float64(c.clip[1]) || x-24*s >= float64(c.clip[2]) || y-24*s >= float64(c.clip[3]) {
			return
		}
		box := rect{x, y, w, h}
		band := math.Max(1.5*s, math.Min(44*s, math.Min(w, h)*.46))
		changed := live.backdropChanged(c, box, glassReadPad(band*1.15*gv.lensK, gv.blur*s))
		pcached = live.piece
		if changed || live.key != key || live.box.x != box.x || live.box.w != box.w || live.box.h != box.h || live.box.y-math.Floor(live.box.y) != box.y-math.Floor(box.y) {
			pcached = nil
		}
		live.key, live.box = key, box
	}
	if pc := pcached; pc != nil && style != stFloat { // (floating glass is always made afresh: what's behind it shows through live)
		q := *pc // in a scroll area the same piece follows the content
		q.x0, q.y0 = int(math.Floor(x)), int(math.Floor(y))
		if u.grab {
			u.grabbed = &q
			return
		}
		shadows()
		u.blitPiece(c, &q)
		light()
		return
	}
	// the region read: the box plus room for the bend
	band := math.Max(1.5*s, math.Min(44*s, math.Min(w, h)*0.46))
	if style == stFloat { // floating glass: frosted all through (CSS backdrop blur), the lens only at its rim
		band = math.Min(band, 14*s)
	}
	pull := band * 1.15 * gv.lensK
	m := glassReadPad(pull, gv.blur*s) // (and room for the frost to gather what's round the edge)
	X0, Y0 := int(math.Floor(x))-m, int(math.Floor(y))-m
	X1, Y1 := int(math.Ceil(x+w))+m, int(math.Ceil(y+h))+m
	// only what this pass has painted is read (never last frame's pixels, which hold the glass's own label):
	// outside the repaint clip the picture is extended from its edge, and such a piece isn't kept
	pc := u.paintClip
	// Scrolling glass follows content coordinates. Never sample the fixed
	// navigation/search bars or cache a partially exposed button.
	if u.page == pageSettings && u.hclip != nil && style != stFloat {
		pc[1] = max(pc[1], int(math.Ceil(u.hclip.y)))
		pc[3] = min(pc[3], int(math.Floor(u.hclip.y+u.hclip.h)))
	}
	clamped := X0 < pc[0] && pc[0] > 0 || Y0 < pc[1] && pc[1] > 0 || X1 > pc[2] && pc[2] < u.W || Y1 > pc[3] && pc[3] < u.H // (the window's own edge is no clamp)
	if on.w > 0 {                                                                                                           // (nothing from beside the panel)
		in := 14 * s
		pc = [4]int{max(pc[0], int(on.x+in)), max(pc[1], int(on.y+in)), min(pc[2], int(on.x+on.w-in)), min(pc[3], int(on.y+on.h-in))}
	}
	if u.revealing > 0 { // a row unrolling: only its own band is drawn yet (the rows round it come later): read that, keep nothing
		pc = [4]int{max(pc[0], c.clip[0]), max(pc[1], c.clip[1]), min(pc[2], c.clip[2]), min(pc[3], c.clip[3])}
		clamped = true
	}
	X0, Y0 = max(X0, pc[0]), max(Y0, pc[1])
	X1, Y1 = min(X1, pc[2]), min(Y1, pc[3])
	rw, rh := X1-X0, Y1-Y0
	if rw <= 2 || rh <= 2 {
		return
	}
	// cut off at the edge of a scroll view or of what's being painted: kept by what of the picture it read. (Made afresh every time,
	// two of them next to each other on a busy processor used up each other's time, and the page never finished drawing)
	keepEdge := clamped && live == nil && !u.grab && u.reuseGlass == nil && u.revealing <= 0 && style != stFloat
	ekey := edgeKey{key, [4]int{X0 - int(math.Floor(x)), Y0 - int(math.Floor(y)), rw, rh}}
	if keepEdge {
		if pc := glassEdge[ekey]; pc != nil {
			q := *pc
			q.x0, q.y0 = int(math.Floor(x)), int(math.Floor(y))
			shadows()
			u.blitPiece(c, &q)
			light()
			return
		}
	}
	// over this frame's time budget for new glass (a resize, a theme change): a quick stand-in now, the real glass in
	// the next frames, a few pieces at a time, so the window never stalls
	late := live == nil && !u.grab && u.noBudget == 0 && (u.resizing || u.glassSpent > 6*time.Millisecond)
	if late && !u.resizing && !u.glassPaid && u.glassOwed[key] { // one that was put off before is made now, one a frame: whatever else takes up the time, it comes to an end
		u.glassPaid, late = true, false
	}
	delete(u.glassOwed, key)
	if late {
		if u.glassOwed == nil || len(u.glassOwed) > 512 {
			u.glassOwed = map[glassKey]bool{}
		}
		u.glassOwed[key] = true
		shadows()
		if last := glassLook[lookKey(key)]; last != nil { // (as it was a moment ago: a stand-in of another look flashed while a slider of the glass was dragged)
			q := *last
			q.x0, q.y0 = int(math.Floor(x)), int(math.Floor(y))
			u.blitPiece(c, &q)
		} else {
			u.quickGlass(c, x, y, w, h, r, tint)
		}
		light()
		pad := math.Max(40*s, float64(m)+2) // (all that it reads: with less, a big panel counted as cut off, was never kept, and was made again with everything on it)
		u.redo = append(u.redo, rect{x - pad, y - pad, w + 2*pad, h + 2*pad})
		u.busy = true
		return
	}
	var sharp []float32
	if style != stFloat {
		sharp = scratchF(&scrSharp, rw*rh*3) // reused buffers: a fresh few MB every frame made the collector stall now and then
		for yy := 0; yy < rh; yy++ {
			o := ((Y0+yy-c.OY)*c.W + X0 - c.OX) * 4
			for xx := 0; xx < rw; xx++ {
				i := (yy*rw + xx) * 3
				sharp[i], sharp[i+1], sharp[i+2] = float32(c.Pix[o+2]), float32(c.Pix[o+1]), float32(c.Pix[o])
				o += 4
			}
		}
	}
	t0 := time.Now()
	defer func() { u.glassSpent += time.Since(t0) }()
	if !u.grab {
		shadows()
	}
	// the frost: what's behind, blurred by Glass blur (at half size: the frost is soft, so it's the same)
	// the frost, as the GPU glass makes it: what's behind at full size, shrunk by sigma/3, a 13-tap gaussian
	// of sigma 3 there, and read back with bilinear filtering (sigma = Glass blur x 1.36, the CSS glass's multiple)
	sigma := gv.blur * s * 1.36
	// worked out at up to a third of the size: shrunk further, the bilinear read back drew diamonds and rings
	// round bright spots at high blur; past that the 13 taps just spread wider
	// shrunk by sigma/3 (13 taps then reach past 3 sigma), and at least to half size for any real blur: at full
	// size a small blur cost more than a big one
	fi := max(1, int(math.Ceil(sigma/3)))
	if sigma >= 1 {
		fi = max(fi, 2)
	}
	f := float64(fi)
	fw, fh := max(1, (rw+fi-1)/fi), max(1, (rh+fi-1)/fi)
	frost := scratchF(&scrFrost, fw*fh*3)
	gather := func(start, end int) {
		for yy := start; yy < end; yy++ {
			xx := 0
			// Full 2x2 cells are the common case at normal DPI. Integer sums
			// through 1020 are exact in float32. Partial edge cells use the loop below.
			if fi == 2 && style == stFloat && yy*2+1 < rh {
				offset := ((Y0+yy*2-c.OY)*c.W + X0 - c.OX) * 4
				a, b := c.Pix[offset:offset+rw*4], c.Pix[offset+c.W*4:offset+c.W*4+rw*4]
				for ; xx < rw/2; xx++ {
					i, o := xx*8, (yy*fw+xx)*3
					frost[o] = float32(int(a[i+2])+int(a[i+6])+int(b[i+2])+int(b[i+6])) * .25
					frost[o+1] = float32(int(a[i+1])+int(a[i+5])+int(b[i+1])+int(b[i+5])) * .25
					frost[o+2] = float32(int(a[i])+int(a[i+4])+int(b[i])+int(b[i+4])) * .25
				}
			}
			for ; xx < fw; xx++ {
				var a [3]float32
				n := float32(0)
				for dy := 0; dy < fi; dy++ {
					sy := yy*fi + dy
					if sy >= rh {
						break
					}
					for dx := 0; dx < fi; dx++ {
						sx := xx*fi + dx
						if sx >= rw {
							break
						}
						if style == stFloat {
							// Floating glass has no sharp component. Read its source directly.
							o := ((Y0+sy-c.OY)*c.W + X0 + sx - c.OX) * 4
							a[0] += float32(c.Pix[o+2])
							a[1] += float32(c.Pix[o+1])
							a[2] += float32(c.Pix[o])
							n++
							continue
						}
						i := (sy*rw + sx) * 3
						a[0] += sharp[i]
						a[1] += sharp[i+1]
						a[2] += sharp[i+2]
						n++
					}
				}
				j := (yy*fw + xx) * 3
				frost[j], frost[j+1], frost[j+2] = a[0]/n, a[1]/n, a[2]/n
			}
		}
	}
	if rw*rh > 100000 {
		parallelRows(0, fh, gather)
	} else {
		gather(0, fh)
	}
	crisp := gv.blur < 0.05
	if sigma >= .3 {
		gauss13(frost, fw, fh, sigma/f)
	}
	pickB := func(px, py float64, ch int) float32 { // bilinear in the frost
		fx := min(max((px-float64(X0))/f-.5, 0), float64(fw-1))
		fy := min(max((py-float64(Y0))/f-.5, 0), float64(fh-1))
		x0, y0 := int(fx), int(fy)
		x1, y1 := min(x0+1, fw-1), min(y0+1, fh-1)
		tx, ty := float32(fx-float64(x0)), float32(fy-float64(y0))
		a := frost[(y0*fw+x0)*3+ch]*(1-tx) + frost[(y0*fw+x1)*3+ch]*tx
		b := frost[(y1*fw+x0)*3+ch]*(1-tx) + frost[(y1*fw+x1)*3+ch]*tx
		return a*(1-ty) + b*ty
	}
	pickS := func(px, py float64, ch int) float32 {
		ix := clampI(int(px)-X0, 0, rw-1)
		iy := clampI(int(py)-Y0, 0, rh-1)
		return sharp[(iy*rw+ix)*3+ch]
	}
	bx0, by0 := int(math.Floor(x)), int(math.Floor(y))
	bw, bh := int(math.Ceil(x+w))-bx0, int(math.Ceil(y+h))-by0
	var px []byte
	if live != nil && live.piece != nil && live.piece.w == bw && live.piece.h == bh {
		px = live.piece.px
	} else if u.reuseGlass != nil && u.grab && u.reuseGlass.w == bw && u.reuseGlass.h == bh {
		px = u.reuseGlass.px
	} else {
		px = make([]byte, bw*bh*4)
	}
	piece := &glassPiece{bx0, by0, bw, bh, px}
	cx, cy := x+w/2, y+h/2
	hbx, hby := w/2, h/2
	rad := math.Min(r, math.Min(hbx, hby))
	mh := math.Min(hbx, hby)
	bd := math.Max(.5, math.Min(band, mh))
	sw := clampF(bd*.25, 1, 32)
	sat := float32(gv.sat)
	if style == stFloat { // menus, popups and the config window: what's behind keeps its own colours (boosted, it looked oversaturated)
		sat = 1
	}
	// the material on top (GLASS_BG), as plain colour layers per pixel
	glossK := gv.hl
	sK := 1.0
	// the shape's part (where it bends, how much of the sharp picture shows, and every layer of material on top) is
	// the same wherever the glass sits: worked out once and kept; each render only reads what's behind it
	pkey := progKey{bw, bh, math.Float64bits(x - float64(bx0)), math.Float64bits(y - float64(by0)), w, h, r, style,
		int(tint.A*64) + int(tint.R)<<8 + int(tint.G)<<16 + int(tint.B)<<24, u.staticGen, s}
	pg := glassProgs[pkey]
	if pg == nil {
		pg = &glassProg{cov: make([]float32, bw*bh), ox: make([]float32, bw*bh), oy: make([]float32, bw*bh), mm: make([]float32, bw*bh),
			A: make([]float32, bw*bh), B: make([]float32, bw*bh*3)}
		parallelRows(0, bh, func(pya, pyb int) {
			for py := pya; py < pyb; py++ {
				for pxi := 0; pxi < bw; pxi++ {
					X, Y := float64(bx0+pxi)+.5, float64(by0+py)+.5
					p0, p1 := X-cx, Y-cy
					d := sdBox(p0, p1, hbx, hby, rad)
					cov := clampF(.5-d, 0, 1)
					i := py*bw + pxi
					if cov <= 0 {
						continue
					}
					var nx, ny, k float64
					if -d < bd+sw*4 { // near the rim: the soft-cornered normal and how far in (deeper in, nothing bends)
						nx, ny, k = glassNormal(p0, p1, hbx, hby, rad, sw, bd)
					}
					var kp, mm float64
					if k > 0 {
						kp, mm = math.Pow(k, 2.2), 0.9*math.Pow(k, 1.6)
					}
					if crisp {
						mm = 1
					}
					if style == stFloat {
						mm = 0
					}
					pg.cov[i], pg.ox[i], pg.oy[i], pg.mm[i] = float32(cov), float32(-nx*pull*kp), float32(-ny*pull*kp), float32(mm)
					// GLASS_BG, bottom layer first, then the RIM - each a colour laid over at a strength, so together
					// they're one multiply and one add on what's behind
					A, Br, Bg, Bb := 1.0, 0.0, 0.0, 0.0
					lay := func(cr, cg, cb, a float64) {
						if a <= 0 {
							return
						}
						a = math.Min(1, a)
						A *= 1 - a
						Br, Bg, Bb = Br*(1-a)+cr*a, Bg*(1-a)+cg*a, Bb*(1-a)+cb*a
					}
					// the accent as coloured glass, at the same strength on every piece of glass (the v6.58:
					// --zg-gtk = its share of light held back x the floating body's strength); pop-ups (POP_BG) have
					// no deep frost under it
					if style != stFloat {
						lay(gv.gt.R, gv.gt.G, gv.gt.B, gv.deep*sK*gv.gt.A)
					}
					lay(gv.gt.R, gv.gt.G, gv.gt.B, gv.gt.A*gv.float*sK)
					lay(tint.R, tint.G, tint.B, tint.A*sK)
					fy := (Y - y) / h
					var lin float64 // .12 at the top, .02 at 52%, .07 at the bottom
					if fy < .52 {
						lin = .12 + (.02-.12)*fy/.52
					} else {
						lin = .02 + (.07-.02)*(fy-.52)/.48
					}
					lay(255, 255, 255, lin*glossK)
					{ // radial 90% x 140% at (18%, -20%)
						dx, dy := ((X-x)/w-.18)/.9, ((Y-y)/h+.2)/1.4
						dd := math.Hypot(dx, dy) / .55
						if dd < 1 {
							lay(255, 255, 255, .17*glossK*(1-dd))
						}
					}
					dIn := -d // distance inside the edge
					// the inset shadows are lines along the edge that faces their offset: the top edge (and the
					// top of the corners) lit, the bottom one faintly, the top-left a little more; the sides stay dark
					if hair := 1 * s; dIn < hair*1.2 {
						e := clampF(1-dIn/(hair*1.2), 0, 1)
						lay(255, 255, 255, gv.specTop*e*clampF(-ny, 0, 1))
						lay(255, 255, 255, gv.specBot*e*clampF(ny, 0, 1))
						lay(255, 255, 255, gv.specDiag*e*clampF(-(nx+ny)*.7071, 0, 1))
					}
					if dIn < 1*s {
						lay(255, 255, 255, .10)
					} else if dIn < 3*s {
						lay(0, 0, 0, .09)
					}
					{ // inset 0 10px 14px -12px (the glow under the top edge) and inset 0 -8px 12px -10px (the caustic)
						dt, db := Y-y, y+h-Y
						lay(255, 255, 255, gv.specGlow*.5*gaussTail((dt-2*s)/(7*s)))
						lay(255, 255, 255, gv.specCaustic*.5*gaussTail((db-2*s)/(6*s)))
					}
					lay(255, 255, 255, .07*gv.lensK*clampF(1-dIn/(7*s), 0, 1)*.6)
					lay(0, 0, 0, .10*gv.lensK*clampF(1-dIn/(22*s), 0, 1)*.5)
					pg.A[i], pg.B[i*3], pg.B[i*3+1], pg.B[i*3+2] = float32(A), float32(Br), float32(Bg), float32(Bb)
				}
			}
		})
		// Cache uniform, opaque spans only when every material coefficient
		// and every offset matches. Textured glass keeps the general shader.
		if style == stFloat && bw >= 64 {
			pg.flat = make([][2]int, bh)
			for y := 0; y < bh; y++ {
				mid := y*bw + bw/2
				same := func(x int) bool {
					i := y*bw + x
					return pg.cov[i] == 1 && pg.ox[i] == 0 && pg.oy[i] == 0 && pg.mm[i] == 0 &&
						pg.A[i] == pg.A[mid] && pg.B[i*3] == pg.B[mid*3] && pg.B[i*3+1] == pg.B[mid*3+1] && pg.B[i*3+2] == pg.B[mid*3+2]
				}
				lo, hi := bw/2, bw/2
				for lo > 0 && same(lo-1) {
					lo--
				}
				for hi < bw && same(hi) {
					hi++
				}
				if hi-lo >= 32 {
					pg.flat[y] = [2]int{lo, hi}
				}
			}
		}
		retainPiece(glassProgs, pkey, pg, 24<<20, func(p *glassProg) int {
			return 256 + cap(p.flat)*16 + 4*(cap(p.cov)+cap(p.ox)+cap(p.oy)+cap(p.mm)+cap(p.A)+cap(p.B))
		})
	}
	// Unbent pixels in each column use identical source texels and fractions.
	if cap(scrCols) < bw {
		scrCols = make([]sampleX, bw)
	}
	cols := scrCols[:bw]
	for x := range cols {
		fx := min(max((float64(bx0+x-X0)+.5)/f-.5, 0), float64(fw-1))
		ix := int(fx)
		cols[x] = sampleX{3 * ix, 3 * min(ix+1, fw-1), float32(fx - float64(ix))}
	}
	ca := float32(gv.ca)
	shadeRows := func(pya, pyb int) {
		for py := pya; py < pyb; py++ {
			Y := float64(by0+py) + .5
			fy := min(max((Y-float64(Y0))/f-.5, 0), float64(fh-1))
			y0 := int(fy)
			top, bottom := 3*fw*y0, 3*fw*min(y0+1, fh-1)
			ty := float32(fy - float64(y0))
			var span [2]int
			if pg.flat != nil && style == stFloat {
				span = pg.flat[py]
			}
			for pxi := 0; pxi < bw; pxi++ {
				i := py*bw + pxi
				if pxi == span[0] && span[1] > pxi {
					shadeFlat(piece.px[i*4:(py*bw+span[1])*4], cols[pxi:span[1]], frost[top:], frost[bottom:], ty, pg.A[i], pg.B[3*i:])
					pxi = span[1] - 1
					continue
				}
				cov := pg.cov[i]
				if cov <= 0 {
					clear(piece.px[i*4 : i*4+4])
					continue
				}
				X := float64(bx0+pxi) + .5
				ox, oy, mm := pg.ox[i], pg.oy[i], pg.mm[i]
				var col [3]float32
				if ox == 0 && oy == 0 && mm <= 0.001 { // nothing bends here: one bilinear read for all three
					cx := cols[pxi]
					tx := cx.frac
					a, b, c, d := frost[top+cx.left:][:3], frost[top+cx.right:][:3], frost[bottom+cx.left:][:3], frost[bottom+cx.right:][:3]
					col[0] = (a[0]*(1-tx)+b[0]*tx)*(1-ty) + (c[0]*(1-tx)+d[0]*tx)*ty
					col[1] = (a[1]*(1-tx)+b[1]*tx)*(1-ty) + (c[1]*(1-tx)+d[1]*tx)*ty
					col[2] = (a[2]*(1-tx)+b[2]*tx)*(1-ty) + (c[2]*(1-tx)+d[2]*tx)*ty
				} else {
					for ch := 0; ch < 3; ch++ { // red, green, blue bent slightly apart
						kk := float32(1)
						if ch == 0 {
							kk = 1 - ca
						} else if ch == 2 {
							kk = 1 + ca
						}
						sx, sy := X+float64(ox*kk), Y+float64(oy*kk)
						v := pickB(sx, sy, ch)
						if mm > 0.001 {
							v += (pickS(sx, sy, ch) - v) * mm
						}
						col[ch] = v
					}
				}
				l := col[0]*.2126 + col[1]*.7152 + col[2]*.0722
				A := pg.A[i]
				r0 := (l+(col[0]-l)*sat)*A + pg.B[i*3]
				g0 := (l+(col[1]-l)*sat)*A + pg.B[i*3+1]
				b0 := (l+(col[2]-l)*sat)*A + pg.B[i*3+2]
				o := i * 4
				if style == stFloat && cov == 1 && r0 >= 0 && g0 >= 0 && b0 >= 0 && r0 < 256 && g0 < 256 && b0 < 256 {
					dst := piece.px[o : o+4]
					dst[0], dst[1], dst[2], dst[3] = byte(b0), byte(g0), byte(r0), 255
					continue
				}
				piece.px[o] = byte(min(max(b0, 0), 255) * cov)
				piece.px[o+1] = byte(min(max(g0, 0), 255) * cov)
				piece.px[o+2] = byte(min(max(r0, 0), 255) * cov)
				piece.px[o+3] = byte(cov * 255)
			}
		}
	}
	// Refraction near the top and bottom is much more expensive than the
	// middle. Let workers take another small strip as soon as they finish.
	if bw*bh >= 100000 {
		var next atomic.Int32
		parallelRows(0, bh, func(_, _ int) {
			for {
				y := int(next.Add(8)) - 8
				if y >= bh {
					return
				}
				shadeRows(y, min(y+8, bh))
			}
		})
	} else {
		parallelRows(0, bh, shadeRows)
	}
	if style != stFloat && !u.grab && live == nil && u.reuseGlass == nil {
		retainPiece(glassLook, lookKey(key), piece, 6<<20, pieceSize)
	}
	if live != nil {
		live.piece = piece
		if clamped {
			live.piece = nil
		}
	} else if keepEdge {
		retainPiece(glassEdge, ekey, piece, 2<<20, pieceSize)
	} else if !clamped && style != stFloat { // (floating glass is never read back from the cache: keeping it only filled memory)
		retainPiece(glassCache, key, piece, 16<<20, pieceSize)
	}
	if u.grab {
		u.grabbed = piece
		return
	}
	u.blitPiece(c, piece)
	light()
}

// glassPiece: the liquid glass for a box, reading what's under it in c, returned rather than drawn (menus and the
// colour picker fade and move as a whole, so their glass goes into their own layer)
func (u *UI) glassPieceFor(c *mCanvas, x, y, w, h, r float64, tint mCol) *glassPiece {
	u.grab, u.grabbed = true, nil
	u.drawGlass(c, x, y, w, h, r, tint, stFloat, 0, 0, 0, 0)
	u.grab = false
	return u.grabbed
}

// blitPieceScaled: the piece drawn into the box (x, y, w, h) (bilinear, premultiplied over)
func (u *UI) blitPieceScaled(c *mCanvas, p *glassPiece, x, y, w, h float64) {
	sx, sy := float64(p.w)/math.Max(1, w), float64(p.h)/math.Max(1, h)
	X0, Y0 := max(int(math.Floor(x)), c.clip[0]), max(int(math.Floor(y)), c.clip[1])
	X1, Y1 := min(int(math.Ceil(x+w)), c.clip[2]), min(int(math.Ceil(y+h)), c.clip[3])
	ga := c.Alpha
	for Y := Y0; Y < Y1; Y++ {
		fy := (float64(Y)+.5-y)*sy - .5
		y0 := clampI(int(math.Floor(fy)), 0, p.h-1)
		y1 := min(y0+1, p.h-1)
		ty := clampF(fy-float64(y0), 0, 1)
		do := ((Y-c.OY)*c.W + X0 - c.OX) * 4
		for X := X0; X < X1; X++ {
			fx := (float64(X)+.5-x)*sx - .5
			x0 := clampI(int(math.Floor(fx)), 0, p.w-1)
			x1 := min(x0+1, p.w-1)
			tx := clampF(fx-float64(x0), 0, 1)
			var v [4]float64
			for ch := 0; ch < 4; ch++ {
				a := float64(p.px[(y0*p.w+x0)*4+ch])*(1-tx) + float64(p.px[(y0*p.w+x1)*4+ch])*tx
				b := float64(p.px[(y1*p.w+x0)*4+ch])*(1-tx) + float64(p.px[(y1*p.w+x1)*4+ch])*tx
				v[ch] = (a*(1-ty) + b*ty) * ga
			}
			if v[3] > .5 {
				k := 1 - v[3]/255
				for ch := 0; ch < 3; ch++ {
					c.Pix[do+ch] = byte(clampF(float64(c.Pix[do+ch])*k+v[ch], 0, 255))
				}
			}
			do += 4
		}
	}
}

// blitPiece: premultiplied over, inside the clip (two channels at a time; big pieces split over the cores)
func (u *UI) blitPiece(c *mCanvas, p *glassPiece) { blitPieceY(c, p, 0) }

// Vertical subpixel movement for the dropdown. A settled layer uses its
// original pixels, with no resampling.
func blitPieceY(c *mCanvas, p *glassPiece, frac uint32) {
	x0, y0 := max(p.x0, c.clip[0]), max(p.y0, c.clip[1])
	x1, y1 := min(p.x0+p.w, c.clip[2]), min(p.y0+p.h, c.clip[3])
	if x1 <= x0 || y1 <= y0 {
		return
	}
	ga := uint32(clampF(c.Alpha, 0, 1)*256 + .5)
	n := x1 - x0
	rows := func(ya, yb int) {
		var between []uint32
		if frac != 0 {
			between = make([]uint32, n)
		}
		for y := ya; y < yb; y++ {
			so := ((y-p.y0)*p.w + x0 - p.x0) * 4
			src := px488(p.px, so, n)
			if frac != 0 && y > p.y0 {
				mixRow(between, src, px488(p.px, so-4*p.w, n), frac)
				src = between
			}
			overRow(px488(c.Pix, ((y-c.OY)*c.W+x0-c.OX)*4, n), src, ga)
		}
	}
	if (y1-y0)*n > 250000 {
		parallelRows(y0, y1, rows)
	} else {
		rows(y0, y1)
	}
}

func (u *UI) shadowK() float64 {
	if T.dark {
		return 1
	}
	return .45
}

// ---- cards: on the glass themes, on the flat ones
func (u *UI) card(c *mCanvas, x, y, w, h, r float64, a float64, grad bool) {
	if c.NoDraw {
		return
	}
	u.piece(c, rect{x - 8*u.s, y - 6*u.s, w + 16*u.s, h + 20*u.s})
	if c.Alpha < .999 { // fading (a tooltip, a toast): drawn directly, it's small
		u.cardDraw(c, x, y, w, h, r, a, grad)
		return
	}
	if u.resizing { // while the window is dragged to a new size: the body and edge only (the full card when it stops)
		fill := surface(a * (0.55 + u.set.Glass.Glass))
		c.fill([][]mPt{roundRect(x, y, w, h, r)}, solid(fill))
		if T.line.A > 0 {
			c.outline(roundRect(x+.5, y+.5, w-1, h-1, r), true, 1, false, solid(T.line))
		} else {
			c.outline(roundRect(x+.5, y+.5, w-1, h-1, r), true, 1, false, solid(withA(c8(255, 255, 255, 255), .3)))
		}
		return
	}
	key := "card|" + ftoa(r) + "|" + ftoa(a) + "|" + ftoa(u.set.Glass.Glass) + "|" + itoa(int(b2f(grad)))
	rh := u.cardRefH
	if tall := 700 * u.s; h > tall || rh > tall { // a tall folder: one picture of it at a fixed height, its middle stretched (never a new one as it grows)
		rh = tall
	}
	if rh > 0 && math.Abs(rh-h) > .5 { // growing or shrinking: its full-size picture, stretched
		u.layerStretched(c, key, x, y, w, h, rh, 16*u.s, r+4*u.s, func(c *mCanvas, x0, y0 float64) { u.cardDraw(c, x0, y0, w, rh, r, a, grad) })
		return
	}
	u.layer(c, key, x, y, w, h, 16*u.s, func(c *mCanvas, x0, y0 float64) { u.cardDraw(c, x0, y0, w, h, r, a, grad) })
}

func (u *UI) cardDraw(c *mCanvas, x, y, w, h, r float64, a float64, grad bool) {
	s := u.s
	fill := surface(a * (0.55 + u.set.Glass.Glass)) // the Glass (panel opacity) setting scales how solid cards are
	if !T.glass {
		big := h > 60
		layers := [][2]float64{{3.5, .022}, {1.6, .036}}
		if big {
			layers = [][2]float64{{12, .010}, {8, .016}, {4.5, .024}, {2, .032}}
		}
		for _, l := range layers {
			g := l[0] * s
			c.fill([][]mPt{roundRect(x-g*.7, y-g*.35+g*.55, w+g*1.4, h+g*1.35, r+g*.7)}, solid(withA(T.shadow, clampF(l[1]*T.shadowK, 0, 1))))
		}
		fb := fill
		fb.A *= .93
		if grad {
			c.fill([][]mPt{roundRect(x, y, w, h, r)}, linear(mPt{x, y}, mPt{x + w, y}, accA(0, fill.A), accA(1, fill.A)))
		} else {
			c.fill([][]mPt{roundRect(x, y, w, h, r)}, linear(mPt{x, y}, mPt{x, y + h}, fill, fb))
		}
		if T.sheenK > 0 {
			c.fill([][]mPt{roundRect(x, y, w, h, r)}, linear(mPt{x, y}, mPt{x, y + math.Min(h, 28*s)}, sheen(.30*.24*255), withA(c8(255, 255, 255, 0), 0)))
		}
		if T.line.A > 0 {
			c.outline(roundRect(x+.5, y+.5, w-1, h-1, r), true, 1, false, solid(T.line))
		}
		return
	}
	big := h > 60
	layers := [][2]float64{{2.5, .035}, {1.2, .05}}
	if big {
		layers = [][2]float64{{7, .012}, {5, .016}, {3, .022}, {1.5, .03}}
	}
	for _, l := range layers {
		g := l[0] * s
		c.fill([][]mPt{roundRect(x-g, y-g+g*.9, w+2*g, h+2*g, r+g)}, solid(shade(l[1]*255)))
	}
	top, bot := fill, fill
	top.A = math.Min(1, fill.A*1.30)
	bot.A = fill.A * .78
	if grad {
		c.fill([][]mPt{roundRect(x, y, w, h, r)}, linear(mPt{x, y}, mPt{x + w, y}, accA(0, fill.A), accA(1, fill.A)))
	} else {
		c.fill([][]mPt{roundRect(x, y, w, h, r)}, linear(mPt{x, y}, mPt{x, y + h}, top, bot))
	}
	if T.sheenK > 0 {
		c.fill([][]mPt{roundRect(x, y, w, h, r)}, linear(mPt{x, y}, mPt{x, y + h*.62}, sheen(math.Min(1, .24*.30)*255), withA(c8(255, 255, 255, 0), 0)))
	}
	rimA, rimB := math.Min(1, .24*1.8), math.Min(1, (.10+.12)*1.3)
	if T.glassRim[0] > 0 {
		rimA, rimB = T.glassRim[0], T.glassRim[1]
	}
	c.outline(roundRect(x+.5, y+.5, w-1, h-1, math.Max(0, r-.5)), true, 1, false,
		linear(mPt{x, y}, mPt{x + w, y + h}, withA(c8(255, 255, 255, 255), rimA), withA(c8(255, 255, 255, 255), rimB*.5)))
}

// quickGlass: the same material without the bend and frost (a stand-in for one or two frames)
func (u *UI) quickGlass(c *mCanvas, x, y, w, h, r float64, tint mCol) {
	gv := u.gv
	body := surface(18)
	if T.dark {
		body = mixC(withA(T.base, .55), withA(c8(255, 255, 255, 255), .10), .5)
	}
	c.fill([][]mPt{roundRect(x, y, w, h, r)}, solid(body))
	c.fill([][]mPt{roundRect(x, y, w, h, r)}, solid(tint))
	c.fill([][]mPt{roundRect(x, y, w, h, r)}, linear(mPt{x, y}, mPt{x, y + h}, withA(c8(255, 255, 255, 255), .12*gv.hl), withA(c8(255, 255, 255, 255), .04*gv.hl)))
	c.outline(roundRect(x+.5, y+.5, w-1, h-1, r), true, 1, false, linear(mPt{x, y}, mPt{x, y + h}, withA(c8(255, 255, 255, 255), gv.specTop), withA(c8(255, 255, 255, 255), gv.specBot)))
}

// ---- cached layers: something drawn once into its own transparent buffer (premultiplied) and blitted after, wherever
// it is. Cards, theme previews and waveforms look the same at any position, so moving or repainting them is a copy.
type layerKey struct {
	key  string
	w, h int
}

var layerCache = map[layerKey]*glassPiece{}

// layer: draw(c, x0, y0) paints the thing with its box at (x0, y0) inside a w x h buffer (plus pad all round)
func (u *UI) layer(c *mCanvas, key string, x, y, w, h, pad float64, draw func(c *mCanvas, x0, y0 float64)) {
	if c.NoDraw {
		return
	}
	p := u.layerPiece(key, x, y, w, h, pad, draw)
	if p == nil {
		return
	}
	q := *p
	q.x0, q.y0 = int(math.Floor(x-pad)), int(math.Floor(y-pad))
	u.blitPiece(c, &q)
}

// layerStretched: a cached layer made at height refH, drawn at height h: the top and bottom (corners, rims) as
// they are, the middle stretched - a card that grows or shrinks every frame costs no redraw
func (u *UI) layerStretched(c *mCanvas, key string, x, y, w, h, refH, pad, edge float64, draw func(c *mCanvas, x0, y0 float64)) {
	if c.NoDraw {
		return
	}
	p := u.layerPiece(key, x, y, w, refH, pad, draw)
	if p == nil {
		return
	}
	x0, y0 := int(math.Floor(x-pad)), int(math.Floor(y-pad))
	dh := int(math.Ceil(h + 2*pad))
	e := int(math.Ceil(edge + pad))
	if e*2 > dh {
		e = dh / 2
	}
	j0, j1 := max(0, c.clip[1]-y0), min(dh, c.clip[3]-y0)
	if j1 <= j0 {
		return
	}
	parallelRows(j0, j1, func(ja, jb int) { u.stretchRows(c, p, x0, y0, dh, e, ja, jb) })
}
func (u *UI) stretchRows(c *mCanvas, p *glassPiece, x0, y0, dh, e, ja, jb int) {
	for j := ja; j < jb; j++ {
		var sj int
		switch {
		case j < e:
			sj = j
		case j >= dh-e:
			sj = p.h - (dh - j)
		default:
			mid, smid := dh-2*e, p.h-2*e
			sj = e + (j-e)*smid/max(1, mid)
		}
		if sj < 0 || sj >= p.h {
			continue
		}
		row := glassPiece{x0, y0 + j, p.w, 1, p.px[sj*p.w*4 : (sj+1)*p.w*4]}
		u.blitPiece(c, &row)
	}
}

func (u *UI) layerPiece(key string, x, y, w, h, pad float64, draw func(c *mCanvas, x0, y0 float64)) *glassPiece {
	pw, ph := int(math.Ceil(w+2*pad)), int(math.Ceil(h+2*pad))
	if pw <= 0 || ph <= 0 || pw*ph > 16<<20 {
		return nil
	}
	fx, fy := math.Round((x-math.Floor(x))*4)/4, math.Round((y-math.Floor(y))*4)/4 // (drawn at just what it's kept under: the same wherever it was first needed)
	k := layerKey{key + "|" + T.key + "|" + ftoa(u.s) + "|" + ftoa(fx) + "|" + ftoa(fy), pw, ph}
	p, ok := layerCache[k]
	if !ok && debugLayers {
		println("layer miss", k.key, k.w, k.h)
	}
	if !ok {
		buf := make([]byte, pw*ph*4)
		oc := &mCanvas{W: pw, H: ph, Pix: buf, Alpha: 1, base: [4]int{0, 0, pw, ph}}
		oc.resetClip()
		draw(oc, pad+fx, pad+fy)
		p = &glassPiece{0, 0, pw, ph, buf}
		retainPiece(layerCache, k, p, 20<<20, pieceSize)
	}
	return p
}

// gaussTail: how much of a blurred edge's light reaches a point x sigmas past it (1 at or before the edge)
func gaussTail(x float64) float64 {
	if x <= 0 {
		return 1
	}
	if x > 4 {
		return 0
	}
	return .5 * math.Erfc(x/math.Sqrt2) * 2
}

var debugLayers = false

// glassProg: the part of a piece of glass that depends only on its shape and the settings (see drawGlass)
type progKey struct {
	bw, bh      int
	fx, fy      uint64
	w, h, r     float64
	style, tint int
	gen         uint64
	s           float64
}

// Keep the same bilinear and luminance rounding as the general shader.
func shadeFlat(dst []byte, cols []sampleX, top, bottom []float32, ty, A float32, B []float32) {
	br, bg, bb := B[0], B[1], B[2]
	for x, s := range cols {
		tx := s.frac
		a, b, c, d := top[s.left:][:3], top[s.right:][:3], bottom[s.left:][:3], bottom[s.right:][:3]
		r := (a[0]*(1-tx)+b[0]*tx)*(1-ty) + (c[0]*(1-tx)+d[0]*tx)*ty
		g := (a[1]*(1-tx)+b[1]*tx)*(1-ty) + (c[1]*(1-tx)+d[1]*tx)*ty
		blue := (a[2]*(1-tx)+b[2]*tx)*(1-ty) + (c[2]*(1-tx)+d[2]*tx)*ty
		l := r*.2126 + g*.7152 + blue*.0722
		pixel := dst[x*4:][:4]
		pixel[0] = byte(clampI(int((l+(blue-l))*A+bb), 0, 255))
		pixel[1] = byte(clampI(int((l+(g-l))*A+bg), 0, 255))
		pixel[2] = byte(clampI(int((l+(r-l))*A+br), 0, 255))
		pixel[3] = 255
	}
}

type glassProg struct {
	flat                  [][2]int
	cov, ox, oy, mm, A, B []float32
}

var glassProgs = map[progKey]*glassProg{}

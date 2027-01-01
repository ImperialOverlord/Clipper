package main

// Page switches: how one page gives way to the next. The page you leave is kept as it was shown and the one you come to is live
// underneath; the backdrop never moves. For the ones that move things, both pages are first lifted off the backdrop into pictures of
// their own (lift), so cards, letters and shadows travel over it. Everything moves by fractions of a pixel, and what moves fast is
// blurred along its way for as long as a shutter would be open, as in a clip.

import (
	"math"
	"sync"
	"time"
)

// SwitchSettings: which one, and how fast. Shared by every theme, unless a theme has its own (as the glass is)
type SwitchSettings struct {
	Kind  string  `json:"kind"`  // "none": pages just change
	Speed float64 `json:"speed"` // 1 normal, 2 twice as fast
}

type switchKind struct {
	id, name, tip string
	ms            float64
	lifted        bool // it moves the pages' content over the backdrop
}

var switchKinds = []switchKind{
	{"rise", "Rise", "The cards rise into place one after the other.", 0, false},
	{"glide", "Glide", "The new page glides in from its side as the old one drifts away.", 560, true},
	{"whip", "Whip pan", "A fast camera pan from one page to the next, with real motion blur.", 620, true},
	{"silk", "Silk", "The page is pulled across like a sheet of silk, its top first.", 780, true},
	{"stream", "Stream", "Every card flows in from the side on its own.", 760, true},
	{"depth", "Depth", "You fly through the old page to the new one behind it.", 600, true},
	{"turn", "Turn", "The two pages are sides of a cube that turns.", 760, true},
	{"focus", "Focus pull", "The old page goes out of focus and the new one comes into it.", 640, false},
	{"ripple", "Ripple", "A drop of water where you click: its ring bends the old page and leaves the new one behind.", 900, false},
	{"liquid", "Liquid", "A wave of glass sweeps across and leaves the new page behind.", 960, false},
	{"blend", "Blend", "The two pages melt into each other.", 420, false},
}

func switchOf(id string) *switchKind {
	for i := range switchKinds {
		if switchKinds[i].id == id {
			return &switchKinds[i]
		}
	}
	return nil
}

func defaultSwitch() SwitchSettings { return SwitchSettings{"whip", 3} }

const switchSlow, switchFast = .25, 3.0

// sw: the settings in use
func (u *UI) sw() *SwitchSettings {
	if !u.set.SwitchSet || u.set.PageSwitch == nil { // coming from an older version: the default, unless another one was picked there
		was := SwitchSettings{"rise", 1} // (the first default)
		if p := u.set.PageSwitch; p == nil || *p == was {
			d := defaultSwitch()
			u.set.PageSwitch = &d
		}
		if p := u.set.SharedSwitch; p != nil && *p == was {
			d := defaultSwitch()
			u.set.SharedSwitch = &d
		}
		u.set.SwitchSet = true
	}
	p := u.set.PageSwitch
	if p.Kind != "none" && switchOf(p.Kind) == nil { // (from a newer Clipper)
		p.Kind = "rise"
	}
	if !(p.Speed >= switchSlow && p.Speed <= switchFast) {
		p.Speed = 1
	}
	return p
}

func (u *UI) ownSwitch(key string) bool { _, ok := u.set.ThemeSwitch[key]; return ok }

// stashSwitch: the settings in use back where they belong, before the theme changes
func (u *UI) stashSwitch() {
	now := *u.sw()
	if u.ownSwitch(u.set.Theme) {
		u.set.ThemeSwitch[u.set.Theme] = now
	} else {
		u.set.SharedSwitch = &now
	}
}

func (u *UI) takeSwitch(key string) {
	d := *u.sw()
	if o, ok := u.set.ThemeSwitch[key]; ok {
		d = o
	} else if u.set.SharedSwitch != nil {
		d = *u.set.SharedSwitch
	}
	u.set.PageSwitch = &d
}

func (u *UI) saveSwitchToTheme() {
	key := u.set.Theme
	now := *u.sw()
	if !u.ownSwitch(key) { // (the other themes keep what they share, as it is now)
		if u.set.SharedSwitch == nil {
			c := now
			u.set.SharedSwitch = &c
		}
	}
	if u.set.ThemeSwitch == nil {
		u.set.ThemeSwitch = map[string]SwitchSettings{}
	}
	u.set.ThemeSwitch[key] = now
	u.save()
	u.say("Saved this page switch to " + u.themeName(key) + ".")
}

func (u *UI) useSharedSwitch() {
	key := u.set.Theme
	if !u.ownSwitch(key) {
		return
	}
	delete(u.set.ThemeSwitch, key)
	u.takeSwitch(key)
	u.save()
	u.say(u.themeName(key) + " uses the shared page switch again.")
}

// ---- pictures

// swLayer: a page's content without the backdrop, premultiplied, the window's size. Where a row has any: [x0, x1)
type swLayer struct {
	px     []uint32
	x0, x1 []int32
}

type swBuffers struct {
	old      []uint32 // the page you leave, as it was shown
	from, to swLayer
	soft     [2][3]softPic
	zm       [2]zoomMap
	tm       [2]turnMap
	W, H     int
	used     time.Time
}

func (b *swBuffers) fit(W, H int) {
	if b.W != W || b.H != H {
		*b = swBuffers{W: W, H: H}
	}
	if b.old == nil {
		b.old = make([]uint32, W*H)
	}
}

func (l *swLayer) fit(W, H int) {
	if len(l.px) != W*H {
		*l = swLayer{make([]uint32, W*H), make([]int32, H), make([]int32, H)}
	}
}

// lift: what of page isn't backdrop. What hardly differs (a soft shadow's edge) is let through in part; put back over the same
// backdrop it's the page again, to the last bit but for the darkest shadows on black
func (l *swLayer) lift(page, bg []uint32, W, x0, y0, x1, y1 int, whole bool) {
	parallelRows(y0, y1, func(a, b int) {
		for y := a; y < b; y++ {
			p, q, d := page[y*W:(y+1)*W], bg[y*W:(y+1)*W], l.px[y*W:(y+1)*W]
			lo, hi := int32(W), int32(0)
			if !whole {
				lo, hi = l.x0[y], l.x1[y]
				if hi <= lo {
					lo, hi = int32(W), 0
				}
			}
			for x := x0; x < x1; x++ {
				if (p[x]^q[x])&0xFFFFFF == 0 {
					d[x] = 0
					continue
				}
				d[x] = lift1(p[x], q[x])
				lo, hi = min(lo, int32(x)), max(hi, int32(x)+1)
			}
			if hi <= lo {
				lo, hi = 0, 0
			}
			l.x0[y], l.x1[y] = lo, hi
		}
	})
}

func lift1(p, b uint32) uint32 {
	pr, pg, pb := int32(p>>16&255), int32(p>>8&255), int32(p&255)
	br, bg, bb := int32(b>>16&255), int32(b>>8&255), int32(b&255)
	a := max(pr-br, br-pr, pg-bg, bg-pg, pb-bb, bb-pb) * 64
	if a >= 255 {
		return p | 0xFF000000
	}
	inv := 256 - a - a>>7
	c := func(p, b int32) uint32 { return uint32(max(0, p-(b*inv+128)>>8)) }
	return uint32(a)<<24 | c(pr, br)<<16 | c(pg, bg)<<8 | c(pb, bb)
}

var swRows = sync.Pool{New: func() any { return new([4][]uint32) }}

// swEach: rows [y0, y1), split over the cores, each with a few rows of its own to work in
func swEach(W, y0, y1 int, f func(y int, t *[4][]uint32)) {
	parallelRows(y0, y1, func(a, b int) {
		t := swRows.Get().(*[4][]uint32)
		for i := range t {
			if cap(t[i]) < W+4 {
				t[i] = make([]uint32, W+4)
			}
			t[i] = t[i][:W]
		}
		for y := a; y < b; y++ {
			f(y, t)
		}
		swRows.Put(t)
	})
}

// slide: a row of the layer over dst, dx to the right (any fraction of a pixel), blurred over blur pixels of its way
func (l *swLayer) slide(dst []uint32, W, y int, dx, blur float64, ga uint32, t []uint32) {
	x0, x1 := int(l.x0[y]), int(l.x1[y])
	if x1 <= x0 || ga == 0 {
		return
	}
	src := l.px[y*W : (y+1)*W]
	if blur > 1.02 {
		a, b := max(0, int(math.Floor(float64(x0)+dx-blur/2))-1), min(W, int(math.Ceil(float64(x1)+dx+blur/2))+1)
		if b > a {
			boxRow(t[a:b], src, float64(a)-dx, blur)
			overRow(dst[a:b], t[a:b], ga)
		}
		return
	}
	f := math.Floor(-dx)
	i, k := int(f), uint32((-dx-f)*256+.5) // dst[x] lies between src[x+i] and the one after
	if k == 256 {
		i, k = i+1, 0
	}
	a, b := max(0, x0-i-1, -i), min(W, x1-i, W-i)
	if b <= a {
		return
	}
	if k == 0 {
		overRow(dst[a:b], src[a+i:b+i], ga)
		return
	}
	if b+i+1 > W {
		b--
	}
	mixRow(t[a:b], src[a+i:b+i], src[a+i+1:b+i+1], k)
	overRow(dst[a:b], t[a:b], ga)
}

func spread64(p uint32) uint64 {
	v := uint64(p)
	return v&0xFF | v&0xFF00<<8 | v&0xFF0000<<16 | v&0xFF000000<<24
}

// boxState18: what box1 (blit488_amd64.s) goes on from
type boxState18 struct {
	sum, ends, part [4]uint32
	inv             [4]float32
}

var lane18 = [4]uint{0, 16, 32, 48} // where spread64 has blue, green, red and alpha

// boxRow: dst[i] = the mean of src from i+at-(w-1)/2 on, w wide (fractions counted; nothing outside src). Four channels at once
func boxRow(dst, src []uint32, at, w float64) {
	const even = 0x0000FFFF0000FFFF
	w = math.Min(w, 255)
	p := at + .5 - w/2
	i := int(math.Floor(p))
	j := int(math.Floor(p + w))
	fl := uint64((1-(p-float64(i)))*256 + .5)
	fr := uint64((p+w-float64(j))*256 + .5)
	rec := uint64(65536 / w)
	n := len(src)
	get := func(k int) uint64 {
		if uint(k) < uint(n) {
			return spread64(src[k])
		}
		return 0
	}
	var sum uint64
	for k := i + 1; k < j; k++ {
		sum += get(k)
	}
	l, r := get(i), get(j)
	put := func(l, r uint64) uint32 {
		v := sum + (l*fl>>8)&0x00FF00FF00FF00FF + (r*fr>>8)&0x00FF00FF00FF00FF
		e := (v&even*rec + 0x0000800000008000) >> 16 // blue and red
		o := (v>>16&even*rec + 0x0000800000008000) >> 16
		return uint32(e&0xFF | o&0xFF<<8 | e>>32&0xFF<<16 | o>>32&0xFF<<24)
	}
	x := 0
	for x < len(dst) {
		if i >= -1 && j+1 < n { // all of it inside: no looking where it ends
			m := min(len(dst)-x, n-1-j)
			d, a, b := dst[x:x+m], src[i+1:i+1+m], src[j+1:j+1+m]
			if wide488 > 0 {
				st := boxState18{}
				for c := range st.sum { // (channel by channel, as the pixels have them)
					st.sum[c] = uint32(sum >> lane18[c] & 0xFFFF)
					st.ends[c] = uint32(l>>lane18[c]&0xFF | r>>lane18[c]&0xFF<<16)
					st.part[c], st.inv[c] = uint32(fl|fr<<16), float32(1/(256*w))
				}
				box1(&d[0], &a[0], &b[0], m, &st)
				sum, l, r = 0, 0, 0
				for c := range st.sum {
					sum |= uint64(st.sum[c]) << lane18[c]
					l |= uint64(st.ends[c]&0xFF) << lane18[c]
					r |= uint64(st.ends[c]>>16) << lane18[c]
				}
				x, i, j = x+m, i+m, j+m
				continue
			}
			for k := range d {
				if sum|l|r != 0 {
					d[k] = put(l, r)
				} else {
					d[k] = 0
				}
				l = spread64(a[k])
				sum += r - l
				r = spread64(b[k])
			}
			x, i, j = x+m, i+m, j+m
			continue
		}
		dst[x] = put(l, r)
		x, i, j = x+1, i+1, j+1
		l = get(i)
		sum += r - l
		r = get(j)
	}
}

// ---- out of focus: the page a half, a quarter and an eighth of its size, softened
type softPic struct {
	w, h int
	px   []uint32
}

func shrink2(src []uint32, w, h int, out *softPic) {
	dw, dh := (w+1)/2, (h+1)/2
	if len(out.px) != dw*dh {
		*out = softPic{dw, dh, make([]uint32, dw*dh)}
	}
	tmp := make([]uint32, dw*dh)
	avg := func(a, b uint32) uint32 { return a&b + (a^b)>>1&0x7F7F7F7F }
	parallelRows(0, dh, func(y0, y1 int) {
		for y := y0; y < y1; y++ {
			r0, r1 := src[2*y*w:(2*y+1)*w], src[2*y*w:(2*y+1)*w]
			if 2*y+1 < h {
				r1 = src[(2*y+1)*w : (2*y+2)*w]
			}
			d := tmp[y*dw : (y+1)*dw]
			for x := range d {
				a := 2 * x
				b := min(a+1, w-1)
				d[x] = avg(avg(r0[a], r1[b]), avg(r1[a], r0[b]))
			}
			for x, l := 0, d[0]; x < dw; x++ { // 1 2 1 along the row
				c := d[x]
				d[x] = avg(avg(l, d[min(x+1, dw-1)]), c)
				l = c
			}
		}
	})
	parallelRows(0, dh, func(y0, y1 int) { // and down
		for y := y0; y < y1; y++ {
			u, m, l := tmp[max(0, y-1)*dw:], tmp[y*dw:], tmp[min(dh-1, y+1)*dw:]
			d := out.px[y*dw : (y+1)*dw]
			for x := range d {
				d[x] = avg(avg(u[x], l[x]), m[x])
			}
		}
	})
}

type softMap struct {
	xs []int32
	wt [][8]uint16
	k  float64
}

func newSoftMap(p *softPic, W, level int) softMap {
	m := softMap{make([]int32, W), make([][8]uint16, W), 1 / float64(int(2)<<level)}
	for x := range m.xs {
		f := clampF((float64(x)+.5)*m.k-.5, 0, float64(p.w-1)-.001)
		i := int(f)
		t := uint16((f - float64(i)) * 256)
		m.xs[x] = int32(i)
		for k := 0; k < 4; k++ {
			m.wt[x][k], m.wt[x][4+k] = 256-t, t
		}
	}
	return m
}

func (p *softPic) row(dst []uint32, m *softMap, y int) {
	f := clampF((float64(y)+.5)*m.k-.5, 0, float64(p.h-1)-.001)
	i := int(f)
	scaleRow(dst, p.px[i*p.w:(i+1)*p.w], p.px[(i+1)*p.w:(i+2)*p.w], m.xs, m.wt, int((f-float64(i))*256))
}

// ---- how things move

// bez: a CSS cubic-bezier
func bez(x1, y1, x2, y2, t float64) float64 {
	if t <= 0 || t >= 1 {
		return clampF(t, 0, 1)
	}
	f := func(a, b, k float64) float64 { return ((1+3*a-3*b)*k*k + (3*b-6*a)*k + 3*a) * k }
	lo, hi, k := 0., 1., t
	for range 22 {
		if v := f(x1, x2, k); v < t {
			lo = k
		} else {
			hi = k
		}
		k = (lo + hi) / 2
	}
	return f(y1, y2, k)
}

func swSettle(t float64) float64 { return bez(.2, .72, .12, 1, t) } // off at once, a long soft landing
func swSweep(t float64) float64  { return bez(.52, .02, .1, 1, t) } // gathers, rushes, lands softly
func swEven(t float64) float64   { return bez(.4, 0, .18, 1, t) }   // the same, calmer
func smooth5(t float64) float64  { t = clampF(t, 0, 1); return t * t * t * (t*(t*6-15) + 10) }
func ga256(v float64) uint32     { return uint32(clampF(v, 0, 1)*256 + .5) }

// swBlur: how far something at e(t) * px travels while the shutter is open (1/48 s, a film camera's), as it's shown
func swBlur(e func(float64) float64, t, px, ms float64) float64 {
	d := math.Min(1000./48/ms/2, math.Max(0, t)) // (nothing was moving before it began)
	return math.Min(200, math.Abs(e(t+d)-e(t-d))*math.Abs(px))
}

// ---- running one

// startSwitch: the next frame's page takes over from what's shown now. dir: 1 the new page lies to the right, -1 to the left
func (u *UI) startSwitch(sw SwitchSettings, dir float64) {
	k := switchOf(sw.Kind)
	was, on := u.head.two, u.pfx != nil && u.pfx.headOn
	if speedOf(u.set.Glass.Motion) <= .001 || k == nil || u.win == nil || u.back == nil {
		u.pfx = nil
		return
	}
	if k.id == "rise" {
		u.pfx = &pageIntro{t0: -1, speed: sw.Speed}
	} else {
		b := &u.swb
		b.fit(u.W, u.H)
		if u.pfx != nil && len(u.win.Pix) == len(b.old)*4 { // (one still under way: on from exactly what's on screen)
			copy(b.old, px488(u.win.Pix, 0, u.W*u.H))
		} else {
			copy(b.old, px488(u.back.Pix, 0, u.W*u.H))
			u.ui.fillSurfaces(b.old, u.W, u.H)
		}
		u.pfx = &pageIntro{t0: -1, speed: sw.Speed, kind: k, dir: dir, ox: clampF(u.mx, 0, float64(u.W)), oy: clampF(u.my, 0, float64(u.H))}
	}
	u.pfx.headWas, u.pfx.headOn = was, on
	u.pieceRec = true
	u.pieces = nil
	u.full = true
}

func (u *UI) beginSwitch() {
	p, b, W := u.pfx, &u.swb, u.W
	b.used = time.Now()
	bg, page := px488(u.bg, 0, W*u.H), px488(u.back.Pix, 0, W*u.H)
	p.total = p.kind.ms
	switch p.kind.id {
	case "focus":
		soften(b.old, W, u.H, &b.soft[0])
		soften(page, W, u.H, &b.soft[1])
		for i := range p.maps {
			p.maps[i] = newSoftMap(&b.soft[0][i], W, i)
		}
	case "stream":
		// the cards apart from the page (one inside another moves with it), and the page without them
		m := 0
		for _, c := range p.pieces {
			in := false
			for _, o := range p.pieces[:m] {
				in = in || c.r.x >= o.r.x-1 && c.r.y >= o.r.y-1 && c.r.x+c.r.w <= o.r.x+o.r.w+1 && c.r.y+c.r.h <= o.r.y+o.r.h+1
			}
			if !in {
				p.pieces[m] = c
				m++
			}
		}
		p.pieces = p.pieces[:m]
	}
	if p.kind.lifted {
		b.from.fit(W, u.H)
		b.to.fit(W, u.H)
		b.from.lift(b.old, bg, W, 0, p.top, W, p.bt, true)
		b.to.lift(page, bg, W, 0, p.top, W, p.bt, true)
		u.headOnly(&b.from)
		u.headOnly(&b.to)
	}
}

func soften(px []uint32, W, H int, s *[3]softPic) {
	shrink2(px, W, H, &s[0])
	shrink2(s[0].px, s[0].w, s[0].h, &s[1])
	shrink2(s[1].px, s[1].w, s[1].h, &s[2])
}

// composeSwitch: one frame of it into the window. dirty: what the page itself just repainted
func (u *UI) composeSwitch(win *mCanvas, dirty []rect) {
	p, b, W, H := u.pfx, &u.swb, u.W, u.H
	if p.first {
		p.el += math.Min(u.dt, .034) * 1000 * p.speed / speedOf(u.set.Glass.Motion) // (a hitch holds it up, it never jumps)
	}
	if len(u.bg) != len(u.back.Pix) || len(b.old) != W*H || p.first && p.el >= p.total {
		u.pfx = nil
		copy(win.Pix, u.back.Pix)
		return
	}
	bg, page, out := px488(u.bg, 0, W*H), px488(u.back.Pix, 0, W*H), px488(win.Pix, 0, W*H)
	if !p.first { // (the page's first drawing, the longest frame of all, still shows the old one: nothing is skipped)
		p.first = true
		u.beginSwitch()
	} else {
		live := false
		for _, d := range dirty {
			y0, y1 := max(p.top, int(d.y)), min(p.bt, int(math.Ceil(d.y+d.h)))
			if y1 <= y0 || p.headOn && y1 <= p.pageTop && (d.x+d.w < p.head.x0 || d.x > p.head.x1) {
				continue
			}
			live = true
			if p.kind.lifted {
				b.to.lift(page, bg, W, max(0, int(d.x)), y0, min(W, int(math.Ceil(d.x+d.w))), y1, false)
				if y0 < p.pageTop {
					u.headOnly(&b.to)
				}
			}
		}
		if live && p.kind.id == "focus" {
			soften(page, W, H, &b.soft[1])
		}
	}
	copy(out[:p.top*W], page[:p.top*W]) // the header and footer are live
	copy(out[p.bt*W:], page[p.bt*W:])
	defer u.keepHead(out, page)
	t := clampF(p.el/p.total, 0, 1)
	ms := p.total / p.speed * speedOf(u.set.Glass.Motion)
	s, w := u.s, float64(W)
	row := func(px []uint32, y int) []uint32 { return px[y*W : (y+1)*W] }
	over := func(f func(d []uint32, y int, t *[4][]uint32)) {
		swEach(W, p.top, p.bt, func(y int, r *[4][]uint32) {
			d := row(out, y)
			copy(d, row(bg, y))
			f(d, y, r)
		})
	}
	switch p.kind.id {
	case "blend":
		k := ga256(bez(.3, .1, .3, 1, t))
		swEach(W, p.top, p.bt, func(y int, _ *[4][]uint32) { mixRow(row(out, y), row(b.old, y), row(page, y), k) })
	case "glide":
		far, away := 150*s*p.dir, 84*s*p.dir
		x, o := far*(1-swSettle(t)), -away*swSettle(t)
		bl, bo := swBlur(swSettle, t, far, ms), swBlur(swSettle, t, away, ms)
		in, gone := ga256(smooth5(t*2.6)), ga256(1-smooth5(t*3.4))
		over(func(d []uint32, y int, r *[4][]uint32) {
			b.from.slide(d, W, y, o, bo, gone, r[0])
			b.to.slide(d, W, y, x, bl, in, r[0])
		})
	case "whip":
		e := swSweep(t)
		bl := swBlur(swSweep, t, w, ms)
		over(func(d []uint32, y int, r *[4][]uint32) {
			b.from.slide(d, W, y, -p.dir*w*e, bl, 256, r[0])
			b.to.slide(d, W, y, p.dir*w*(1-e), bl, 256, r[0])
		})
	case "silk":
		const lag = .42
		h := float64(p.bt - p.top)
		over(func(d []uint32, y int, r *[4][]uint32) {
			q := float64(y-p.top) / h
			q = .35*q + .65*q*q*(3-2*q) // (it hangs in a curve)
			tr := t*(1+lag) - lag*q
			e := swEven(tr)
			bl := swBlur(swEven, tr, w, ms/(1+lag))
			b.from.slide(d, W, y, -p.dir*w*e, bl, 256, r[0])
			b.to.slide(d, W, y, p.dir*w*(1-e), bl, 256, r[0])
		})
	case "stream":
		u.composeStream(out, bg, t, ms)
	case "depth":
		e := swSettle(t)
		cx, cy := w/2, float64(p.top+p.bt)/2
		z0, z1 := math.Exp(.34*e), math.Exp(-.16*(1-e))
		gone, in := ga256(1-smooth5(t*2.7)), ga256(smooth5(t*2.4-.12))
		m0, m1 := &b.zm[0], &b.zm[1]
		m0.set(W, cx, z0)
		m1.set(W, cx, z1)
		over(func(d []uint32, y int, r *[4][]uint32) {
			b.to.zoom(d, W, y, p.top, p.bt, cy, m1, in, r)
			b.from.zoom(d, W, y, p.top, p.bt, cy, m0, gone, r)
		})
	case "turn":
		th := swEven(t) * math.Pi / 2
		cy := float64(p.top+p.bt) / 2
		f0, f1 := &b.tm[0], &b.tm[1]
		f0.set(W, -p.dir*th)
		f1.set(W, p.dir*(math.Pi/2-th))
		over(func(d []uint32, y int, _ *[4][]uint32) {
			b.from.turn(d, W, y, p.top, p.bt, cy, f0)
			b.to.turn(d, W, y, p.top, p.bt, cy, f1)
		})
	case "focus":
		// how far out of focus each is, and which one is seen
		v0, v1 := 3*easeOutCubic(t/.6), 3*(1-swSettle((t-.24)/.76))
		k := ga256(smooth5((t - .1) / .44))
		swEach(W, p.top, p.bt, func(y int, r *[4][]uint32) {
			if k < 256 {
				b.softRow(r[0], row(b.old, y), 0, v0, y, p, r[2])
			}
			if k > 0 {
				b.softRow(r[1], row(page, y), 1, v1, y, p, r[2])
			}
			switch {
			case k == 0:
				copy(row(out, y), r[0])
			case k == 256:
				copy(row(out, y), r[1])
			default:
				mixRow(row(out, y), r[0], r[1], k)
			}
		})
	case "ripple":
		u.composeRipple(out, page, t)
	case "liquid":
		u.composeLiquid(out, page, t)
	}
}

// ---- Depth
type zoomMap struct {
	a, b int // the columns the page reaches
	z    float64
	xs   []int32
	wt   [][8]uint16
}

func (m *zoomMap) set(W int, cx, z float64) {
	if len(m.xs) != W {
		m.xs, m.wt = make([]int32, W), make([][8]uint16, W)
	}
	m.z, m.a, m.b = z, W, 0
	for x := range m.xs {
		f := (float64(x)+.5-cx)/z + cx - .5
		if f < -.5 || f > float64(W)-.5 {
			continue
		}
		f = clampF(f, 0, float64(W-1))
		i := math.Min(math.Floor(f), float64(W-2))
		t := uint16((f - i) * 256)
		m.xs[x] = int32(i)
		for k := 0; k < 4; k++ {
			m.wt[x][k], m.wt[x][4+k] = 256-t, t
		}
		m.a, m.b = min(m.a, x), x+1
	}
}

func (l *swLayer) zoom(d []uint32, W, y, top, bt int, cy float64, m *zoomMap, ga uint32, r *[4][]uint32) {
	if ga == 0 || m.b <= m.a {
		return
	}
	f := (float64(y)+.5-cy)/m.z + cy - .5
	i := int(math.Floor(f))
	ty := int((f - math.Floor(f)) * 256)
	get := func(i int, z []uint32) ([]uint32, bool) {
		if i < top || i >= bt || l.x1[i] <= l.x0[i] {
			clear(z)
			return z, false
		}
		return l.px[i*W : (i+1)*W], true
	}
	r0, ok0 := get(i, r[1])
	r1, ok1 := get(i+1, r[2])
	if !ok0 && !ok1 {
		return
	}
	scaleRow(r[0][m.a:m.b], r0, r1, m.xs[m.a:m.b], m.wt[m.a:m.b], ty)
	overRow(d[m.a:m.b], r[0][m.a:m.b], ga)
}

// ---- Turn: the sides of a cube as deep as the window is wide, seen from a little over two widths away
type turnMap struct {
	a, b int
	u    []int32  // the page's column behind each of the window's
	k    []uint32 // how far to the next one, of 256
	z    []int64  // and how much smaller it is there (1/scale), of 65536
	ga   uint32
}

func (m *turnMap) set(W int, th float64) {
	h := float64(W) / 2
	D := 2.3 * float64(W)
	sn, cs := math.Sincos(th)
	if len(m.u) != W {
		m.u, m.k, m.z = make([]int32, W), make([]uint32, W), make([]int64, W)
	}
	m.a, m.b = W, 0
	if cs <= .004 {
		return
	}
	E := D + h + h*(cs+math.Abs(sn)-1)               // (it steps back as it turns, so its near corner never leaves the window)
	m.ga = ga256(1 - .8*math.Pow(math.Abs(sn), 1.4)) // (it turns out of the light)
	for x := range m.u {
		sx := float64(x) + .5 - h
		den := sx*sn - D*cs
		if den > -1e-6 {
			continue
		}
		v := (D*h*sn - sx*(E-h*cs)) / den
		if v < -h || v > h {
			continue
		}
		c := clampF(v+h-.5, 0, float64(W)-1.001)
		m.u[x], m.k[x], m.z[x] = int32(c), uint32((c-math.Floor(c))*256), int64((E-h*cs+v*sn)/D*65536)
		m.a, m.b = min(m.a, x), x+1
	}
}

func (l *swLayer) turn(d []uint32, W, y, top, bt int, cy float64, m *turnMap) {
	if m.b <= m.a || m.ga == 0 {
		return
	}
	dy, c := int64(float64(y)+.5-cy), int64((cy-.5)*65536)
	lo, hi := int64(top)<<16, int64(bt-1)<<16
	ga := m.ga
	us, ks, zs, d := m.u[m.a:m.b], m.k[m.a:m.b], m.z[m.a:m.b], d[m.a:m.b]
	if len(ks) != len(us) || len(zs) != len(us) || len(d) != len(us) {
		return
	}
	half := int64((float64(y) + .5 - cy - float64(dy)) * 65536)
	for x, i := range us {
		v := c + dy*zs[x] + half*zs[x]>>16
		if v < lo || v >= hi { // (its first and last rows end where the page does)
			if v < lo-1<<15 || v >= hi+1<<15 {
				continue
			}
			v = min(max(v, lo), hi-1)
		}
		o := int(v>>16)*W + int(i)
		p, q := l.px[o:o+2:o+2], l.px[o+W:o+W+2:o+W+2]
		p0, p1, q0, q1 := p[0], p[1], q[0], q[1]
		if p0|p1|q0|q1 == 0 {
			continue
		}
		s := p0
		if p0 != p1 || p0 != q0 || p0 != q1 {
			ty := uint32(v>>8) & 255
			s = mix32(mix32(p0, p1, ks[x]), mix32(q0, q1, ks[x]), ty)
		}
		if s >= 0xFF000000 {
			d[x] = mix32(d[x], s, ga)
		} else {
			d[x] = over1(d[x], s, ga)
		}
	}
}

// ---- Focus pull
func (b *swBuffers) softRow(dst, sharp []uint32, which int, v float64, y int, p *pageIntro, t []uint32) {
	i := min(int(v), 2)
	k := ga256(v - float64(i))
	pic := func(i int, d []uint32) {
		if i == 0 {
			copy(d, sharp)
		} else {
			b.soft[which][i-1].row(d, &p.maps[i-1], y)
		}
	}
	pic(i, dst)
	if k > 0 {
		pic(i+1, t)
		mixRow(dst, dst, t, k)
	}
}

// ---- Stream: every card on its own, the first ones first
func (u *UI) composeStream(out, bg []uint32, t, ms float64) {
	p, b, W, s := u.pfx, &u.swb, u.W, u.s
	n := len(p.pieces)
	gap := math.Min(.055, .42/math.Max(1, float64(n-1)))
	long := 1 - gap*float64(max(0, n-1))
	far := 260 * s * p.dir
	gone := ga256(1 - smooth5(t*4))
	o := -90 * s * p.dir * swSettle(t)
	bo := swBlur(swSettle, t, 90*s, ms)
	rest := ga256(smooth5(t * 2.2))
	type at struct {
		x0, x1, y0, y1 int
		dx, blur       float64
		ga             uint32
	}
	ps := make([]at, 0, n)
	for i, c := range p.pieces {
		q := (t - gap*float64(i)) / long
		a := at{max(0, int(c.r.x)), min(W, int(math.Ceil(c.r.x+c.r.w))), max(p.top, int(c.r.y)), min(p.bt, int(math.Ceil(c.r.y+c.r.h))), 0, 0, 0}
		if q > 0 {
			a.dx, a.blur, a.ga = far*(1-swSettle(q)), swBlur(swSettle, q, far, ms*long), ga256(smooth5(q*2.4))
		}
		ps = append(ps, a)
	}
	swEach(W, p.top, p.bt, func(y int, r *[4][]uint32) {
		d := out[y*W : (y+1)*W]
		copy(d, bg[y*W:(y+1)*W])
		b.from.slide(d, W, y, o, bo, gone, r[0])
		// what isn't a card just comes up
		on, x := p.cover[y], 0
		src := b.to.px[y*W : (y+1)*W]
		for i := 0; ; i += 2 {
			e := W
			if i < len(on) {
				e = int(on[i])
			}
			if e > x {
				overRow(d[x:e], src[x:e], rest)
			}
			if i >= len(on) {
				break
			}
			x = int(on[i+1])
		}
		for i := range ps {
			if c := &ps[i]; y >= c.y0 && y < c.y1 && c.ga > 0 && c.x1 > c.x0 {
				one := swLayer{px: src[c.x0:c.x1], x0: []int32{0}, x1: []int32{int32(c.x1 - c.x0)}}
				one.slideIn(d, c.x0, c.dx, c.blur, c.ga, r[0])
			}
		}
	})
}

// slideIn: slide, for a stretch of a row that starts at x (its ends are its own: nothing beside it comes along)
func (l *swLayer) slideIn(d []uint32, x int, dx, blur float64, ga uint32, t []uint32) {
	at := float64(x) + dx
	w := math.Max(1, blur)
	n := len(l.px)
	if n == 0 {
		return
	}
	if blur <= 1.02 && math.Abs(at-math.Round(at)) < .002 {
		o := int(math.Round(at))
		if a, b := max(0, -o), min(n, len(d)-o); b > a {
			overRow(d[o+a:o+b], l.px[a:b], ga)
		}
		return
	}
	if blur <= 1.02 { // between two pixels
		o := int(math.Floor(at))
		k := uint32((at-float64(o))*256 + .5) // how much of the one on the left
		if k == 256 {
			o, k = o+1, 0
		}
		if o >= 0 && o < len(d) {
			d[o] = over1(d[o], l.px[0], ga*(256-k)>>8)
		}
		if a, b := max(1, -o), min(n, len(d)-o); b > a {
			mixRow(t[:b-a], l.px[a:b], l.px[a-1:b-1], k)
			overRow(d[o+a:o+b], t[:b-a], ga)
		}
		if o+n >= 0 && o+n < len(d) {
			d[o+n] = over1(d[o+n], l.px[n-1], ga*k>>8)
		}
		return
	}
	a, b := max(0, int(math.Floor(at-w/2))-1), min(len(d), int(math.Ceil(at+float64(n)+w/2))+1)
	if b > a {
		boxRow(t[a:b], l.px, float64(a)-at, w)
		overRow(d[a:b], t[a:b], ga)
	}
}

// ---- glass edges (Ripple and Liquid)

// lens: how the glass at a wave's edge bends and lights what's under it, by the distance from the edge in quarter pixels
type lens struct {
	half  float64
	shift []float32 // px along the wave's way
	mix   []uint32  // 0 the old page .. 256 the new one
	light []uint32  // white over it, of 256
}

func newLens(half, bend, light float64) lens {
	n := int(half*8) + 2
	l := lens{half, make([]float32, n), make([]uint32, n), make([]uint32, n)}
	for i := range l.shift {
		q := (float64(i)/4 - half) / half // -1 inside the new page .. 1 out in the old one
		b := 1 - q*q
		l.shift[i] = float32(-bend * math.Sin(q*math.Pi) * b)
		l.mix[i] = ga256(1 - smooth5((q+.16)/.32))
		rim := math.Exp(-math.Pow((q-.02)/.07, 2)) + .42*math.Exp(-math.Pow((q-.44)/.16, 2)) + .3*math.Exp(-math.Pow((q+.5)/.2, 2))
		l.light[i] = ga256(light * rim * math.Min(1, b*3))
	}
	return l
}

// sample2: px at (x, y), between four, kept within the page's rows
func sample2(px []uint32, W, top, bt int, x, y float32) uint32 {
	x, y = min(max(x, 0), float32(W)-1.01), min(max(y, float32(top)), float32(bt)-1.01)
	i, j := int(x), int(y)
	o := j*W + i
	p, q := px[o:o+2:o+2], px[o+W:o+W+2:o+W+2]
	tx, ty := uint32((x-float32(i))*256), uint32((y-float32(j))*256)
	return mix32(mix32(p[0], p[1], tx), mix32(q[0], q[1], tx), ty)
}

func (u *UI) composeRipple(out, page []uint32, t float64) {
	p, b, W, s := u.pfx, &u.swb, u.W, u.s
	ox, oy := p.ox, clampF(p.oy, 0, float64(u.H))
	reach := 0.
	for _, c := range [][2]float64{{0, float64(p.top)}, {float64(W), float64(p.top)}, {0, float64(p.bt)}, {float64(W), float64(p.bt)}} {
		reach = math.Max(reach, math.Hypot(ox-c[0], oy-c[1]))
	}
	half := 62 * s
	e := bez(.3, .12, .3, 1, t)
	R := e*(reach+1.2*half) - .2*half
	env := smooth5(t*7) * (1 - .55*t)
	ln := newLens(half, 30*s*env, .5*env)
	tint := lensTint()
	in, on := R-half, R+half
	swEach(W, p.top, p.bt, func(y int, _ *[4][]uint32) {
		d, a, n := out[y*W:(y+1)*W], b.old[y*W:(y+1)*W], page[y*W:(y+1)*W]
		dy := float64(y) + .5 - oy
		q := on*on - dy*dy
		if on <= 0 || q <= 0 {
			copy(d, a)
			return
		}
		h := math.Sqrt(q)
		l, r := clampI(int(ox-h), 0, W), clampI(int(ox+h)+1, 0, W)
		copy(d[:l], a[:l])
		copy(d[r:], a[r:])
		i0, i1 := r, r // all the new page between the two sides of the ring
		if in > 0 && in*in > dy*dy {
			h := math.Sqrt(in*in - dy*dy)
			if i0, i1 = clampI(int(ox-h)+1, l, r), clampI(int(ox+h), l, r); i1 > i0 {
				copy(d[i0:i1], n[i0:i1])
			} else {
				i0, i1 = r, r
			}
		}
		fy := float32(dy)
		band := func(x0, x1 int) {
			for x := x0; x < x1; x++ {
				fx := float32(float64(x) + .5 - ox)
				dist := float32(math.Sqrt(float64(fx*fx + fy*fy)))
				d[x] = ln.at(b.old, page, W, p.top, p.bt, x, y, float64(dist)-R, fx/max(dist, 1), fy/max(dist, 1), tint)
			}
		}
		band(l, i0)
		band(i1, r)
	})
}

// at: the pixel at x, y, off px outside the edge, the wave going (nx, ny)
func (l *lens) at(old, page []uint32, W, top, bt, x, y int, off float64, nx, ny float32, tint uint32) uint32 {
	k := int((off + l.half) * 4)
	if k < 0 {
		return page[y*W+x]
	}
	if k >= len(l.shift) {
		return old[y*W+x]
	}
	sx, sy := float32(x)+nx*l.shift[k], float32(y)+ny*l.shift[k]
	var c uint32
	switch m := l.mix[k]; m {
	case 0:
		c = sample2(old, W, top, bt, sx, sy)
	case 256:
		c = sample2(page, W, top, bt, sx, sy)
	default:
		c = mix32(sample2(old, W, top, bt, sx, sy), sample2(page, W, top, bt, sx, sy), m)
	}
	if li := l.light[k]; li > 0 {
		c = mix32(c, tint, li)
	}
	return c
}

func lensTint() uint32 {
	c := accFx()
	if T.text.R+T.text.G+T.text.B < 380 { // (a light theme: the light on it is the accent, white wouldn't show)
		c = accentOne()
	}
	return 0xFF000000 | uint32(c.R)<<16 | uint32(c.G)<<8 | uint32(c.B)
}

func (u *UI) composeLiquid(out, page []uint32, t float64) {
	p, b, W, s := u.pfx, &u.swb, u.W, u.s
	half := 84 * s
	h := float64(p.bt - p.top)
	swing := math.Min(70*s, .12*float64(W)) * math.Sin(math.Pi*clampF(t, 0, 1))
	lim := .2 * half // (the edge alone: the glass round it grows as it comes in and is gone as it leaves)
	e := bez(.42, .06, .22, 1, t)
	front := -lim + (float64(W)+2*lim)*e // how far it has come, from the side it comes from
	env := smooth5(t*7) * smooth5((1-t)*7)
	ln := newLens(half, 40*s*env, .55*env)
	tint := lensTint()
	swEach(W, p.top, p.bt, func(y int, _ *[4][]uint32) {
		q := float64(y-p.top) / h
		a1, a2, a3 := q*4.4+t*7.5, q*9.1-t*5.2+1.3, q*15.7+t*10.5+.4
		f := front + swing*(.62*math.Sin(a1)+.28*math.Sin(a2)+.1*math.Sin(a3))
		slope := swing * (.62*4.4*math.Cos(a1) + .28*9.1*math.Cos(a2) + .1*15.7*math.Cos(a3)) / h
		nl := 1 / math.Sqrt(1+slope*slope)
		d, o, n := out[y*W:(y+1)*W], b.old[y*W:(y+1)*W], page[y*W:(y+1)*W]
		nx, ny := nl, -slope*nl
		// in the window: the new page lies on p.dir's side of the edge
		edge := f
		if p.dir > 0 {
			edge, nx = float64(W)-f, -nx
		}
		w := half / nl
		x0, x1 := clampI(int(math.Floor(edge-w)), 0, W), clampI(int(math.Ceil(edge+w)), 0, W)
		if p.dir > 0 {
			copy(d[:x0], o[:x0])
			copy(d[x1:], n[x1:])
		} else {
			copy(d[:x0], n[:x0])
			copy(d[x1:], o[x1:])
		}
		for x := x0; x < x1; x++ {
			off := (float64(x) + .5 - edge) * nl
			if p.dir > 0 {
				off = -off
			}
			d[x] = ln.at(b.old, page, W, p.top, p.bt, x, y, off, float32(nx), float32(ny), tint)
		}
	})
}

// startPageFx: the entrance of what isn't a page of its own (Library's viewer opening and closing): its cards rise
func (u *UI) startPageFx() {
	if p := u.pfx; p != nil && p.kind != nil && !p.first { // (a page switch closed it: that one runs)
		return
	}
	sw := *u.sw()
	if sw.Kind != "none" {
		sw.Kind = "rise"
	}
	u.startSwitch(sw, 1)
}

// pageDir: which side of the open page p is on, by the tabs
func (a *appUI) pageDir(p int) float64 {
	ids, _, _, _ := a.navPages()
	at, to := -1, -1
	for i, id := range ids {
		if id == a.u.page {
			at = i
		}
		if id == p {
			to = i
		}
	}
	if at >= 0 && to >= 0 && to < at {
		return -1
	}
	return 1
}

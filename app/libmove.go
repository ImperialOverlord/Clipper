package main

// The library's cards when a clip goes or comes: the ones after it move along, one place after the other, into the new order - out at
// the end of a row and in at the start of the next, like a belt. Each follows a critically damped spring, so one that's still under way
// when the next clip goes just carries on from where it is. Pictures already there are kept (keepThumbs), never loaded again.

import (
	"math"
	"strconv"
	"unsafe"
)

type libSlot struct {
	p, v float64 // the place it's at in the order (between two while it moves), and its speed in places a second
	wait float64 // s until it sets off
	in   float64 // 0..1: how far a new one has come up
}

// libGhost: a card that's gone, fading where it was
type libGhost struct {
	at   float64
	left float64 // 1..0
	face libFace
}

type libFace struct {
	x, y float64 // where it was last drawn, in the window
	it   LibItem
	th   *Thumb
	tint string
	sel  float64
	in   float64 // how far its picture has come in (thumbIn18)
	only bool    // its picture by itself (cardPicture)
}

type libMoves struct {
	items  []LibItem // the list as it was last shown
	gen    int
	cols   int
	filter string
	faces  map[string]libFace // the cards last shown, by path
	slots  map[string]*libSlot
	ghosts []libGhost
	h, hv  float64 // how much longer the page still is than it will be
	fresh  bool    // (nothing has moved yet: the first frame, the longest, shows it all as it was)
	frame  uint64
	pad    zoomMap
	row    []uint32
	draws  []libDraw // what drawCards has to draw
	query  string
	flies  map[string]*libFly
	cardW  float64
	view   rect // what the list shows of itself
	pieces cardPieces18
	outs   []libOut
}

// libFly: a card that glides straight to its place when the whole list changed (another game, a search, another order): how far off it still
// is. libOut: one that leaves the window, or the list
type libFly struct {
	x, y, vx, vy float64
	wait, in     float64
}

type libOut struct {
	face           libFace
	x, y           float64
	dx, dy, vx, vy float64 // how far it still has to go
	left           float64
}

// libPlace: where the cards are
type libPlace struct {
	view         rect // what shows of the list
	x0, edge     float64
	sx, sy, w, h float64
	cols         int
	sc           *scroller
}

func (g *libPlace) at(i int, pos float64) (x, y float64) {
	return g.x0 + float64(i%g.cols)*g.sx, g.view.y + g.edge - pos + float64(i/g.cols)*g.sy
}

func (m *libMoves) forget() { *m = libMoves{} }

// springTo: a critically damped spring towards to, exact at any frame rate
func springTo(p, v *float64, to, w, dt float64) {
	d := *p - to
	k := (*v + w*d) * dt
	e := math.Exp(-w * dt)
	*p = to + (d+k)*e
	*v = (*v - w*k) * e
}

const libSpring, libGlide = 13.5, 15.

// few: a clip or two went or came, the rest are as they were: they move up (change). false: the list is another one, or in another order
func (m *libMoves) few(items []LibItem) bool {
	was := make(map[string]int, len(m.items))
	for i := range m.items {
		was[m.items[i].P] = i
	}
	last, new_, kept := -1, 0, 0
	for i := range items {
		j, ok := was[items[i].P]
		if !ok {
			new_++
			continue
		}
		kept++
		if j < last {
			return false
		}
		last = j
	}
	return new_ <= 3 && len(m.items)-kept <= 3 || kept == 0 && new_ == len(m.items) && new_ > 0 // (renamed all at once: change knows)
}

// reshuffle: another list in the same place. What's in both glides from where it was to where it is now, whatever has no place on screen any
// more goes out towards where it went, or fades if it's gone, and the rest comes in from where it was, or up if it's new. Only what's on
// screen before or after is touched: ten thousand clips move like ten
func (m *libMoves) reshuffle(items []LibItem, g *libPlace, top bool) {
	rows := func(n int) float64 { return float64((n + g.cols - 1) / g.cols) }
	was := make(map[string]int, len(m.items))
	for i := range m.items {
		was[m.items[i].P] = i
	}
	pos := 0.
	if g.sc != nil {
		if !top {
			pos = clampF(g.sc.pos, 0, math.Max(0, rows(len(items))*g.sy-g.view.h))
		}
		g.sc.pos, g.sc.target, g.sc.v = pos, pos, 0
	}
	flies := map[string]*libFly{}
	r0 := max(0, int((pos-g.h)/g.sy))
	r1 := int((pos+g.view.h)/g.sy) + 1
	lo, hi := math.MaxInt, -1 // what was on screen, by its place in the old list
	for p := range m.faces {
		if i, ok := was[p]; ok {
			lo, hi = min(lo, i), max(hi, i)
		}
	}
	shown := map[string]bool{}
	k := 0.
	for i := r0 * g.cols; i < min(len(items), (r1+1)*g.cols); i++ {
		p := items[i].P
		shown[p] = true
		x, y := g.at(i, pos)
		if f, ok := m.faces[p]; ok {
			if fl := (&libFly{x: f.x - x, y: f.y - y, in: 1}); fl.x != 0 || fl.y != 0 {
				if o := m.flies[p]; o != nil {
					fl.vx, fl.vy, fl.in = o.vx, o.vy, o.in
				}
				flies[p] = fl
			}
			continue
		}
		fl := &libFly{wait: .012 * math.Min(12, k)}
		k++
		if j, ok := was[p]; ok { // (it was further down, or up)
			fl.y = .8 * g.sy
			if j < lo {
				fl.y = -fl.y
			}
		}
		flies[p] = fl
	}
	at := map[string]int{}
	for i := range items {
		if _, ok := m.faces[items[i].P]; ok {
			at[items[i].P] = i
		}
	}
	m.outs = m.outs[:0]
	for p, f := range m.faces {
		if shown[p] {
			continue
		}
		o := libOut{face: f, x: f.x, y: f.y, left: 1}
		if i, ok := at[p]; ok {
			x, y := g.at(i, pos)
			o.x, o.y = x, clampF(y, f.y-1.5*g.view.h, f.y+1.5*g.view.h)
			o.dx, o.dy = f.x-o.x, f.y-o.y
		}
		m.outs = append(m.outs, o)
	}
	m.flies, m.slots, m.ghosts, m.h, m.hv = flies, nil, nil, 0, 0
	m.fresh = true
}

// update: once a frame. perRow: the height of a row
func (m *libMoves) update(u *UI, lib LibState, g libPlace, query string) {
	cols, perRow := g.cols, g.sy
	m.cardW, m.view = g.w, g.view
	defer func() {
		m.items, m.gen, m.cols, m.filter, m.query = lib.Items, lib.Gen, cols, u.tools.filter, query
	}()
	k := speedOf(u.set.Glass.Motion)
	if k <= .001 || cols != m.cols || u.pfx != nil || m.faces == nil {
		m.slots, m.ghosts, m.h, m.flies, m.outs = nil, nil, 0, nil, nil
		if k <= .001 || m.faces == nil || cols != m.cols {
			return
		}
	}
	if u.pfx == nil {
		switch {
		case u.tools.filter != m.filter || query != m.query && lib.Gen != m.gen:
			m.reshuffle(lib.Items, &g, true)
		case lib.Gen != m.gen && !m.few(lib.Items):
			m.reshuffle(lib.Items, &g, false)
		case lib.Gen != m.gen && len(m.items) > 0 && len(lib.Items) > 0:
			m.change(lib.Items, cols, perRow)
		}
	}
	if len(m.slots)+len(m.ghosts)+len(m.flies)+len(m.outs) == 0 && m.h == 0 {
		return
	}
	u.busy = true
	if m.frame == u.frameNo { // (a frame can be laid out twice)
		return
	}
	m.frame = u.frameNo
	if m.fresh {
		m.fresh = false
		return
	}
	dt := math.Min(u.dt, .034) / k
	left := m.ghosts[:0]
	for _, g := range m.ghosts {
		if g.left -= dt / .2; g.left > 0 {
			left = append(left, g)
		}
	}
	m.ghosts = left
	outs := m.outs[:0]
	for _, o := range m.outs {
		springTo(&o.dx, &o.vx, 0, libGlide, dt)
		springTo(&o.dy, &o.vy, 0, libGlide, dt)
		if o.left -= dt / .24; o.left > 0 {
			outs = append(outs, o)
		}
	}
	m.outs = outs
	for p, f := range m.flies {
		d := dt
		if f.wait > 0 {
			if f.wait -= dt; f.wait > 0 {
				continue
			}
			d = -f.wait
		}
		springTo(&f.x, &f.vx, 0, libGlide, d)
		springTo(&f.y, &f.vy, 0, libGlide, d)
		f.in = math.Min(1, f.in+d/.24)
		if math.Abs(f.x)+math.Abs(f.y) < .3 && math.Abs(f.vx)+math.Abs(f.vy) < 6 && f.in == 1 {
			delete(m.flies, p)
		}
	}
	if springTo(&m.h, &m.hv, 0, libSpring, dt); math.Abs(m.h) < .5 {
		m.h, m.hv = 0, 0
	}
	at := m.where(lib.Items)
	for p, s := range m.slots {
		d := dt
		if s.wait > 0 {
			if s.wait -= dt; s.wait > 0 {
				continue
			}
			d = -s.wait
		}
		to := float64(at[p])
		springTo(&s.p, &s.v, to, libSpring, d)
		s.in = math.Min(1, s.in+d/.26)
		if math.Abs(s.p-to) < 2e-4 && math.Abs(s.v) < .004 && s.in == 1 {
			delete(m.slots, p)
		}
	}
}

// where: the places of the cards under way
func (m *libMoves) where(items []LibItem) map[string]int {
	at := make(map[string]int, len(m.slots))
	for i := range items {
		if _, ok := m.slots[items[i].P]; ok {
			at[items[i].P] = i
		}
	}
	return at
}

func (m *libMoves) change(items []LibItem, cols int, perRow float64) {
	was := make(map[string]int, len(m.items))
	for i := range m.items {
		was[m.items[i].P] = i
	}
	now := make(map[string]bool, len(items))
	kept := 0
	for i := range items {
		now[items[i].P] = true
		if _, ok := was[items[i].P]; ok {
			kept++
		}
	}
	// a renamed clip is the same card in the same place
	if len(items) == len(m.items) {
		same := true
		for i := range items {
			same = same && items[i].Z == m.items[i].Z && items[i].M == m.items[i].M
		}
		if same {
			for i := range items {
				if s := m.slots[m.items[i].P]; s != nil && items[i].P != m.items[i].P {
					delete(m.slots, m.items[i].P)
					m.slots[items[i].P] = s
				}
			}
			return
		}
	}
	if kept == 0 { // (another folder altogether)
		m.slots, m.ghosts, m.h = nil, nil, 0
		return
	}
	first := -1 // where the order changes
	lo, hi := math.MaxInt, -1
	for p := range m.faces { // the cards on screen
		i, ok := was[p]
		if !ok {
			continue
		}
		lo, hi = min(lo, i), max(hi, i)
		if !now[p] {
			at := float64(i)
			if s := m.slots[p]; s != nil {
				at = s.p
			}
			m.ghosts = append(m.ghosts, libGhost{at: at, left: 1, face: m.faces[p]})
		}
	}
	slots := map[string]*libSlot{}
	most := float64(3 * cols)
	for i := range items {
		it := &items[i]
		if j, ok := was[it.P]; ok {
			p, v := float64(j), 0.
			if s := m.slots[it.P]; s != nil {
				p, v = s.p, s.v
			} else if i == j {
				continue
			}
			if i > hi+cols && j > hi+cols || i < lo-cols && j < lo-cols {
				continue // (nowhere near)
			}
			s := &libSlot{p: clampF(p, float64(i)-most, float64(i)+most), v: v, in: 1}
			if s.p != p {
				s.v, s.in = 0, 0
			}
			if first < 0 {
				first = i
			}
			if v == 0 {
				s.wait = .045 + .012*math.Min(16, float64(max(0, i-first)))
			}
			slots[it.P] = s
		} else if i >= lo-cols && i <= hi+cols {
			if first < 0 {
				first = i
			}
			slots[it.P] = &libSlot{p: float64(i), wait: .1}
		}
	}
	m.slots = slots
	rows := func(n int) float64 { return float64((n + cols - 1) / cols) }
	m.h += (rows(len(m.items)) - rows(len(items))) * perRow
	m.fresh = true
}

// spread: how far past the shown places cards may still be
func (m *libMoves) spread() int {
	if len(m.slots) == 0 {
		return 0
	}
	return 3 * m.cols
}

// each: where a card at place p is drawn: in one cell, or half out at a row's end and half in at the next one's start
func (m *libMoves) each(p float64, cols int, f func(row int, col, a float64)) {
	r := math.Floor(p / float64(cols))
	c := p - r*float64(cols)
	if o := c - float64(cols-1); o > 1e-6 {
		f(int(r), c, 1-smooth5(o))
		f(int(r)+1, o-1, smooth5(o))
		return
	}
	f(int(r), c, 1)
}

type libDraw struct {
	p       *glassPiece
	x       float64
	y       int
	blur, a float64
}

// tall: a card's picture blurred along its way up or down, by px
func tall18(p *glassPiece, px float64) *glassPiece {
	pad := int(math.Ceil(px/2)) + 1
	q := &glassPiece{w: p.w, h: p.h + 2*pad, px: make([]byte, p.w*(p.h+2*pad)*4)}
	src := make([]uint32, p.w*(p.h+2*pad))
	copy(src[pad*p.w:], px488(p.px, 0, p.w*p.h))
	boxCols(px488(q.px, 0, q.w*q.h), src, p.w, 0, 0, p.w, q.h, px)
	return q
}

// drawCards: the pictures of the cards under way, at any fraction of a pixel and blurred a little along their way, split over the cores
func (m *libMoves) drawCards(c *mCanvas) {
	x0, x1 := c.clip[0]-c.OX, c.clip[2]-c.OX
	if len(m.draws) > 0 && x1 > x0 {
		parallelRows(c.clip[1], c.clip[3], func(y0, y1 int) {
			t := swRows.Get().(*[4][]uint32)
			if cap(t[0]) < x1-x0 {
				t[0] = make([]uint32, x1-x0)
			}
			row := t[0][:x1-x0]
			for i := range m.draws {
				d := &m.draws[i]
				ga := ga256(d.a * c.Alpha)
				at := d.x - float64(c.OX+x0)
				l := math.Floor(at)
				for y := max(y0, d.y); y < min(y1, d.y+d.p.h) && ga > 0; y++ {
					one := swLayer{px: px488(d.p.px, (y-d.y)*d.p.w*4, d.p.w)}
					one.slideIn(px488(c.Pix, ((y-c.OY)*c.W+x0)*4, x1-x0), int(l), at-l, d.blur, ga, row)
				}
			}
			swRows.Put(t)
		})
	}
	clear(m.draws)
	m.draws = m.draws[:0]
}

// zoomCard: a card's picture z of its size about its middle
func (m *libMoves) zoomCard(c *mCanvas, p *glassPiece, x float64, y int, z, a float64) {
	ga := ga256(a * c.Alpha)
	if ga == 0 || p.w < 2 || p.h < 2 {
		return
	}
	m.pad.set(p.w, float64(p.w)/2, z)
	X := int(math.Floor(x))
	a0, a1 := max(m.pad.a, c.clip[0]-X), min(m.pad.b, c.clip[2]-X)
	if a1 <= a0 {
		return
	}
	if len(m.row) < p.w {
		m.row = make([]uint32, p.w)
	}
	cy := float64(p.h) / 2
	src := px488(p.px, 0, p.w*p.h)
	for j := max(0, c.clip[1]-y); j < p.h && y+j < c.clip[3]; j++ {
		f := (float64(j)+.5-cy)/z + cy - .5
		if f < -.5 || f > float64(p.h)-.5 {
			continue
		}
		f = clampF(f, 0, float64(p.h)-1.001)
		i := int(f)
		t := m.row[a0:a1]
		scaleRow(t, src[i*p.w:(i+1)*p.w], src[(i+1)*p.w:(i+2)*p.w], m.pad.xs[a0:a1], m.pad.wt[a0:a1], int((f-float64(i))*256))
		overRow(px488(c.Pix, ((y+j-c.OY)*c.W+X+a0-c.OX)*4, a1-a0), t, ga)
	}
}

// facePiece: a library card as a picture of its own, for a card that will come to rest at r
func (a *appUI) facePiece(f libFace, r rect) (*glassPiece, float64) {
	u := a.u
	pad := math.Ceil(6 * u.s)
	at := uintptr(0)
	if f.th != nil {
		at = uintptr(unsafe.Pointer(f.th))
	}
	sub := strconv.FormatBool(f.only) + "|" + ftoa(math.Round(f.sel*16)) + "|" + ftoa(math.Round(f.in*12)) + "|" + f.tint + "|" + itoa(int(at))
	p := a.libMv.pieces.get(cardKey18{f.it.P + "|" + sub + "|" + T.key, u.s, r.w, r.x - math.Floor(r.x), r.y - math.Floor(r.y)}, u, func() *glassPiece {
		pw, ph := int(math.Ceil(r.w+2*pad)), int(math.Ceil(r.h+2*pad))
		c := &mCanvas{W: pw, H: ph, Pix: make([]byte, pw*ph*4), Alpha: 1, base: [4]int{0, 0, pw, ph}}
		c.resetClip()
		u.libFace(c, rect{pad + r.x - math.Floor(r.x), pad + r.y - math.Floor(r.y), r.w, r.h}, f, 0)
		return &glassPiece{0, 0, pw, ph, c.Pix}
	})
	return p, pad
}

// cardPieces18: the pictures of the cards, made once; the ones not shown for the longest go first when there are too many (a few windows' worth),
// and all of them with the page
type cardKey18 struct {
	what         string
	s, w, fx, fy float64
}
type cardPieces18 struct {
	m     map[cardKey18]*cardPiece18
	bytes int
}
type cardPiece18 struct {
	p    *glassPiece
	used uint64
}

func (c *cardPieces18) get(k cardKey18, u *UI, make_ func() *glassPiece) *glassPiece {
	if e := c.m[k]; e != nil {
		e.used = u.frameNo
		return e.p
	}
	if c.m == nil {
		c.m = map[cardKey18]*cardPiece18{}
	}
	p := make_()
	c.m[k] = &cardPiece18{p, u.frameNo}
	c.bytes += len(p.px)
	for most := max(24<<20, 4*u.W*u.H*4); c.bytes > most; {
		var old cardKey18
		at := u.frameNo
		for k, e := range c.m {
			if e.used < at {
				old, at = k, e.used
			}
		}
		if at == u.frameNo { // (all of them are on screen)
			break
		}
		c.bytes -= len(c.m[old].p.px)
		delete(c.m, old)
	}
	return p
}

// keepThumbs: the pictures of a new list's clips that the old one had, under their new numbers. (st.mu held)
func (st *EngineState) keepThumbs(old, now []LibItem) {
	type key struct {
		p    string
		z, m int64
	}
	have := map[key]*Thumb{}
	for i := range old {
		it := &old[i]
		if t := st.thumbs[it.X]; t != nil {
			have[key{it.P, it.Z, it.M}] = t
			have[key{"", it.Z, it.M}] = t // (renamed or moved: the same file)
		}
	}
	for k, t := range st.kept18 {
		if q := (key{k.p, k.z, k.m}); have[q] == nil {
			have[q] = t
		}
	}
	st.thumbs = map[int]*Thumb{}
	st.thumbBytes = 0
	if len(have) == 0 {
		return
	}
	used := map[*Thumb]bool{}
	for i := range now {
		it := &now[i]
		t := have[key{it.P, it.Z, it.M}]
		if t == nil {
			t = have[key{"", it.Z, it.M}]
		}
		if t != nil {
			st.thumbs[it.X] = t
			if !used[t] {
				used[t] = true
				t.seen = st.thumbTurn
				st.thumbBytes += len(t.Pix)
			}
		}
	}
}

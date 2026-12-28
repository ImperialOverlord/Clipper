package main

// The library's cards when a clip goes or comes: the ones after it move along, one place after the other, into the new order - out at
// the end of a row and in at the start of the next, like a belt. Each follows a critically damped spring, so one that's still under way
// when the next clip goes just carries on from where it is. Pictures already there are kept (keepThumbs), never loaded again.

import (
	"math"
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
	it   LibItem
	th   *Thumb
	tint string
	sel  float64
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

const libSpring = 13.5

// update: once a frame. perRow: the height of a row
func (m *libMoves) update(u *UI, lib LibState, cols int, perRow float64) {
	defer func() { m.items, m.gen, m.cols, m.filter = lib.Items, lib.Gen, cols, u.tools.filter }()
	k := speedOf(u.set.Glass.Motion)
	if k <= .001 {
		m.slots, m.ghosts, m.h = nil, nil, 0
		return
	}
	if lib.Gen != m.gen && len(m.items) > 0 && len(lib.Items) > 0 && cols == m.cols && u.tools.filter == m.filter && u.pfx == nil {
		m.change(lib.Items, cols, perRow)
	} else if cols != m.cols || u.tools.filter != m.filter || len(lib.Items) != len(m.items) {
		m.slots, m.ghosts, m.h = nil, nil, 0
	}
	if len(m.slots)+len(m.ghosts) == 0 && m.h == 0 {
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
	sub := ftoa(f.it.D) + "|" + ftoa(math.Round(f.sel*16)) + "|" + f.tint + "|" + itoa(int(at))
	p := u.layerPiece("libface|"+f.it.P+"|"+sub, r.x, r.y, r.w, r.h, pad, func(c *mCanvas, x, y float64) {
		u.libFace(c, rect{x, y, r.w, r.h}, f, 0)
	})
	return p, pad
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
				st.thumbBytes += len(t.Pix)
			}
		}
	}
}

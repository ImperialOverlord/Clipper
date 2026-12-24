package main

import "math"

// The same spring-like entrance and accelerating dismissal as the config
// window. Returning exact endpoints matters when motion is disabled.
func panelMotion(age, k, s float64, closing bool) (op, scale, dy float64, done bool) {
	if closing {
		if k <= .001 || age >= .18*k {
			return 0, .965, 6 * s, true
		}
		v := cubicBezier(.42, 0, 1, 1, age/(.18*k))
		return 1 - v, 1 - .035*v, 6 * s * v, false
	}
	if k <= .001 || age >= .34*k {
		return 1, 1, 0, true
	}
	e := cubicBezier(.2, .9, .3, 1.15, age/(.34*k))
	return math.Min(1, e*1.25), .92 + .08*e, 12 * s * (1 - e), false
}

type modalBounds struct {
	key   string
	box   rect
	shade float64
}
type modalTransition struct {
	next, current      modalBounds
	t0                 float64
	closing, animating bool
	under              []byte
	piece              glassPiece
}

// frozen488: the page under a full-window menu, as it was when the menu opened - plain, and with the menu's shade over it.
// While the menu is up nothing behind it is laid out or drawn: the menu costs what it shows, whatever page it's over.
type frozen488 struct {
	pix, dim []byte
	w, h     int
}

func (f *frozen488) on(u *UI) bool {
	return f.w > 0 && f.w == u.W && f.h == u.H && u.tools.libraryEditor && !u.warming
}
func (f *frozen488) take(u *UI, shade float64) {
	*f = frozen488{pix: f.pix, dim: f.dim}
	n := u.W * u.H * 4
	if u.back == nil || len(u.back.Pix) != n || u.pfx != nil || u.wipe != nil || u.intro != nil {
		return // (nothing to show yet: the page is drawn under it as usual)
	}
	if cap(f.pix) < n {
		f.pix, f.dim = make([]byte, n), make([]byte, n)
	}
	f.pix, f.dim = f.pix[:n], f.dim[:n]
	copy(f.pix, u.back.Pix)
	dimCopy(f.dim, f.pix, u.W, u.H, shade)
	f.w, f.h = u.W, u.H
}
func (f *frozen488) drop() { *f = frozen488{} }
func (f *frozen488) restore(c *mCanvas, r rect) {
	x0, x1 := int(r.x)*4, min(int(r.x+r.w), f.w)*4
	for y := int(r.y); y < min(int(r.y+r.h), f.h); y++ {
		o := y * f.w * 4
		copy(c.Pix[o+x0:o+x1], f.dim[o+x0:o+x1])
	}
}

// In layout record the topmost panel. In paint take the background before
// its shade is drawn. The modal's controls always run at normal size.
func (u *UI) trackModal(key string, box rect, shade float64) {
	if u.warming {
		return
	}
	m := &u.modal
	if u.rec {
		m.next = modalBounds{key, box, shade / 255}
		return
	}
	if m.animating && !m.closing && m.current.key == key && m.under == nil {
		if u.frozen.on(u) {
			m.under = u.frozen.pix
		} else {
			m.under = append([]byte{}, u.back.Pix...)
		}
	}
}

func (u *UI) prepareModal() {
	m := &u.modal
	id := m.current.key
	if m.closing {
		id = ""
	}
	if id == m.next.key {
		if id != "" {
			m.current = m.next
		}
		return
	}
	k := speedOf(u.set.Glass.Motion)
	u.full = true
	closing := m.next.key == ""
	b := m.next
	if closing {
		b = m.current
	}
	if k <= .001 || len(u.back.Pix) > 64<<20 {
		*m = modalTransition{current: m.next}
		return
	}
	m.current = b
	m.t0, m.closing, m.animating = u.t, closing, true
	m.under = nil
	m.piece = glassPiece{}
	if closing {
		m.capture(u.back)
	}
}

func (m *modalTransition) capture(c *mCanvas) {
	b := m.current.box
	x, y := max(0, int(math.Floor(b.x))), max(0, int(math.Floor(b.y)))
	w, h := min(c.W, int(math.Ceil(b.x+b.w)))-x, min(c.H, int(math.Ceil(b.y+b.h)))-y
	if w < 2 || h < 2 {
		return
	}
	n := 4 * w * h
	if cap(m.piece.px) < n {
		m.piece.px = make([]byte, n)
	}
	m.piece = glassPiece{x, y, w, h, m.piece.px[:n]}
	for j := 0; j < h; j++ {
		off := ((y+j)*c.W + x) * 4
		copy(m.piece.px[j*w*4:], c.Pix[off:off+4*w])
	}
}

func (u *UI) composeModal(win *mCanvas, dirty bool) bool {
	m := &u.modal
	if !m.animating {
		return false
	}
	k := speedOf(u.set.Glass.Motion)
	op, sc, dy, done := panelMotion(u.t-m.t0, k, u.s, m.closing)
	if done || (!m.closing && (len(m.under) != len(win.Pix) || u.down || u.pop != nil || u.picker != nil)) {
		copy(win.Pix, u.back.Pix)
		b := m.current
		if m.closing {
			b = modalBounds{}
		}
		*m = modalTransition{current: b}
		return true
	}
	bg := m.under
	if m.closing {
		bg = u.back.Pix
	} else if dirty || m.piece.px == nil {
		m.capture(u.back)
	}
	dimCopy(win.Pix, bg, u.W, u.H, m.current.shade*op)
	p := &m.piece
	if op > .001 && p.w > 0 {
		w, h := float64(p.w), float64(p.h)
		blitScaledFast(win, p, float64(p.x0)+.5*w*(1-sc), float64(p.y0)+dy+.5*h*(1-sc), w*sc, h*sc, op)
	}
	u.busy = true
	return true
}

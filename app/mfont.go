package main

// Minimal TrueType reader for the menu's text: cmap (formats 4 and 12),
// metrics and glyf outlines (simple and composite). Glyphs are rasterized by
// mdraw and cached as alpha masks.

import (
	"encoding/binary"
	"errors"
	"math"
	"os"
	"sync"
)

type ttFont struct {
	b              []byte
	upem           float64
	locaLong       bool
	nGlyphs, nHM   int
	hmtx, loca     int
	glyf, glyfLen  int
	cmapFmt, cmapO int
	asc, desc      float64
	mu             sync.Mutex
	gidCache       map[rune]uint16
	masks          map[glyphKey]*glyphMask
	Fallback       func() *ttFont // for symbols this font doesn't have
}

// pick returns the font that has r (this one or its fallback) and the glyph.
// Call with f.mu held; the fallback has its own lock.
func (f *ttFont) pick(r rune) (*ttFont, uint16) {
	if g := f.gid(r); g != 0 || f.Fallback == nil {
		return f, g
	}
	fb := f.Fallback()
	if fb == nil {
		return f, 0
	}
	fb.mu.Lock()
	g := fb.gid(r)
	fb.mu.Unlock()
	if g == 0 {
		return f, 0
	}
	return fb, g
}

type glyphKey struct {
	g    uint16
	size uint16 // px * 4
	sub  uint8  // x subpixel / 4
}

type glyphMask struct {
	ox, oy, w, h int
	a            []uint8
}

func loadFont(paths ...string) *ttFont {
	for _, p := range paths {
		if b, err := os.ReadFile(p); err == nil {
			if f, err := parseTTF(b); err == nil {
				return f
			}
		}
	}
	return nil
}

func parseTTF(b []byte) (*ttFont, error) {
	if len(b) < 12 {
		return nil, errors.New("short font")
	}
	u16 := func(o int) int { return int(binary.BigEndian.Uint16(b[o:])) }
	u32 := func(o int) int { return int(binary.BigEndian.Uint32(b[o:])) }
	n := u16(4)
	tab := map[string][2]int{}
	for i := 0; i < n; i++ {
		o := 12 + 16*i
		if o+16 > len(b) {
			break
		}
		tab[string(b[o:o+4])] = [2]int{u32(o + 8), u32(o + 12)}
	}
	for _, t := range []string{"head", "maxp", "cmap", "hhea", "hmtx", "loca", "glyf"} {
		if v, ok := tab[t]; !ok || v[0]+v[1] > len(b) {
			return nil, errors.New("font has no " + t)
		}
	}
	f := &ttFont{b: b, gidCache: map[rune]uint16{}, masks: map[glyphKey]*glyphMask{}}
	head := tab["head"][0]
	f.upem = float64(u16(head + 18))
	f.locaLong = u16(head+50) == 1
	f.nGlyphs = u16(tab["maxp"][0] + 4)
	hh := tab["hhea"][0]
	f.asc = float64(int16(u16(hh + 4)))
	f.desc = float64(int16(u16(hh + 6)))
	f.nHM = u16(hh + 34)
	f.hmtx, f.loca = tab["hmtx"][0], tab["loca"][0]
	f.glyf, f.glyfLen = tab["glyf"][0], tab["glyf"][1]
	cm := tab["cmap"][0]
	best := -1
	for i := 0; i < u16(cm+2); i++ {
		o := cm + 4 + 8*i
		pid, eid, off := u16(o), u16(o+2), u32(o+4)
		fmt := u16(cm + off)
		if pid == 3 && eid == 10 && fmt == 12 {
			f.cmapFmt, f.cmapO = 12, cm+off
			best = 2
		} else if best < 1 && (pid == 3 && eid == 1 || pid == 0) && fmt == 4 {
			f.cmapFmt, f.cmapO = 4, cm+off
			best = 1
		}
	}
	if best < 0 {
		return nil, errors.New("font has no unicode cmap")
	}
	return f, nil
}

func (f *ttFont) u16(o int) int { return int(binary.BigEndian.Uint16(f.b[o:])) }
func (f *ttFont) u32(o int) int { return int(binary.BigEndian.Uint32(f.b[o:])) }

// gid and mask use the caches: call them with f.mu held.
func (f *ttFont) gid(r rune) uint16 {
	if g, ok := f.gidCache[r]; ok {
		return g
	}
	g := f.lookup(r)
	f.gidCache[r] = g
	return g
}

func (f *ttFont) lookup(r rune) uint16 {
	o := f.cmapO
	if f.cmapFmt == 12 {
		n := f.u32(o + 12)
		lo, hi := 0, n-1
		for lo <= hi {
			m := (lo + hi) / 2
			g := o + 16 + 12*m
			s, e := rune(f.u32(g)), rune(f.u32(g+4))
			if r < s {
				hi = m - 1
			} else if r > e {
				lo = m + 1
			} else {
				return uint16(f.u32(g+8) + int(r-s))
			}
		}
		return 0
	}
	if r > 0xFFFF {
		return 0
	}
	seg := f.u16(o+6) / 2
	ends, starts := o+14, o+16+2*seg
	deltas, ranges := starts+2*seg, starts+4*seg
	for i := 0; i < seg; i++ {
		if int(r) > f.u16(ends+2*i) {
			continue
		}
		s := f.u16(starts + 2*i)
		if int(r) < s {
			return 0
		}
		ro := f.u16(ranges + 2*i)
		if ro == 0 {
			return uint16(int(r) + f.u16(deltas+2*i))
		}
		p := ranges + 2*i + ro + 2*(int(r)-s)
		if p+2 > len(f.b) {
			return 0
		}
		g := f.u16(p)
		if g == 0 {
			return 0
		}
		return uint16(g + f.u16(deltas+2*i))
	}
	return 0
}

func (f *ttFont) advance(g uint16) float64 {
	i := int(g)
	if i >= f.nHM {
		i = f.nHM - 1
	}
	return float64(f.u16(f.hmtx + 4*i))
}

type ttPt struct {
	x, y float64
	on   bool
}

func (f *ttFont) glyphRange(g uint16) (int, int) {
	if int(g) >= f.nGlyphs {
		return 0, 0
	}
	var a, b int
	if f.locaLong {
		a, b = f.u32(f.loca+4*int(g)), f.u32(f.loca+4*int(g)+4)
	} else {
		a, b = 2*f.u16(f.loca+2*int(g)), 2*f.u16(f.loca+2*int(g)+2)
	}
	if b <= a || b > f.glyfLen {
		return 0, 0
	}
	return f.glyf + a, f.glyf + b
}

func (f *ttFont) contours(g uint16, depth int) [][]ttPt {
	o, end := f.glyphRange(g)
	if end == 0 || depth > 6 {
		return nil
	}
	nc := int(int16(f.u16(o)))
	if nc < 0 { // composite
		var out [][]ttPt
		p := o + 10
		for {
			flags, cg := f.u16(p), uint16(f.u16(p+2))
			p += 4
			var dx, dy float64
			if flags&1 != 0 {
				dx, dy = float64(int16(f.u16(p))), float64(int16(f.u16(p+2)))
				p += 4
			} else {
				dx, dy = float64(int8(f.b[p])), float64(int8(f.b[p+1]))
				p += 2
			}
			a, bb, c, d := 1.0, 0.0, 0.0, 1.0
			f2 := func(o int) float64 { return float64(int16(f.u16(o))) / 16384 }
			switch {
			case flags&8 != 0:
				a = f2(p)
				d = a
				p += 2
			case flags&0x40 != 0:
				a, d = f2(p), f2(p+2)
				p += 4
			case flags&0x80 != 0:
				a, bb, c, d = f2(p), f2(p+2), f2(p+4), f2(p+6)
				p += 8
			}
			if flags&2 == 0 { // point matching: rare, ignore the offset
				dx, dy = 0, 0
			}
			for _, ct := range f.contours(cg, depth+1) {
				nct := make([]ttPt, len(ct))
				for i, q := range ct {
					nct[i] = ttPt{a*q.x + c*q.y + dx, bb*q.x + d*q.y + dy, q.on}
				}
				out = append(out, nct)
			}
			if flags&0x20 == 0 || p+4 > end {
				break
			}
		}
		return out
	}
	if nc == 0 {
		return nil
	}
	ends := make([]int, nc)
	for i := range ends {
		ends[i] = f.u16(o + 10 + 2*i)
	}
	np := ends[nc-1] + 1
	p := o + 10 + 2*nc
	p += 2 + f.u16(p)
	flags := make([]byte, 0, np)
	for len(flags) < np && p < end {
		fl := f.b[p]
		p++
		flags = append(flags, fl)
		if fl&8 != 0 && p < end {
			rep := int(f.b[p])
			p++
			for k := 0; k < rep && len(flags) < np; k++ {
				flags = append(flags, fl)
			}
		}
	}
	if len(flags) < np {
		return nil
	}
	pts := make([]ttPt, np)
	v := 0
	for i := 0; i < np; i++ {
		fl := flags[i]
		if fl&2 != 0 {
			d := int(f.b[p])
			p++
			if fl&16 == 0 {
				d = -d
			}
			v += d
		} else if fl&16 == 0 {
			v += int(int16(f.u16(p)))
			p += 2
		}
		pts[i].x = float64(v)
		pts[i].on = fl&1 != 0
	}
	v = 0
	for i := 0; i < np; i++ {
		fl := flags[i]
		if fl&4 != 0 {
			d := int(f.b[p])
			p++
			if fl&32 == 0 {
				d = -d
			}
			v += d
		} else if fl&32 == 0 {
			v += int(int16(f.u16(p)))
			p += 2
		}
		pts[i].y = float64(v)
	}
	var out [][]ttPt
	s := 0
	for _, e := range ends {
		if e >= s && e < np {
			out = append(out, pts[s:e+1])
		}
		s = e + 1
	}
	return out
}

// glyphPolys flattens a glyph's outline at scale (font units -> px, y down).
func glyphPolys(cts [][]ttPt, sc, ox float64) [][]mPt {
	var out [][]mPt
	for _, ct := range cts {
		n := len(ct)
		if n < 2 {
			continue
		}
		P := func(q ttPt) mPt { return mPt{q.x*sc + ox, -q.y * sc} }
		// start on an on-curve point (or the midpoint of two off-curve ones)
		st := -1
		for i, q := range ct {
			if q.on {
				st = i
				break
			}
		}
		var start mPt
		if st < 0 {
			start = mPt{(P(ct[0]).X + P(ct[1]).X) / 2, (P(ct[0]).Y + P(ct[1]).Y) / 2}
			st = 0
		} else {
			start = P(ct[st])
			st++
		}
		poly := []mPt{start}
		cur := start
		var ctrl *mPt
		steps := clampI(int(sc*30)+2, 2, 10)
		for k := 0; k < n; k++ {
			q := ct[(st+k)%n]
			pq := P(q)
			if q.on {
				if ctrl != nil {
					poly = append(poly, quadPts(cur, *ctrl, pq, steps)...)
					ctrl = nil
				} else {
					poly = append(poly, pq)
				}
				cur = pq
			} else {
				if ctrl != nil {
					mid := mPt{(ctrl.X + pq.X) / 2, (ctrl.Y + pq.Y) / 2}
					poly = append(poly, quadPts(cur, *ctrl, mid, steps)...)
					cur = mid
				}
				c := pq
				ctrl = &c
			}
		}
		if ctrl != nil {
			poly = append(poly, quadPts(cur, *ctrl, start, steps)...)
		}
		out = append(out, poly)
	}
	return out
}

func (f *ttFont) mask(c *mCanvas, g uint16, px float64, sub int) *glyphMask {
	k := glyphKey{g, uint16(px * 4), uint8(sub)}
	if m, ok := f.masks[k]; ok {
		return m
	}
	sc := px / f.upem
	polys := glyphPolys(f.contours(g, 0), sc, float64(sub)/4)
	m := &glyphMask{}
	if len(polys) > 0 {
		minx, miny, maxx, maxy := polysBox(polys)
		x0, y0 := int(math.Floor(minx)), int(math.Floor(miny))
		w, h := int(math.Ceil(maxx))-x0+1, int(math.Ceil(maxy))-y0+1
		if w > 0 && h > 0 && w < 2000 && h < 2000 {
			acc := c.accumulate(polys, x0, y0, w, h)
			m.ox, m.oy, m.w, m.h = x0, y0, w, h
			m.a = make([]uint8, w*h)
			for y := 0; y < h; y++ {
				var s float32
				for x := 0; x < w; x++ {
					s += acc[y*(w+2)+x]
					v := s
					if v < 0 {
						v = -v
					}
					if v > 1 {
						v = 1
					}
					m.a[y*w+x] = uint8(v*255 + .5)
				}
			}
		}
	}
	if len(f.masks) > 6000 {
		f.masks = map[glyphKey]*glyphMask{}
	}
	f.masks[k] = m
	return m
}

func (f *ttFont) measure(px float64, s string) float64 {
	if f == nil {
		return 0
	}
	var w float64
	f.mu.Lock()
	for _, r := range s {
		ff, g := f.pick(r)
		w += ff.advance(g) / ff.upem
	}
	f.mu.Unlock()
	return w * px
}

// text draws s with its baseline at y; returns the width.
func (c *mCanvas) text(f *ttFont, px, x, y float64, s string, col mCol) float64 {
	if f == nil || c.Alpha <= 0.003 {
		return 0
	}
	if c.NoDraw {
		return f.measure(px, s)
	}
	col = themed(col)
	// nothing of it inside the clip (a partial repaint elsewhere): just the width
	if y+px*0.4 < float64(c.clip[1]) || y-px*1.1 > float64(c.clip[3]) || x > float64(c.clip[2]) {
		return f.measure(px, s)
	}
	pen := x
	iy := int(math.Round(y))
	a0 := float32(col.A * c.Alpha)
	for _, r := range s {
		ix := int(math.Floor(pen))
		sub := int((pen - float64(ix)) * 4)
		f.mu.Lock()
		ff, g := f.pick(r)
		f.mu.Unlock()
		if pen > float64(c.clip[2]) {
			break
		}
		if pen+px*1.5 < float64(c.clip[0]) { // left of the clip: advance only
			pen += ff.advance(g) * px / ff.upem
			continue
		}
		ff.mu.Lock()
		m := ff.mask(c, g, px, sub)
		ff.mu.Unlock()
		for yy := 0; yy < m.h; yy++ {
			py := iy + m.oy + yy
			if py < c.clip[1] || py >= c.clip[3] {
				continue
			}
			for xx := 0; xx < m.w; xx++ {
				v := m.a[yy*m.w+xx]
				if v == 0 {
					continue
				}
				pxx := ix + m.ox + xx
				if pxx < c.clip[0] || pxx >= c.clip[2] {
					continue
				}
				i := ((py-c.OY)*c.W + pxx - c.OX) * 4
				blendPx(c.Pix[i:i+4:i+4], col, float32(v)/255*a0)
			}
		}
		pen += ff.advance(g) * px / ff.upem
	}
	return pen - x
}

// fitText shortens s with an ellipsis to fit in w pixels.
func fitText(f *ttFont, px float64, s string, w float64) string {
	if f == nil || f.measure(px, s) <= w {
		return s
	}
	r := []rune(s)
	for len(r) > 0 && f.measure(px, string(r)+"…") > w {
		r = r[:len(r)-1]
	}
	return string(r) + "…"
}

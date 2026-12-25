package main

// A small software 2D renderer : anti-aliased polygon
// fills (signed-area accumulation), gradients, strokes and glyph masks, all
// into a BGRA frame. Plain Go, so frames can be rendered and checked anywhere.

import "math"

type mPt struct{ X, Y float64 }
type mCol struct{ R, G, B, A float64 } // 0..255 colour, 0..1 alpha (straight)

func rgb(r, g, b uint8, a float64) mCol { return mCol{float64(r), float64(g), float64(b), a} }

type mPaint struct {
	kind   int // 0 solid, 1 linear, 2 radial, 3 a function of the pixel
	c0, c1 mCol
	p0, p1 mPt // linear: p0 -> p1; radial: centre p0, radius p1.X
	fn     func(x, y float64) mCol
}

// fnPaint: any colour per pixel (many-stop gradients and its ripples, clipped to whatever shape is filled)
func fnPaint(f func(x, y float64) mCol) mPaint { return mPaint{kind: 3, fn: f} }

func solid(c mCol) mPaint                   { return mPaint{c0: c} }
func linear(p0, p1 mPt, c0, c1 mCol) mPaint { return mPaint{kind: 1, p0: p0, p1: p1, c0: c0, c1: c1} }
func radial(c mPt, r float64, c0, c1 mCol) mPaint {
	return mPaint{kind: 2, p0: c, p1: mPt{r, 0}, c0: c0, c1: c1}
}

func (p *mPaint) at(x, y float64) mCol {
	var t float64
	switch p.kind {
	case 0:
		return p.c0
	case 3:
		return p.fn(x, y)
	case 1:
		dx, dy := p.p1.X-p.p0.X, p.p1.Y-p.p0.Y
		l := dx*dx + dy*dy
		if l > 0 {
			t = ((x-p.p0.X)*dx + (y-p.p0.Y)*dy) / l
		}
	default:
		t = math.Hypot(x-p.p0.X, y-p.p0.Y) / p.p1.X
	}
	if t < 0 {
		t = 0
	} else if t > 1 {
		t = 1
	}
	return mCol{p.c0.R + (p.c1.R-p.c0.R)*t, p.c0.G + (p.c1.G-p.c0.G)*t, p.c0.B + (p.c1.B-p.c0.B)*t, p.c0.A + (p.c1.A-p.c0.A)*t}
}

type mCanvas struct {
	W, H   int
	Pix    []byte // BGRA (alpha unused: the frame is opaque)
	clip   [4]int
	Alpha  float64 // multiplies everything drawn
	Rec    bool    // the layout pass: records clickable areas and state
	NoDraw bool    // compute only, paint nothing
	base   [4]int  // this canvas's strip of the frame
	OX, OY int     // screen position of Pix's first pixel (a part's own buffer)
	acc    []float32
	rmin   []int32 // per row: first / last touched cell
	rmax   []int32
}

func newCanvas(w, h int, pix []byte) *mCanvas {
	c := &mCanvas{W: w, H: h, Pix: pix, Alpha: 1, base: [4]int{0, 0, w, h}}
	c.resetClip()
	return c
}

func (c *mCanvas) resetClip() { c.clip = c.base }
func (c *mCanvas) setClip(x0, y0, x1, y1 float64) {
	b := c.base
	c.clip = [4]int{clampI(int(math.Floor(x0)), b[0], b[2]), clampI(int(math.Floor(y0)), b[1], b[3]), clampI(int(math.Ceil(x1)), b[0], b[2]), clampI(int(math.Ceil(y1)), b[1], b[3])}
	if c.clip[2] < c.clip[0] {
		c.clip[2] = c.clip[0]
	}
	if c.clip[3] < c.clip[1] {
		c.clip[3] = c.clip[1]
	}
}

// strip returns a canvas drawing only rows y0..y1 of the same frame.
func (c *mCanvas) strip(y0, y1 int) *mCanvas {
	n := &mCanvas{W: c.W, H: c.H, Pix: c.Pix, Alpha: 1, base: [4]int{0, y0, c.W, y1}, OX: c.OX, OY: c.OY}
	n.resetClip()
	return n
}

func clampI(v, lo, hi int) int {
	if v < lo {
		return lo
	}
	if v > hi {
		return hi
	}
	return v
}
func clampF(v, lo, hi float64) float64 { return max(lo, min(hi, v)) }

// accumulate rasterizes polygons into a coverage accumulation buffer for the
// box (x0,y0,w,h); the stride is w+2. Running-summing it gives the coverage.
func (c *mCanvas) accumulate(polys [][]mPt, x0, y0, w, h int) []float32 {
	stride := w + 2
	n := stride*h + 2
	if cap(c.acc) < n {
		c.acc = make([]float32, n)
	}
	acc := c.acc[:n]
	clear(acc)
	if cap(c.rmin) < h {
		c.rmin, c.rmax = make([]int32, h), make([]int32, h)
	}
	c.rmin, c.rmax = c.rmin[:h], c.rmax[:h]
	for i := range c.rmin {
		c.rmin[i], c.rmax[i] = int32(stride), -1
	}
	fx, fy := float64(x0), float64(y0)
	for _, poly := range polys {
		for i := range poly {
			p0, p1 := poly[i], poly[(i+1)%len(poly)]
			accLine(acc, c.rmin, c.rmax, stride, w, h, p0.X-fx, p0.Y-fy, p1.X-fx, p1.Y-fy)
		}
	}
	return acc
}

func accLine(acc []float32, rmin, rmax []int32, stride, w, h int, x0, y0, x1, y1 float64) {
	if y0 == y1 {
		return
	}
	dir := float32(1)
	if y0 > y1 {
		x0, y0, x1, y1 = x1, y1, x0, y0
		dir = -1
	}
	dxdy := (x1 - x0) / (y1 - y0)
	ys := math.Max(y0, 0)
	ye := math.Min(y1, float64(h))
	if ys >= ye {
		return
	}
	x := x0 + (ys-y0)*dxdy
	fw := float64(w)
	for yi := int(ys); yi < h && float64(yi) < ye; yi++ {
		rowTop := math.Max(float64(yi), ys)
		rowBot := math.Min(float64(yi+1), ye)
		dy := rowBot - rowTop
		if dy <= 0 {
			continue
		}
		xn := x + dxdy*dy
		d := float32(dy) * dir
		xa, xb := clampF(x, 0, fw), clampF(xn, 0, fw)
		if xa > xb {
			xa, xb = xb, xa
		}
		ls := yi * stride
		x0f := math.Floor(xa)
		x0i := int(x0f)
		x1c := math.Ceil(xb)
		x1i := int(x1c)
		if int32(x0i) < rmin[yi] {
			rmin[yi] = int32(x0i)
		}
		if int32(x1i+1) > rmax[yi] {
			rmax[yi] = int32(x1i + 1)
		}
		if x1i <= x0i+1 {
			xmf := float32(0.5*(xa+xb) - x0f)
			acc[ls+x0i] += d - d*xmf
			acc[ls+x0i+1] += d * xmf
		} else {
			s := float32(1 / (xb - xa))
			x0r := float32(xa - x0f)
			a0 := 0.5 * s * (1 - x0r) * (1 - x0r)
			x1r := float32(xb - x1c + 1)
			am := 0.5 * s * x1r * x1r
			acc[ls+x0i] += d * a0
			if x1i == x0i+2 {
				acc[ls+x0i+1] += d * (1 - a0 - am)
			} else {
				a1 := s * (1.5 - x0r)
				acc[ls+x0i+1] += d * (a1 - a0)
				for xi := x0i + 2; xi < x1i-1; xi++ {
					acc[ls+xi] += d * s
				}
				a2 := a1 + float32(x1i-x0i-3)*s
				acc[ls+x1i-1] += d * (1 - a2 - am)
			}
			acc[ls+x1i] += d * am
		}
		x = xn
	}
}

func polysBox(polys [][]mPt) (minx, miny, maxx, maxy float64) {
	minx, miny, maxx, maxy = math.Inf(1), math.Inf(1), math.Inf(-1), math.Inf(-1)
	for _, p := range polys {
		for _, q := range p {
			minx, miny, maxx, maxy = math.Min(minx, q.X), math.Min(miny, q.Y), math.Max(maxx, q.X), math.Max(maxy, q.Y)
		}
	}
	return
}

// fill paints the union of the polygons (non-zero winding).
func (c *mCanvas) fill(polys [][]mPt, p mPaint) {
	if c.NoDraw || c.Alpha <= 0.003 {
		return
	}
	p = themedPaint(p)
	minx, miny, maxx, maxy := polysBox(polys)
	if math.IsInf(minx, 0) {
		return
	}
	x0 := max(int(math.Floor(minx)), c.clip[0])
	y0 := max(int(math.Floor(miny)), c.clip[1])
	x1 := min(int(math.Ceil(maxx))+1, c.clip[2])
	y1 := min(int(math.Ceil(maxy))+1, c.clip[3])
	if x0 >= x1 || y0 >= y1 {
		return
	}
	w, h := x1-x0, y1-y0
	acc := c.accumulate(polys, x0, y0, w, h)
	stride := w + 2
	ga := float32(c.Alpha)
	vert := p.kind == 1 && p.p0.X == p.p1.X // colour only depends on y
	var across []mCol                       // ...or only on x: worked out once for all rows
	if p.kind == 1 && !vert && p.p0.Y == p.p1.Y && h > 1 {
		across = make([]mCol, w)
		for x := range across {
			across[x] = p.at(float64(x0+x)+.5, 0)
		}
	}
	paintRows := func(start, end int) {
		sc := p.c0
		cb, cg, cr, ca := int32(sc.B), int32(sc.G), int32(sc.R), float32(sc.A)*ga*256
		for y := start; y < end; y++ {
			var sum float32
			row := acc[y*stride : y*stride+stride]
			off := ((y0+y-c.OY)*c.W + x0 - c.OX) * 4
			xs, xe := int(c.rmin[y]), min(int(c.rmax[y]), w)
			if xe <= xs {
				continue
			}
			if vert {
				sc = p.at(0, float64(y0+y)+.5)
				cb, cg, cr, ca = int32(sc.B), int32(sc.G), int32(sc.R), float32(sc.A)*ga*256
			}
			flat := p.kind == 0 || vert // one colour along the row: whatever lies between two edges is filled at once
			for x := xs; x < xe; x++ {
				sum += row[x]
				cov := sum
				if cov < 0 {
					cov = -cov
				}
				if cov < 0.003 {
					if row[min(x+1, xe-1)] == 0 {
						x += zeroRun(row[x+1 : xe])
					}
					continue
				}
				if cov > 1 {
					cov = 1
				}
				if across != nil {
					sc = across[x]
					cb, cg, cr, ca = int32(sc.B), int32(sc.G), int32(sc.R), float32(sc.A)*ga*256
				} else if !flat {
					sc = p.at(float64(x0+x)+.5, float64(y0+y)+.5)
					cb, cg, cr, ca = int32(sc.B), int32(sc.G), int32(sc.R), float32(sc.A)*ga*256
				}
				ai := int32(cov * ca)
				i := off + x*4
				if flat && row[min(x+1, xe-1)] == 0 {
					if n := 1 + zeroRun(row[x+1:xe]); n >= 8 {
						if ai > 0 {
							paintRow(px488(c.Pix, i, n), uint32(byte(cb))|uint32(byte(cg))<<8|uint32(byte(cr))<<16|0xFF000000, int(ai))
						}
						x += n - 1
						continue
					}
				}
				px := c.Pix[i : i+4 : i+4]
				if ai >= 255 {
					px[0], px[1], px[2], px[3] = byte(cb), byte(cg), byte(cr), 255
				} else {
					b, g, r, al := int32(px[0]), int32(px[1]), int32(px[2]), int32(px[3])
					px[0] = byte(b + (cb-b)*ai>>8)
					px[1] = byte(g + (cg-g)*ai>>8)
					px[2] = byte(r + (cr-r)*ai>>8)
					px[3] = byte(al + (255-al)*ai>>8)
				}
			}
		}
	}
	if p.kind == 3 && w*h >= 32000 {
		parallelRows(0, h, paintRows)
	} else {
		paintRows(0, h)
	}
}

// blendPx paints col at coverage a over a premultiplied BGRA pixel.
func blendPx(px []byte, col mCol, a float32) {
	if a >= 0.999 {
		px[0], px[1], px[2], px[3] = byte(col.B), byte(col.G), byte(col.R), 255
		return
	}
	inv := 1 - a
	px[0] = byte(float32(px[0])*inv + float32(col.B)*a)
	px[1] = byte(float32(px[1])*inv + float32(col.G)*a)
	px[2] = byte(float32(px[2])*inv + float32(col.R)*a)
	px[3] = byte(float32(px[3])*inv + 255*a)
}

// clear makes the canvas's own area fully transparent.
func (c *mCanvas) clear() {
	b := c.base
	for y := b[1]; y < b[3]; y++ {
		r := (y - c.OY) * c.W
		clear(c.Pix[(r+b[0]-c.OX)*4 : (r+b[2]-c.OX)*4])
	}
}

// ---------- shapes ----------

func orientPos(p []mPt) []mPt { // counter-clockwise (positive area)
	var a float64
	for i := range p {
		q, r := p[i], p[(i+1)%len(p)]
		a += q.X*r.Y - r.X*q.Y
	}
	if a < 0 {
		for i, j := 0, len(p)-1; i < j; i, j = i+1, j-1 {
			p[i], p[j] = p[j], p[i]
		}
	}
	return p
}

func circlePoly(cx, cy, r float64) []mPt {
	n := clampI(int(r*1.2)+10, 10, 96)
	p := make([]mPt, n)
	for i := range p {
		a := 2 * math.Pi * float64(i) / float64(n)
		p[i] = mPt{cx + r*math.Cos(a), cy + r*math.Sin(a)}
	}
	return p
}

func roundRect(x, y, w, h, r float64) []mPt {
	r = math.Min(r, math.Min(w, h)/2)
	if r <= 0.5 {
		return []mPt{{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}
	}
	n := clampI(int(r/2)+3, 3, 24)
	var p []mPt
	corner := func(cx, cy, a0 float64) {
		for i := 0; i <= n; i++ {
			a := a0 + math.Pi/2*float64(i)/float64(n)
			p = append(p, mPt{cx + r*math.Cos(a), cy + r*math.Sin(a)})
		}
	}
	corner(x+w-r, y+r, -math.Pi/2)
	corner(x+w-r, y+h-r, 0)
	corner(x+r, y+h-r, math.Pi/2)
	corner(x+r, y+r, math.Pi)
	return p
}

// strokePolys turns a polyline into quads (plus round caps/joins when asked)
// that the non-zero fill unions into a stroke.
func strokePolys(pts []mPt, closed bool, width float64, round bool) [][]mPt {
	hw := width / 2
	n := len(pts)
	segs := n - 1
	if closed {
		segs = n
	}
	caps := 0
	if round && hw > 0.9 {
		caps = n
	}
	cn := 0
	if caps > 0 {
		cn = clampI(int(hw*1.2)+10, 10, 96)
	}
	// one allocation for all the pieces
	buf := make([]mPt, 0, segs*4+caps*cn)
	out := make([][]mPt, 0, segs+caps)
	for i := 0; i < segs; i++ {
		p0, p1 := pts[i], pts[(i+1)%n]
		dx, dy := p1.X-p0.X, p1.Y-p0.Y
		l := math.Hypot(dx, dy)
		if l < 1e-6 {
			continue
		}
		nx, ny := -dy/l*hw, dx/l*hw
		st := len(buf)
		// counter-clockwise for every segment, so the fill unions them
		buf = append(buf, mPt{p0.X - nx, p0.Y - ny}, mPt{p1.X - nx, p1.Y - ny}, mPt{p1.X + nx, p1.Y + ny}, mPt{p0.X + nx, p0.Y + ny})
		out = append(out, buf[st:len(buf):len(buf)])
	}
	if caps > 0 {
		for i, p := range pts {
			if !closed && i != 0 && i != n-1 && hw < 2.5 {
				continue
			}
			st := len(buf)
			for k := 0; k < cn; k++ {
				a := 2 * math.Pi * float64(k) / float64(cn)
				buf = append(buf, mPt{p.X + hw*math.Cos(a), p.Y + hw*math.Sin(a)})
			}
			out = append(out, buf[st:len(buf):len(buf)])
		}
	}
	return out
}

// outline strokes pts, skipping all work if it can't touch this canvas.
func (c *mCanvas) outline(pts []mPt, closed bool, width float64, round bool, p mPaint) {
	if c.NoDraw || c.Alpha <= 0.003 || len(pts) == 0 {
		return
	}
	minx, miny, maxx, maxy := polysBox([][]mPt{pts})
	hw := width/2 + 1
	if maxx+hw < float64(c.clip[0]) || minx-hw > float64(c.clip[2]) || maxy+hw < float64(c.clip[1]) || miny-hw > float64(c.clip[3]) {
		return
	}
	c.fillPieces(strokePolys(pts, closed, width, round), p)
}

func (c *mCanvas) stroke(pts []mPt, closed bool, width float64, p mPaint) {
	c.outline(pts, closed, width, true, p)
}

// fillPieces fills runs of neighbouring polygons separately, so a long thin
// outline doesn't scan the whole box it encloses.
func (c *mCanvas) fillPieces(polys [][]mPt, p mPaint) {
	if c.NoDraw {
		return
	}
	for len(polys) > 0 {
		n := 1
		minx, miny, maxx, maxy := polysBox(polys[:1])
		for n < len(polys) {
			a, b, cc, d := polysBox(polys[n : n+1])
			nx0, ny0, nx1, ny1 := math.Min(minx, a), math.Min(miny, b), math.Max(maxx, cc), math.Max(maxy, d)
			if (nx1-nx0)*(ny1-ny0) > 24000 && n >= 2 {
				break
			}
			minx, miny, maxx, maxy = nx0, ny0, nx1, ny1
			n++
		}
		c.fill(polys[:n], p)
		polys = polys[n:]
	}
}

// glow: soft halo around a closed outline, then a crisp line on top.
func (c *mCanvas) glowStroke(pts []mPt, width float64, col mCol, glow float64) {
	if c.NoDraw {
		return
	}
	if glow > 0 {
		for _, k := range [][2]float64{{6.5, .05}, {4.2, .08}, {2.4, .13}} {
			cc := col
			cc.A = col.A * k[1] * glow
			c.outline(pts, true, width*k[0], false, solid(cc))
		}
	}
	c.outline(pts, true, width, false, solid(col))
}

func (c *mCanvas) dot(x, y, r float64, col mCol) {
	if c.NoDraw {
		return
	}
	col = themed(col)
	x0, x1 := int(x-r-1), int(x+r+2)
	y0, y1 := int(y-r-1), int(y+r+2)
	for py := max(y0, c.clip[1]); py < min(y1, c.clip[3]); py++ {
		for px := max(x0, c.clip[0]); px < min(x1, c.clip[2]); px++ {
			d := math.Hypot(float64(px)+.5-x, float64(py)+.5-y)
			cov := clampF(r+.5-d, 0, 1)
			if cov > 0 {
				i := ((py-c.OY)*c.W + px - c.OX) * 4
				blendPx(c.Pix[i:i+4:i+4], col, float32(cov*col.A*c.Alpha))
			}
		}
	}
}

func quadPts(p0, p1, p2 mPt, n int) []mPt {
	out := make([]mPt, 0, n)
	for i := 1; i <= n; i++ {
		t := float64(i) / float64(n)
		u := 1 - t
		out = append(out, mPt{u*u*p0.X + 2*u*t*p1.X + t*t*p2.X, u*u*p0.Y + 2*u*t*p1.Y + t*t*p2.Y})
	}
	return out
}

func arcPts(cx, cy, r, a0, a1 float64) []mPt {
	n := clampI(int(math.Abs(a1-a0)*r/4)+4, 4, 200)
	out := make([]mPt, n+1)
	for i := 0; i <= n; i++ {
		a := a0 + (a1-a0)*float64(i)/float64(n)
		out[i] = mPt{cx + r*math.Cos(a), cy + r*math.Sin(a)}
	}
	return out
}

// ---------- images ----------

// blurBackdrop makes the frosted backdrop: a soft blur (at quarter size),
// a little darker and more saturated, with a vignette.
func blurBackdrop(src []byte, w, h int) []byte {
	const f = 4
	sw, sh := max(1, w/f), max(1, h/f)
	small := make([]float32, sw*sh*3)
	for y := 0; y < sh; y++ {
		for x := 0; x < sw; x++ {
			var r, g, b float32
			for yy := 0; yy < f; yy++ {
				sy := min(y*f+yy, h-1)
				o := (sy*w + x*f) * 4
				for xx := 0; xx < f && x*f+xx < w; xx++ {
					b += float32(src[o+xx*4])
					g += float32(src[o+xx*4+1])
					r += float32(src[o+xx*4+2])
				}
			}
			i := (y*sw + x) * 3
			small[i], small[i+1], small[i+2] = r/(f*f), g/(f*f), b/(f*f)
		}
	}
	tmp := make([]float32, len(small))
	rad := max(2, sw/220)
	for pass := 0; pass < 3; pass++ {
		boxBlur(small, tmp, sw, sh, rad, true)
		boxBlur(tmp, small, sw, sh, rad, false)
	}
	// grade
	for y := 0; y < sh; y++ {
		for x := 0; x < sw; x++ {
			i := (y*sw + x) * 3
			r, g, b := small[i], small[i+1], small[i+2]
			l := .3*r + .59*g + .11*b
			r, g, b = l+(r-l)*1.15, l+(g-l)*1.15, l+(b-l)*1.15
			dx, dy := (float32(x)/float32(sw)-.5)*2, (float32(y)/float32(sh)-.5)*2
			v := .62 * (1 - .32*float32(math.Min(1, float64(dx*dx+dy*dy)*.55)))
			// a faint lavender tint
			small[i], small[i+1], small[i+2] = r*v+14, g*v+10, b*v+26
		}
	}
	out := make([]byte, w*h*4)
	for y := 0; y < h; y++ {
		fy := (float32(y)+.5)/f - .5
		y0 := clampI(int(math.Floor(float64(fy))), 0, sh-1)
		y1 := min(y0+1, sh-1)
		ty := clampF(float64(fy)-float64(y0), 0, 1)
		for x := 0; x < w; x++ {
			fx := (float32(x)+.5)/f - .5
			x0 := clampI(int(math.Floor(float64(fx))), 0, sw-1)
			x1 := min(x0+1, sw-1)
			tx := float32(clampF(float64(fx)-float64(x0), 0, 1))
			o := (y*w + x) * 4
			for ch := 0; ch < 3; ch++ {
				a := small[(y0*sw+x0)*3+ch]*(1-tx) + small[(y0*sw+x1)*3+ch]*tx
				b := small[(y1*sw+x0)*3+ch]*(1-tx) + small[(y1*sw+x1)*3+ch]*tx
				v := a*(1-float32(ty)) + b*float32(ty)
				if v > 255 {
					v = 255
				} else if v < 0 {
					v = 0
				}
				out[o+2-ch] = byte(v)
			}
			out[o+3] = 255
		}
	}
	return out
}

func boxBlur(src, dst []float32, w, h, r int, horiz bool) {
	n, m := w, h
	if !horiz {
		n, m = h, w
	}
	inv := 1 / float32(2*r+1)
	for j := 0; j < m; j++ {
		idx := func(i int) int {
			i = clampI(i, 0, n-1)
			if horiz {
				return (j*w + i) * 3
			}
			return (i*w + j) * 3
		}
		var s [3]float32
		for i := -r; i <= r; i++ {
			k := idx(i)
			s[0] += src[k]
			s[1] += src[k+1]
			s[2] += src[k+2]
		}
		for i := 0; i < n; i++ {
			k := idx(i)
			dst[k], dst[k+1], dst[k+2] = s[0]*inv, s[1]*inv, s[2]*inv
			a, b := idx(i+r+1), idx(i-r)
			s[0] += src[a] - src[b]
			s[1] += src[a+1] - src[b+1]
			s[2] += src[a+2] - src[b+2]
		}
	}
}

// mixInto writes a + (b-a)*t into dst (all BGRA, same size).
func mixInto(dst, a, b []byte, t float64) {
	if t <= 0 {
		copy(dst, a)
		return
	}
	if t >= 1 {
		copy(dst, b)
		return
	}
	k := int32(t * 256)
	for i := 0; i+3 < len(dst); i += 4 {
		dst[i] = byte(int32(a[i]) + (int32(b[i])-int32(a[i]))*k>>8)
		dst[i+1] = byte(int32(a[i+1]) + (int32(b[i+1])-int32(a[i+1]))*k>>8)
		dst[i+2] = byte(int32(a[i+2]) + (int32(b[i+2])-int32(a[i+2]))*k>>8)
	}
}

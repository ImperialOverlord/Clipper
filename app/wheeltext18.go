package main

import "math"

// The values on a wheel turn with it: every name is drawn at its own size and height to a fraction of a pixel, and grows bolder as it comes to
// the middle. (Ordinary text stands on whole pixels and comes in steps of a size, which on something that turns shows as a tremble.)

const namePx18 = 16.0

// nameMid18: the height a name's middle stands at so that it's exactly where ordinary text in the middle of cy would be
func nameMid18(cy, s float64) float64 {
	h := float64(int(namePx18*s*.8 + 2))
	return math.Round(cy+namePx18*s*.36) - math.Round(h+namePx18*s*.36) + h
}

// name18: a value's letters, regular and bold, in the middle of a picture
type name18 struct {
	w, h int
	a    [2][]byte
}

func (u *UI) name18(text string, most, cx float64) *name18 {
	text = u.fit(text, namePx18, most, true)
	fx := cx - math.Floor(cx)
	k := ftoa(u.s) + "|" + ftoa(fx) + "|" + text
	if n := u.names[k]; n != nil {
		return n
	}
	wide := math.Max(u.tw(text, namePx18, false), u.tw(text, namePx18, true))
	n := &name18{w: 2 * (int(wide/2) + 3), h: 2 * int(namePx18*u.s*.8+2)}
	for i := range n.a {
		c := newCanvas(n.w, n.h, make([]byte, 4*n.w*n.h))
		u.textC(c, rect{fx, 0, float64(n.w), float64(n.h)}, text, namePx18, c8(255, 255, 255, 255), i == 1)
		n.a[i] = make([]byte, n.w*n.h)
		for j := range n.a[i] {
			n.a[i][j] = c.Pix[4*j+3]
		}
	}
	if u.names == nil || len(u.names) > 400 {
		u.names = map[string]*name18{}
	}
	u.names[k] = n
	return n
}

// nameAt: its middle at cx, cy, px tall letters, bold by b (0..1)
func (u *UI) nameAt(c *mCanvas, n *name18, cx, cy, px, b float64, col mCol) {
	k := px / namePx18
	al := col.A * c.Alpha
	if c.NoDraw || al <= .003 || k <= 0 {
		return
	}
	cx = math.Floor(cx) // (the rest of it is in the picture)
	x0, x1 := max(int(math.Floor(cx-float64(n.w)/2*k)), c.clip[0]), min(int(math.Ceil(cx+float64(n.w)/2*k)), c.clip[2])
	y0, y1 := max(int(math.Floor(cy-float64(n.h)/2*k)), c.clip[1]), min(int(math.Ceil(cy+float64(n.h)/2*k)), c.clip[3])
	bk := int32(clampF(b, 0, 1)*256 + .5)
	at := func(y, x int) int32 {
		if x < 0 || y < 0 || x >= n.w || y >= n.h {
			return 0
		}
		i := y*n.w + x
		switch bk {
		case 0:
			return int32(n.a[0][i]) << 8
		case 256:
			return int32(n.a[1][i]) << 8
		}
		return int32(n.a[0][i])*(256-bk) + int32(n.a[1][i])*bk
	}
	for y := y0; y < y1; y++ {
		fy := (float64(y)+.5-cy)/k + float64(n.h)/2 - .5
		iy := int(math.Floor(fy))
		ty := int32((fy - float64(iy)) * 256)
		row := c.Pix[((y-c.OY)*c.W-c.OX)*4:]
		for x := x0; x < x1; x++ {
			fx := (float64(x)+.5-cx)/k + float64(n.w)/2 - .5
			ix := int(math.Floor(fx))
			tx := int32((fx - float64(ix)) * 256)
			v := (at(iy, ix)>>4*(256-tx)+at(iy, ix+1)>>4*tx)>>8*(256-ty) + (at(iy+1, ix)>>4*(256-tx)+at(iy+1, ix+1)>>4*tx)>>8*ty
			if v > 0 {
				blendPx(row[4*x:4*x+4:4*x+4], col, float32(v)/(255*4096)*float32(al))
			}
		}
	}
}

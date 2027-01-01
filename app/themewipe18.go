package main

import "math"

// ---- theme switch: the new theme spreads out in a circle from where it was picked, over the whole window - the top bar and all - and carries a
// line of light in its own colour: bright right on the edge, with a wide soft glow on both sides of it that grows with the circle and goes out
// as it reaches the last corner. In front of it is the window as it was, behind it the window as it is, live.

type wipeFx struct {
	old  []byte
	t0   float64 // (<0: the first picture of the new theme takes a moment: the clock starts with it)
	x, y float64
	glow mCol
	lit  []uint32 // a row of its light
	k    float64  // how much of the window has it now
}

const wipeSec = .95

func (u *UI) startWipe(newKey string) {
	var w *wipeFx
	if speedOf(u.set.Glass.Motion) > .001 && u.win != nil && len(u.win.Pix) == u.W*u.H*4 {
		w = &wipeFx{old: append([]byte(nil), u.win.Pix...), t0: -1, x: clampF(u.mx, 0, float64(u.W)), y: clampF(u.my, 0, float64(u.H))}
	}
	u.wipe = w
	u.set.Theme = newKey
	u.save()
	u.applyTheme()
	if w != nil {
		w.glow = T.glowC
		if T.key == "amoled_dark" { // (white on black and white: a breath of blue, or the light would just be a line)
			w.glow = hx("#aab9ff")
		}
		if !u.set.Glass.AccentAuto {
			w.glow = accRaw
		}
	}
	u.changed = true
}

// wipeBand18: the light's rings from the middle out: up to d (px from the middle) it's k/256 of it over the new theme or the old one; edge: the ring
// where one theme becomes the other, worked out for each pixel
type wipeBand18 struct {
	d         float64
	k         uint32
	old, edge bool
}

func wipeLight18(q, w, s, env float64) float64 {
	return math.Min(1, env*(.55*math.Exp(-q/w)+.8*math.Exp(-q/(2.2*s))))
}

func wipeBands18(r, w, s, env float64) []wipeBand18 {
	var in, out []wipeBand18
	edge, most := 5*s, w*math.Log(1+256*.55*2)
	fine := func(q float64) float64 {
		if q < 14*s {
			return .1
		}
		return .5
	} // (it falls off steeply beside the edge)
	last := uint32(999)
	for q := edge; q < most && q < r; q += fine(q) { // (towards the middle: its square, so it's tight and the new theme is clear at once)
		g := wipeLight18(q, w, s, env)
		if k := uint32(g*g*256 + .5); k != last {
			if last != 999 {
				in[len(in)-1].d = r - q // (this far in it goes)
			}
			in, last = append(in, wipeBand18{k: k}), k
			if k == 0 {
				break
			}
		}
	}
	bands := make([]wipeBand18, 0, 2*len(in)+2)
	to := r - edge
	for i := range in { // (from the edge inwards: what each one reaches outwards is where the one before it began)
		lo := 0.
		if i < len(in)-1 {
			lo = in[i].d
		}
		in[i].d = to
		to = lo
	}
	for i := len(in) - 1; i >= 0; i-- {
		bands = append(bands, in[i])
	}
	bands = append(bands, wipeBand18{d: r + edge, edge: true})
	last = 999
	for q := edge; ; q += fine(q) {
		k := uint32(0)
		if q < most {
			k = uint32(wipeLight18(q, w, s, env)*256 + .5)
		}
		if k != last {
			if last != 999 {
				out[len(out)-1].d = r + q
			}
			out, last = append(out, wipeBand18{k: k, old: true}), k
			if k == 0 {
				out[len(out)-1].d = math.Inf(1)
				break
			}
		}
	}
	return append(bands, out...)
}

func (u *UI) composeWipe(win *mCanvas) {
	w := u.wipe
	if w.t0 < 0 {
		w.t0 = u.t - math.Min(u.dt, 1.0/60)
	}
	t := (u.t - w.t0) / (wipeSec * speedOf(u.set.Glass.Motion))
	if t >= 1 || len(w.old) != len(win.Pix) {
		u.wipe = nil
		copy(win.Pix, u.back.Pix)
		return
	}
	s, W, H := u.s, u.W, u.H
	e := 4 * t * t * t
	if t >= .5 {
		e = 1 - math.Pow(2-2*t, 3)/2
	}
	w.k = e
	r := e * (math.Hypot(math.Max(w.x, float64(W)-w.x), math.Max(w.y, float64(H)-w.y)) + 40*s)
	env, wide := math.Pow(1-t, .7), 26*s+r*.05
	bands := wipeBands18(r, wide, s, env)
	if len(w.lit) != W {
		w.lit = make([]uint32, W)
		for i := range w.lit {
			w.lit[i] = 0xFF000000 | uint32(w.glow.R)<<16 | uint32(w.glow.G)<<8 | uint32(w.glow.B)
		}
	}
	parallelRows(0, H, func(ya, yb int) {
		for y := ya; y < yb; y++ {
			o := y * W * 4
			row, was, now := px488(win.Pix, o, W), px488(w.old, o, W), px488(u.back.Pix, o, W)
			dy := math.Abs(float64(y) + .5 - w.y)
			part := func(b *wipeBand18, x0, x1 int) {
				x0, x1 = max(x0, 0), min(x1, W)
				if x1 <= x0 {
					return
				}
				if b.edge {
					for x := x0; x < x1; x++ {
						q := math.Hypot(float64(x)+.5-w.x, dy) - r
						a, g := smoothStep(-1.5*s, 1.5*s, q), wipeLight18(math.Abs(q), wide, s, env)
						row[x] = mix32(mix32(now[x], was[x], ga256(a)), w.lit[x], ga256(g*(a+(1-a)*g)))
					}
					return
				}
				from := now
				if b.old {
					from = was
				}
				if b.k == 0 {
					copy(row[x0:x1], from[x0:x1])
				} else {
					mixRow(row[x0:x1], from[x0:x1], w.lit[x0:x1], b.k)
				}
			}
			// from the middle out, to both sides at once
			right := int(math.Ceil(w.x - .5))
			left := right
			for i := range bands {
				b := &bands[i]
				if b.d <= dy {
					continue
				}
				x0, x1 := 0, W
				if h := math.Sqrt(b.d*b.d - dy*dy); h < float64(W) {
					x0, x1 = int(math.Floor(w.x-h-.5))+1, int(math.Ceil(w.x+h-.5))
				}
				part(b, right, max(x1, right))
				part(b, min(x0, left), left)
				right, left = max(x1, right), min(x0, left)
				if left <= 0 && right >= W {
					break
				}
			}
		}
	})
}

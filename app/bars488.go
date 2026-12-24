package main

// The bars at a clip's sides (or top and bottom) when a game ran at another shape than the recording. The viewer shows the
// picture alone, on the theme; recordings made while the driver painted those bars teal (see Recorder::convert) are cleaned
// up everywhere they're shown or exported.
type bars488 struct {
	l, t, r, b int // px of bar on each side
	teal       bool
}

func (b bars488) any() bool { return b.l > 0 || b.t > 0 || b.r > 0 || b.b > 0 }

// barAt488: a pixel of an NV12 picture is bar-coloured: exact video black, or the driver's teal (RGB 16,127,127)
func barAt488(px []byte, w, h, x, y int, teal bool) bool {
	uv := w*h + y/2*w + x&^1
	Y, U, V := int(px[y*w+x]), int(px[uv]), int(px[uv+1])
	if teal {
		return absI(Y-105) <= 6 && absI(U-139) <= 6 && absI(V-79) <= 6
	}
	return absI(Y-16) <= 1 && absI(U-128) <= 1 && absI(V-128) <= 1
}
func absI(v int) int { return max(v, -v) }

// barLine488: a whole column (or row) is bar
func barLine488(px []byte, w, h, i int, col, teal bool) bool {
	for k := 0; k < 48; k++ {
		x, y := i, (2*k+1)*h/96
		if !col {
			x, y = (2*k+1)*w/96, i
		}
		if !barAt488(px, w, h, x, y, teal) {
			return false
		}
	}
	return true
}

// findBars488: the bars of a picture, or none. Black ones only when they can't be a dark scene: the same width on both sides,
// ending in a sharp edge (the picture right beside them isn't black).
func findBars488(px []byte, w, h int) bars488 {
	if w < 32 || h < 32 || len(px) < w*h*3/2 {
		return bars488{}
	}
	for _, teal := range []bool{true, false} {
		for _, col := range []bool{true, false} {
			n := h
			if col {
				n = w
			}
			if !barLine488(px, w, h, 0, col, teal) || !barLine488(px, w, h, n-1, col, teal) {
				continue
			}
			a, b := 1, 1
			for a < n*2/5 && barLine488(px, w, h, a, col, teal) {
				a++
			}
			for b < n*2/5 && barLine488(px, w, h, n-1-b, col, teal) {
				b++
			}
			if a >= n*2/5 || b >= n*2/5 || absI(a-b) > 3 || a < 4 {
				continue
			}
			if !teal && (!edge488(px, w, h, a+2, col) || !edge488(px, w, h, n-3-b, col)) {
				continue
			}
			a, b = min((a+3)&^1, n/2-8), min((b+3)&^1, n/2-8) // (the blended line where the picture starts)
			if col {
				return bars488{l: a, r: b, teal: teal}
			}
			return bars488{t: a, b: b, teal: teal}
		}
	}
	return bars488{}
}

// edge488: a good part of this line is clearly not black
func edge488(px []byte, w, h, i int, col bool) bool {
	n := 0
	for k := 0; k < 48; k++ {
		x, y := i, (2*k+1)*h/96
		if !col {
			x, y = (2*k+1)*w/96, i
		}
		if px[y*w+x] > 26 {
			n++
		}
	}
	return n >= 16
}

// holds488: the known bars are still bars in this picture (the game may change its resolution mid-clip)
func (b bars488) holds(px []byte, w, h int) bool {
	ok := func(i int, col bool) bool { return barLine488(px, w, h, i, col, b.teal) }
	return (b.l == 0 || ok(b.l/2, true)) && (b.r == 0 || ok(w-1-b.r/2, true)) && (b.t == 0 || ok(b.t/2, false)) && (b.b == 0 || ok(h-1-b.b/2, false))
}

// blankTeal488: teal bars in an NV12 picture painted black (library thumbnails)
func blankTeal488(px []byte, w, h int) {
	b := findBars488(px, w, h)
	if !b.teal {
		return
	}
	fill := func(x0, y0, x1, y1 int) {
		for y := y0; y < y1; y++ {
			for x := x0; x < x1; x++ {
				px[y*w+x] = 16
			}
		}
		for y := y0 / 2; y < y1/2; y++ {
			for x := x0 &^ 1; x < x1; x++ {
				px[w*h+y*w+x] = 128
			}
		}
	}
	fill(0, 0, b.l, h)
	fill(w-b.r, 0, w, h)
	fill(0, 0, w, b.t)
	fill(0, h-b.b, w, h)
}

// filter: FFmpeg's drawbox over teal bars, for exports ("" when there's nothing to clean)
func (b bars488) filter() string {
	if !b.teal || !b.any() {
		return ""
	}
	box := func(x, y, w, h string) string {
		return "drawbox=x=" + x + ":y=" + y + ":w=" + w + ":h=" + h + ":color=black:t=fill,"
	}
	out := ""
	if b.l > 0 {
		out += box("0", "0", itoa(b.l), "ih") + box("iw-"+itoa(b.r), "0", itoa(b.r), "ih")
	}
	if b.t > 0 {
		out += box("0", "0", "iw", itoa(b.t)) + box("0", "ih-"+itoa(b.b), "iw", itoa(b.b))
	}
	return out
}

// cropNV12: the part of an NV12 picture at (x, y), w x h (made even)
func cropNV12(px []byte, sw, sh, x, y, w, h int) ([]byte, int, int) {
	x, y = clampI(x, 0, sw-2)&^1, clampI(y, 0, sh-2)&^1
	w, h = clampI(w, 2, sw-x)&^1, clampI(h, 2, sh-y)&^1
	out := make([]byte, w*h*3/2)
	for j := 0; j < h; j++ {
		copy(out[j*w:(j+1)*w], px[(y+j)*sw+x:])
	}
	for j := 0; j < h/2; j++ {
		copy(out[w*h+j*w:w*h+(j+1)*w], px[sw*sh+(y/2+j)*sw+x:])
	}
	return out, w, h
}

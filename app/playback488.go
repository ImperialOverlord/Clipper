package main

import (
	"encoding/binary"
	"io"
	"math"
	"strconv"
	"sync"
	"sync/atomic"
	"time"
)

// master488: the master volume (%), for everything the Library plays, exports and shares
var master488 atomic.Int32

func init() { master488.Store(100) }

// clock488: where playback is in the clip, at any speed. The picture and the sound both follow it, so a new speed takes
// effect at once and they can't drift apart.
type clock488 struct {
	mu    sync.Mutex
	t0    time.Time
	at0   float64
	speed float64
	turn  chan struct{} // closed when the speed changes: whoever waits for a moment works it out again
}

func newClock488(speed float64) *clock488 {
	return &clock488{speed: speed, turn: make(chan struct{})}
}
func (c *clock488) start(t time.Time, at float64) {
	c.mu.Lock()
	c.t0, c.at0 = t, at
	c.mu.Unlock()
}
func (c *clock488) running() bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	return !c.t0.IsZero()
}
func (c *clock488) at(t time.Time) float64 {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.t0.IsZero() {
		return c.at0
	}
	return c.at0 + t.Sub(c.t0).Seconds()*c.speed
}

// until: how long to wait for a moment of the clip, and the channel that says the answer changed
func (c *clock488) until(media float64) (time.Duration, <-chan struct{}) {
	c.mu.Lock()
	defer c.mu.Unlock()
	return time.Until(c.t0.Add(time.Duration((media - c.at0) / c.speed * 1e9))), c.turn
}
func (c *clock488) set(speed float64) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if speed <= 0 || speed == c.speed {
		return
	}
	if !c.t0.IsZero() {
		now := time.Now()
		c.at0 += now.Sub(c.t0).Seconds() * c.speed
		c.t0 = now
	}
	c.speed = speed
	close(c.turn)
	c.turn = make(chan struct{})
}

// stretch488: the sound at any speed with its pitch kept (WSOLA: 20 ms pieces, overlapped by half, each taken where the wave
// lines up best with the one before). Which part of the clip to play comes from the clock and from when this block will be
// heard, so it follows speed changes and stays with the picture by itself. At 1x the samples pass through unchanged.
// s16 stereo, 48 kHz.
type stretch488 struct {
	src     io.Reader
	clk     *clock488
	at      float64 // the clip time src starts at
	now     func() time.Time
	t0      time.Time // when the first sample out was heard
	out     int64     // frames given out
	buf     []int16   // the clip's sound around the current place
	base    int64     // the frame buf starts at
	next    int64     // where the last piece carries on
	begun   bool
	eof     bool
	hop     [stHop488 * 2]int16
	left    []int16
	chunk   []byte
	started bool
}

const (
	stHop488  = 480   // 10 ms
	stSeek488 = 240   // how far a piece may move to line up
	stKeep488 = 48000 // history kept: slowing down steps back into what was read ahead
)

func (s *stretch488) time() time.Time {
	if s.now != nil {
		return s.now()
	}
	return time.Now()
}

// fill: the clip's sound up to frame `to` is in buf (silence past its end)
func (s *stretch488) fill(to int64) {
	for s.base+int64(len(s.buf)/2) < to {
		if s.eof {
			s.buf = append(s.buf, make([]int16, 2*(to-s.base-int64(len(s.buf)/2)))...)
			return
		}
		if s.chunk == nil {
			s.chunk = make([]byte, 3840)
		}
		n, err := io.ReadFull(s.src, s.chunk)
		for i := 0; i+1 < n&^3; i += 2 {
			s.buf = append(s.buf, int16(binary.LittleEndian.Uint16(s.chunk[i:])))
		}
		if err != nil {
			s.eof = true
		}
		if d := s.next - stKeep488 - s.base; s.begun && d > stKeep488 { // (trimmed a second at a time)
			s.buf = s.buf[:copy(s.buf, s.buf[2*d:])]
			s.base += d
		}
	}
}

// line: how well the piece at frame p continues the one at q (normalised correlation of the first 10 ms)
func (s *stretch488) line(p, q int64) float64 {
	a, b := s.buf[2*(p-s.base):], s.buf[2*(q-s.base):]
	var ab, aa float64
	for i := 0; i < stHop488*2; i += 6 {
		x, y := float64(a[i])+float64(a[i+1]), float64(b[i])+float64(b[i+1])
		ab += x * y
		aa += x * x
	}
	return ab / math.Sqrt(aa+1)
}

func (s *stretch488) Read(dst []byte) (int, error) {
	n := 0
	for n+4 <= len(dst) {
		if len(s.left) == 0 {
			if !s.piece() {
				if n > 0 {
					return n, nil
				}
				return 0, io.EOF
			}
		}
		k := min(len(s.left), (len(dst)-n)/4*2)
		for i := 0; i < k; i++ {
			binary.LittleEndian.PutUint16(dst[n+2*i:], uint16(s.left[i]))
		}
		s.left = s.left[k:]
		n += 2 * k
	}
	return n, nil
}

func (s *stretch488) piece() bool {
	now := s.time()
	if !s.started {
		s.started, s.t0 = true, now
	}
	heard := s.t0.Add(time.Duration(float64(s.out) / 48000 * 1e9))
	if heard.Before(now) { // (the device ran dry: it carries on from now)
		s.t0 = s.t0.Add(now.Sub(heard))
		heard = now
	}
	s.clk.mu.Lock()
	speed := s.clk.speed
	s.clk.mu.Unlock()
	want := max(0, int64(math.Round((s.clk.at(heard)-s.at)*48000)))
	pos := want
	if s.begun {
		if off := want - s.next; speed == 1 && off > -1440 && off < 1440 {
			pos = s.next // exactly where it left off
		} else {
			lo := max(s.base, want-stSeek488)
			pos = max(lo, want)
			s.fill(max(pos, s.next) + stSeek488 + 2*stHop488)
			lo = max(s.base, want-stSeek488) // (fill may have let history go)
			pos = max(lo, want)
			best := math.Inf(-1)
			for p := lo; p <= want+stSeek488; p += 4 {
				if v := s.line(p, s.next); v > best {
					best, pos = v, p
				}
			}
			for p, e := max(lo, pos-3), pos+3; p <= e; p++ {
				if v := s.line(p, s.next); v > best {
					best, pos = v, p
				}
			}
		}
	}
	s.fill(max(pos, s.next) + 2*stHop488)
	if s.eof && pos > s.base+int64(len(s.buf)/2) || s.eof && s.quiet(pos) {
		return false
	}
	a := s.buf[2*(pos-s.base):]
	if s.begun && pos != s.next {
		b := s.buf[2*(s.next-s.base):]
		for i := 0; i < stHop488; i++ {
			w := .5 - .5*math.Cos(math.Pi*(float64(i)+.5)/stHop488)
			for c := 0; c < 2; c++ {
				s.hop[2*i+c] = int16(math.Round(float64(a[2*i+c])*w + float64(b[2*i+c])*(1-w)))
			}
		}
	} else {
		copy(s.hop[:], a[:2*stHop488])
	}
	s.begun = true
	s.next = pos + stHop488
	s.out += stHop488
	s.left = s.hop[:]
	return true
}

// quiet: past the end of the sound (only the silence fill added is left)
func (s *stretch488) quiet(p int64) bool {
	for _, v := range s.buf[2*(p-s.base):] {
		if v != 0 {
			return false
		}
	}
	return true
}

// loud488: a mixed sample at the master volume. Turned up past full scale it is eased into the top instead of clipping.
func loud488(v, master int) int16 {
	if master == 100 {
		return int16(clampI(v, -32768, 32767))
	}
	x := float64(v) * float64(master) / 100
	if master > 100 {
		const knee = 24576.0
		if a := math.Abs(x); a > knee {
			x = math.Copysign(knee+(32767-knee)*math.Tanh((a-knee)/(32767-knee)), x)
		}
	}
	return int16(max(-32768, min(32767, math.Round(x))))
}

// speeds488: the playback speeds, slowest first
var speeds488 = []float64{.1, .25, .5, 1, 1.5, 2}

// divide488: how many of a clip's frames one shown frame stands for: past 400 pictures a second nothing more can be seen,
// so fast clips (or fast playback) hand over every 2nd, 3rd ... frame
func divide488(fps, speed float64) int { return max(1, int(math.Ceil(fps*speed/400-.001))) }

// ---- zoom: the wheel over the video zooms into the spot under the pointer, dragging moves the picture. Drawn on the GPU
// at the display's rate, playing or paused.
type zoom488 struct {
	z, target float64 // how far in now, and where the wheel has taken it (0 and 1: the whole picture)
	x, y      float64 // the shown part's corner, 0..1 of the picture
	ax, ay    float64 // the spot being zoomed into: where on the view...
	px, py    float64 // ...and what's there in the picture
	hold      bool    // that spot is held in place (zooming, not dragging)
	grab      bool
	moved     bool
	gx, gy    float64
	frame     uint64
}

const maxZoom488 = 16

func (z *zoom488) level() float64 { return max(1, z.z) }

// wheel: d notches at view position (ax, ay), 0..1
func (z *zoom488) wheel(d, ax, ay float64) {
	cur := z.level()
	z.target = clampF(max(1, z.target)*math.Pow(1.25, d), 1, maxZoom488)
	if z.target < 1.02 {
		z.target = 1
	}
	z.ax, z.ay = clampF(ax, 0, 1), clampF(ay, 0, 1)
	z.px, z.py = z.x+z.ax/cur, z.y+z.ay/cur
	z.hold = true
}

// step: one frame of it; false once it's still
func (z *zoom488) step(dt float64) bool {
	t := max(1, z.target)
	z.z = z.level()
	if z.z == t {
		return false
	}
	z.z = math.Exp(math.Log(t) + (math.Log(z.z)-math.Log(t))*math.Exp(-26*dt))
	if math.Abs(z.z/t-1) < .0008 {
		z.z = t
	}
	if z.hold {
		z.x, z.y = z.px-z.ax/z.z, z.py-z.ay/z.z
	}
	z.clamp()
	return z.z != t
}
func (z *zoom488) clamp() {
	k := 1 - 1/z.level()
	z.x, z.y = clampF(z.x, 0, k), clampF(z.y, 0, k)
}

// drag: the picture follows the pointer (dx, dy: 0..1 of the view)
func (z *zoom488) drag(dx, dy float64) {
	z.hold = false
	z.x -= dx / z.level()
	z.y -= dy / z.level()
	z.clamp()
}

// part488: the part of a w x h picture to show (0..1): without its bars, then zoomed
func part488(b bars488, z *zoom488, w, h int) rect {
	k := 1 / z.level()
	W, H := float64(w), float64(h)
	x, y := float64(b.l)/W, float64(b.t)/H
	pw, ph := 1-float64(b.l+b.r)/W, 1-float64(b.t+b.b)/H
	return rect{x + z.x*pw, y + z.y*ph, k * pw, k * ph}
}

// fit488: where a w x h picture without its bars sits in the view
func fit488(r rect, b bars488, w, h int) rect {
	pw, ph := float64(w-b.l-b.r), float64(h-b.t-b.b)
	if pw < 2 || ph < 2 {
		return r
	}
	k := math.Min(r.w/pw, r.h/ph)
	return rect{r.x + (r.w-pw*k)/2, r.y + (r.h-ph*k)/2, pw * k, ph * k}
}

func speedName488(x float64) string { return strconv.FormatFloat(x, 'g', 3, 64) + "×" }
func speedIndex488(v float64) int {
	at := 0
	for i, x := range speeds488 {
		if math.Abs(x-v) < math.Abs(speeds488[at]-v) {
			at = i
		}
	}
	return at
}

// speedBar488: every speed side by side, with the page tabs' pill: it slides to the one picked, leading edge first.
// Too narrow for that: a menu.
func (a *appUI) speedBar488(c *mCanvas, r rect, wide bool, speed float64, set func(float64)) {
	u := a.u
	names := make([]string, len(speeds488))
	for i, x := range speeds488 {
		names[i] = speedName488(x)
	}
	sel := speedIndex488(speed)
	if !wide {
		u.dropdown(c, "watch:speeds", r, names, sel, true, "", func(i int) { set(speeds488[i]) })
		return
	}
	if i := a.slideSeg(c, "watch:speed", r, names, sel, true, true, func(v ...float64) { u.mark("watch:speed", r, newH().f(v...).h) }); i >= 0 {
		set(speeds488[i])
	}
}

// setMaster488: the master volume, for everything the player plays
func (a *appUI) setMaster488(x float64) {
	if math.Abs(x-100) < 4 { // (settles on 100%)
		x = 100
	}
	a.u.set.MasterVol = int(math.Round(x))
	master488.Store(int32(a.u.set.MasterVol))
	a.masterDirty = true
	a.u.changed = true
}
func (a *appUI) saveMaster488() { // (once the slider is let go)
	if a.masterDirty && !a.u.down && a.u.rec {
		a.masterDirty = false
		a.u.save()
	}
}

// popOver: an open menu lies over this area (its shadow included). Its first frame, still invisible, is what tells where.
func (u *UI) popOver(r rect) bool {
	p := u.pop
	if p == nil {
		return u.popShown.w > 0 && u.popShown.inter(r)
	}
	m := 34 * u.s
	b := p.box
	return b.w > 0 && rect{b.x - m, b.y - m, b.w + 2*m, b.h + 2*m}.inter(r) || u.popShown.w > 0 && u.popShown.inter(r)
}

// covered488: something of the window's own is drawn over this part of the page (a window, a list, a tip, the line that says what was done):
// a video on a surface of its own would hide it
func (u *UI) covered488(r rect) bool {
	if u.popOver(r) || u.dialog != nil || u.picker != nil || u.setup > 0 || u.tools.libraryEditor || u.ui.askLive || u.ui.cfgOpen() {
		return true
	}
	for _, o := range u.overs {
		if o.inter(r) {
			return true
		}
	}
	return false
}

// partNV12: a part (0..1) of an NV12 picture at dw x dh, BGRA: the same sampling and colours as the GPU's (videoShader483)
func partNV12(px []byte, sw, sh int, part rect, dw, dh int) []byte {
	if sw < 2 || sh < 2 || dw < 1 || dh < 1 || dw > 8192 || dh > 8192 || len(px) < sw*sh*3/2 {
		return nil
	}
	type tap struct{ a, b, t int32 } // two texels and how far in between (0..256)
	taps := func(n, size int, at, span float64) []tap {
		out := make([]tap, n)
		for i := range out {
			f := (at+span*(float64(i)+.5)/float64(n))*float64(size) - .5
			k := math.Floor(f)
			out[i] = tap{int32(clampI(int(k), 0, size-1)), int32(clampI(int(k)+1, 0, size-1)), int32(math.Round((f - k) * 256))}
		}
		return out
	}
	lx, ly := taps(dw, sw, part.x, part.w), taps(dh, sh, part.y, part.h)
	cx, cy := taps(dw, sw/2, part.x, part.w), taps(dh, sh/2, part.y, part.h)
	out := make([]byte, dw*dh*4)
	uv := px[sw*sh:]
	b8 := func(v int32) byte {
		v = (v + 1<<20) >> 21
		if v < 0 {
			return 0
		} else if v > 255 {
			return 255
		}
		return byte(v)
	}
	parallelRows(0, dh, func(y0, y1 int) {
		for y := y0; y < y1; y++ {
			t, w := ly[y], cy[y]
			a, b := px[int(t.a)*sw:], px[int(t.b)*sw:]
			e, g := uv[int(w.a)*sw:], uv[int(w.b)*sw:]
			row := out[y*dw*4 : (y+1)*dw*4]
			for x := 0; x < dw; x++ {
				h, k := lx[x], cx[x]
				Y := ((int32(a[h.a])*(256-h.t)+int32(a[h.b])*h.t)*(256-t.t)+(int32(b[h.a])*(256-h.t)+int32(b[h.b])*h.t)*t.t)>>8 - 16<<8
				i, j := 2*k.a, 2*k.b
				U := ((int32(e[i])*(256-k.t)+int32(e[j])*k.t)*(256-w.t)+(int32(g[i])*(256-k.t)+int32(g[j])*k.t)*w.t)>>8 - 128<<8
				V := ((int32(e[i+1])*(256-k.t)+int32(e[j+1])*k.t)*(256-w.t)+(int32(g[i+1])*(256-k.t)+int32(g[j+1])*k.t)*w.t)>>8 - 128<<8
				Y *= 9539 // (x 255/219, in 1/8192ths: the brightest and most colourful values together still fit 32 bits)
				o := row[x*4 : x*4+4 : x*4+4]
				o[0], o[1], o[2], o[3] = b8(Y+17305*U), b8(Y-1747*U-4366*V), b8(Y+14686*V), 255
			}
		}
	})
	return out
}

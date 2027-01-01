package main

// The engine as the UI sees it: its state, a command queue and its latest pictures. Commands never block the UI
// thread: they go into a buffered channel that a writer goroutine drains into the engine's stdin.

import (
	"math"
	"strconv"
	"sync"
	"sync/atomic"
	"time"
)

type Frame struct {
	Seq  uint32
	W, H int // size of Pix (already scaled to the view)
	SW   int // source size
	SH   int
	Pix  []byte // BGRA
	// 1.48: the picture is in the engine's shared texture (its handle), not in Pix
	T    int64 // (shared) when the engine made it: QPC ticks
	Item int   // the clip it's of (its id in the list; 0: not said, -1: none of them)
}

type Engine struct {
	hidden         atomic.Bool
	signals        chan int
	confirmations  chan *question
	links          sharing
	st             *EngineState
	out            chan string
	wake           func() // nudges the UI loop (a new state or picture)
	fmu            sync.Mutex
	frames         [slots18]*Frame
	want           [slots18]atomic.Uint64 // target view size per slot (w<<32 | h)
	bgBuf          [3][]byte              // the screen view's pictures for the window's own drawing (three in turn)
	bgN            int
	bgMu           sync.Mutex
	ringFloor      atomic.Uint32 // pictures up to this one are from before the view was opened
	surface        atomic.Bool   // the screen view is on its own surface: the window needs none of its pictures
	reconvert      atomic.Bool   // 1.48: the pictures were let go on a page switch: convert the newest again when asked
	quit           atomic.Bool
	resumeRec      atomic.Bool  // the engine stopped while recording: it goes on recording once it's back
	back           atomic.Bool  // it stopped and is being started again: said once it's there
	rest           atomic.Int32 // rest48.go
	showing        gate         // open while the window is on screen
	sendErrorUntil atomic.Int64
	// platform: the shared memory reader (engine_windows.go) or a stand-in (engine_other.go)
	plat      enginePlat
	frameHook func(slot, w, h int) *Frame // stand-in pictures (the off-Windows preview)
}

func newEngine(wake func()) *Engine {
	e := &Engine{signals: make(chan int, 64), confirmations: make(chan *question, 1), st: newEngineState(), out: make(chan string, 4096), wake: wake, plat: newEnginePlat()}
	e.links.send = e.links.uploadClip
	e.links.copy = copyShareLink
	return e
}

func (e *Engine) Send(f ...string) {
	if e.st.notYet(f...) {
		return
	}
	switch f[0] {
	case "set", "click", "cfgreset", "confirm": // (what the engine writes into its settings for)
		keepSoon()
	}
	select {
	case e.out <- cmdLine(f...):
	default:
		e.deliveryError()
	}
}
func (e *Engine) deliveryError() {
	e.sendErrorUntil.Store(time.Now().Add(10 * time.Second).UnixMilli())
	if e.wake != nil {
		e.wake()
	}
}

// allowFgHook: lets a window the engine opens (Explorer for Show in folder) come to the front - only this process, which the
// user just clicked, may hand that right on (set on Windows)
var allowFgHook = func() {}

func (e *Engine) Click(id int) { allowFgHook(); e.Send("click", strconv.Itoa(id)) }
func (e *Engine) Set(id int, v string) {
	if e.st.notYet("set", strconv.Itoa(id)) {
		return
	}
	e.st.setPending(id, v)
	e.Send("set", strconv.Itoa(id), v)
}
func (e *Engine) SetCheck(id int, on bool) {
	v := "0"
	if on {
		v = "1"
	}
	e.Set(id, v)
}

// Frame: the latest picture of a slot (0 the clip, 1 the blur preview, 2 the live output), scaled for a view of w x h
func (e *Engine) Frame(slot, w, h int) *Frame {
	if e.frameHook != nil {
		return e.frameHook(slot, w, h)
	}
	if w >= 8 && h >= 8 { // a collapsed or animating view asks for nothing (a negative size once wrapped into billions of pixels)
		w, h = min(w, 8192), min(h, 8192)
		if w*h > 3840*2160 {
			k := math.Sqrt(float64(3840*2160) / float64(w*h))
			w, h = int(float64(w)*k), int(float64(h)*k)
		}
		e.want[slot].Store(uint64(w)<<32 | uint64(h))
	}
	e.fmu.Lock()
	defer e.fmu.Unlock()
	return e.frames[slot]
}

// slots18: the pictures the engine hands over: 0 the clip, 1 its blur preview, 2 the live view
const slots18 = 3

// FrameOf: the slot's picture if it's of this clip. The last one of the clip before can still be in there (a blur that just
// ended, a clip just removed): it's never shown as another's
func (e *Engine) FrameOf(slot, item, w, h int) *Frame {
	if f := e.Frame(slot, w, h); f != nil && (f.Item == 0 || f.Item == item) {
		return f
	}
	return nil
}

// releaseFrames lets go of every converted picture and every view's request (a page switch: the new page asks again
// for what it shows; the engine's own copy stays, so nothing has to be decoded again)
func (e *Engine) releaseFrames() {
	for i := range e.want {
		e.want[i].Store(0)
	}
	e.fmu.Lock()
	e.frames = [slots18]*Frame{}
	e.fmu.Unlock()
	e.reconvert.Store(true)
}

func (e *Engine) putFrame(slot int, f *Frame) {
	e.fmu.Lock()
	e.frames[slot] = f
	e.fmu.Unlock()
	if e.wake != nil {
		e.wake()
	}
}

// scaleNV12: NV12 -> BGRA fitted inside (tw, th), aspect kept, brightness and colour both sampled between their texels
func scaleNV12(px []byte, sw, sh, tw, th int, seq uint32) *Frame {
	if sw < 2 || sh < 2 || sw%2 != 0 || sh%2 != 0 || tw <= 0 || th <= 0 || tw > 8192 || th > 8192 || len(px) < sw*sh*3/2 {
		return nil
	}
	k := math.Min(float64(tw)/float64(sw), float64(th)/float64(sh))
	dw, dh := max(1, int(float64(sw)*k)), max(1, int(float64(sh)*k))
	fw, fh := sw, sh
	part := rect{0, 0, 1, 1}
	if m := int(1/k + 1e-9); m >= 2 && sw/m >= 4 && sh/m >= 4 { // shown at half size or less: whole pixels averaged first (one sample out of several shimmers)
		small, w, h := boxNV12(px, sw, sh, m)
		part = rect{0, 0, float64(sw) / float64(m*w), float64(sh) / float64(m*h)}
		px, sw, sh = small, w, h
	}
	out := partNV12(px, sw, sh, part, dw, dh)
	return &Frame{Seq: seq, W: dw, H: dh, SW: fw, SH: fh, Pix: out}
}

// boxNV12: m x m pixels averaged into one, in both planes (what doesn't fill a last block is left out: under m pixels at the edge)
func boxNV12(px []byte, sw, sh, m int) (out []byte, w, h int) {
	w, h = sw/m&^1, sh/m&^1
	out = make([]byte, w*h*3/2)
	mul := uint32((1<<24 + m*m/2) / (m * m))
	parallelRows(0, h*3/2, func(y0, y1 int) {
		sum := make([]uint32, w)
		for y := y0; y < y1; y++ {
			clear(sum)
			if y < h {
				for r := y * m; r < y*m+m; r++ {
					in := px[r*sw:][:w*m]
					for x := range sum {
						s := uint32(0)
						for _, v := range in[:m] {
							s += uint32(v)
						}
						sum[x] += s
						in = in[m:]
					}
				}
			} else {
				for r := (y - h) * m; r < (y-h)*m+m; r++ {
					in := px[(sh+r)*sw:][:w*m]
					for x := 0; x+1 < len(sum); x += 2 {
						u, v := uint32(0), uint32(0)
						for i := 0; i+1 < 2*m; i += 2 {
							u += uint32(in[i])
							v += uint32(in[i+1])
						}
						sum[x] += u
						sum[x+1] += v
						in = in[2*m:]
					}
				}
			}
			for x, s := range sum {
				out[y*w+x] = byte((uint64(s)*uint64(mul) + 1<<23) >> 24)
			}
		}
	})
	return out, w, h
}

// shrink48: a BGRA picture (colours not multiplied by opacity) made smaller, every pixel of it counted by the area it covers.
// Colours are weighed by their opacity, so see-through parts don't darken the edges.
func shrink48(dst []byte, tw, th int, src []byte, w, h int) {
	type span struct {
		at int
		k  []float32
	}
	spans := func(n, size int) []span {
		out, f := make([]span, n), float64(size)/float64(n)
		for i := range out {
			a, b := float64(i)*f, float64(i+1)*f
			s := span{at: int(a)}
			for p := s.at; p < size && float64(p) < b-1e-9; p++ {
				s.k = append(s.k, float32((math.Min(b, float64(p+1))-math.Max(a, float64(p)))/f))
			}
			out[i] = s
		}
		return out
	}
	xs, ys := spans(tw, w), spans(th, h)
	parallelRows(0, th, func(y0, y1 int) {
		for y := y0; y < y1; y++ {
			for x := range tw {
				var b, g, r, a float32
				for j, ky := range ys[y].k {
					in := src[((ys[y].at+j)*w+xs[x].at)*4:]
					for i, kx := range xs[x].k {
						p := in[i*4 : i*4+4 : i*4+4]
						k := kx * ky * float32(p[3])
						b, g, r, a = b+k*float32(p[0]), g+k*float32(p[1]), r+k*float32(p[2]), a+k
					}
				}
				o := dst[(y*tw+x)*4:][:4]
				if a > 0 {
					o[0], o[1], o[2], o[3] = byte(b/a+.5), byte(g/a+.5), byte(r/a+.5), byte(a+.5)
				} else {
					o[0], o[1], o[2], o[3] = 0, 0, 0, 0
				}
			}
		}
	})
}

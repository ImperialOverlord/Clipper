package main

// The engine as the UI sees it: its state, a command queue and its latest pictures. Commands never block the UI
// thread: they go into a buffered channel that a writer goroutine drains into the engine's stdin.

import (
	"math"
	"runtime"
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
}

type Engine struct {
	signals        chan int
	confirmations  chan *question
	links          sharing
	st             *EngineState
	out            chan string
	wake           func() // nudges the UI loop (a new state or picture)
	fmu            sync.Mutex
	frames         [3]*Frame
	want           [3]atomic.Uint64 // target view size per slot (w<<32 | h)
	quit           atomic.Bool
	sendErrorUntil atomic.Int64
	// platform: the shared memory reader (engine_windows.go) or a stand-in (engine_other.go)
	plat      enginePlat
	frameHook func(slot, w, h int) *Frame // stand-in pictures (the off-Windows preview)
}

func newEngine(wake func()) *Engine {
	e := &Engine{signals: make(chan int, 64), confirmations: make(chan *question, 1), st: newEngineState(), out: make(chan string, 4096), wake: wake}
	e.links.send = e.links.uploadClip
	e.links.copy = copyShareLink
	return e
}

func (e *Engine) Send(f ...string) {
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
		e.want[slot].Store(uint64(min(w, 8192))<<32 | uint64(min(h, 8192)))
	}
	e.fmu.Lock()
	defer e.fmu.Unlock()
	return e.frames[slot]
}

func (e *Engine) putFrame(slot int, f *Frame) {
	e.fmu.Lock()
	e.frames[slot] = f
	e.fmu.Unlock()
	if e.wake != nil {
		e.wake()
	}
}

// scaleNV12: NV12 -> BGRA fitted inside (tw, th), aspect kept (bilinear luma, nearest chroma pairs)
func scaleNV12(px []byte, sw, sh, tw, th int, seq uint32) *Frame {
	if sw < 2 || sh < 2 || sw%2 != 0 || sh%2 != 0 || tw <= 0 || th <= 0 || tw > 8192 || th > 8192 || len(px) < sw*sh*3/2 {
		return nil
	}
	k := math.Min(float64(tw)/float64(sw), float64(th)/float64(sh))
	dw, dh := max(1, int(float64(sw)*k)), max(1, int(float64(sh)*k))
	out := make([]byte, dw*dh*4)
	yP, uvP := px[:sw*sh], px[sw*sh:]
	xs := make([]int32, dw)
	xf := make([]int32, dw)
	for x := 0; x < dw; x++ {
		fx := (float64(x)+.5)/k - .5
		x0 := clampI(int(fx), 0, sw-2)
		xs[x] = int32(x0)
		xf[x] = int32(min(max(fx-float64(x0), 0), 1) * 256)
	}
	var wg sync.WaitGroup
	strips := max(2, min(8, runtime.NumCPU()))
	for s := 0; s < strips; s++ {
		y0, y1 := dh*s/strips, dh*(s+1)/strips
		wg.Add(1)
		go func(y0, y1 int) {
			defer wg.Done()
			defer func() { recover() }()
			for y := y0; y < y1; y++ {
				fy := (float64(y)+.5)/k - .5
				r0 := clampI(int(fy), 0, sh-2)
				ty := int32(min(max(fy-float64(r0), 0), 1) * 256)
				a, b := yP[r0*sw:], yP[(r0+1)*sw:]
				cr := uvP[((r0+int(ty>>7))/2)*sw:]
				o := y * dw * 4
				for x := 0; x < dw; x++ {
					x0, t := xs[x], xf[x]
					l0 := int32(a[x0])*(256-t) + int32(a[x0+1])*t
					l1 := int32(b[x0])*(256-t) + int32(b[x0+1])*t
					Y := float32(((l0*(256-ty)+l1*ty)>>16)-16) * 1.164
					ci := int(x0+t>>7) &^ 1
					U, V := float32(cr[ci])-128, float32(cr[ci+1])-128
					out[o+2] = clamp8(Y + 1.793*V)
					out[o+1] = clamp8(Y - .213*U - .533*V)
					out[o] = clamp8(Y + 2.112*U)
					out[o+3] = 255
					o += 4
				}
			}
		}(y0, y1)
	}
	wg.Wait()
	return &Frame{Seq: seq, W: dw, H: dh, SW: sw, SH: sh, Pix: out}
}

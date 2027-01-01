package main

import (
	"log"
	"math"
	"runtime"
	"runtime/debug"
	"sort"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"
)

// ---- the screen view's pictures, shared with the engine (ViewShm in engine_ipc.h)
type viewBuf488 struct {
	seq, n, w, h int32
	t, done      int64
	_            [8]int32
}
type viewRing488 struct {
	n, locked int32
	at, every int64 // (ours to write: see ViewShm)
	_         [10]int32
	b         [8]viewBuf488
}

const viewHead488, viewPic488 = 4096, 3840 * 2160 * 4

func (e *Engine) openRing488() {
	e.dropRing488()
	h, _, _ := pOpenFileMappingW.Call(0x0006 /* FILE_MAP_READ|WRITE */, 0, uintptr(unsafe.Pointer(u16("Local\\ClipperView-"+e.plat.token))))
	if h == 0 {
		return
	}
	p, _, _ := pMapViewOfFile.Call(h, 0x0006, 0, 0, viewHead488+8*viewPic488)
	syscall.CloseHandle(syscall.Handle(h))
	e.plat.ringMu.Lock()
	e.plat.ring = *(*unsafe.Pointer)(unsafe.Pointer(&p))
	e.plat.ringMu.Unlock()
}

func (e *Engine) dropRing488() {
	e.plat.ringMu.Lock()
	if p := e.plat.ring; p != nil {
		syscall.UnmapViewOfFile(uintptr(p))
	}
	e.plat.ring = nil
	e.ringFloor.Store(0)
	e.plat.ringMu.Unlock()
}

// ringNewest488: the newest picture's number, 0 when there's none since the view was opened
func (e *Engine) ringNewest488() uint32 {
	e.plat.ringMu.RLock()
	defer e.plat.ringMu.RUnlock()
	if e.plat.ring == nil {
		return 0
	}
	n := uint32(atomic.LoadInt32(&(*viewRing488)(e.plat.ring).n))
	if int32(n-e.ringFloor.Load()) <= 0 {
		return 0
	}
	return n
}

// ringSkip488: the pictures there now are from before: never shown again
func (e *Engine) ringSkip488() {
	if n := e.ringNewest488(); n != 0 {
		e.ringFloor.Store(n)
	}
}

// ringShots488: the pictures there are, oldest first, and the newest one's size
func (e *Engine) ringShots488(to []turn488) ([]turn488, int, int) {
	e.plat.ringMu.RLock()
	defer e.plat.ringMu.RUnlock()
	to = to[:0]
	if e.plat.ring == nil {
		return to, 0, 0
	}
	floor, top, w, h := e.ringFloor.Load(), uint32(0), 0, 0
	for i := range (*viewRing488)(e.plat.ring).b {
		b := &(*viewRing488)(e.plat.ring).b[i]
		seq := atomic.LoadInt32(&b.seq)
		s := turn488{uint32(b.n), float64(b.t) / freq48, float64(b.done) / freq48}
		bw, bh := int(b.w), int(b.h)
		if seq&1 != 0 || s.n == 0 || int32(s.n-floor) <= 0 || atomic.LoadInt32(&b.seq) != seq {
			continue
		}
		if to = append(to, s); top == 0 || int32(s.n-top) > 0 {
			top, w, h = s.n, bw, bh
		}
	}
	sort.Slice(to, func(i, j int) bool { return int32(to[i].n-to[j].n) < 0 })
	return to, w, h
}

// ringAim488: tells the engine when a frame has to be captured to be just in time, and how far apart the refreshes are (0: no
// refreshes to be in time for); true when it's taking them so
func (e *Engine) ringAim488(at, every float64) bool {
	e.plat.ringMu.RLock()
	defer e.plat.ringMu.RUnlock()
	if e.plat.ring == nil {
		return false
	}
	r := (*viewRing488)(e.plat.ring)
	atomic.StoreInt64(&r.at, int64(at*freq48))
	atomic.StoreInt64(&r.every, int64(every*freq48))
	return atomic.LoadInt32(&r.locked) != 0 && every > 0
}

// ringUse488: picture n where the engine left it. still: it hasn't been written over since
func (e *Engine) ringUse488(n uint32, use func(px unsafe.Pointer, w, h int, still func() bool)) bool {
	e.plat.ringMu.RLock()
	defer e.plat.ringMu.RUnlock()
	if e.plat.ring == nil {
		return false
	}
	for i := range (*viewRing488)(e.plat.ring).b {
		b := &(*viewRing488)(e.plat.ring).b[i]
		seq := atomic.LoadInt32(&b.seq)
		w, h := int(b.w), int(b.h)
		if uint32(b.n) != n || seq&1 != 0 || w < 2 || h < 2 || w*h*4 > viewPic488 {
			continue
		}
		still := func() bool { return atomic.LoadInt32(&b.seq) == seq }
		if still() {
			use(unsafe.Add(e.plat.ring, viewHead488+i*viewPic488), w, h, still)
			return still()
		}
	}
	return false
}

// ringFrame488: a copy of picture n for the window's own drawing (three buffers in turn)
func (e *Engine) ringFrame488(n uint32) (f *Frame) {
	e.bgMu.Lock()
	defer e.bgMu.Unlock()
	ok := e.ringUse488(n, func(px unsafe.Pointer, w, h int, still func() bool) {
		e.bgN = (e.bgN + 1) % len(e.bgBuf)
		b := e.bgBuf[e.bgN]
		if cap(b) < w*h*4 {
			b = make([]byte, w*h*4)
		}
		b = b[:w*h*4]
		copy(b, unsafe.Slice((*byte)(px), len(b)))
		e.bgBuf[e.bgN] = b
		f = &Frame{W: w, H: h, SW: w, SH: h, Seq: n, Pix: b}
	})
	if !ok {
		return nil
	}
	return f
}

// ---- the refresh of the monitor a window is on, from Windows itself (no graphics device of its own needed)
var (
	gdi32b488          = syscall.NewLazyDLL("gdi32.dll")
	kmtOpen488         = gdi32b488.NewProc("D3DKMTOpenAdapterFromGdiDisplayName")
	kmtWait488         = gdi32b488.NewProc("D3DKMTWaitForVerticalBlankEvent")
	kmtClose488        = gdi32b488.NewProc("D3DKMTCloseAdapter")
	pSetLayeredAttr488 = user32.NewProc("SetLayeredWindowAttributes")
	pSetDIBits488      = gdi32b488.NewProc("SetDIBitsToDevice")
	pStretchDIBits488  = gdi32b488.NewProc("StretchDIBits")
	pStretchMode488    = gdi32b488.NewProc("SetStretchBltMode")
)

// monitors488: what's known of each monitor, asked once (asking Windows holds up everything that draws) and again after a
// display change
var monitors488 struct {
	sync.Mutex
	hz   map[uintptr]float64
	name map[uintptr][32]uint16
}

func displayChanged488() {
	monitors488.Lock()
	monitors488.hz, monitors488.name = nil, nil
	monitors488.Unlock()
}

// monitorHz488: a monitor's refresh rate (60 when Windows doesn't say)
func monitorHz488(mon uintptr) float64 {
	hz, _ := monitorInfo488(mon)
	return hz
}
func monitorInfo488(mon uintptr) (float64, [32]uint16) {
	monitors488.Lock()
	defer monitors488.Unlock()
	if hz, ok := monitors488.hz[mon]; ok {
		return hz, monitors488.name[mon]
	}
	var mi [104]byte // MONITORINFOEXW
	*(*uint32)(unsafe.Pointer(&mi[0])) = uint32(len(mi))
	if ok, _, _ := pGetMonitorInfo.Call(mon, uintptr(unsafe.Pointer(&mi[0]))); mon == 0 || ok == 0 {
		return 60, [32]uint16{}
	}
	name := *(*[32]uint16)(unsafe.Pointer(&mi[40]))
	hz := 60.0
	var dm [220]byte // DEVMODEW
	*(*uint16)(unsafe.Pointer(&dm[68])) = uint16(len(dm))
	if ok, _, _ := user32.NewProc("EnumDisplaySettingsW").Call(uintptr(unsafe.Pointer(&name[0])), ^uintptr(0), uintptr(unsafe.Pointer(&dm[0]))); ok != 0 {
		switch f := float64(*(*uint32)(unsafe.Pointer(&dm[184]))); {
		case f <= 1 || f > 1000:
		case f == 23 || f == 29 || f == 59 || f == 119 || f == 143 || f == 239: // (a whole number for 59.94 and its like)
			hz = (f + 1) / 1.001
		default:
			hz = f
		}
	}
	if monitors488.hz == nil {
		monitors488.hz, monitors488.name = map[uintptr]float64{}, map[uintptr][32]uint16{}
	}
	monitors488.hz[mon], monitors488.name[mon] = hz, name
	return hz, name
}

func primaryMonitor488() uintptr {
	mon, _, _ := pMonitorFromWindow.Call(0, 1)
	return mon
}

type refresh488 struct {
	mon      uintptr
	next     uintptr // the monitor the window seems to be on now: taken once it stays there
	adapter  uint32
	source   uint32
	hz       float64 // as Windows names it
	last     float64
	from     float64 // measured since, over n refreshes
	n        float64
	exact    float64 // measured (0: not yet)
	look     time.Time
	bad      int
	noVblank bool
}

func now488() float64 { return float64(qpcNow488()) / freq48 }

func (v *refresh488) drop() {
	if v.adapter != 0 {
		kmtClose488.Call(uintptr(unsafe.Pointer(&v.adapter)))
	}
	*v = refresh488{}
}

// wait: until the next refresh of the monitor hwnd is on; its time
func (v *refresh488) wait(hwnd uintptr) float64 {
	if time.Since(v.look) > 400*time.Millisecond {
		v.look = time.Now()
		mon, _, _ := pMonitorFromWindow.Call(hwnd, 2)
		hz, name := monitorInfo488(mon)
		if v.hz == 0 || (mon != v.mon || hz != v.hz) && mon == v.next {
			look := v.look
			v.drop()
			*v = refresh488{mon: mon, hz: hz, look: look}
			var o struct { // D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME
				name            [32]uint16
				adapter         uint32
				luidLo, luidHi  uint32
				source, _unused uint32
			}
			o.name = name
			if kmtOpen488.Find() == nil && kmtWait488.Find() == nil {
				if r, _, _ := kmtOpen488.Call(uintptr(unsafe.Pointer(&o))); int32(r) >= 0 {
					v.adapter, v.source = o.adapter, o.source
				}
			}
			v.noVblank = v.adapter == 0
		}
		v.next = mon
	}
	p := 1 / v.hz
	if v.exact != 0 {
		p = 1 / v.exact
	}
	if over := now488() - v.last; v.exact != 0 && over >= p && over < 1.9*p { // (it came while the last picture was drawn: not another one's wait)
		v.last += p
		v.n++
		return v.last
	}
	if !v.noVblank {
		w := struct{ adapter, device, source uint32 }{v.adapter, 0, v.source}
		r, _, _ := kmtWait488.Call(uintptr(unsafe.Pointer(&w)))
		if now := now488(); int32(r) != 0 || now-v.last < p*.4 { // (a monitor that's off can answer at once)
			if v.bad++; v.bad > 4 {
				v.noVblank = true
			}
		} else {
			v.bad = max(0, v.bad-1)
		}
	}
	if v.noVblank {
		time.Sleep(time.Duration((math.Max(p*.1, v.last+p-now488())) * 1e9))
	}
	now := now488()
	if gap := now - v.last; v.last == 0 || gap > .5 {
		v.from, v.n = now, 0
	} else {
		v.n += math.Round(gap / p)
		if t := now - v.from; t > 1 && v.n > 0 {
			if e := v.n / t; math.Abs(e-v.hz) < v.hz*.03 {
				v.exact = e
			}
			if t > 30 {
				v.from, v.n = now, 0
			}
		}
	}
	v.last = now
	return now
}

// ---- present488: the screen view on its monitor. A thread of its own waits for each refresh and shows the picture whose turn
// it is (cadence488), so nothing the window does - or a game, or how unevenly pictures arrive - is seen in it.
//
// How a picture gets to the screen decides how smooth everything else on it is: with monitors of different refresh rates,
// Windows can hold back the fast one's composition for a window that updates on the slow one, and which way of drawing does
// that depends on the Windows version and the driver. So there are two, and which one is used is measured (measure). A flip-model
// surface is never used: beside a faster monitor it made every window dragged there stutter.
const (
	bySurface488 = iota // Direct3D into the window's own surface (as ordinary windows draw)
	byGDI488            // copied by Windows
	ways488
)

var wayNames488 = [ways488]string{"Direct3D", "GDI"}

type present488 struct {
	e      *Engine
	hwnd   uintptr
	way    int
	on     atomic.Bool
	gen    atomic.Uint32 // each time it's turned on
	ready  atomic.Uint32 // the turn it has shown a picture for
	size   atomic.Uint64 // that picture's size
	box    atomic.Uint64 // the window's
	mhz    atomic.Int64  // the monitor's measured refresh rate, in thousandths
	again  atomic.Bool   // just shown: draw its picture once more (one given to a hidden window may be lost)
	busy   atomic.Bool   // being measured: a picture every refresh, a still one too
	score  atomic.Int32  // measured: how much of its own refresh rate the desktop keeps meanwhile, in thousandths (0: not yet)
	quit   atomic.Bool
	done   atomic.Bool
	failed atomic.Bool
}

func (p *present488) run() {
	runtime.LockOSThread() // (never unlocked: the thread ends with it)
	g := &display483{hwnd: p.hwnd, screen: true, blit: true}
	var v refresh488
	var st struct{ from, shown, still, skipped, late, draw float64 }
	defer func() {
		if r := recover(); r != nil {
			log.Printf("screen view: %v\n%s", r, debug.Stack())
			p.failed.Store(true)
		}
		if t := now488() - st.from; st.from != 0 && t > 2 {
			log.Printf("screen view: %s, %.2f Hz monitor, %.0f s: %.1f pictures a second, %.0f skipped, %.0f refreshes without a new one, %.1f ms from capture to monitor (%.1f ms of it drawing)", wayNames488[p.way], v.hz, t, st.shown/t, st.skipped, st.still, st.late*1000, st.draw*1000)
		}
		p.e.ringAim488(0, 0)
		v.drop()
		g.hwnd = 0 // (the window belongs to the app's own thread)
		g.release()
		p.done.Store(true)
		if p.e.wake != nil {
			p.e.wake()
		}
	}()
	th, _, _ := kernel32.NewProc("GetCurrentThread").Call()
	kernel32.NewProc("SetThreadPriority").Call(th, 2) // THREAD_PRIORITY_HIGHEST: a few hundred microseconds a refresh
	var k cadence488
	var shots []turn488
	var gen uint32
	var told time.Time
	draw := .002 // how long drawing one takes
	for !p.quit.Load() {
		if !p.on.Load() {
			p.e.ringAim488(0, 0)
			time.Sleep(8 * time.Millisecond)
			continue
		}
		if gen != p.gen.Load() {
			gen, k = p.gen.Load(), cadence488{}
		}
		var w, h int
		if shots, w, h = p.e.ringShots488(shots); w < 2 {
			time.Sleep(4 * time.Millisecond)
			continue
		}
		if p.way != byGDI488 && g.dev == 0 {
			if !g.open(0, w, h) {
				p.failed.Store(true)
				return
			}
			g.bw, g.bh = w, h
		}
		now := v.wait(p.hwnd)
		if st.from == 0 {
			st.from = now
		}
		if v.exact != 0 && time.Since(told) > 2*time.Second {
			told = time.Now()
			if m := int64(math.Round(v.exact * 1000)); math.Abs(float64(m-p.mhz.Load())) > float64(m)*.0002 {
				p.mhz.Store(m)
			}
		}
		if v.exact == 0 && p.mhz.Load() != 0 && math.Abs(float64(p.mhz.Load())-v.hz*1000) > v.hz*30 { // (another monitor)
			p.mhz.Store(0)
		}
		refresh := 1 / v.hz
		if v.exact != 0 {
			refresh = 1 / v.exact
		}
		// Drawn as late as still makes this refresh: Windows composes at the main monitor's pace, then it's on its way. The engine is
		// told when that is, less what a picture takes to get here, and takes the screen just then.
		before := 1/monitorHz488(primaryMonitor488()) + .0015 + draw
		if slack := refresh - before; refresh > .005 && slack > .001 {
			time.Sleep(time.Duration((slack - (now488() - now)) * 1e9))
			now += slack
		}
		locked := p.e.ringAim488(now+refresh-k.lead(), refresh)
		shots, _, _ = p.e.ringShots488(shots)
		was := k.cur
		i := k.pick(now488(), refresh, shots, locked)
		if i >= 0 {
			st.late += (now488() + math.Min(before, refresh) - shots[i].t - st.late) * .02
		}
		if i < 0 && (p.again.Swap(false) || p.busy.Load()) { // (the same one once more)
			for j := range shots {
				if shots[j].n == k.cur {
					i = j
				}
			}
		} else if i >= 0 {
			st.shown++
			if was != 0 {
				st.skipped += float64(shots[i].n - was - 1)
			}
		}
		if i < 0 {
			st.still++
			continue
		}
		fine := true
		if !p.e.ringUse488(shots[i].n, func(px unsafe.Pointer, w, h int, still func() bool) {
			start := now488()
			bw, bh := w, h
			if b := p.box.Load(); b != 0 {
				bw, bh = int(b>>32), int(uint32(b))
			}
			if p.way == byGDI488 {
				gdiPicture488(p.hwnd, px, w, h, bw, bh)
			} else {
				fine = g.pixels(px, w, h, bw, bh, still)
			}
			took := math.Min(now488()-start, .008)
			draw = math.Max(took, draw-.00002)
			st.draw += (took - st.draw) * .02
			if fine && still() {
				size := uint64(w)<<32 | uint64(h)
				if p.size.Swap(size) != size || p.ready.Swap(gen) != gen {
					p.ready.Store(gen)
					if p.e.wake != nil {
						p.e.wake() // (the window puts it in place, and shows it)
					}
				}
			}
		}) && fine {
			continue // (written over just then: the next one)
		}
		if !fine {
			p.failed.Store(true)
			return
		}
	}
}

// gdiPicture488: finished pixels into a window, copied by Windows
func gdiPicture488(hwnd uintptr, px unsafe.Pointer, w, h, bw, bh int) {
	dc, _, _ := pGetDC.Call(hwnd)
	if dc == 0 {
		return
	}
	bi := [10]int32{40, int32(w), -int32(h), 1 | 32<<16}
	if w == bw && h == bh {
		pSetDIBits488.Call(dc, 0, 0, uintptr(w), uintptr(h), 0, 0, 0, uintptr(h), uintptr(px), uintptr(unsafe.Pointer(&bi)), 0)
	} else {
		pStretchMode488.Call(dc, 3) // COLORONCOLOR
		pStretchDIBits488.Call(dc, 0, 0, uintptr(bw), uintptr(bh), 0, 0, uintptr(w), uintptr(h), uintptr(px), uintptr(unsafe.Pointer(&bi)), 0, 0x00CC0020)
	}
	pReleaseDC.Call(hwnd, dc)
}

// measure: with a picture shown at every refresh of its monitor, how much of its own refresh rate does the main one keep? A tiny
// window, all but invisible, changes there at every composition for half a second, as a dragged window does.
func (p *present488) measure() {
	p.busy.Store(true)
	defer p.busy.Store(false)
	p.score.Store(int32(math.Max(1, math.Min(1000, math.Round(desktopRate488("with the preview by "+wayNames488[p.way], &p.quit)*1000)))))
}

// desktopRate488: the part of its refresh rate the main monitor's picture keeps right now (1 when Windows doesn't say)
func desktopRate488(when string, quit *atomic.Bool) (part float64) {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	part = 1
	defer func() { recover() }()
	hz := monitorHz488(primaryMonitor488())
	hw := bareWindow488(0x080800A8, 0x80000000, 0, 2, 2) // layered, click-through, tool window, topmost, never activates
	if hw == 0 {
		return
	}
	defer pDestroyWindow.Call(hw)
	pSetLayeredAttr488.Call(hw, 0, 1, 2)
	pShowWindow.Call(hw, 4)
	n, slow, from, last := 0, 0.0, 0.0, 0.0
	for i := 0; ; i++ {
		pSetLayeredAttr488.Call(hw, 0, uintptr(1+i&1), 2)
		if r, _, _ := pDwmFlush.Call(); int32(r) < 0 || quit.Load() {
			return
		}
		now := now488()
		if i < 12 { // (settling)
			from, last = now, now
			continue
		}
		n++
		slow, last = math.Max(slow, now-last), now
		if now-from > .5 {
			break
		}
	}
	rate := float64(n) / (last - from)
	log.Printf("desktop %s: %.0f of %.0f updates a second (longest wait %.1f ms)", when, rate, hz, slow*1000)
	return rate / hz
}

// bareWindow488: a window nothing is ever drawn in but what's put there: no background, no painting, not in the mouse's way
var bareClass488 sync.Once

func bareWindow488(ex, style, parent uintptr, w, h int) uintptr {
	inst, _, _ := pGetModuleHandleW.Call(0)
	name := u16("ClipperPicture")
	bareClass488.Do(func() {
		wc := wndClassEx{instance: inst, className: name, wndProc: syscall.NewCallback(func(hwnd, msg, wp, lp uintptr) uintptr {
			switch msg {
			case 0x0014: // WM_ERASEBKGND
				return 1
			case 0x000F: // WM_PAINT
				pValidateRect.Call(hwnd, 0)
				return 0
			case 0x0084: // WM_NCHITTEST: HTTRANSPARENT
				return ^uintptr(0)
			}
			r, _, _ := pDefWindowProcW.Call(hwnd, msg, wp, lp)
			return r
		})}
		wc.cbSize = uint32(unsafe.Sizeof(wc))
		pRegisterClassExW.Call(uintptr(unsafe.Pointer(&wc)))
	})
	hw, _, _ := pCreateWindowExW.Call(ex, uintptr(unsafe.Pointer(name)), 0, style, 0, 0, uintptr(w), uintptr(h), parent, 0, inst, 0)
	return hw
}

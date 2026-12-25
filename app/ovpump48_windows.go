package main

// 1.48: the live overlays, handed to the engine, which draws them into every captured frame on the GPU (like OBS):
// clips, recordings and the screen view have them as they happen, at the overlay's own frame rate - nothing is rendered
// into a clip afterwards. A shared memory block the engine reads (see the engine's Recorder::ovPoll for the layout):
// "OV48", a generation (odd while the list is rewritten), the count, 64-byte entries, then two picture buffers per layer.

import (
	"hash/fnv"
	"log"
	"math"
	"os"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"
)

const (
	ovMax48   = 6
	ovSlot48  = 1920 * 1080 * 4 // one picture at most (larger ones are scaled down to fit)
	ovHead48  = 4096
	ovBytes48 = ovHead48 + ovMax48*2*ovSlot48
)

var ovSnap48 atomic.Pointer[[]layer48] // the live layers as the Layers editor has them right now (moving / resizing included)

type ovPump48 struct {
	e      *Engine
	base   unsafe.Pointer
	h, v   uintptr // the mapping and its view: only while overlays are being drawn (no memory at all otherwise)
	name   string
	maps   int
	hellos int
	gen    uint32
	desc   [ovMax48]struct {
		id     uint32
		tw, th int
		x, y   float64
		w      float64
	}
	n      int
	pic    [ovMax48]*Frame
	seq    [ovMax48]uint32
	cur    [ovMax48]uint32
	decs   map[string]*decoder48
	logged [3]int
}

var k32ov48 = syscall.NewLazyDLL("kernel32.dll")

func startOvPump48(e *Engine) {
	loop48("live overlays", (&ovPump48{e: e, decs: map[string]*decoder48{}}).run)
}

// open: a new shared block (a new name each time), told to the engine
func (p *ovPump48) open() bool {
	p.maps++
	name := "Local\\ClipperOv48-" + itoa(os.Getpid()) + "-" + itoa(p.maps)
	n16, _ := syscall.UTF16PtrFromString(name)
	h, _, _ := k32ov48.NewProc("CreateFileMappingW").Call(^uintptr(0), 0, 0x04, 0, ovBytes48, uintptr(unsafe.Pointer(n16)))
	if h == 0 {
		return false
	}
	v, _, _ := k32ov48.NewProc("MapViewOfFile").Call(h, 0x0002, 0, 0, 0)
	if v == 0 {
		syscall.CloseHandle(syscall.Handle(h))
		return false
	}
	p.h, p.v, p.base, p.name = h, v, previewBase(v), name
	*(*uint32)(p.base) = 0x3834564F // "OV48"
	p.gen, p.n = 0, 0
	p.desc = [ovMax48]struct {
		id     uint32
		tw, th int
		x, y   float64
		w      float64
	}{}
	p.pic, p.seq, p.cur = [ovMax48]*Frame{}, [ovMax48]uint32{}, [ovMax48]uint32{}
	p.e.Send("ovmap", name)
	return true
}

// close: the engine lets go of it, then so does the app - its memory is gone
func (p *ovPump48) close() {
	if p.base == nil {
		return
	}
	p.e.Send("ovmap", "")
	k32ov48.NewProc("UnmapViewOfFile").Call(p.v)
	syscall.CloseHandle(syscall.Handle(p.h))
	p.base, p.h, p.v, p.name = nil, 0, 0, ""
}

func (p *ovPump48) u32(off int) *uint32 { return (*uint32)(unsafe.Add(p.base, off)) }

// wakePump48: a layer or a web page's picture changed
func wakePump48() {
	select {
	case pumpWake48 <- struct{}{}:
	default:
	}
}

var pumpWake48 = make(chan struct{}, 1)

func (p *ovPump48) rest(most time.Duration) {
	t := time.NewTimer(most)
	defer t.Stop()
	select {
	case <-pumpWake48:
	case <-t.C:
	}
}

func (p *ovPump48) run() {
	for {
		var layers []layer48
		if s := ovSnap48.Load(); s != nil {
			layers = *s
		} else {
			history48.Lock()
			layers = append(layers, history48.live...)
			history48.Unlock()
		}
		on := false
		for _, l := range layers {
			on = on || !l.Off
		}
		if !webNeeded48.Load() || !on { // nothing captured, or no overlay on: no shared block, no decoding, no copying
			if p.base != nil {
				p.close()
				for k, d := range p.decs {
					d.Lock()
					d.req = nil
					d.Unlock()
					delete(p.decs, k)
				}
			}
			if webNeeded48.Load() {
				p.rest(time.Second)
			} else {
				capturing48.wait() // (no looking around meanwhile)
			}
			continue
		}
		if h := p.e.st.Hellos(); h != p.hellos && p.base != nil { // (the engine started again: told again)
			p.hellos = h
			p.e.Send("ovmap", p.name)
		}
		if p.base == nil {
			if !p.open() {
				time.Sleep(time.Second)
				continue
			}
			p.hellos = p.e.st.Hellos()
		}
		p.publish(layers)
		// (videos are asked for their picture of now: up to 240 fps. Web pages and pictures say when there's a new one)
		media := false
		for _, l := range layers {
			media = media || !l.Off && l.Web == ""
		}
		if media {
			time.Sleep(4 * time.Millisecond)
		} else {
			p.rest(250 * time.Millisecond)
		}
	}
}

// publish: the list (when it changed) and each layer's newest picture (when it's new)
func (p *ovPump48) publish(layers []layer48) {
	type item struct {
		l   layer48
		pic *Frame
		id  uint32
	}
	var items []item
	used := map[string]bool{}
	for _, l := range layers {
		if l.Off || len(items) == ovMax48 {
			continue
		}
		var pic *Frame
		key := l.Web
		if l.Web != "" {
			if v, ok := feeds48.Load(l.Web); ok {
				f := v.(*webFeed48)
				f.Lock()
				pic = f.pic
				f.Unlock()
			}
		} else if l.Path != "" {
			key = l.Path + "|" + dec48(l.Start)
			used[key] = true
			d := p.decs[key]
			if d == nil {
				d = &decoder48{req: make(chan float64, 1)}
				p.decs[key] = d
				go func() { defer caught48("overlay file"); d.run(l, nil) }()
			}
			d.Lock()
			pic = d.frame
			if d.req != nil {
				select {
				case d.req <- now48():
				default:
				}
			} else if !d.bad && d.m.Duration > 0 {
				delete(p.decs, key) // (a video's decoder that stopped: started again next time)
			}
			d.Unlock()
		}
		h := fnv.New32a()
		h.Write([]byte(key))
		items = append(items, item{l, pic, h.Sum32()})
	}
	for k, d := range p.decs { // (layers removed: their decoders end)
		if !used[k] {
			d.Lock()
			d.req = nil
			d.Unlock()
			delete(p.decs, k)
		}
	}
	// the pictures: scaled to fit a slot if larger
	type geo struct {
		tw, th int
	}
	gs := make([]geo, len(items))
	for i, it := range items {
		if it.pic != nil && it.pic.W > 0 && it.pic.H > 0 && len(it.pic.Pix) >= it.pic.W*it.pic.H*4 {
			tw, th := it.pic.W, it.pic.H
			if tw*th*4 > ovSlot48 {
				k := math.Sqrt(float64(ovSlot48) / float64(tw*th*4))
				tw, th = max(1, int(float64(tw)*k)), max(1, int(float64(th)*k))
			}
			gs[i] = geo{tw, th}
		}
	}
	// the list: rewritten (generation odd, then even) when anything in it changed
	changed := len(items) != p.n
	for i, it := range items {
		d := p.desc[i]
		changed = changed || d.id != it.id || d.tw != gs[i].tw || d.th != gs[i].th || d.x != it.l.X || d.y != it.l.Y || d.w != it.l.W
	}
	if changed {
		withPic := 0
		for _, it := range items {
			if it.pic != nil {
				withPic++
			}
		}
		if k := [3]int{len(items), withPic, map[bool]int{true: 1}[ovEngine48.Load()]}; k != p.logged { // (once per change, not per drag step)
			p.logged = k
			log.Printf("overlays to the engine: %d layer(s), %d with a picture (engine draws them: %v)", len(items), withPic, ovEngine48.Load())
		}
		g := p.u32(4)
		atomic.StoreUint32(g, p.gen|1)
		*p.u32(8) = uint32(len(items))
		for i, it := range items {
			e := 16 + i*64
			*p.u32(e) = it.id
			*p.u32(e + 8), *p.u32(e + 12) = uint32(gs[i].tw), uint32(gs[i].th)
			*(*float64)(unsafe.Add(p.base, e+16)) = it.l.X
			*(*float64)(unsafe.Add(p.base, e+24)) = it.l.Y
			*(*float64)(unsafe.Add(p.base, e+32)) = it.l.W
			*p.u32(e + 40) = uint32(ovHead48 + (2*i)*ovSlot48)
			*p.u32(e + 44) = uint32(ovHead48 + (2*i+1)*ovSlot48)
			if p.desc[i].id != it.id || p.desc[i].tw != gs[i].tw || p.desc[i].th != gs[i].th {
				p.pic[i] = nil // (a different layer or size in this place: its picture is written again)
			}
			p.desc[i] = struct {
				id     uint32
				tw, th int
				x, y   float64
				w      float64
			}{it.id, gs[i].tw, gs[i].th, it.l.X, it.l.Y, it.l.W}
		}
		for i := len(items); i < ovMax48; i++ {
			p.pic[i] = nil
		}
		p.n = len(items)
		p.gen += 2
		atomic.StoreUint32(g, p.gen)
	}
	for i, it := range items {
		if it.pic == nil || it.pic == p.pic[i] || gs[i].tw == 0 {
			continue
		}
		e := 16 + i*64
		next := p.cur[i] ^ 1 // the buffer the engine isn't reading
		dst := unsafe.Slice((*byte)(unsafe.Add(p.base, ovHead48+(2*i+int(next))*ovSlot48)), gs[i].tw*gs[i].th*4)
		if gs[i].tw == it.pic.W && gs[i].th == it.pic.H {
			copy(dst, it.pic.Pix[:len(dst)])
		} else { // (only a picture over 1920x1080)
			shrink48(dst, gs[i].tw, gs[i].th, it.pic.Pix, it.pic.W, it.pic.H)
		}
		p.cur[i] = next
		atomic.StoreUint32(p.u32(e+48), next)
		p.seq[i] += 2
		atomic.StoreUint32(p.u32(e+4), p.seq[i])
		p.pic[i] = it.pic
	}
}

func sameLayers48(a, b []layer48) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

package main

import (
	"math"
	"runtime"
	"sync/atomic"
	"syscall"
	"unsafe"
)

// The video surface has its own flip chain. No full-size BGRA intermediate,
// CPU scaling, GPU readback or repaint of the rest of Library per frame.
const videoShader483 = `
Texture2D<float> yPlane:register(t0);
Texture2D<float2> uvPlane:register(t1);
SamplerState linearClamp:register(s0);
RWTexture2D<float4> target:register(u0);
cbuffer part:register(b0){float4 part;}; // the part of the picture shown (Library: without its bars, zoomed)
[numthreads(16,16,1)]
void main(uint3 id:SV_DispatchThreadID){
 uint w,h;target.GetDimensions(w,h);
 if(id.x>=w||id.y>=h)return;
 float2 pos=part.xy+part.zw*(float2(id.xy)+.5)/float2(w,h);
 float y=(yPlane.SampleLevel(linearClamp,pos,0)-16./255.)*(255./219.);
 float2 uv=(uvPlane.SampleLevel(linearClamp,pos,0)-128./255.)*(255./224.);
 target[id.xy]=float4(saturate(y+float3(1.5748*uv.y,-.187324*uv.x-.468124*uv.y,1.8556*uv.x)),1.);
}`

// 1.48: the screen view from the engine's shared texture (RGB, already at the shown size): sampled into the window
const rgbShader483 = `
Texture2D<float4> src:register(t0);
SamplerState linearClamp:register(s0);
RWTexture2D<float4> target:register(u0);
[numthreads(16,16,1)]
void main(uint3 id:SV_DispatchThreadID){
 uint w,h;target.GetDimensions(w,h);
 if(id.x>=w||id.y>=h)return;
 target[id.xy]=float4(src.SampleLevel(linearClamp,(float2(id.xy)+.5)/float2(w,h),0).rgb,1.);
}`

type display483 struct {
	hwnd                                     uintptr
	dev, ctx, chain, shader, sampler, target gpuObject
	tex, view                                [2]gpuObject
	w, h                                     int
	area                                     rect
	seq                                      uint32
	run                                      *watchRun482
	visible, failed                          bool
	stretch                                  bool // 1.48: resizing every frame (an animation): the window is moved and its buffers stretched, not remade
	bw, bh                                   int  // the buffers' size
	rgbShader                                gpuObject
	bgTex, bgView                            gpuObject // finished pixels (BGRA), uploaded
	bgW, bgH                                 int
	part, drawn                              rect      // the part of the picture to show (0..1; empty: all of it), and the one on screen
	partBuf                                  gpuObject // the shader's copy of it
	upRun                                    *watchRun482
	upSeq                                    uint32 // the picture in the textures
	missed                                   bool   // the last present wasn't taken: draw again
	leaving                                  bool   // see leave
	pending                                  bool   // 1.48: positioned, but hidden until it presents a new picture
	screen                                   bool   // the screen view's (present488)
	blit                                     bool   // drawn into the window's own surface, not flipped
	prep                                     *prep483
}

// prep483: a surface that's being made or let go, on a thread of its own: Windows and the driver take their time over either (a device, its
// shaders, its buffers), and the window's own pictures never wait for it. Only its window is the UI's to make and to destroy.
type prep483 struct {
	g    display483
	ok   bool
	busy bool
	done atomic.Bool
}

var gone483 []*prep483 // (the UI's: surfaces nobody wants any more, until they're gone)

// prepared: there's a surface to draw on (it's made in the background when there isn't; wake: as soon as it's there)
func (g *display483) prepared(parent uintptr, w, h int, wake func()) bool {
	if g.dev != 0 {
		return true
	}
	p := g.prep
	if p == nil {
		hw := childWindow488(parent, w, h)
		if hw == 0 {
			g.failed = true
			return false
		}
		p = &prep483{g: display483{hwnd: hw}}
		g.prep = p
		go func() {
			defer wake()
			defer p.done.Store(true)
			defer caught48("video surface")
			runtime.LockOSThread()
			defer runtime.UnlockOSThread()
			p.ok = p.g.open(0, w, h)
			p.g.bw, p.g.bh = w, h
		}()
		return false
	}
	if !p.done.Load() {
		return false
	}
	g.prep = nil
	if !p.ok {
		p.g.close()
		g.failed = true
		return false
	}
	*g = p.g
	return true
}

// close: it stays in front until the window has shown its own picture (sweep483), then it goes
func (g *display483) close() {
	if p := g.prep; p != nil {
		p.busy = true
		gone483 = append(gone483, p)
	}
	if g.hwnd != 0 || g.dev != 0 {
		p := &prep483{g: *g}
		p.g.prep = nil
		p.g.leaving = p.g.leaving || p.g.visible && !p.g.pending
		gone483 = append(gone483, p)
	}
	*g = display483{}
}

// sweep483: after each frame of the window (and while it's hidden): what's been closed goes
func sweep483(wake func()) {
	rest := gone483[:0]
	for _, p := range gone483 {
		if p.busy { // (being made, or let go)
			if !p.done.Load() {
				rest = append(rest, p)
				continue
			}
			p.busy = false
			p.done.Store(false)
			if p.g.dev == 0 && p.g.chain == 0 && p.g.ctx == 0 {
				if p.g.hwnd != 0 {
					pDestroyWindow.Call(p.g.hwnd)
				}
				continue
			}
		}
		p.g.leaveNow()
		pShowWindow.Call(p.g.hwnd, 0)
		p.busy = true
		go func(p *prep483) {
			defer wake()
			defer p.done.Store(true)
			defer caught48("video surface")
			hw := p.g.hwnd
			p.g.hwnd = 0
			p.g.release()
			p.g.hwnd = hw
		}(p)
		rest = append(rest, p)
	}
	clear(gone483[len(rest):])
	gone483 = rest
}

func (g *display483) release() {
	if g.ctx != 0 {
		g.ctx.call(110)
	}
	for i := range g.tex {
		g.view[i].drop()
		g.tex[i].drop()
	}
	g.sampler.drop()
	g.partBuf.drop()
	g.shader.drop()
	g.bgView.drop()
	g.bgTex.drop()
	g.rgbShader.drop()
	g.target.drop()
	g.chain.drop()
	g.ctx.drop()
	g.dev.drop()
	if g.hwnd != 0 {
		pDestroyWindow.Call(g.hwnd)
	}
	*g = display483{}
}

// leave: the window's own picture takes over (something lies over the video): this one stays in front until that is on screen
// (leaveNow, right after the window showed its frame) - hidden first, whatever was underneath flashed up in between
func (g *display483) leave() {
	if g.visible && !g.pending {
		g.visible, g.leaving = false, true
		return
	}
	if !g.leaving {
		g.hide()
	}
}
func (g *display483) leaveNow() {
	if g.leaving {
		g.leaving = false
		if g.hwnd != 0 {
			g.under()
			pShowWindow.Call(g.hwnd, 0)
		}
	}
}

// under: the window's own picture, put in place beneath this one before it goes. (The window never draws where a child
// window lies - so what showed there for a moment was whatever had been drawn before the video: the white flash.)
func (g *display483) under() { under488(g.area) }
func under488(area rect) {
	w := theWin
	if w == nil || w.hwnd == 0 || w.bits == nil || area.w < 1 {
		return
	}
	if dc, _, _ := pGetDCEx.Call(w.hwnd, 0, 2 /* DCX_CACHE: not cut round the children */); dc != 0 {
		pBitBlt.Call(dc, uintptr(int(area.x)), uintptr(int(area.y)), uintptr(int(area.w)), uintptr(int(area.h)), w.dc, uintptr(int(area.x)), uintptr(int(area.y)), 0x00CC0020)
		pReleaseDC.Call(w.hwnd, dc)
		pGdiFlush.Call()
	}
}
func (g *display483) hide() {
	g.leaveNow()
	if g.visible && !g.pending {
		g.under()
	}
	g.pending = false
	if g.visible {
		pShowWindow.Call(g.hwnd, 0)
		g.visible = false
	}
}

// childWindow488: a hidden, black window for a picture of its own inside the app's
func childWindow488(parent uintptr, w, h int) uintptr {
	inst, _, _ := pGetModuleHandleW.Call(0)
	hw, _, _ := pCreateWindowExW.Call(0x08000000, uintptr(unsafe.Pointer(u16("STATIC"))), 0, 0x48000004 /* SS_BLACKRECT: never a white flash */, 0, 0, uintptr(w), uintptr(h), parent, 0, inst, 0)
	return hw
}
func (g *display483) open(parent uintptr, w, h int) bool {
	create := syscall.NewLazyDLL("d3d11.dll").NewProc("D3D11CreateDeviceAndSwapChain")
	compile := syscall.NewLazyDLL("d3dcompiler_47.dll").NewProc("D3DCompile")
	if create.Find() != nil || compile.Find() != nil {
		return false
	}
	if g.hwnd == 0 {
		g.hwnd = childWindow488(parent, w, h)
	}
	if g.hwnd == 0 {
		return false
	}
	desc := struct {
		width, height, num, den, format, scan, scale, count, quality, usage, buffers uint32
		output                                                                       uintptr
		windowed, effect, flags                                                      uint32
	}{width: uint32(w), height: uint32(h), format: 28, count: 1, usage: 0x420, buffers: 2, output: g.hwnd, windowed: 1, effect: 4}
	if g.screen {
		desc.buffers = 3
	}
	if g.blit {
		desc.buffers, desc.effect = 1, 0
	}
	level := uint32(0xb000)
	hr, _, _ := create.Call(0, 1, 0, 0, uintptr(unsafe.Pointer(&level)), 1, 7, uintptr(unsafe.Pointer(&desc)), uintptr(unsafe.Pointer(&g.chain)), uintptr(unsafe.Pointer(&g.dev)), 0, uintptr(unsafe.Pointer(&g.ctx)))
	if int32(hr) < 0 {
		return false
	}
	src, entry, target := []byte(videoShader483), []byte("main\x00"), []byte("cs_5_0\x00")
	var blob, diag gpuObject
	defer blob.drop()
	defer diag.drop()
	hr, _, _ = compile.Call(uintptr(unsafe.Pointer(&src[0])), uintptr(len(src)), 0, 0, 0, uintptr(unsafe.Pointer(&entry[0])), uintptr(unsafe.Pointer(&target[0])), 0, 0, uintptr(unsafe.Pointer(&blob)), uintptr(unsafe.Pointer(&diag)))
	if int32(hr) < 0 || int32(g.dev.call(18, blob.call(3), blob.call(4), 0, uintptr(unsafe.Pointer(&g.shader)))) < 0 {
		return false
	}
	{ // (the shared-texture shader: without it only copied pictures are drawn)
		src2 := []byte(rgbShader483)
		var b2, d2 gpuObject
		if r2, _, _ := compile.Call(uintptr(unsafe.Pointer(&src2[0])), uintptr(len(src2)), 0, 0, 0, uintptr(unsafe.Pointer(&entry[0])), uintptr(unsafe.Pointer(&target[0])), 0, 0, uintptr(unsafe.Pointer(&b2)), uintptr(unsafe.Pointer(&d2))); int32(r2) >= 0 {
			g.dev.call(18, b2.call(3), b2.call(4), 0, uintptr(unsafe.Pointer(&g.rgbShader)))
		}
		b2.drop()
		d2.drop()
	}
	// D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, clamp at all three edges.
	samp := [13]uint32{0x14, 3, 3, 3, 0, 1, 1, 0, 0, 0, 0, 0, 0x7f7fffff}
	if int32(g.dev.call(23, uintptr(unsafe.Pointer(&samp)), uintptr(unsafe.Pointer(&g.sampler)))) < 0 {
		return false
	}
	cb := [6]uint32{16, 0, 4} // the shown part: 4 floats
	if int32(g.dev.call(3, uintptr(unsafe.Pointer(&cb)), 0, uintptr(unsafe.Pointer(&g.partBuf)))) < 0 {
		return false
	}
	g.ctx.call(69, uintptr(g.shader), 0, 0)
	g.ctx.call(70, 0, 1, uintptr(unsafe.Pointer(&g.sampler)))
	g.ctx.call(71, 0, 1, uintptr(unsafe.Pointer(&g.partBuf)))
	if g.screen { // (a small copy a refresh: ahead of a game that fills the GPU, or its pictures come late; far behind the desktop's own)
		iid := [4]uint32{0x77db970f, 0x48ba6276, 0x010728ba, 0x2c39b443} // IDXGIDevice1
		var dx gpuObject
		if int32(g.dev.call(0, uintptr(unsafe.Pointer(&iid)), uintptr(unsafe.Pointer(&dx)))) >= 0 && dx != 0 {
			dx.call(10, 4) // SetGPUThreadPriority
			dx.call(12, 2) // SetMaximumFrameLatency
			dx.drop()
		}
	}
	return g.backbuffer()
}
func (g *display483) backbuffer() bool {
	iid := [4]uint32{0x6f15aaf2, 0x4e89d208, 0x9548b49a, 0x9c4fd335}
	var tex gpuObject
	defer tex.drop()
	if int32(g.chain.call(9, 0, uintptr(unsafe.Pointer(&iid)), uintptr(unsafe.Pointer(&tex)))) < 0 {
		return false
	}
	return int32(g.dev.call(8, uintptr(tex), 0, uintptr(unsafe.Pointer(&g.target)))) >= 0
}
func (g *display483) draw(parent uintptr, r rect, p *watchRun482, f Frame) bool {
	if g.failed || f.W < 2 || f.H < 2 || len(f.Pix) != f.W*f.H*3/2 {
		return false
	}
	part := g.part
	if part.w <= 0 || part.h <= 0 {
		part = rect{0, 0, 1, 1}
	}
	scale := math.Min(r.w/float64(f.W), r.h/float64(f.H))
	w, h := int(scale*float64(f.W)), int(scale*float64(f.H))
	if g.part.w > 0 { // (Library: the view is already the picture's shape)
		w, h = int(math.Round(r.w)), int(math.Round(r.h))
	}
	if w < 2 || h < 2 {
		return false
	}
	area := rect{math.Round(r.x + (r.w-float64(w))/2), math.Round(r.y + (r.h-float64(h))/2), float64(w), float64(h)}
	if g.leaving { // (wanted again before it went: it simply stays)
		g.leaving, g.visible, g.seq = false, true, 0
	}
	if g.hwnd == 0 {
		if !g.open(parent, w, h) {
			return false
		}
		g.bw, g.bh = w, h
	} else if (g.bw != w || g.bh != h) && !g.stretch {
		g.target.drop()
		if int32(g.chain.call(13, 0, uintptr(w), uintptr(h), 0, 0)) < 0 || !g.backbuffer() {
			return false
		}
		g.bw, g.bh = w, h
		g.seq = 0
		g.pending = true
	}
	if g.area != area || !g.visible {
		// 1.48: shown only once it has presented a new picture at this size (pending) - it showed its last picture first,
		// stretched to the new size: an old frame, big or small, for a moment
		if !g.visible {
			g.seq = 0
			g.pending = true
		}
		flags := uintptr(0x10 | 0x40) // SWP_NOACTIVATE, SWP_SHOWWINDOW
		if g.pending {
			flags = 0x10 | 0x80 // SWP_HIDEWINDOW until then
		}
		pSetWindowPos.Call(g.hwnd, 0, uintptr(area.x), uintptr(area.y), uintptr(w), uintptr(h), flags)
		g.area = area
		g.visible = true
	}
	g.missed = false
	if g.run == p && g.seq == f.Seq && g.drawn == part {
		return true
	}
	g.ctx.call(69, uintptr(g.shader), 0, 0)
	if f.W != g.w || f.H != g.h {
		for i, format := range []uint32{61, 49} {
			g.view[i].drop()
			g.tex[i].drop()
			d := [11]uint32{uint32(f.W >> i), uint32(f.H >> i), 1, 1, format, 1, 0, 0, 8, 0, 0}
			if int32(g.dev.call(5, uintptr(unsafe.Pointer(&d)), 0, uintptr(unsafe.Pointer(&g.tex[i])))) < 0 || int32(g.dev.call(7, uintptr(g.tex[i]), 0, uintptr(unsafe.Pointer(&g.view[i])))) < 0 {
				return false
			}
		}
		g.w, g.h = f.W, f.H
		g.upRun, g.upSeq = nil, 0
	}
	if p == nil || g.upRun != p || g.upSeq != f.Seq || f.Seq == 0 { // (zooming a still picture uploads nothing)
		for i := range g.tex {
			g.ctx.call(48, uintptr(g.tex[i]), 0, 0, uintptr(unsafe.Pointer(&f.Pix[i*f.W*f.H])), uintptr(f.W), 0)
		}
		g.upRun, g.upSeq = p, f.Seq
	}
	show := [4]float32{float32(part.x), float32(part.y), float32(part.w), float32(part.h)}
	g.ctx.call(48, uintptr(g.partBuf), 0, 0, uintptr(unsafe.Pointer(&show)), 0, 0)
	g.ctx.call(67, 0, 2, uintptr(unsafe.Pointer(&g.view)))
	g.ctx.call(68, 0, 1, uintptr(unsafe.Pointer(&g.target)), 0)
	g.ctx.call(41, uintptr((g.bw+15)/16), uintptr((g.bh+15)/16), 1)
	empty := [2]gpuObject{}
	g.ctx.call(68, 0, 1, uintptr(unsafe.Pointer(&empty)), 0)
	g.ctx.call(67, 0, 2, uintptr(unsafe.Pointer(&empty)))
	hr := uint32(g.chain.call(8, 0, 8)) // DXGI_PRESENT_DO_NOT_WAIT
	if hr == 0x887a000a {
		g.missed = true
		return true
	}
	if int32(hr) < 0 {
		return false
	}
	g.seq = f.Seq
	g.run = p
	g.drawn = part
	if g.pending {
		g.pending = false
		pShowWindow.Call(g.hwnd, 8) // SW_SHOWNA: now, with the new picture in it
	}
	return true
}

// pixels: finished BGRA pixels into the surface (bw x bh), shown at the next refresh. Never synced to one: that tied the whole
// desktop's composition to this window's monitor, and a faster one beside it lagged.
func (g *display483) pixels(px unsafe.Pointer, w, h, bw, bh int, still func() bool) bool {
	if g.rgbShader == 0 {
		return false
	}
	if g.bw != bw || g.bh != bh {
		g.target.drop()
		if int32(g.chain.call(13, 0, uintptr(bw), uintptr(bh), 0, 0)) < 0 || !g.backbuffer() {
			return false
		}
		g.bw, g.bh = bw, bh
	}
	if w != g.bgW || h != g.bgH || g.bgView == 0 {
		g.bgView.drop()
		g.bgTex.drop()
		g.bgW, g.bgH = w, h
		d := [11]uint32{uint32(w), uint32(h), 1, 1, 87 /* B8G8R8A8 */, 1, 0, 0, 8, 0, 0}
		if int32(g.dev.call(5, uintptr(unsafe.Pointer(&d)), 0, uintptr(unsafe.Pointer(&g.bgTex)))) < 0 || int32(g.dev.call(7, uintptr(g.bgTex), 0, uintptr(unsafe.Pointer(&g.bgView)))) < 0 {
			return false
		}
	}
	g.ctx.call(48, uintptr(g.bgTex), 0, 0, uintptr(px), uintptr(w*4), 0)
	if !still() { // (the engine wrote over it meanwhile: never half of each)
		return true
	}
	g.ctx.call(69, uintptr(g.rgbShader), 0, 0)
	g.ctx.call(67, 0, 1, uintptr(unsafe.Pointer(&g.bgView)))
	g.ctx.call(68, 0, 1, uintptr(unsafe.Pointer(&g.target)), 0)
	g.ctx.call(41, uintptr((bw+15)/16), uintptr((bh+15)/16), 1)
	empty := [2]gpuObject{}
	g.ctx.call(68, 0, 1, uintptr(unsafe.Pointer(&empty)), 0)
	g.ctx.call(67, 0, 1, uintptr(unsafe.Pointer(&empty)))
	return int32(g.chain.call(8, 0, 0)) >= 0
}

func qpcNow488() int64 {
	var n int64
	counter48.Call(uintptr(unsafe.Pointer(&n)))
	return n
}

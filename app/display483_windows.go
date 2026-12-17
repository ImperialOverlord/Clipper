package main

import (
	"math"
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
[numthreads(16,16,1)]
void main(uint3 id:SV_DispatchThreadID){
 uint w,h;target.GetDimensions(w,h);
 if(id.x>=w||id.y>=h)return;
 float2 pos=(float2(id.xy)+.5)/float2(w,h);
 float y=(yPlane.SampleLevel(linearClamp,pos,0)-16./255.)*(255./219.);
 float2 uv=(uvPlane.SampleLevel(linearClamp,pos,0)-128./255.)*(255./224.);
 target[id.xy]=float4(saturate(y+float3(1.5748*uv.y,-.187324*uv.x-.468124*uv.y,1.8556*uv.x)),1.);
}`

// 1.48.8: the screen view from the engine's shared texture (RGB, already at the shown size): sampled into the window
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
	hwnd                                      uintptr
	dev, ctx, chain, shader, sampler, target  gpuObject
	tex, view                                 [2]gpuObject
	w, h                                      int
	area                                      rect
	seq                                       uint32
	run                                       *watchRun482
	visible, failed                           bool
	rgnW, rgnH                                float64 // the rounded corners' size (Show screen)
	stretch                                   bool    // 1.48.8: resizing every frame (an animation): the window is moved and its buffers stretched, not remade
	bw, bh                                    int     // the buffers' size
	rgbShader, sharedTex, sharedSRV, sharedKm gpuObject
	sharedH                                   uint32
	pending                                   bool // 1.48.8: positioned, but hidden until it presents a new picture
	lowPri                                    bool // 1.48.8 (Show screen): lowest GPU priority, one frame queued, synced to its own monitor
}

func (g *display483) close() {
	if g.ctx != 0 {
		g.ctx.call(110)
	}
	for i := range g.tex {
		g.view[i].drop()
		g.tex[i].drop()
	}
	g.sampler.drop()
	g.shader.drop()
	g.sharedSRV.drop()
	g.sharedKm.drop()
	g.sharedTex.drop()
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
func (g *display483) hide() {
	g.pending = false
	if g.visible {
		pShowWindow.Call(g.hwnd, 0)
		g.visible = false
	}
}
func (g *display483) open(parent uintptr, w, h int) bool {
	create := syscall.NewLazyDLL("d3d11.dll").NewProc("D3D11CreateDeviceAndSwapChain")
	compile := syscall.NewLazyDLL("d3dcompiler_47.dll").NewProc("D3DCompile")
	if create.Find() != nil || compile.Find() != nil {
		return false
	}
	inst, _, _ := pGetModuleHandleW.Call(0)
	g.hwnd, _, _ = pCreateWindowExW.Call(0x08000000, uintptr(unsafe.Pointer(u16("STATIC"))), 0, 0x48000004 /* SS_BLACKRECT: never a white flash */, 0, 0, uintptr(w), uintptr(h), parent, 0, inst, 0)
	if g.hwnd == 0 {
		return false
	}
	desc := struct {
		width, height, num, den, format, scan, scale, count, quality, usage, buffers uint32
		output                                                                       uintptr
		windowed, effect, flags                                                      uint32
	}{width: uint32(w), height: uint32(h), format: 28, count: 1, usage: 0x420, buffers: 2, output: g.hwnd, windowed: 1, effect: 4}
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
	g.ctx.call(69, uintptr(g.shader), 0, 0)
	g.ctx.call(70, 0, 1, uintptr(unsafe.Pointer(&g.sampler)))
	if g.lowPri { // (the desktop's compositor and a game on another monitor always go first)
		iid := [4]uint32{0x77db970f, 0x48ba6276, 0x010728ba, 0x2c39b443} // IDXGIDevice1
		var dx gpuObject
		if int32(g.dev.call(0, uintptr(unsafe.Pointer(&iid)), uintptr(unsafe.Pointer(&dx)))) >= 0 && dx != 0 {
			lo := int32(-7)
			dx.call(10, uintptr(lo)) // SetGPUThreadPriority(-7)
			dx.call(12, 1)           // SetMaximumFrameLatency(1)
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
	if g.failed || f.W < 2 || f.H < 2 || f.Shared == 0 && len(f.Pix) != f.W*f.H*3/2 {
		return false
	}
	scale := math.Min(r.w/float64(f.W), r.h/float64(f.H))
	w, h := int(scale*float64(f.W)), int(scale*float64(f.H))
	if w < 2 || h < 2 {
		return false
	}
	area := rect{math.Round(r.x + (r.w-float64(w))/2), math.Round(r.y + (r.h-float64(h))/2), float64(w), float64(h)}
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
		// 1.48.8: shown only once it has presented a new picture at this size (pending) - it showed its last picture first,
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
	if g.run == p && g.seq == f.Seq {
		return true
	}
	if f.Shared != 0 { // the engine's own texture: nothing to upload
		if g.rgbShader == 0 {
			return false
		}
		if g.sharedH != f.Shared || g.sharedSRV == 0 {
			g.sharedSRV.drop()
			g.sharedKm.drop()
			g.sharedTex.drop()
			iid := [4]uint32{0x6f15aaf2, 0x4e89d208, 0x9548b49a, 0x9c4fd335} // ID3D11Texture2D
			km := [4]uint32{0x9d8e1289, 0x465fd7b3, 0x0e252681, 0x5df89a34}  // IDXGIKeyedMutex
			if int32(g.dev.call(28, uintptr(f.Shared), uintptr(unsafe.Pointer(&iid)), uintptr(unsafe.Pointer(&g.sharedTex)))) < 0 ||
				int32(g.sharedTex.call(0, uintptr(unsafe.Pointer(&km)), uintptr(unsafe.Pointer(&g.sharedKm)))) < 0 ||
				int32(g.dev.call(7, uintptr(g.sharedTex), 0, uintptr(unsafe.Pointer(&g.sharedSRV)))) < 0 {
				g.sharedSRV.drop()
				g.sharedKm.drop()
				g.sharedTex.drop()
				return false
			}
			g.sharedH = f.Shared
		}
		// 1.48.8: the engine's picture is taken only when it's done writing it (key 1) and handed back right after this draw
		// is queued (key 0) - neither side ever waits: not ready yet -> the next refresh tries again
		if uint32(g.sharedKm.call(8, 1, 0)) != 0 {
			return true
		}
		// a picture made over 150 ms ago is one left from before the view paused: handed back unseen (the engine then
		// writes a current one at once)
		if f.T != 0 && qpcNow488()-f.T > int64(freq48*0.15) {
			g.sharedKm.call(9, 0)
			return true
		}
		g.ctx.call(69, uintptr(g.rgbShader), 0, 0)
		g.ctx.call(67, 0, 1, uintptr(unsafe.Pointer(&g.sharedSRV)))
	} else {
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
		}
		for i := range g.tex {
			g.ctx.call(48, uintptr(g.tex[i]), 0, 0, uintptr(unsafe.Pointer(&f.Pix[i*f.W*f.H])), uintptr(f.W), 0)
		}
		g.ctx.call(67, 0, 2, uintptr(unsafe.Pointer(&g.view)))
	}
	g.ctx.call(68, 0, 1, uintptr(unsafe.Pointer(&g.target)), 0)
	g.ctx.call(41, uintptr((g.bw+15)/16), uintptr((g.bh+15)/16), 1)
	empty := [2]gpuObject{}
	g.ctx.call(68, 0, 1, uintptr(unsafe.Pointer(&empty)), 0)
	g.ctx.call(67, 0, 2, uintptr(unsafe.Pointer(&empty)))
	if f.Shared != 0 {
		g.sharedKm.call(9, 0)
	}
	sync := uintptr(0)
	if g.lowPri {
		sync = 1 // (one present per refresh of its own monitor: never more than it can show)
	}
	hr := uint32(g.chain.call(8, sync, 8)) // DXGI_PRESENT_DO_NOT_WAIT
	if hr == 0x887a000a {
		return true
	}
	if int32(hr) < 0 {
		return false
	}
	g.seq = f.Seq
	g.run = p
	if g.pending {
		g.pending = false
		pShowWindow.Call(g.hwnd, 8) // SW_SHOWNA: now, with the new picture in it
	}
	return true
}

func qpcNow488() int64 {
	var n int64
	counter48.Call(uintptr(unsafe.Pointer(&n)))
	return n
}

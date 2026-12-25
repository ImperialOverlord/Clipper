package main

import (
	"runtime"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

// CPU owns the window surface. Large full-frame compositions and glass
// convolutions share a D3D11 compute context. Small spans stay SIMD on CPU.
const glassShader = `
cbuffer Parameters : register(b0) {
 uint W,H,mode,n;
 float4 Q,R,S,T;
};
StructuredBuffer<uint> a:register(t0);
StructuredBuffer<uint> b:register(t1);
RWStructuredBuffer<uint> dst:register(u0);
float3 unpackRGB(uint c){return float3(c&255,(c>>8)&255,(c>>16)&255);}
float3 lit(float3 c,float3 l,float k) {return T.x>0 ? c+k*l*(1-c/255) : lerp(c,l,k);}
float weight(uint i){return i<4?Q[i&3]:i<8?R[i&3]:i<12?S[i&3]:T.x;}
[numthreads(16,16,1)]
void main(uint3 id:SV_DispatchThreadID){
 uint x=id.x,y=id.y,off=W*y+x;
 if(x>=W||y>=H)return;
 if(mode!=0){
   uint pos=mode==1?x:y,lim=mode==1?W:H,stride=mode==1?3:3*W;
   [unroll] for(uint ch=0;ch<3;ch++){
    uint i=3*off+ch;
    precise float v=asfloat(a[i])*Q.x;
    [loop] for(uint j=1;j<n;j++) {
      v+=asfloat(a[i-min(pos,j)*stride])*weight(j);
      v+=asfloat(a[i+min(lim-1-pos,j)*stride])*weight(j);
    }
    dst[i]=asuint(v);
   }
   return;
 }
 float s=Q.x,nx=Q.y,ny=Q.z,sc=Q.w, env=R.w;
 float d=((x+.5)*nx+(y+.5)*ny-s)/sc;
 bool fresh=((float)x<floor((s-y*ny)/nx))==(nx>0);
 uint p=fresh?b[off]:a[off];
 if(env<=.002||d< -540||d>120){dst[off]=p;return;}
 float3 c=unpackRGB(p);
 if(d>=0)c*=1-64./255*env*(1-d/120);
 if(d< -57){
   float q=(d+540)/483;
   c=lit(c,float3(255,255,255),20./255*env*S.w*(q<.78?q/.78:1-(q-.78)/.22));
 }
 if(d<0&&d> -190){
   float q=(d+190)/190;
   c=lit(c,R.xyz,env*S.w/255*(q<.62?52*q/.62:52+76*(q-.62)/.38));
 }
 c=lerp(c,R.xyz,120./255*env*saturate((3-abs(d))*sc+.5));
 c=lerp(c,S.xyz,235./255*env*saturate((.75-abs(d))*sc+.5));
 uint3 z=(uint3)(clamp(c,0,255)+.5);
 dst[off]=(p&0xff000000)|z.x|(z.y<<8)|(z.z<<16);
}`

type gpuObject uintptr

//go:uintptrescapes
func (o gpuObject) call(i int, args ...uintptr) uintptr {
	vt := **(***[120]uintptr)(unsafe.Pointer(&o))
	fn := vt[i]
	r, _, _ := syscall.SyscallN(fn, append([]uintptr{uintptr(o)}, args...)...)
	return r
}
func (o *gpuObject) drop() {
	if *o != 0 {
		o.call(2)
		*o = 0
	}
}

type gpuParams struct {
	width, height, mode, n uint32
	values                 [16]float32
}
type gpuBuffers struct {
	src, aux, out, read, srv, asrv, uav, auav gpuObject
	size                                      int
}

func (b *gpuBuffers) close() {
	for _, p := range []*gpuObject{&b.srv, &b.asrv, &b.uav, &b.auav, &b.src, &b.aux, &b.out, &b.read} {
		p.drop()
	}
	b.size = 0
}

type glassDevice struct {
	dev, ctx, shader, cb gpuObject
	buffers              [2]gpuBuffers
}

func (g *glassDevice) close() {
	for i := range g.buffers {
		g.buffers[i].close()
	}
	g.cb.drop()
	g.shader.drop()
	g.ctx.drop()
	g.dev.drop()
}
func (g *glassDevice) buffer(o *gpuObject, size int, bind uint32) bool {
	d := [6]uint32{uint32(size), 0, bind, 0, 0x40, 4}
	if bind == 0 {
		d = [6]uint32{uint32(size), 3, 0, 0x20000}
	} // CPU readback
	if bind == 4 {
		d = [6]uint32{uint32(size), 0, 4}
	} // constants
	return int32(g.dev.call(3, uintptr(unsafe.Pointer(&d)), 0, uintptr(unsafe.Pointer(o)))) >= 0
}

func (g *glassDevice) open(driver uintptr) bool {
	create := syscall.NewLazyDLL("d3d11.dll").NewProc("D3D11CreateDevice")
	compile := syscall.NewLazyDLL("d3dcompiler_47.dll").NewProc("D3DCompile")
	if create.Find() != nil || compile.Find() != nil {
		return false
	}
	level := uint32(0xb000)
	r, _, _ := create.Call(0, driver, 0, 0, uintptr(unsafe.Pointer(&level)), 1, 7, uintptr(unsafe.Pointer(&g.dev)), 0, uintptr(unsafe.Pointer(&g.ctx)))
	if int32(r) < 0 {
		return false
	}
	src, entry, target := []byte(glassShader), []byte("main\x00"), []byte("cs_5_0\x00")
	var blob, diagnostic gpuObject
	defer blob.drop()
	defer diagnostic.drop()
	r, _, _ = compile.Call(uintptr(unsafe.Pointer(&src[0])), uintptr(len(src)), 0, 0, 0, uintptr(unsafe.Pointer(&entry[0])), uintptr(unsafe.Pointer(&target[0])), 0, 0, uintptr(unsafe.Pointer(&blob)), uintptr(unsafe.Pointer(&diagnostic)))
	if int32(r) < 0 {
		return false
	}
	return int32(g.dev.call(18, blob.call(3), blob.call(4), 0, uintptr(unsafe.Pointer(&g.shader)))) >= 0 && g.buffer(&g.cb, 80, 4)
}

func (g *glassDevice) prepare(b *gpuBuffers, size int) bool {
	if b.size >= size {
		return true
	}
	b.close()
	if !g.buffer(&b.src, size, 8) || !g.buffer(&b.aux, size, 8|128) || !g.buffer(&b.out, size, 128) || !g.buffer(&b.read, size, 0) {
		return false
	}
	for _, v := range []struct {
		i    int
		buf  gpuObject
		view *gpuObject
	}{{7, b.src, &b.srv}, {7, b.aux, &b.asrv}, {8, b.aux, &b.auav}, {8, b.out, &b.uav}} {
		if int32(g.dev.call(v.i, uintptr(v.buf), 0, uintptr(unsafe.Pointer(v.view)))) < 0 {
			return false
		}
	}
	b.size = size
	return true
}
func (g *glassDevice) run(p gpuParams, src, aux, dst unsafe.Pointer, size int) bool {
	b := &g.buffers[0]
	if p.mode != 0 {
		b = &g.buffers[1]
	}
	if !g.prepare(b, size) {
		return false
	}
	ctx := g.ctx
	box := [6]uint32{0, 0, 0, uint32(size), 1, 1}
	ctx.call(48, uintptr(b.src), 0, uintptr(unsafe.Pointer(&box)), uintptr(src), 0, 0)
	if aux != nil {
		ctx.call(48, uintptr(b.aux), 0, uintptr(unsafe.Pointer(&box)), uintptr(aux), 0, 0)
	}
	ctx.call(69, uintptr(g.shader), 0, 0)
	ctx.call(71, 0, 1, uintptr(unsafe.Pointer(&g.cb)))
	dispatch := func(a, c, u gpuObject) {
		views := [2]gpuObject{a, c}
		ctx.call(48, uintptr(g.cb), 0, 0, uintptr(unsafe.Pointer(&p)), 0, 0)
		ctx.call(67, 0, 2, uintptr(unsafe.Pointer(&views)))
		ctx.call(68, 0, 1, uintptr(unsafe.Pointer(&u)), 0)
		ctx.call(41, uintptr((p.width+15)/16), uintptr((p.height+15)/16), 1)
		u = 0
		ctx.call(68, 0, 1, uintptr(unsafe.Pointer(&u)), 0)
	}
	if p.mode != 0 {
		dispatch(b.srv, 0, b.auav)
		p.mode = 2
		dispatch(b.asrv, 0, b.uav)
	} else {
		dispatch(b.srv, b.asrv, b.uav)
	}
	ctx.call(110)
	ctx.call(47, uintptr(b.read), uintptr(b.out))
	var mapped struct {
		ptr        unsafe.Pointer
		row, depth uint32
	}
	if int32(ctx.call(14, uintptr(b.read), 0, 1, 0, uintptr(unsafe.Pointer(&mapped)))) < 0 {
		return false
	}
	copy(unsafe.Slice((*byte)(dst), size), unsafe.Slice((*byte)(mapped.ptr), size))
	ctx.call(15, uintptr(b.read), 0)
	runtime.KeepAlive(src)
	runtime.KeepAlive(aux)
	return true
}

var glassGPU struct {
	sync.Mutex
	opening, unavailable bool
	gpu                  *glassDevice
	epoch                uint64
	idle                 *time.Timer
}

func releaseGlassGPU() {
	st := &glassGPU
	st.Lock()
	defer st.Unlock()
	st.epoch++
	if st.idle != nil {
		st.idle.Stop()
		st.idle = nil
	}
	if st.gpu != nil {
		st.gpu.close()
		st.gpu = nil
	}
}

func gpuDraw(p gpuParams, a, b, out unsafe.Pointer, size int) bool {
	st := &glassGPU
	if size <= 0 || size > 12<<20 || !st.TryLock() {
		return false
	}
	defer st.Unlock()
	if st.unavailable || st.opening {
		return false
	}
	if st.gpu == nil {
		st.opening = true
		epoch := st.epoch
		job48("glass", func() {
			g := new(glassDevice)
			ok := g.open(1)
			st.Lock()
			defer st.Unlock()
			st.opening = false
			if !ok || epoch != st.epoch {
				st.unavailable = !ok
				g.close()
				return
			}
			st.gpu = g
			st.idle = time.AfterFunc(10*time.Second, releaseGlassGPU)
		})
		return false
	}
	st.idle.Reset(10 * time.Second)
	if st.gpu.run(p, a, b, out, size) {
		return true
	}
	st.gpu.close()
	st.gpu = nil
	st.unavailable = true
	return false
}
func gpuWipe(out, a, b []byte, w, h int, s, nx, ny, sc, env, kk float64, dark bool, acc, core mCol) bool {
	size := w * h * 4
	if size < 2<<20 || size > min(len(a), len(b), len(out)) || sc <= 0 || nx == 0 {
		return false
	}
	p := gpuParams{width: uint32(w), height: uint32(h), values: [16]float32{float32(s), float32(nx), float32(ny), float32(sc), float32(acc.B), float32(acc.G), float32(acc.R), float32(env), float32(core.B), float32(core.G), float32(core.R), float32(kk), float32(b2f(dark))}}
	return gpuDraw(p, unsafe.Pointer(&a[0]), unsafe.Pointer(&b[0]), unsafe.Pointer(&out[0]), size)
}
func gpuFrost(v []float32, w, h, n int, wt [13]float32) bool {
	if w*h < 65536 || len(v) < w*h*3 || n < 5 {
		return false
	}
	p := gpuParams{width: uint32(w), height: uint32(h), mode: 1, n: uint32(n)}
	copy(p.values[:], wt[:])
	return gpuDraw(p, unsafe.Pointer(&v[0]), nil, unsafe.Pointer(&v[0]), w*h*12)
}

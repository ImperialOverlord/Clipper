package main

import (
	"math"
	"testing"
	"unsafe"
)

func TestGlassD3D43(t *testing.T) {
	var g glassDevice
	defer g.close()
	if !g.open(5) {
		t.Fatal("D3D11 WARP/shader unavailable")
	}
	const w, h = 128, 80
	img := make([]float32, w*h*3)
	for i := range img {
		img[i] = float32(i % 251)
	}
	expected := append([]float32{}, img...)
	p := gpuParams{width: w, height: h, mode: 1, n: 4}
	var sum float64
	for i := 0; i < 4; i++ {
		v := math.Exp(-.5 * float64(i*i))
		sum += 2 * v
	}
	sum--
	for i := 0; i < 4; i++ {
		p.values[i] = float32(math.Exp(-.5*float64(i*i)) / sum)
	}
	gauss13once(expected, w, h, 1)
	if !g.run(p, unsafe.Pointer(&img[0]), nil, unsafe.Pointer(&img[0]), len(img)*4) {
		t.Fatal("frost dispatch")
	}
	for i, v := range img {
		if math.Abs(float64(v-expected[i])) > .001 {
			t.Fatal(i, v, expected[i])
		}
	}
	a, b, out := make([]uint32, w*h), make([]uint32, w*h), make([]uint32, w*h)
	for i := range a {
		a[i] = 0xff102030
		b[i] = 0xff7090a0
	}
	p = gpuParams{width: w, height: h, values: [16]float32{64, 1, 0, 1}}
	if !g.run(p, unsafe.Pointer(&a[0]), unsafe.Pointer(&b[0]), unsafe.Pointer(&out[0]), w*h*4) {
		t.Fatal("wipe dispatch")
	}
	for i, v := range out {
		if i%w < 64 && v != b[i] || i%w >= 64 && v != a[i] {
			t.Fatalf("wipe pixel %d %x", i, v)
		}
	}
}
func TestGlassBudget43(t *testing.T) {
	cache := make(map[int]*glassPiece)
	for i := 0; i < 150; i++ {
		retainPiece(cache, i, &glassPiece{px: make([]byte, 1024+i)}, 4096, pieceSize)
	}
	var total int
	for _, p := range cache {
		total += pieceSize(p)
	}
	if total > 4096 || total == 0 {
		t.Fatal(total)
	}
}

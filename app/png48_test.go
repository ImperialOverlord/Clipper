package main

import (
	"bytes"
	"compress/zlib"
	"image"
	"image/draw"
	"image/png"
	"io"
	"math/rand"
	"testing"
)

func testPNG48(w, h int, opaque, premul bool, lvl png.CompressionLevel, seed int64) []byte {
	r := rand.New(rand.NewSource(seed))
	m := image.NewNRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			a := 0
			if y > h/3 {
				a = 255
			}
			if (x/40+y/30)%3 == 0 {
				a = r.Intn(256)
			}
			if opaque {
				a = 255
			}
			o := m.PixOffset(x, y)
			for k, v := range [3]int{x * 255 / w, y * 255 / h, (x ^ y) & 255} {
				if premul {
					v = v * a / 255
				}
				m.Pix[o+k] = uint8(v)
			}
			m.Pix[o+3] = uint8(a)
		}
	}
	var b bytes.Buffer
	(&png.Encoder{CompressionLevel: lvl}).Encode(&b, m)
	return b.Bytes()
}

// what the library plus two passes gave
func oldPNG48(data []byte, premul bool) []byte {
	img, _ := png.Decode(bytes.NewReader(data))
	pix, ok := img.(*image.NRGBA)
	if b := img.Bounds(); !ok || b.Dx() != 800 || b.Dy() != 450 {
		pix = image.NewNRGBA(image.Rect(0, 0, 800, 450))
		draw.Draw(pix, pix.Bounds(), img, img.Bounds().Min, draw.Src)
	}
	for i := 0; i < len(pix.Pix); i += 4 {
		pix.Pix[i], pix.Pix[i+2] = pix.Pix[i+2], pix.Pix[i]
		if a := uint32(pix.Pix[i+3]); premul && a > 0 && a < 255 {
			for k := i; k < i+3; k++ {
				pix.Pix[k] = uint8(min(255, (uint32(pix.Pix[k])*255+a/2)/a))
			}
		}
	}
	return pix.Pix
}

func TestPNG48(t *testing.T) {
	var d pngBGRA48
	n := int64(0)
	for _, sz := range [][2]int{{800, 450}, {801, 451}, {799, 449}, {790, 466}} {
		for _, opaque := range []bool{false, true} {
			for _, premul := range []bool{false, true} {
				for _, l := range []png.CompressionLevel{png.NoCompression, png.BestSpeed, png.DefaultCompression} {
					n++
					b := testPNG48(sz[0], sz[1], opaque, premul, l, n)
					got, w, h, err := d.decode(b, 800, 450, premul)
					if err != nil || w != sz[0] || h != sz[1] {
						t.Fatal(err, w, h)
					}
					if want := oldPNG48(b, premul); !opaqueSame48(got, want) {
						t.Fatal("differs", sz, opaque, premul, l)
					}
				}
			}
		}
	}
	b := testPNG48(800, 450, false, true, png.BestSpeed, 1)
	r := rand.New(rand.NewSource(3))
	for i := 0; i < 400; i++ { // damaged files: an error or a picture, never a crash, and the next good one is right
		c := bytes.Clone(b[:1+r.Intn(len(b))])
		c[r.Intn(len(c))] ^= byte(1 << r.Intn(8))
		d.decode(c, 800, 450, true)
	}
	if got, _, _, err := d.decode(b, 800, 450, true); err != nil || !bytes.Equal(got, oldPNG48(b, true)) {
		t.Fatal("after damaged ones", err)
	}
	if f, err := pngFrame48(testPNG48(801, 451, false, true, png.BestSpeed, 1), 1, true); err != nil || f.W*f.H*4 != len(f.Pix) {
		t.Fatal("size and picture don't agree", err)
	}
}

// the same where it can be seen (see-through pixels have no colour)
func opaqueSame48(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for i := 0; i < len(a); i += 4 {
		if a[i+3] != b[i+3] || a[i+3] != 0 && !bytes.Equal(a[i:i+3], b[i:i+3]) {
			return false
		}
	}
	return true
}

func BenchmarkPNGOld48(b *testing.B) {
	p := testPNG48(800, 450, false, true, png.BestSpeed, 1)
	b.ReportAllocs()
	for i := 0; i < b.N; i++ {
		oldPNG48(p, true)
	}
}
func BenchmarkPNGNew48(b *testing.B) {
	p := testPNG48(800, 450, false, true, png.BestSpeed, 1)
	b.ReportAllocs()
	var d pngBGRA48
	for i := 0; i < b.N; i++ {
		d.decode(p, 800, 450, true)
	}
}

func TestInflate48(t *testing.T) {
	var d inflate48
	r := rand.New(rand.NewSource(7))
	for i := 0; i < 600; i++ {
		b := make([]byte, r.Intn(90000))
		switch i % 5 {
		case 0:
			r.Read(b)
		case 1:
			for k := range b {
				b[k] = byte(r.Intn(1 + i%9))
			}
		case 2:
			for k := range b {
				b[k] = byte(int(r.ExpFloat64() * 9)) // skewed: codes of 11 to 15 bits
			}
		case 3:
			for k := range b {
				if k > 40 && r.Intn(50) != 0 {
					b[k] = b[k-1-i%40]
				} else {
					b[k] = byte(r.Intn(256))
				}
			}
		}
		var z bytes.Buffer
		w, _ := zlib.NewWriterLevel(&z, []int{-2, 0, 1, 6, 9}[r.Intn(5)])
		w.Write(b[:len(b)/3])
		if i%3 == 0 {
			w.Flush()
		}
		w.Write(b[len(b)/3:])
		w.Close()
		out := make([]byte, len(b))
		if err := d.run(z.Bytes(), out); err != nil || !bytes.Equal(out, b) {
			t.Fatal(i, len(b), err)
		}
		for k := 0; k < 20; k++ { // damaged: never a crash, and never taken for good when the library says it isn't
			c := bytes.Clone(z.Bytes()[:1+r.Intn(z.Len())])
			c[r.Intn(len(c))] ^= byte(1 << r.Intn(8))
			if d.run(c, out) == nil {
				rd, err := zlib.NewReader(bytes.NewReader(c))
				if err != nil {
					t.Fatal("bad header taken")
				}
				if got, err := io.ReadAll(rd); err != nil || !bytes.Equal(got, out) {
					t.Fatal("damaged data taken", i, err)
				}
			}
		}
	}
}

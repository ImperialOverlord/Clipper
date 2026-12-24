package main

import (
	"bytes"
	"encoding/binary"
	"io"
	"math"
	"testing"
	"time"
)

func sine488(secs, hz float64) []byte {
	n := int(secs * 48000)
	b := make([]byte, n*4)
	for i := 0; i < n; i++ {
		v := uint16(int16(12000*math.Sin(2*math.Pi*hz*float64(i)/48000) + 1))
		binary.LittleEndian.PutUint16(b[4*i:], v)
		binary.LittleEndian.PutUint16(b[4*i+2:], v)
	}
	return b
}

// pitch and smoothness: zero crossings per second, and the biggest jump between samples
func hear488(b []byte) (hz float64, jump int) {
	prev, up := 0, 0
	for i := 0; i+4 <= len(b); i += 4 {
		v := int(int16(binary.LittleEndian.Uint16(b[i:])))
		if i > 0 {
			if prev <= 0 && v > 0 {
				up++
			}
			jump = max(jump, absI(v-prev))
		}
		prev = v
	}
	return float64(up) / (float64(len(b)) / 4 / 48000), jump
}

// a sound card: 6 blocks of 20 ms queued, then one block per 20 ms
func play488(t *testing.T, src []byte, clk *clock488, secs float64, at func(sec float64)) ([]byte, *stretch488) {
	base := time.Unix(1000, 0)
	now := base
	s := &stretch488{src: bytes.NewReader(src), clk: clk, now: func() time.Time { return now }}
	clk.start(base, 0)
	var out []byte
	b := make([]byte, 3840)
	for i := 0; i < int(secs*50); i++ {
		now = base.Add(time.Duration(max(0, i-5)) * 20 * time.Millisecond)
		if at != nil {
			at(now.Sub(base).Seconds())
		}
		if _, err := io.ReadFull(s, b); err != nil {
			t.Fatal(i, err)
		}
		out = append(out, b...)
	}
	return out, s
}
func TestStretch488(t *testing.T) {
	src := sine488(12, 440)
	for _, sp := range speeds488 {
		out, s := play488(t, src, newClock488(sp), 3, nil)
		hz, jump := hear488(out)
		if math.Abs(hz-440) > 6 || jump > 1100 {
			t.Errorf("%gx: %.1f Hz, jump %d", sp, hz, jump)
		}
		if got := float64(s.next) / 48000; math.Abs(got-3*sp) > .03 {
			t.Errorf("%gx: at %.3f s of the clip after 3 s", sp, got)
		}
		if sp == 1 && !bytes.Equal(out, src[:len(out)]) {
			t.Error("1x isn't the original")
		}
	}
	// a speed change: the sound is where the picture is again within the queue's length, without a click
	clk := newClock488(1)
	set := false
	base := time.Unix(1000, 0)
	out, s := play488(t, src, clk, 4, func(sec float64) {
		if sec >= 1 && !set {
			set = true
			clk.at0, clk.t0, clk.speed = 1, base.Add(time.Second), 2
		}
	})
	if _, jump := hear488(out); jump > 1100 {
		t.Error("click at the change", jump)
	}
	if got := float64(s.next) / 48000; math.Abs(got-7) > .03 {
		t.Error("after the change at", got, "want 7")
	}
	// the sound ends with the clip
	e := &stretch488{src: bytes.NewReader(sine488(.5, 440)), clk: newClock488(1)}
	e.clk.start(time.Now(), 0)
	b, err := io.ReadAll(io.LimitReader(e, 1<<20))
	if err != nil || len(b) < 90000 || len(b) > 110000 {
		t.Error("end", len(b), err)
	}
}
func TestClock488(t *testing.T) {
	c := newClock488(1)
	c.start(time.Now().Add(-time.Second), 5)
	_, ch := c.until(10)
	a := c.at(time.Now())
	c.set(.5)
	select {
	case <-ch:
	default:
		t.Fatal("waiters weren't told")
	}
	if b := c.at(time.Now()); math.Abs(a-6) > .01 || math.Abs(b-a) > .01 {
		t.Fatal("jumped", a, b)
	}
	if d, _ := c.until(7); math.Abs(d.Seconds()-2) > .05 {
		t.Fatal(d)
	}
}
func TestLoud488(t *testing.T) {
	if loud488(1000, 50) != 500 || loud488(-40000, 100) != -32768 || loud488(10000, 200) != 20000 {
		t.Fatal("gain")
	}
	last := int16(0)
	for v := 0; v < 32767; v += 97 {
		x := loud488(v, 300)
		if x < last {
			t.Fatal("not smooth at", v)
		}
		last = x
	}
}

func pic488(w, h, bar int, col [3]byte, dark bool) []byte {
	px := make([]byte, w*h*3/2)
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			v := byte(60 + (x*7+y*13)%120)
			if dark {
				v = 16
			}
			if x < bar || x >= w-bar {
				v = col[0]
			}
			px[y*w+x] = v
			uv := w*h + y/2*w + x
			if x < bar || x >= w-bar {
				px[uv] = col[1+x&1]
			} else {
				px[uv] = byte(120 + x&1*10)
			}
		}
	}
	return px
}
func TestBars488(t *testing.T) {
	teal, black := [3]byte{105, 139, 79}, [3]byte{16, 128, 128}
	b := findBars488(pic488(1920, 1080, 96, teal, false), 1920, 1080)
	if !b.teal || b.l < 96 || b.l > 100 || b.r != b.l || b.t != 0 {
		t.Fatal(b)
	}
	if b.filter() == "" || !b.holds(pic488(1920, 1080, 96, teal, false), 1920, 1080) || b.holds(pic488(1920, 1080, 0, teal, false), 1920, 1080) {
		t.Fatal("holds")
	}
	if k := findBars488(pic488(1920, 1080, 240, black, false), 1920, 1080); k.teal || k.l < 240 || k.l > 244 || k.filter() != "" {
		t.Fatal(k)
	}
	if k := findBars488(pic488(1920, 1080, 240, black, true), 1920, 1080); k.any() {
		t.Fatal("a dark scene was cropped", k)
	}
	if k := findBars488(pic488(1920, 1080, 0, black, false), 1920, 1080); k.any() {
		t.Fatal("no bars", k)
	}
	th := pic488(160, 90, 8, teal, false)
	blankTeal488(th, 160, 90)
	if th[0] != 16 || th[160*90] != 128 || th[80] == 16 {
		t.Fatal("thumbnail")
	}
	c, w, h := cropNV12(pic488(64, 48, 8, black, false), 64, 48, 8, 0, 48, 48)
	if w != 48 || h != 48 || c[0] == 16 || len(c) != 48*48*3/2 {
		t.Fatal("crop")
	}
}

func TestScaleEdges488(t *testing.T) { // the last column and row are the picture's own (they took the next row's colour)
	const w, h = 64, 48
	px := pic488(w, h, 0, [3]byte{}, false)
	for y := 0; y < h/2; y++ {
		for x := 0; x < w; x++ {
			px[w*h+y*w+x] = 128
			if x < 8 {
				px[w*h+y*w+x] = 240
			}
		}
	}
	f := scaleNV12(px, w, h, 160, 120, 1)
	for y := 0; y < f.H; y++ {
		o := (y*f.W + f.W - 1) * 4
		if f.Pix[o+3] != 255 || absI(int(f.Pix[o])-int(f.Pix[o+2])) > 3 {
			t.Fatal("edge", y, f.Pix[o:o+4])
		}
	}
}

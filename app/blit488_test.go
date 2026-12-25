package main

import (
	"math/rand"
	"testing"
)

// The four-at-a-time loops give what the plain ones give, for every kind of pixel, length and strength.
func TestBlitRows488(t *testing.T) {
	r := rand.New(rand.NewSource(3))
	px := func() uint32 {
		switch r.Intn(6) {
		case 0:
			return 0
		case 1:
			return r.Uint32() | 0xFF000000
		case 2:
			return r.Uint32() & 0x00FFFFFF // (colour without alpha)
		case 3: // premultiplied
			a := uint32(r.Intn(256))
			return a<<24 | uint32(r.Intn(int(a)+1))<<16 | uint32(r.Intn(int(a)+1))<<8 | uint32(r.Intn(int(a)+1))
		}
		return r.Uint32()
	}
	row := func(n int) []uint32 {
		v := make([]uint32, n)
		run := px()
		same := r.Intn(3) == 0
		for i := range v {
			if v[i] = px(); same && r.Intn(4) > 0 {
				v[i] = run
			}
		}
		return v
	}
	same := func(what string, a, b []uint32, more ...any) {
		t.Helper()
		for i := range a {
			if a[i] != b[i] {
				t.Fatalf("%s: pixel %d of %d is %08x, not %08x %v", what, i, len(a), a[i], b[i], more)
			}
		}
	}
	for k := 0; k < 20000; k++ {
		n := r.Intn(70) + 1
		off := r.Intn(4) // (rows start anywhere)
		d, a, b := row(n + off)[off:], row(n + off)[off:], row(n + 1)[1:]
		n = min(n, len(b))
		d, a, b = d[:n], a[:n], b[:n]
		want, got := make([]uint32, n), append([]uint32(nil), d...)

		ga := []int{256, 256, r.Intn(257), 0, 255, 1}[r.Intn(6)]
		for i := range want {
			want[i] = over1(d[i], a[i], uint32(ga))
		}
		overRow(got, a, uint32(ga))
		same("over", got, want, ga)

		dk := r.Intn(257)
		for i, v := range a {
			want[i] = v&0xFF*uint32(dk)>>8 | v>>8&0xFF*uint32(dk)>>8<<8 | v>>16&0xFF*uint32(dk)>>8<<16 | v&0xFF000000
		}
		dimRow(got, a, uint32(dk))
		same("dim", got, want, dk)

		mk := r.Intn(257)
		for i := range a {
			want[i] = mix32(a[i], b[i], uint32(mk))
		}
		mixRow(got, a, b, uint32(mk))
		same("mix", got, want, mk)

		ai, col := r.Intn(300), r.Uint32()
		copy(got, d)
		for i, v := range d {
			w := uint32(0)
			for sh := 0; sh < 32; sh += 8 { // (as the shapes are filled: towards the colour, rounded down)
				o, c := int32(v>>sh&255), int32(col>>sh&255)
				if ai < 255 {
					c = o + (c-o)*int32(ai)>>8
				}
				w |= uint32(byte(c)) << sh
			}
			want[i] = w
		}
		paintRow(got, col, ai)
		same("paint", got, want, ai)

		z := make([]float32, r.Intn(60))
		first := len(z)
		for i := range z {
			if r.Intn(25) == 0 {
				z[i] = r.Float32() - .5
				first = min(first, i)
			}
		}
		if g := zeroRun(z); g != first {
			t.Fatal("zeros", g, first)
		}

		if n > 2 {
			xs, wt := make([]int32, r.Intn(90)+1), [][8]uint16(nil)
			for i := range xs {
				xs[i] = int32(r.Intn(n - 1))
				q := uint16(r.Intn(256))
				wt = append(wt, [8]uint16{256 - q, 256 - q, 256 - q, 256 - q, q, q, q, q})
			}
			ty := r.Intn(256)
			o, w := make([]uint32, len(xs)), make([]uint32, len(xs))
			scaleRow(o, a, b, xs, wt, ty)
			scaleGo(w, &a[0], &b[0], xs, wt, ty)
			same("scale", o, w, ty)
		}
	}
}

func BenchmarkOverRow488(b *testing.B) {
	d, s := make([]uint32, 1200), make([]uint32, 1200)
	for i := range s {
		s[i] = 0x40101820 + uint32(i%16)
	}
	b.Run("plain", func(b *testing.B) {
		for i := 0; i < b.N; i++ {
			for j := range s {
				d[j] = over1(d[j], s[j], 256)
			}
		}
	})
	b.Run("four", func(b *testing.B) {
		for i := 0; i < b.N; i++ {
			overRow(d, s, 256)
		}
	})
}

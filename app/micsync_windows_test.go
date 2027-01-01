package main

import (
	"bytes"
	"encoding/binary"
	"io"
	"math"
	"math/rand"
	"testing"
)

// two mics that hear the same thing, the second 37.4 ms later: Sync lines them up to the sample, whatever size is asked for, and when it's
// pressed halfway through
func TestMixerSync18(t *testing.T) {
	const frames, us = 48000, 37396 // 1795 samples
	voice := make([]int16, frames)
	r := rand.New(rand.NewSource(1))
	for i := range voice {
		voice[i] = int16(6000 * math.Sin(float64(i)*.05) * r.Float64())
	}
	src := make([]byte, frames*8)
	put := func(i, ch int, v int16) { binary.LittleEndian.PutUint16(src[i*8+2*ch:], uint16(v)) }
	for i := range voice {
		put(i, 0, voice[i])
		put(i, 1, voice[i])
		if i >= 1795 {
			put(i, 2, -voice[i-1795])
			put(i, 3, -voice[i-1795])
		}
	}
	run := func(first bool) []int16 {
		l := newLevels483([]string{"a", "b"})
		m := &mixer483{src: bytes.NewReader(src), l: l, master: 100}
		if first {
			l.late[1].Store(us)
		}
		var out []byte
		b := make([]byte, 3000)
		for n := 0; ; n++ {
			if n == 20 {
				l.late[1].Store(us)
			}
			k, e := m.Read(b[:len(b)-n%7*4])
			out = append(out, b[:k]...)
			if e == io.EOF {
				break
			}
			if e != nil || n > 1000 {
				t.Fatal(e, n)
			}
		}
		s := make([]int16, len(out)/4)
		for i := range s {
			s[i] = int16(binary.LittleEndian.Uint16(out[i*4:]))
		}
		return s
	}
	for _, first := range []bool{true, false} {
		s := run(first)
		if len(s) != frames {
			t.Fatal("length", len(s))
		}
		from := 0
		if !first {
			from = 20 * 750
		}
		for i := from; i < frames-1795; i++ {
			if s[i] != 0 {
				t.Fatalf("pressed at the start %v: sample %d is %d (not lined up)", first, i, s[i])
			}
		}
	}
	// a mic that's on the left alone comes out in both ears at its own level
	l := newLevels483([]string{"a"})
	l.mono[0].Store(true)
	one := make([]byte, frames*4)
	for i := range voice {
		binary.LittleEndian.PutUint16(one[i*4:], uint16(voice[i]))
	}
	got, _ := io.ReadAll(&mixer483{src: bytes.NewReader(one), l: l, master: 100})
	for i := 960; i < frames; i++ {
		a, b := int16(binary.LittleEndian.Uint16(got[i*4:])), int16(binary.LittleEndian.Uint16(got[i*4+2:]))
		if a != b || math.Abs(float64(a)-float64(voice[i])) > 2 {
			t.Fatalf("mono: %d %d, want %d at %d", a, b, voice[i], i)
		}
	}
}

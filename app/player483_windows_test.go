package main

import (
	"bytes"
	"context"
	"encoding/binary"
	"io"
	"math"
	"os"
	"path/filepath"
	"runtime"
	"testing"
	"time"
	"unsafe"
)

func TestDisplay483(t *testing.T) {
	if os.Getenv("CLIPPER_GPU_TEST") == "" {
		t.Skip("requires desktop")
	}
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	inst, _, _ := pGetModuleHandleW.Call(0)
	parent, _, _ := pCreateWindowExW.Call(0, uintptr(unsafe.Pointer(u16("STATIC"))), 0, 0x82000000, 0, 0, 1440, 960, 0, 0, inst, 0)
	if parent == 0 {
		t.Fatal("parent")
	}
	defer pDestroyWindow.Call(parent)
	var g display483
	defer g.close()
	f := Frame{W: 1920, H: 1080, Seq: 1, Pix: make([]byte, 1920*1080*3/2)}
	if !g.draw(parent, rect{0, 0, 1280, 720}, nil, f) {
		t.Fatalf("gpu startup chain=%v shader=%v target=%v sampler=%v", g.chain != 0, g.shader != 0, g.target != 0, g.sampler != 0)
	}
	f.Seq++
	if !g.draw(parent, rect{20, 50, 800, 450}, nil, f) {
		t.Fatal("resize")
	}
	g.hide()
}
func TestPacing484(t *testing.T) {
	p := &watchRun482{}
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	var seen []uint32
	n := p.present484(ctx, bytes.NewReader(make([]byte, 6*36)), 2, 2, 120, 0, false, time.Now, func() {
		seen = append(seen, p.frame.Seq)
		if len(seen) == 1 {
			time.Sleep(48 * time.Millisecond)
		}
	})
	if n != 36 || len(seen) < 2 || seen[1] < 5 || seen[len(seen)-1] != 36 {
		t.Fatal("late frame burst", seen)
	}
}
func TestMixer483(t *testing.T) {
	l := newLevels483([]string{"a", "b"})
	b := []byte{100, 0, 100, 0, 200, 0, 200, 0}
	m := &mixer483{src: bytes.NewReader(bytes.Repeat(b, 4)), l: l}
	for _, row := range [][3]int{{100, 100, 300}, {100, 0, 100}, {0, 50, 100}, {0, 0, 0}} {
		l.gain[0].Store(int32(row[0]))
		l.gain[1].Store(int32(row[1]))
		var out [4]byte
		if n, e := m.Read(out[:]); e != nil || n != 4 || int(binary.LittleEndian.Uint16(out[:])) != row[2] {
			t.Fatal(row, out, n, e)
		}
	}
}

// two loud tracks: held under full scale without a step, back at full level a moment later
func TestMixerLimit483(t *testing.T) {
	const n = 48000
	src := make([]byte, 0, n*8)
	for i := range n {
		v := int16(26000 * math.Sin(2*math.Pi*440*float64(i)/48000))
		if i >= n/2 {
			v /= 10
		}
		for range 4 {
			src = binary.LittleEndian.AppendUint16(src, uint16(v))
		}
	}
	m := &mixer483{src: bytes.NewReader(src), l: newLevels483([]string{"a", "b"})}
	out := make([]byte, n*4)
	if _, e := io.ReadFull(m, out); e != nil {
		t.Fatal(e)
	}
	last, step, peak, end := 0, 0, 0, 0
	for i := range n {
		v := int(int16(binary.LittleEndian.Uint16(out[i*4:])))
		if i != n/2 {
			step = max(step, absI(v-last))
		}
		peak = max(peak, absI(v))
		if i > n-4800 {
			end = max(end, absI(v))
		}
		last = v
	}
	if peak > 32700 || peak < 32000 || step > 3200 || end < 5150 || end > 5201 {
		t.Fatal(peak, step, end)
	}
}

// an exported trim is as loud as the clip's tracks are together
func TestTrimLoudness483(t *testing.T) {
	dir := t.TempDir()
	ctx := context.Background()
	for _, row := range []struct {
		amp    string
		master int
		want   float64
	}{{"0.25", 100, .25}, {"0.25", 50, .125}, {"0.9", 100, 0}, {"0.25", 200, .5}} {
		src := filepath.Join(dir, "a"+row.amp+itoa(row.master)+".mkv")
		gen := func(f string) []string {
			tone := row.amp + "*sin(2*PI*" + f + "*t)"
			return []string{"-f", "lavfi", "-i", "aevalsrc=" + tone + "|" + tone + ":s=48000:d=2"}
		}
		args := append([]string{"-v", "error", "-y", "-f", "lavfi", "-i", "color=c=gray:s=64x64:r=30:d=2"}, append(gen("440"), gen("660")...)...)
		if out, e := tool48(ctx, "ffmpeg", append(args, "-map", "0:v", "-map", "1:a", "-map", "2:a", "-c:v", "libx264", "-c:a", "pcm_s16le", src)...).CombinedOutput(); e != nil {
			t.Skip("ffmpeg", e, string(out))
		}
		res, e := exportTrim488(ctx, src, .5, 1.5, func(int) {}, 0, 0, row.master, "", trim18{})
		if e != nil {
			t.Fatal(e)
		}
		pcm, e := tool48(ctx, "ffmpeg", "-v", "error", "-i", res, "-map", "0:a", "-f", "s16le", "-ac", "2", "-ar", "48000", "pipe:1").Output()
		if e != nil || len(pcm) < 4*40000 {
			t.Fatal(e, len(pcm))
		}
		sum, peak, k := 0., 0., 0
		for i := 4 * 4800; i < 4*40000; i += 4 {
			v := float64(int16(binary.LittleEndian.Uint16(pcm[i:]))) / 32768
			sum += v * v
			peak = max(peak, math.Abs(v))
			k++
		}
		rms := math.Sqrt(sum / float64(k)) // (two tones of that height, apart in pitch: each adds height²/2)
		if row.want > 0 && math.Abs(rms/row.want-1) > .05 || peak > 1 {
			t.Fatal(row, rms, peak)
		}
	}
}
func TestLocal483(t *testing.T) {
	path := os.Getenv("CLIPPER_LOCAL_PLAY")
	if path == "" {
		t.Skip("local opt-in")
	}
	u, c := fixture36(t)
	if os.Getenv("CLIPPER_GPU_TEST") != "" {
		runtime.LockOSThread()
		defer runtime.UnlockOSThread()
		inst, _, _ := pGetModuleHandleW.Call(0)
		parent, _, _ := pCreateWindowExW.Call(0, uintptr(unsafe.Pointer(u16("STATIC"))), 0, 0x82000000, 0, 0, 1440, 960, 0, 0, inst, 0)
		if parent == 0 {
			t.Fatal("parent")
		}
		defer pDestroyWindow.Call(parent)
		theWin = &win{ui: u, hwnd: parent}
		defer func() { theWin = nil }()
	}
	u.page = pageLibrary
	u.eng.st.lib.Items = []LibItem{{P: path, X: 1, Sel: 1}}
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()
	var meta details483
	w, h, _, tracks, e := probeWatch482(ctx, path, &meta)
	if e != nil {
		t.Fatal(e)
	}
	t.Log(w, h, meta.fps, tracks)
	if tracks > 0 {
		l := newLevels483(meta.names)
		audioCtx, stop := context.WithCancel(ctx)
		success := false
		_ = audioWatch482(audioCtx, path, .3, tracks, make(chan time.Time, 1), func(_ context.Context, r io.Reader, _ chan<- time.Time) error {
			_, e := io.ReadFull(r, make([]byte, 96000))
			success = e == nil
			stop()
			return e
		}, l)
		if !success {
			t.Fatal("audio decode")
		}
	}
	a := u.ui
	a.watch = watch482{mute: true, items: []string{path}}
	a.stepWatch(0)
	defer a.closeWatch()
	seen := 0
	var start time.Time
	var last, first uint32
	var worst time.Duration
	for ctx.Err() == nil {
		u.frame(c, .003)
		p := a.watch.run
		p.mu.Lock()
		seq, err := p.frame.Seq, p.err
		if theWin != nil {
			seq = a.watch.display.seq
			if a.watch.display.failed {
				t.Fatal("GPU failure")
			}
		}
		p.mu.Unlock()
		if err != "" {
			t.Fatal(err)
		}
		if seq > last {
			seen++
			last = seq
			if start.IsZero() {
				start = time.Now()
				first = seq
			}
		}
		if !start.IsZero() {
			d := time.Since(start) - time.Duration(float64(last-first)*1e9/meta.fps)
			worst = max(worst, d, -d)
		}
		if !start.IsZero() && time.Since(start) > 3*time.Second {
			break
		}
	}
	t.Log("3s, drawn", seen, "advanced", last-first, "worst offset", worst)
	if seen < 5 {
		t.Fatal("frozen")
	}
}

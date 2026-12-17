package main

import (
	"bytes"
	"context"
	"encoding/binary"
	"io"
	"os"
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
	for _, row := range [][3]int{{100, 100, 150}, {100, 0, 50}, {0, 50, 50}, {0, 0, 0}} {
		l.gain[0].Store(int32(row[0]))
		l.gain[1].Store(int32(row[1]))
		var out [4]byte
		if n, e := m.Read(out[:]); e != nil || n != 4 || int(binary.LittleEndian.Uint16(out[:])) != row[2] {
			t.Fatal(row, out, n, e)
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

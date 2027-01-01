package main

import (
	"bytes"
	"compress/gzip"
	"io"
	"os"
	"sync/atomic"
	"syscall"
	"testing"
	"time"
	"unsafe"
)

func TestExtractEngine(t *testing.T) {
	t.Setenv("LOCALAPPDATA", t.TempDir())
	p, err := extractEngine()
	if err != nil {
		t.Fatal(err)
	}
	raw, err := os.ReadFile("engine/ClipperEngine.exe")
	if os.IsNotExist(err) {
		// In the source ZIP only the packed engine is present.
		packed, e := os.Open("engine/ClipperEngine.gz")
		if e != nil {
			t.Fatal(e)
		}
		defer packed.Close()
		z, e := gzip.NewReader(packed)
		if e != nil {
			t.Fatal(e)
		}
		defer z.Close()
		raw, err = io.ReadAll(z)
	}
	if err != nil {
		t.Fatal(err)
	}
	check := func() {
		got, err := os.ReadFile(p)
		if err != nil || !bytes.Equal(got, raw) {
			t.Fatal("embedded engine differs from native build", err)
		}
	}
	check()
	if err := os.Truncate(p, 1); err != nil {
		t.Fatal(err)
	}
	if _, err = extractEngine(); err != nil {
		t.Fatal(err)
	}
	check()
}

func TestPreviewRestart(t *testing.T) {
	e := newEngine(nil)
	e.Frame(0, 8, 8)
	go e.frameReader()
	defer func() { e.quit.Store(true); e.replaceView(nil) }()
	for _, level := range []byte{16, 235} {
		h, err := syscall.CreateFileMapping(syscall.InvalidHandle, nil, syscall.PAGE_READWRITE, 0, mapped18(), nil)
		if err != nil {
			t.Fatal(err)
		}
		p, err := syscall.MapViewOfFile(h, syscall.FILE_MAP_WRITE, 0, 0, 0)
		syscall.CloseHandle(h)
		if err != nil {
			t.Fatal(err)
		}
		base := previewBase(p)
		if base == nil {
			syscall.UnmapViewOfFile(p)
			t.Fatal("mapping validation")
		}
		hdr := (*[16]int32)(base)
		hdr[2], hdr[3] = 8, 8
		px := unsafe.Slice((*byte)(unsafe.Add(base, 64)), 96)
		for j := range px {
			px[j] = 128
			if j < 64 {
				px[j] = level
			}
		}
		atomic.StoreInt32(&hdr[0], 2)
		e.replaceView(base)
		deadline := time.Now().Add(2 * time.Second)
		for {
			if f := e.Frame(0, 8, 8); f != nil {
				if f.Seq != 2 || (f.Pix[0] > 127) != (level > 127) {
					t.Fatal("stale preview")
				}
				break
			}
			if time.Now().After(deadline) {
				t.Fatal("preview timed out")
			}
			time.Sleep(2 * time.Millisecond)
		}
		e.replaceView(nil)
		if e.Frame(0, 8, 8) != nil {
			t.Fatal("detached preview retained")
		}
	}
}

package main

import (
	"os"
	"runtime"
	"slices"
	"strings"
	"testing"
	"unsafe"
)

func TestHangWatch48(t *testing.T) {
	run := func(steps int, busy, capture bool, beat, packets func(i int) int64) int {
		var w hangWatch
		for i := range steps {
			if w.step(beat(i), packets(i), busy, capture) {
				return i
			}
		}
		return -1
	}
	up, still := func(i int) int64 { return int64(i) }, func(int) int64 { return 7 }
	if n := run(100, true, true, up, still); n != -1 { // it answers: no frames is its own watchdog's business
		t.Fatal("an engine that answers was ended at ", n)
	}
	if n := run(100, true, true, still, up); n != 12 {
		t.Fatal("no answer, frames still coming: ", n)
	}
	if n := run(100, true, true, still, still); n != 4 {
		t.Fatal("no answer, no frames: ", n)
	}
	if n := run(100, true, false, still, still); n != 12 {
		t.Fatal("no answer, nothing recorded: ", n)
	}
	if n := run(100, false, false, still, still); n != -1 {
		t.Fatal("nobody asked: ", n)
	}
}

func TestKeepRoot48(t *testing.T) {
	k := newKeepRoot()
	if k.mem == nil || k.beat() != 0 || k.packets() != 0 || k.left() != 0 {
		t.Fatal("not made")
	}
	*(*int64)(unsafe.Add(k.mem, 8+8*3)) = 5
	*(*int64)(unsafe.Add(k.mem, 8+8*64)) = 42
	*(*byte)(unsafe.Add(k.mem, keepBytes-1)) = 1
	if k.left() != 1 || k.beat() != 42 {
		t.Fatal("read from the wrong place")
	}
	if e := k.env(); len(e) != 2 || !strings.HasPrefix(e[0], `CLIPPER_KEEP=Local\ClipperKeep-`+itoa(os.Getpid())) {
		t.Fatal(e)
	}
}

func TestHandover48(t *testing.T) {
	want := []string{`C:\clips\a.mkv`, `D:\Ünï codé\b (1).mp4`}
	if got := blendArgs48(append([]string{"--tray", "--blend"}, want...)); !slices.Equal(got, want) {
		t.Fatal(got)
	}
	text := append(utf16From(strings.Join(append(want, "not a path"), "\n")), 0)
	cd := copyData48{handover48, uint32(len(text) * 2), uintptr(unsafe.Pointer(&text[0]))}
	if got := handedPaths48(uintptr(unsafe.Pointer(&cd))); !slices.Equal(got, want) {
		t.Fatal(got)
	}
	cd.what = 1
	if handedPaths48(uintptr(unsafe.Pointer(&cd))) != nil || handedPaths48(0) != nil {
		t.Fatal("somebody else's message")
	}
	runtime.KeepAlive(text)
}

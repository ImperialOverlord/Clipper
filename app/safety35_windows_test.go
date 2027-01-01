package main

import (
	"runtime"
	"syscall"
	"testing"
	"unsafe"
)

// mapped18: as large as the engine's pictures take together
func mapped18() (n uint32) {
	for _, b := range slotBytes {
		n += uint32(b)
	}
	return
}

func TestReservedView35(t *testing.T) {
	h, err := syscall.CreateFileMapping(syscall.InvalidHandle, nil, syscall.PAGE_READWRITE|0x4000000, 0, mapped18(), nil)
	if err != nil {
		t.Fatal(err)
	}
	defer syscall.CloseHandle(h)
	view := func() uintptr {
		p, err := syscall.MapViewOfFile(h, syscall.FILE_MAP_WRITE, 0, 0, 0)
		if err != nil {
			t.Fatal(err)
		}
		return p
	}
	writer := view()
	defer syscall.UnmapViewOfFile(writer)
	if previewBase(writer) != nil {
		t.Fatal("accepted uncommitted headers")
	}
	off := uintptr(0)
	for _, n := range slotBytes {
		if p, _, err := kernel32.NewProc("VirtualAlloc").Call(writer+off, 4096, 0x1000, 4); p == 0 {
			t.Fatal(err)
		}
		off += uintptr(n)
	}
	reader := view()
	defer syscall.UnmapViewOfFile(reader)
	if previewBase(reader) == nil {
		t.Fatal("reserved mapping rejected")
	}
	if nv12Size(8, 8, 96) != 96 || nv12Size(8, 8, 95) != 0 || nv12Size(2147483646, 2147483646, 4096) != 0 {
		t.Fatal("size validation")
	}
}
func TestNativeBuffers35(t *testing.T) {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	dc, bmp, old, pix := newDIB(16, 16)
	if len(pix) != 1024 {
		t.Fatal("bitmap")
	}
	pix[1023] = 255
	pSelectObject.Call(dc, old)
	pDeleteObject.Call(bmp)
	pDeleteDC.Call(dc)
	h, _, _ := kernel32.NewProc("GlobalAlloc").Call(0x42, 6)
	if h == 0 {
		t.Fatal("alloc")
	}
	defer kernel32.NewProc("GlobalFree").Call(h)
	p, _, _ := pGlobalLock.Call(h)
	if p == 0 {
		t.Fatal("lock")
	}
	data := [3]uint16{'a', 'b', 0}
	pMoveMemory.Call(p, uintptr(unsafe.Pointer(&data)), 6)
	pGlobalUnlock.Call(h)
	if globalText(h) != "ab" {
		t.Fatal("short clipboard allocation")
	}
}
func TestShareSelection35(t *testing.T) {
	u, c := ui32(t)
	v := &u.eng.links
	v.current = "original.mp4"
	u.eng.st.q.Items[0].Path = "changed.mp4"
	u.eng.st.q.Sel = []int{1}
	for _, origin := range []string{"share:clip"} {
		v.origin = origin
		for _, pct := range []int{71, 100} {
			v.percent = pct
			u.frame(c, .016)
			if _, ok := u.prevItems[origin+":progress"]; !ok {
				t.Fatal("progress lost")
			}
			for _, h := range u.prevHits {
				if h.id == origin && h.hand {
					t.Fatal("button re-enabled during upload")
				}
			}
			before := u.prevItems[origin].h
			u.eng.st.q.Items[0].Path = v.current
			u.layout(c)
			for _, it := range u.items {
				if it.id == origin && it.h != before {
					t.Fatal("selection changed label")
				}
			}
			u.eng.st.q.Items[0].Path = "changed.mp4"
		}
	}
}

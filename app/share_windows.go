package main

import (
	"runtime"
	"syscall"
	"time"
	"unsafe"
)

func copyShareLink(hwnd uintptr, link string) bool {
	if hwnd == 0 {
		return false
	}
	data, err := syscall.UTF16FromString(link)
	if err != nil {
		return false
	}
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	h, _, _ := kernel32.NewProc("GlobalAlloc").Call(2, uintptr(len(data)*2))
	if h == 0 {
		return false
	}
	defer func() {
		if h != 0 {
			kernel32.NewProc("GlobalFree").Call(h)
		}
	}()
	p, _, _ := pGlobalLock.Call(h)
	if p == 0 {
		return false
	}
	kernel32.NewProc("RtlMoveMemory").Call(p, uintptr(unsafe.Pointer(&data[0])), uintptr(len(data)*2))
	pGlobalUnlock.Call(h)
	for i := 0; i < 6; i++ {
		if ok, _, _ := pOpenClipboard.Call(hwnd); ok != 0 {
			defer pCloseClipboard.Call()
			if ok, _, _ := user32.NewProc("EmptyClipboard").Call(); ok == 0 {
				return false
			}
			if ok, _, _ := user32.NewProc("SetClipboardData").Call(13, h); ok == 0 {
				return false
			}
			h = 0
			return true
		}
		time.Sleep(25 * time.Millisecond)
	}
	return false
}

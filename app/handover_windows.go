package main

// "Frame blend with Clipper" in Explorer's right-click menu starts Clipper.exe --blend <clip>. A Clipper that's already running gets the
// clip from the new one (WM_COPYDATA) and blurs it right away.

import (
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
	"unsafe"
)

const handover48 = 0xC11B

type copyData48 struct {
	what uintptr
	size uint32
	data uintptr
}

func blendArgs48(args []string) (files []string) {
	on := false
	for _, a := range args {
		if a == "--blend" {
			on = true
		} else if on {
			if p, err := filepath.Abs(a); err == nil {
				files = append(files, p)
			}
		}
	}
	return
}

func handPaths48(hwnd uintptr, files []string) {
	text := append(utf16From(strings.Join(files, "\n")), 0)
	cd := copyData48{handover48, uint32(len(text) * 2), uintptr(unsafe.Pointer(&text[0]))}
	var got uintptr
	user32.NewProc("SendMessageTimeoutW").Call(hwnd, 0x004A, 0, uintptr(unsafe.Pointer(&cd)), 2 /* SMTO_ABORTIFHUNG */, 5000, uintptr(unsafe.Pointer(&got)))
	runtime.KeepAlive(text)
}

func handedPaths48(lp uintptr) (files []string) {
	if lp == 0 {
		return
	}
	var cd copyData48
	pMoveMemory.Call(uintptr(unsafe.Pointer(&cd)), lp, unsafe.Sizeof(cd))
	if cd.what != handover48 || cd.data == 0 || cd.size < 4 || cd.size > 1<<20 {
		return
	}
	text := make([]uint16, cd.size/2)
	pMoveMemory.Call(uintptr(unsafe.Pointer(&text[0])), cd.data, uintptr(len(text)*2))
	for _, p := range strings.Split(syscall.UTF16ToString(text), "\n") {
		if filepath.IsAbs(p) {
			files = append(files, p)
		}
	}
	return
}

package main

import (
	"syscall"
	"unsafe"
)

var (
	ntdll18         = syscall.NewLazyDLL("ntdll.dll")
	ntQueryProc18   = ntdll18.NewProc("NtQueryInformationProcess")
	enumWindows18   = user32.NewProc("EnumWindows")
	getWindowText18 = user32.NewProc("GetWindowTextW") // (another program's: read from Windows, the program isn't asked)
	isVisible18     = user32.NewProc("IsWindowVisible")
	windowRect18    = user32.NewProc("GetWindowRect")
)

// commandLine18: ProcessCommandLineInformation (Windows 8.1 and on): with no more rights than its path takes
func commandLine18(h uintptr) string {
	const info = 60
	var n uint32
	ntQueryProc18.Call(h, info, 0, 0, uintptr(unsafe.Pointer(&n)))
	if n == 0 || n > 1<<20 {
		return ""
	}
	b := make([]uint64, (n+7)/8+1)
	if r, _, _ := ntQueryProc18.Call(h, info, uintptr(unsafe.Pointer(&b[0])), uintptr(n), uintptr(unsafe.Pointer(&n))); r != 0 {
		return ""
	}
	u := (*struct { // UNICODE_STRING, its text right behind it
		Length, Max uint16
		Buffer      *uint16
	})(unsafe.Pointer(&b[0]))
	at, start := uintptr(unsafe.Pointer(u.Buffer)), uintptr(unsafe.Pointer(&b[0]))
	if u.Buffer == nil || at < start || at+uintptr(u.Length) > start+uintptr(len(b)*8) {
		return ""
	}
	return syscall.UTF16ToString(unsafe.Slice(u.Buffer, int(u.Length/2)))
}

type titleAsk18 struct {
	pid   uint32
	area  int64
	title string
}

var titleOf18 titleAsk18 // (the window thread only)
var titleCB18 = syscall.NewCallback(func(hwnd, _ uintptr) uintptr {
	var pid uint32
	windowProcess.Call(hwnd, uintptr(unsafe.Pointer(&pid)))
	if pid != titleOf18.pid {
		return 1
	}
	if v, _, _ := isVisible18.Call(hwnd); v == 0 {
		return 1
	}
	var r [4]int32
	windowRect18.Call(hwnd, uintptr(unsafe.Pointer(&r[0])))
	if a := int64(r[2]-r[0]) * int64(r[3]-r[1]); a > titleOf18.area {
		var b [256]uint16
		if n, _, _ := getWindowText18.Call(hwnd, uintptr(unsafe.Pointer(&b[0])), 256); n > 0 {
			titleOf18.area, titleOf18.title = a, syscall.UTF16ToString(b[:])
		}
	}
	return 1
})

func procFacts18w(pid uint32) (cmd, title string) {
	if h, _, _ := openGame.Call(0x1000, 0, uintptr(pid)); h != 0 { // PROCESS_QUERY_LIMITED_INFORMATION
		cmd = commandLine18(h)
		syscall.CloseHandle(syscall.Handle(h))
	}
	titleOf18 = titleAsk18{pid: pid}
	enumWindows18.Call(titleCB18, 0)
	return cmd, titleOf18.title
}

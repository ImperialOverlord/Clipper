package main

import (
	"errors"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"syscall"
	"time"
	"unicode/utf16"
	"unsafe"
)

func init() {
	findDiscord488 = discordPipes488
	shadowDir488 = func() string {
		var k syscall.Handle
		if syscall.RegOpenKeyEx(syscall.HKEY_CURRENT_USER, u16(`Software\NVIDIA Corporation\Global\ShadowPlay\NVSPCAPS`), 0, syscall.KEY_READ, &k) == nil {
			defer syscall.RegCloseKey(k)
			var b [1024]uint16 // (stored as raw bytes: UTF-16)
			n, typ := uint32(len(b)*2-2), uint32(0)
			if syscall.RegQueryValueEx(k, u16("DefaultPathW"), nil, &typ, (*byte)(unsafe.Pointer(&b[0])), &n) == nil {
				end := 0
				for end < int(n/2) && b[end] != 0 {
					end++
				}
				if p := filepath.Clean(string(utf16.Decode(b[:end]))); filepath.IsAbs(p) {
					return p
				}
			}
		}
		if home, err := os.UserHomeDir(); err == nil && !isDir488(`C:\Videos`) && isDir488(filepath.Join(home, "Videos")) { // (ShadowPlay's own default)
			return filepath.Join(home, "Videos")
		}
		return `C:\Videos`
	}
}

// discordPipes488: the pipe of every Discord that's running, found by name ("discord-ipc-0" and up; other clients may number theirs
// differently). Looking them up opens none of them.
func discordPipes488() (out []func() (discordPipe488, error)) {
	const root = `\\.\pipe\`
	var names []string
	var fd syscall.Win32finddata
	if h, err := syscall.FindFirstFile(u16(root+"*"), &fd); err == nil {
		for ; err == nil; err = syscall.FindNextFile(h, &fd) {
			n := syscall.UTF16ToString(fd.FileName[:])
			if l := strings.ToLower(n); strings.HasPrefix(l, "discord-ipc-") || strings.Contains(l, "discord") && strings.Contains(l, "ipc") {
				names = append(names, n)
			}
		}
		syscall.FindClose(h)
	} else { // (no list to be had: the ten names there are)
		for i := range 10 {
			names = append(names, "discord-ipc-"+itoa(i))
		}
	}
	sort.SliceStable(names, func(i, j int) bool {
		if len(names[i]) != len(names[j]) {
			return len(names[i]) < len(names[j])
		}
		return names[i] < names[j]
	})
	for i, n := range names {
		if i == 0 || n != names[i-1] {
			out = append(out, func() (discordPipe488, error) { return dialPipe488(root + n) })
		}
	}
	return
}

func dialPipe488(name string) (discordPipe488, error) {
	const busy = syscall.Errno(231) // ERROR_PIPE_BUSY: it's there, with somebody else on it (Discord Phoenix takes one at a time)
	for try := 0; ; try++ {
		// overlapped: a read may wait while something is written; and Discord may ask who this is, not act as this user
		h, err := syscall.CreateFile(u16(name), syscall.GENERIC_READ|syscall.GENERIC_WRITE, 0, nil, syscall.OPEN_EXISTING, 0x40000000|0x00110000, 0)
		if err == nil {
			p := &winPipe488{h: h}
			for i := range p.ops {
				ev, _, _ := kernel32.NewProc("CreateEventW").Call(0, 1, 0, 0)
				p.ops[i].ov.HEvent = syscall.Handle(ev)
			}
			return p, nil
		}
		if err != busy || try >= 6 {
			return nil, err
		}
		kernel32.NewProc("WaitNamedPipeW").Call(uintptr(unsafe.Pointer(u16(name))), 1000)
	}
}

type winPipe488 struct {
	h       syscall.Handle
	mu      sync.Mutex
	closed  bool
	running int
	until   time.Time // for writes
	ops     [2]struct {
		ov  syscall.Overlapped
		buf [4096]byte // (Windows writes into it while nobody here is looking: it has to stay where it is)
		n   uint32
	}
}

var (
	pReadFile488   = kernel32.NewProc("ReadFile")
	pWriteFile488  = kernel32.NewProc("WriteFile")
	pOverlapped488 = kernel32.NewProc("GetOverlappedResult")
	pCancelIo488   = kernel32.NewProc("CancelIoEx")
	pResetEvent488 = kernel32.NewProc("ResetEvent")
)

func (p *winPipe488) SetWriteDeadline(t time.Time) error { p.until = t; return nil }

func (p *winPipe488) do(k int, proc *syscall.LazyProc, size int, ms uint32) (int, error) {
	p.mu.Lock()
	if p.closed {
		p.mu.Unlock()
		return 0, os.ErrClosed
	}
	p.running++
	p.mu.Unlock()
	defer func() { p.mu.Lock(); p.running--; p.mu.Unlock() }()
	o := &p.ops[k]
	o.ov = syscall.Overlapped{HEvent: o.ov.HEvent}
	pResetEvent488.Call(uintptr(o.ov.HEvent))
	if ok, _, err := proc.Call(uintptr(p.h), uintptr(unsafe.Pointer(&o.buf[0])), uintptr(size), 0, uintptr(unsafe.Pointer(&o.ov))); ok == 0 && err != syscall.ERROR_IO_PENDING {
		if err == syscall.ERROR_BROKEN_PIPE {
			err = io.EOF
		}
		return 0, err
	}
	if r, _ := syscall.WaitForSingleObject(o.ov.HEvent, ms); r != 0 { // (too long: taken back, and it's really over before anybody uses the buffer again)
		pCancelIo488.Call(uintptr(p.h), uintptr(unsafe.Pointer(&o.ov)))
	}
	if ok, _, err := pOverlapped488.Call(uintptr(p.h), uintptr(unsafe.Pointer(&o.ov)), uintptr(unsafe.Pointer(&o.n)), 1); ok == 0 {
		if err == syscall.ERROR_BROKEN_PIPE {
			err = io.EOF
		}
		return 0, err
	}
	return int(o.n), nil
}

func (p *winPipe488) Read(b []byte) (int, error) {
	if len(b) == 0 {
		return 0, nil
	}
	n, err := p.do(0, pReadFile488, min(len(b), len(p.ops[0].buf)), 0xFFFFFFFF)
	if err == nil && n == 0 {
		err = io.EOF
	}
	return copy(b, p.ops[0].buf[:n]), err
}

func (p *winPipe488) Write(b []byte) (done int, err error) {
	for done < len(b) {
		left := time.Until(p.until)
		if left <= 0 {
			return done, os.ErrDeadlineExceeded
		}
		n := copy(p.ops[1].buf[:], b[done:])
		if n, err = p.do(1, pWriteFile488, n, uint32(left.Milliseconds())+1); err != nil {
			return done, err
		} else if n == 0 {
			return done, errors.New("nothing written")
		}
		done += n
	}
	return
}

func (p *winPipe488) Close() error {
	p.mu.Lock()
	if p.closed {
		p.mu.Unlock()
		return nil
	}
	p.closed = true
	for p.running > 0 { // (a read that's waiting is taken back first)
		p.mu.Unlock()
		pCancelIo488.Call(uintptr(p.h), 0)
		time.Sleep(time.Millisecond)
		p.mu.Lock()
	}
	p.mu.Unlock()
	for i := range p.ops {
		syscall.CloseHandle(p.ops[i].ov.HEvent)
	}
	return syscall.CloseHandle(p.h)
}

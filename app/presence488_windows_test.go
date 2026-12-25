package main

import (
	"strings"
	"syscall"
	"testing"
	"time"
	"unsafe"
)

// a client's pipe the way Windows has it: one connection at a time (as Discord Phoenix), slow to say hello, pings, and its end
func TestDiscordPipe488(t *testing.T) {
	name := "discord-ipc-7" + itoa(int(time.Now().UnixNano()%100000))
	server := func() uintptr {
		h, _, err := kernel32.NewProc("CreateNamedPipeW").Call(uintptr(unsafe.Pointer(u16(`\\.\pipe\`+name))), 3, 0, 1, 65536, 65536, 0, 0)
		if h == ^uintptr(0) {
			t.Fatal(err)
		}
		return h
	}
	h := server()
	defer func(old func() []func() (discordPipe488, error)) { findDiscord488 = old }(findDiscord488)
	mine := func() (d []func() (discordPipe488, error)) { // (only this test's, should there be a real one)
		for _, f := range discordPipes488() {
			d = append(d, f)
		}
		return
	}
	if n := len(mine()); n == 0 {
		t.Fatal("not found by its name")
	}
	connect := kernel32.NewProc("ConnectNamedPipe")
	read := func(h uintptr) (uint32, map[string]any, error) { return discordRead488(rawPipe(h)) }
	first, err := dialPipe488(`\\.\pipe\` + name)
	if err != nil {
		t.Fatal(err)
	}
	connect.Call(h, 0)
	// somebody has it: the second one waits its turn
	got := make(chan error, 1)
	var second discordPipe488
	go func() {
		var err error
		second, err = dialPipe488(`\\.\pipe\` + name)
		got <- err
	}()
	select {
	case err := <-got:
		t.Fatal("two at once", err)
	case <-time.After(700 * time.Millisecond):
	}
	// a read that waits ends with Close, and the pipe is free again
	over := make(chan error, 1)
	go func() { _, err := first.Read(make([]byte, 8)); over <- err }()
	time.Sleep(50 * time.Millisecond)
	at := time.Now()
	first.Close()
	if <-over; time.Since(at) > time.Second {
		t.Fatal("Close waited for a read")
	}
	kernel32.NewProc("DisconnectNamedPipe").Call(h)
	connect.Call(h, 0)
	select {
	case err := <-got:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("never its turn")
	}
	times := presenceTimes488{time.Second, time.Hour, time.Millisecond, 5 * time.Second, time.Second, time.Second}
	said := make(chan string, 20)
	go func() {
		op, m, err := read(h)
		if err != nil || op != 0 || m["client_id"] != "42" {
			said <- "bad hello"
			return
		}
		time.Sleep(1200 * time.Millisecond) // (its half minute, shorter)
		discordWrite488(rawPipe(h), 1, map[string]any{"cmd": "DISPATCH", "evt": "READY"})
		discordWrite488(rawPipe(h), 3, map[string]any{"n": 1})
		for {
			op, m, err := read(h)
			if err != nil {
				said <- "gone"
				return
			}
			if op == 4 {
				said <- "pong"
				continue
			}
			said <- m["args"].(map[string]any)["activity"].(map[string]any)["details"].(string) // (it never answers these)
			if len(m["nonce"].(string)) > 0 && op == 1 && strings.Contains(m["nonce"].(string), "-2") {
				syscall.CloseHandle(syscall.Handle(h)) // Discord is closed
				said <- "closed"
				return
			}
		}
	}()
	d, err := meet488(second, "42", times)
	if err != nil {
		t.Fatal(err)
	}
	for i, want := range []string{"pong", "Clipping A with Clipper", "Clipping B with Clipper", "closed"} {
		if i == 1 || i == 2 {
			if err := d.tell([]string{"", "Clipping A with Clipper", "Clipping B with Clipper"}[i], 1); err != nil && i == 1 {
				t.Fatal(err)
			}
		}
		select {
		case s := <-said:
			if s != want {
				t.Fatal(s, want)
			}
		case <-time.After(5 * time.Second):
			t.Fatal("never: ", want)
		}
	}
	for end := time.After(3 * time.Second); ; { // its end is known at once, without asking
		select {
		case _, ok := <-d.frames:
			if ok {
				continue
			}
			d.c.Close()
			return
		case <-end:
			t.Fatal("nobody noticed that Discord closed")
		}
	}
}

type rawPipe uintptr

func (p rawPipe) Read(b []byte) (int, error) {
	var n uint32
	err := syscall.ReadFile(syscall.Handle(p), b, &n, nil)
	return int(n), err
}
func (p rawPipe) Write(b []byte) (int, error) {
	var n uint32
	err := syscall.WriteFile(syscall.Handle(p), b, &n, nil)
	return int(n), err
}

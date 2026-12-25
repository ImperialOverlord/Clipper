package main

import (
	"testing"
	"time"
)

func TestGate48(t *testing.T) {
	g := &gate{}
	g.wait() // open to begin with
	g.set(false)
	got := make(chan int, 3)
	for range 3 {
		go func() { g.wait(); got <- 1 }()
	}
	select {
	case <-got:
		t.Fatal("a shut gate let one through")
	case <-time.After(30 * time.Millisecond):
	}
	g.set(false) // (shut twice: the same)
	g.set(true)
	for range 3 {
		select {
		case <-got:
		case <-time.After(time.Second):
			t.Fatal("an open gate holds one back")
		}
	}
	g.set(true)
	g.wait()
}

// the way to rest and back: 12 s of nothing, the engine agrees, and the loop may sleep; anything going on holds it off
func TestRest48(t *testing.T) {
	e := newEngine(nil)
	u := &UI{eng: e}
	e.setHidden(true)
	left := jobs48.Swap(0) // (other tests' jobs)
	defer func() { jobs48.Add(left) }()
	defer webNeeded48.Store(webNeeded48.Swap(false))
	looking := make(chan int)
	defer close(looking)
	look48("test", func() { <-looking }) // (a look at which games run, every few seconds: no reason to stay up)
	calls := 0
	defer func(old func(bool)) { restRuntime48 = old }(restRuntime48)
	restRuntime48 = func(on bool) { calls++ }
	at := time.Now()
	tick := func(quiet bool, after time.Duration) bool { at = at.Add(after); return u.restTick(quiet, at) }
	if tick(true, 0) || tick(true, 5*time.Second) || len(e.out) != 0 {
		t.Fatal("rests too soon")
	}
	tick(false, 6*time.Second) // the tray's menu is open
	if tick(true, 8*time.Second); len(e.out) != 0 {
		t.Fatal("the menu didn't count")
	}
	e.st.misc.Clip = 1
	if tick(true, 60*time.Second); len(e.out) != 0 {
		t.Fatal("rests with the buffer on")
	}
	e.st.misc.Clip = 0
	tick(true, 13*time.Second)
	if len(e.out) != 1 || <-e.out != "rest\n" || e.rest.Load() != asked48 {
		t.Fatal("not asked")
	}
	if tick(true, time.Second); len(e.out) != 0 {
		t.Fatal("asked twice")
	}
	e.rest.Store(resting48) // the engine agreed
	if tick(true, time.Second) || calls != 1 {
		t.Fatal("asleep before the memory went back")
	}
	if !tick(true, 2*time.Second) || calls != 2 || !tick(true, time.Hour) || calls != 2 {
		t.Fatalf("doesn't sleep (%d)", calls)
	}
	if tick(false, time.Second) || tick(true, time.Second) || !tick(true, 2*time.Second) || calls != 3 {
		t.Fatalf("the menu's memory isn't given back (%d)", calls)
	}
	for _, line := range []string{"ping\n", "trim\n", "capview\t0\n", "profile\tC:\\\\x\t60\n"} {
		if !housekeeping48(line) {
			t.Fatal("would wake the engine: ", line)
		}
	}
	if housekeeping48("click\t121\n") || housekeeping48("blend\tC:\\\\a.mkv\n") {
		t.Fatal("lost while resting")
	}
	u.awakeTick()
	if e.resting() || calls != 4 {
		t.Fatal("doesn't wake")
	}
}

func TestJobs48(t *testing.T) {
	left := jobs48.Load()
	done := make(chan int)
	job48("test", func() { defer close(done); panic("nothing to worry about") })
	<-done
	for i := 0; jobs48.Load() > left && i < 100; i++ {
		time.Sleep(time.Millisecond)
	}
	if jobs48.Load() > left {
		t.Fatal("a failed job still counts")
	}
}

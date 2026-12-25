package main

// Goroutines that can't take Clipper down: a panic in one is written to app.log and ends that job alone.

import (
	"log"
	"runtime/debug"
	"sync/atomic"
	"time"
)

var jobs48 atomic.Int32 // jobs under way (Clipper doesn't rest meanwhile: rest48.go)

func caught48(what string) {
	if r := recover(); r != nil {
		log.Printf("%s: %v\n%s", what, r, debug.Stack())
	}
}

// job48: work with an end, on a goroutine of its own
func job48(what string, f func()) {
	jobs48.Add(1)
	go func() {
		defer jobs48.Add(-1)
		defer caught48(what)
		f()
	}()
}

// look48: the same for a look round that comes again every few seconds (which games run): it doesn't keep Clipper from resting
func look48(what string, f func()) {
	go func() {
		defer caught48(what)
		f()
	}()
}

// loop48: work that goes on as long as Clipper does. Should it ever fail it starts over, a second later
func loop48(what string, f func()) {
	go func() {
		for {
			if func() (done bool) { defer caught48(what); f(); return true }() {
				return
			}
			time.Sleep(time.Second)
		}
	}()
}

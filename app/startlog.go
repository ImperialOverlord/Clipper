package main

// How long a start takes, one line of it in app.log: from the double-click (when Windows made the process) to the window, its first
// picture, the engine and the moment everything in the window can be used.

import (
	"log"
	"strconv"
	"strings"
	"sync"
	"time"
)

var starting struct {
	mu   sync.Mutex
	from time.Time // zero: not told, or written already
	line []string
}

func startMark(what string) {
	s := &starting
	s.mu.Lock()
	defer s.mu.Unlock()
	if !s.from.IsZero() {
		s.line = append(s.line, what+" "+strconv.FormatInt(time.Since(s.from).Milliseconds(), 10))
	}
}

// startDone: usable; the line is written, once
func startDone() {
	startMark("usable")
	s := &starting
	s.mu.Lock()
	defer s.mu.Unlock()
	if !s.from.IsZero() {
		log.Print("start (ms from the double-click): ", strings.Join(s.line, ", "))
		s.from, s.line = time.Time{}, nil
	}
}
func startPending() bool {
	starting.mu.Lock()
	defer starting.mu.Unlock()
	return !starting.from.IsZero()
}

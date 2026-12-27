package main

import (
	"syscall"
	"time"
)

// startClock: from when Windows made this process
func startClock() {
	var c, e, k, u syscall.Filetime
	h, err := syscall.GetCurrentProcess()
	if err == nil && syscall.GetProcessTimes(h, &c, &e, &k, &u) == nil {
		if t := time.Unix(0, c.Nanoseconds()); time.Since(t) >= 0 && time.Since(t) < 5*time.Minute {
			starting.from = t
			return
		}
	}
	starting.from = time.Now()
}

//go:build !windows

package main

import "sync/atomic"

var updBusy atomic.Bool

func updMsg() string    { return "" }
func checkUpdate(u *UI) {}

func startupUpdateCheck(u *UI) {}

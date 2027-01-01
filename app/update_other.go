//go:build !windows

package main

import (
	"os"
	"sync/atomic"
)

var updBusy atomic.Bool

func updMsg() string    { return "" }
func checkUpdate(u *UI) {}

func startupUpdateCheck(u *UI) {}

func downloads18() string { return os.TempDir() }

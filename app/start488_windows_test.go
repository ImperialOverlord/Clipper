package main

import (
	"path/filepath"
	"testing"
)

// Saved live overlays come back at start with Show screen left off.
func TestScreenOffAtStart(t *testing.T) {
	u, c := fixture36(t)
	t.Setenv("APPDATA", t.TempDir())
	defer func() { history48.Lock(); history48.live = nil; history48.Unlock() }()
	if err := remember487([]layer48{{Path: filepath.Join(t.TempDir(), "a.png"), X: .1, Y: .1, W: .3}}); err != nil {
		t.Fatal(err)
	}
	if err := restoreLive487(u); err != nil {
		t.Fatal(err)
	}
	history48.Lock()
	n := len(history48.live)
	history48.Unlock()
	if n != 1 || u.ui.capOn {
		t.Fatal("overlays", n, "Show screen", u.ui.capOn)
	}
	u.page = pageHome
	for i := 0; i < 10; i++ {
		u.frame(c, .016)
	}
	if len(u.ui.layers.Layers) != 1 || u.ui.capOn {
		t.Fatal("not under Layers with the screen off")
	}
}

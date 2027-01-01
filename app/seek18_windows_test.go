package main

import (
	"context"
	"math"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// The Library's viewer: a click on its timeline puts the playhead exactly there - between keyframes, while it plays and while it stands still,
// outside the trim too - asks the engine for that very picture at once, and playing goes on from there without a step back.
func TestLibrarySeek18(t *testing.T) {
	u, _ := fixture36(t)
	c := newCanvas(1900, 1000, make([]byte, 1900*1000*4))
	path := filepath.Join(t.TempDir(), "clip.mp4")
	if out, err := tool48(context.Background(), "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=320x180:r=60:d=8",
		"-c:v", "libx264", "-g", "240", "-pix_fmt", "yuv420p", path).CombinedOutput(); err != nil {
		t.Skip(err, string(out))
	}
	u.page = pageLibrary
	a := u.ui
	a.openWatch(path)
	v := &a.watch
	var sent string
	run := func(d time.Duration, done func() bool) bool {
		for end := time.Now().Add(d); time.Now().Before(end); time.Sleep(5 * time.Millisecond) {
			u.frame(c, .016)
			for len(u.eng.out) > 0 {
				sent += <-u.eng.out
			}
			if done != nil && done() {
				return true
			}
		}
		return done == nil
	}
	has := func() bool { v.run.mu.Lock(); defer v.run.mu.Unlock(); return v.run.frame.W > 0 }
	if !run(20*time.Second, func() bool { return v.duration > 7 && has() }) {
		t.Fatal("no picture")
	}
	click := func(at float64) {
		t.Helper()
		var bar rect
		for _, h := range u.prevHits {
			if h.id == "watch:seek" {
				bar = h.r
			}
		}
		sent = ""
		play := !v.paused
		x := bar.x + bar.w*at/v.duration
		u.events = []event{{k: evDown, x: x, y: bar.cy()}}
		run(1, nil)
		u.frame(c, .016)
		for len(u.eng.out) > 0 {
			sent += <-u.eng.out
		}
		if math.Abs(v.pos-at) > 1e-6 || !strings.Contains(sent, cmdLine("peek", path, fmtF(v.pos, 4))) {
			t.Fatal("pressed at", at, "is at", v.pos, sent)
		}
		u.events = []event{{k: evUp, x: x, y: bar.cy()}}
		u.frame(c, .016)
		if v.paused == play || math.Abs(v.pos-at) > 1e-6 {
			t.Fatal("let go:", v.paused, v.pos)
		}
		last := v.pos
		ok := run(20*time.Second, func() bool {
			if v.pos < last-1e-9 {
				t.Fatal("stepped back from", last, "to", v.pos)
			}
			if !has() && v.pos != last {
				t.Fatal("moved before the picture was there", last, v.pos)
			}
			last = v.pos
			return has() && (!play || v.pos > at+.1)
		})
		if !ok || !play && v.pos != at {
			t.Fatal("after it", v.pos, ok)
		}
	}
	click(2.9) // (its keyframes are at 0 and 4 s)
	if v.paused {
		a.toggleWatch()
	}
	click(1.37)
	a.pauseWatch()
	click(5.21)
	v.hi = 3
	click(6.4)
	a.closeWatch()
}

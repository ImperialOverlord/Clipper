package main

import (
	"context"
	"os"
	"strings"
	"testing"
	"time"
)

// The media tools come out of the program whole, run, and are read through once only - until one of them changes.
func TestMediaTools17(t *testing.T) {
	t.Setenv("LOCALAPPDATA", t.TempDir())
	toolPaths48 = map[string]string{}
	defer func() { toolPaths48 = map[string]string{} }()
	for _, n := range []string{"ffprobe", "ffmpeg"} {
		at := time.Now()
		if _, err := extract48(n); err != nil {
			t.Fatal(err)
		}
		t.Log(n, time.Since(at))
		if b, err := tool48(context.Background(), n, "-version").Output(); err != nil || !strings.Contains(string(b), "9.1") {
			t.Fatal(n, err, string(b))
		}
		toolPaths48 = map[string]string{}
		at = time.Now()
		if !toolValid48(n) || time.Since(at) > 50*time.Millisecond {
			t.Error(n, "was read through again")
		}
	}
	p := toolPath48("ffprobe")
	b, _ := os.ReadFile(p)
	b[5000]++
	os.WriteFile(p, b, 0o600)
	if toolValid48("ffprobe") {
		t.Error("a changed tool was taken for the right one")
	}
	if _, err := extract48("ffprobe"); err != nil || !toolValid48("ffprobe") {
		t.Error("not mended:", err)
	}
}

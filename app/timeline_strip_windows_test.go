package main

import (
	"context"
	"os"
	"path/filepath"
	"testing"
)

// The filmstrip has a picture in every place, also when the clip's last keyframe is well before its end
func TestStripWhole18(t *testing.T) {
	t.Setenv("LOCALAPPDATA", t.TempDir())
	path := filepath.Join(t.TempDir(), "clip.mp4")
	cmd := tool48(context.Background(), "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc=size=320x180:rate=30:duration=5", "-c:v", "libx264", "-g", "60", "-pix_fmt", "yuv420p", path)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Skip("no test clip: ", err, string(out))
	}
	if _, err := os.Stat(path); err != nil {
		t.Fatal(err)
	}
	for range 2 { // (and out of its cache)
		var s strip482
		s.load(context.Background(), path, 5, func() {})
		for i := range s.pix {
			if f := s.pix[i].Load(); f == nil || len(f.Pix) != 128*72*4 {
				t.Fatal("nothing at ", i)
			}
		}
	}
}

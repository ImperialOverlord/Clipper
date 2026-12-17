package main

import (
	"bytes"
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestSequence487(t *testing.T) {
	if os.Getenv("CLIPPER_BROWSER_TEST") == "" {
		t.Skip("media tools")
	}
	dir := filepath.Join(t.TempDir(), "Sam's queue")
	os.MkdirAll(dir, 0700)
	ctx, cancel := context.WithTimeout(context.Background(), 40*time.Second)
	defer cancel()
	clip := func(name, size string, audio bool) string {
		p := filepath.Join(dir, name+".mp4")
		args := []string{"-v", "error", "-f", "lavfi", "-i", "color=" + name + ":s=" + size + ":d=0.5:r=30"}
		if audio {
			args = append(args, "-f", "lavfi", "-i", "sine=d=0.5", "-c:a", "aac")
		}
		if b, e := tool48(ctx, "ffmpeg", append(args, "-c:v", "libx264", p)...).CombinedOutput(); e != nil {
			t.Fatal(e, string(b))
		}
		return p
	}
	red, blue, green := clip("red", "320x180", true), clip("blue", "320x180", true), clip("green", "160x120", false)
	for i, files := range [][]string{{red, blue}, {green, blue}, {red, blue, green}} {
		list := filepath.Join(dir, "batch")
		out := filepath.Join(dir, itoa(i)+".mkv")
		os.WriteFile(list, []byte(strings.Join(files, "\n")+"\n"), 0600)
		if err := sequence487(ctx, list, out); err != nil {
			t.Fatal(i, err)
		}
		p, e := inspect487(ctx, out)
		if e != nil || p.frames != 15*len(files) || p.audio != 1 {
			t.Fatal(i, e, p.frames, p.audio)
		}
		pixels, e := tool48(ctx, "ffmpeg", "-v", "error", "-i", out, "-an", "-vf", "scale=1:1", "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1").Output()
		if e != nil || len(pixels) < p.frames*3 || pixels[20*3+2] < 180 || files[0] == red && pixels[0] < 180 {
			t.Fatal("order", i, e)
		}
	}
}
func TestLive487(t *testing.T) {
	u, _ := fixture36(t)
	path := filepath.Join(t.TempDir(), "overlay.png")
	live := []layer48{{W: .35, X: .2, Y: .3, Path: path}}
	if err := remember487(live); err != nil {
		t.Fatal(err)
	}
	if e := restoreLive487(u); e != nil {
		t.Fatal(e)
	}
	defer func() { history48.Lock(); history48.live = nil; history48.past = nil; history48.Unlock() }()
	var s sceneEditor
	s.load(u, "")
	if len(s.Layers) != 1 || s.Layers[0].Path != path || s.Layers[0].W != .35 || s.Layers[0].From <= 0 {
		t.Fatal("missing layout")
	}
	enqueue, drain := u.eng.sceneWriter487()
	for i := 0; i < 4; i++ {
		b, _ := json.Marshal(map[string]any{"savedScene": itoa(i), "first": int64((now48() - 2) * freq48), "last": int64((now48() + 1) * freq48)})
		enqueue(b)
		clear(b)
	}
	drain()
	for i := 0; i < 4; i++ {
		b, e := os.ReadFile(sceneFile48(itoa(i)))
		if e != nil || !bytes.Contains(b, []byte("overlay.png")) {
			t.Fatal("lost scene", i, e)
		}
	}
	if err := remember487(nil); err != nil {
		t.Fatal(err)
	}
	if _, e := os.Stat(liveFile487()); !os.IsNotExist(e) {
		t.Fatal("removed layout returned")
	}
}

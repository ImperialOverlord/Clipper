package main

import (
	"context"
	"image"
	"image/png"
	"math"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// The Clips page's open clip in the Library's player: play, pause, Q / E, zoom, speeds, the timeline and its trim handles.
func TestClips488(t *testing.T) {
	if os.Getenv("CLIPPER_VIEW_TEST") == "" {
		t.Skip("local opt-in")
	}
	u, c := fixture36(t)
	if os.Getenv("CLIPPER_SMALL") != "" {
		c = newCanvas(1000, 680, make([]byte, 1000*680*4))
	} else {
		c = newCanvas(1900, 1000, make([]byte, 1900*1000*4))
	}
	if th := os.Getenv("CLIPPER_THEME"); th != "" {
		u.switchTheme(th)
		u.wipe = nil
	}
	path := filepath.Join(t.TempDir(), "clip.mkv")
	if out, err := tool48(context.Background(), "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=640x360:r=60:d=6", "-f", "lavfi", "-i", "sine=f=440:d=6",
		"-c:v", "libx264", "-qp", "12", "-g", "120", "-pix_fmt", "yuv420p", "-c:a", "aac", path).CombinedOutput(); err != nil {
		t.Fatal(err, string(out))
	}
	u.page = pageClips
	u.set.InlineLive = "no"
	st := u.eng.st
	st.ed = EdState{A: 1, ID: 1, Path: path, Dur: 6, R: 60, FPS: 60, Pos: 60, N: 360, In: -1, Out: -1, Tr: []Track{{N: 2, Name: "Game", Gain: 40, Dc: 1}}}
	for _, id := range []int{IDE_IN, IDE_PREVIEW, IDE_BLUR, IDE_QUEUE, IDE_TRIMONLY} {
		st.ctl[id] = Ctl{I: id, E: 1, V: 1, T: "x"}
	}
	a := u.ui
	v := &a.watch
	var sent string
	run := func(d time.Duration, done func() bool) bool {
		for end := time.Now().Add(d); time.Now().Before(end); time.Sleep(8 * time.Millisecond) {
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
	has := func(f ...string) bool { return strings.Contains(sent, cmdLine(f...)) }
	shot := func(name string) {
		if dir := os.Getenv("CLIPPER_SHOT"); dir != "" {
			u.full = true
			u.frame(c, .016)
			img := image.NewRGBA(image.Rect(0, 0, c.W, c.H))
			for i := 0; i < c.W*c.H; i++ {
				img.Pix[4*i], img.Pix[4*i+1], img.Pix[4*i+2], img.Pix[4*i+3] = c.Pix[4*i+2], c.Pix[4*i+1], c.Pix[4*i], 255
			}
			f, _ := os.Create(filepath.Join(dir, name+".png"))
			png.Encode(f, img)
			f.Close()
		}
	}
	frame := func() (Frame, float64) { v.run.mu.Lock(); defer v.run.mu.Unlock(); return v.run.frame, v.run.pos }
	key := func(vk uintptr) { a.key(event{k: evKey, vk: vk}) }
	// it opens standing still where the engine is
	if !run(20*time.Second, func() bool { f, _ := frame(); return f.W > 0 }) {
		t.Fatal("no picture", v.run.err)
	}
	if !v.paused || math.Abs(v.pos-1) > 1e-9 || !v.clips {
		t.Fatal("opened at", v.pos, v.paused)
	}
	run(50*time.Millisecond, nil)
	if !has("edext", "1") {
		t.Fatal("engine not told", sent)
	}
	if g := v.levels.gain[0].Load(); g != 40 {
		t.Error("track level", g)
	}
	shot("clips")
	// Space: plays from this very frame and pauses on the one it shows
	key(0x20)
	if v.paused || !run(5*time.Second, func() bool { f, p := frame(); return f.W > 0 && p >= 1.3 }) {
		t.Fatal("doesn't play")
	}
	key(0x20)
	f0, p0 := frame()
	at := v.pos
	run(300*time.Millisecond, nil)
	if f, p := frame(); f.Seq != f0.Seq || p != p0 || !v.paused || v.pos != at || math.Abs(at-p0) > 1e-9 {
		t.Fatal("moved after the pause", at, v.pos, p0, p, f0.Seq, f.Seq)
	}
	// Q and E: exactly one frame; the engine follows
	settle := func() {
		if !run(15*time.Second, func() bool { return !v.stepping }) {
			t.Fatal("no frame")
		}
	}
	n := frameOf488(v.pos, 60)
	sent = ""
	for _, k := range "EEEQ" {
		key(uintptr(k))
		settle()
	}
	if g := math.Round(v.pos * 60); g != float64(n+2) {
		t.Fatal("stepped to", g, "from", n)
	}
	run(200*time.Millisecond, nil)
	if !has("edpos", fmtF(v.pos, 6)) {
		t.Error("position not told", sent)
	}
	// speeds: the same everywhere
	key(0xDD)
	if v.speed != 1.5 || a.clipSpeed() != 1.5 {
		t.Error("speed", v.speed)
	}
	key(0xDB)
	// zoom
	u.events = append(u.events, event{k: evWheel, x: v.view.cx(), y: v.view.cy(), d: 3})
	run(500*time.Millisecond, nil)
	if math.Abs(v.zoom.level()-math.Pow(1.25, 3)) > .01 {
		t.Error("zoom", v.zoom.level())
	}
	shot("zoomed")
	// the timeline: dragged, the engine shows the way; let go, the player is there
	var tl rect
	hit := func(id string) rect {
		for _, h := range u.prevHits {
			if h.id == id {
				return h.r
			}
		}
		t.Fatal("no", id)
		return rect{}
	}
	tl = hit("timeline")
	sent = ""
	u.events = []event{{k: evDown, x: tl.x + tl.w*.5, y: tl.cy()}}
	run(30*time.Millisecond, nil)
	if !has("edext", "0") || !strings.Contains(sent, "seek\t3") {
		t.Fatal("drag", sent)
	}
	u.eng.putFrame(0, &Frame{Seq: 9, W: 64, H: 36, Pix: make([]byte, 64*36*4)})
	u.events = []event{{k: evUp, x: tl.x + tl.w*.5, y: tl.cy()}}
	if !run(10*time.Second, func() bool { f, _ := frame(); return !a.seekHeld && f.W > 0 && a.clipPlay.ext }) {
		t.Fatal("not taken back")
	}
	if math.Abs(v.pos-3) > .001 || !v.paused {
		t.Fatal("dropped at", v.pos)
	}
	// a trim handle
	e := hit("timeline:edge0")
	sent = ""
	u.events = []event{{k: evDown, x: e.cx(), y: e.cy()}}
	run(20*time.Millisecond, nil)
	u.events = []event{{k: evMove, x: tl.x + tl.w*.25, y: e.cy()}}
	run(20*time.Millisecond, nil)
	u.events = []event{{k: evUp, x: tl.x + tl.w*.25, y: e.cy()}}
	run(60*time.Millisecond, nil)
	if !has("ed43", "state", "1", "1500000", "-1000000", "2:40") {
		t.Fatal("trim", sent)
	}
	if v.lo != 1.5 || v.hi != 6 {
		t.Error("kept", v.lo, v.hi)
	}
	st.ed.In = 1.5
	// O: ends with this frame
	run(800*time.Millisecond, nil)
	sent = ""
	a.clipDo("seek", 4, st.ed)
	run(300*time.Millisecond, nil)
	key('O')
	run(20*time.Millisecond, nil)
	if !has("ed43", "state", "1", "1500000", itoa(int(math.Round((4+1./60)*1e6))), "2:40") {
		t.Fatal("trim end", sent)
	}
	st.ed.Out = 4 + 1./60
	shot("trimmed")
	// the blur preview: the engine's two views, zoomed as one; then the player again
	key('P')
	run(50*time.Millisecond, nil)
	if !has("preview") || !has("edext", "0") || v.path != "" {
		t.Fatal("preview", sent, v.path)
	}
	u.eng.putFrame(1, &Frame{Seq: 3, W: 64, H: 36, Pix: make([]byte, 64*36*4)})
	run(5*time.Second, func() bool { return a.pairView[1].w > 0 })
	b := a.pairView[1]
	u.events = []event{{k: evWheel, x: b.cx(), y: b.cy(), d: 2}}
	run(400*time.Millisecond, nil)
	if a.pairZoom.level() < 1.5 {
		t.Error("preview zoom", a.pairZoom.level(), b, a.pairView, a.watch.clips, u.dialog != nil, a.pairZoom.target)
	}
	shot("preview")
	a.preview = false
	if !run(10*time.Second, func() bool { return v.clips && a.clipPlay.ext }) {
		t.Fatal("player not back")
	}
	u.page = pageRecording
	run(30*time.Millisecond, nil)
	if v.path != "" {
		t.Error("left open")
	}
}

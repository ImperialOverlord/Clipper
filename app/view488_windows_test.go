package main

import (
	"context"
	"image"
	"image/png"
	"math"
	"os"
	"path/filepath"
	"testing"
	"time"
)

// The viewer on a real clip (CLIPPER_VIEW_TEST=1: needs FFmpeg): teal bars gone, Q / E exactly one frame each, speed changes
// at once without a jump, zoom into the spot under the pointer. CLIPPER_SHOT: a folder for pictures of it.
func TestView488(t *testing.T) {
	if os.Getenv("CLIPPER_VIEW_TEST") == "" {
		t.Skip("local opt-in")
	}
	u, c := fixture36(t)
	if os.Getenv("CLIPPER_SMALL") != "" { // a small window: the speeds fold into a menu
		c = newCanvas(900, 640, make([]byte, 900*640*4))
	}
	path := filepath.Join(t.TempDir(), "clip.mkv")
	out, err := tool48(context.Background(), "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=640x360:r=60:d=6", "-f", "lavfi", "-i", "sine=f=440:d=6",
		"-f", "lavfi", "-i", "color=white:s=10x20:r=60:d=6", "-filter_complex", "[0:v]drawbox=x=0:y=0:w=48:h=ih:color=0x107F7F:t=fill,drawbox=x=592:y=0:w=48:h=ih:color=0x107F7F:t=fill[a];[a][2:v]overlay=x='100+mod(n\\,40)*10':y=170:format=rgb,scale=out_color_matrix=bt709,format=yuv420p[v]", "-map", "[v]", "-map", "1:a",
		"-c:v", "libx264", "-qp", "12", "-g", "60", "-c:a", "aac", path).CombinedOutput()
	if err != nil {
		t.Fatal(err, string(out))
	}
	if th := os.Getenv("CLIPPER_THEME"); th != "" {
		u.switchTheme(th)
	}
	u.page = pageLibrary
	u.eng.st.lib.Items = []LibItem{{P: path, X: 1, Sel: 1}}
	a := u.ui
	a.openWatch(path)
	v := &a.watch
	run := func(d time.Duration, done func() bool) bool {
		for end := time.Now().Add(d); time.Now().Before(end); time.Sleep(8 * time.Millisecond) {
			u.frame(c, .016)
			if done != nil && done() {
				return true
			}
		}
		return done == nil
	}
	shot := func(name string) {
		dir := os.Getenv("CLIPPER_SHOT")
		if dir == "" {
			return
		}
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
	if !run(20*time.Second, func() bool { return v.pos > .5 }) {
		t.Fatal("didn't play", v.pos, v.run.err)
	}
	if !v.bars.teal || v.bars.l < 48 || v.bars.l > 52 || v.bars.r != v.bars.l {
		t.Fatal("bars", v.bars)
	}
	if r := v.view.w / v.view.h; math.Abs(r-float64(640-v.bars.l-v.bars.r)/360) > .01 {
		t.Fatal("view shape", r)
	}
	run(500*time.Millisecond, nil)
	shot("play")
	key := func(vk uintptr) { a.key(event{k: evKey, vk: vk}) }
	// the white box says which frame is shown: x = 100 + 10 * (n mod 40)
	first := 0
	read := func(f Frame) int {
		for n := 0; n < 40; n++ {
			if x := 105 + 10*n; f.Pix[180*f.W+x] > 228 && f.Pix[175*f.W+x] > 228 && f.Pix[185*f.W+x] > 228 {
				return (n - first + 40) % 40
			}
		}
		return -1
	}
	if raw, _ := tool48(context.Background(), "ffmpeg", "-v", "error", "-i", path, "-frames:v", "1", "-pix_fmt", "nv12", "-f", "rawvideo", "pipe:1").Output(); len(raw) == 640*360*3/2 {
		first = read(Frame{W: 640, H: 360, Pix: raw}) // (the overlay filter's own count of the first frame)
	}
	shown := func() int {
		v.run.mu.Lock()
		defer v.run.mu.Unlock()
		return read(v.run.frame)
	}
	// 2x and 0.25x: the position carries on from where it was, at the new rate
	for _, sp := range []float64{2, .25, 1} {
		p0 := v.run.clk.at(time.Now())
		a.watchSpeed(sp)
		if d := v.run.clk.at(time.Now()) - p0; d < 0 || d > .1 {
			t.Fatal("jump", sp, d)
		}
		t0, m0 := time.Now(), v.run.clk.at(time.Now())
		run(400*time.Millisecond, nil)
		el := time.Since(t0).Seconds()
		if d := v.pos - m0; math.Abs(d-el*sp) > .12 {
			t.Error("speed", sp, "moved", d, "in", el)
		}
	}
	// E while playing: pauses, one frame on
	v.run.mu.Lock()
	v.pos = v.run.pos
	v.run.mu.Unlock()
	key('E')
	if !v.paused {
		t.Fatal("E didn't pause")
	}
	settle := func() {
		if !run(15*time.Second, func() bool { return !v.stepping }) {
			t.Fatal("no frame")
		}
	}
	settle()
	at := shown()
	if want := frameOf488(v.pos, 60) % 40; at != want {
		t.Fatal("shows", at, "at", v.pos, "want", want)
	}
	t0 := time.Now()
	for i := 1; i <= 45; i++ {
		key('E')
		settle()
		if g := shown(); g != (at+i)%40 {
			t.Fatal("forward", i, g, "from", at)
		}
	}
	fwd := time.Since(t0)
	t0 = time.Now()
	for i := 1; i <= 70; i++ {
		key('Q')
		settle()
		if g := shown(); g != ((at+45-i)%40+40)%40 {
			t.Fatal("back", i, g, "from", at)
		}
	}
	t.Logf("45 forward %v, 70 back %v", fwd, time.Since(t0))
	// playing again starts on that very frame
	at = shown()
	a.toggleWatch()
	if !run(10*time.Second, func() bool { v.run.mu.Lock(); defer v.run.mu.Unlock(); return v.run.frame.W > 0 }) {
		t.Fatal("didn't resume")
	}
	if g := shown(); (g-at+40)%40 > 6 { // (a busy machine sees it a few pictures late)
		t.Error("resumed at", g, "from", at)
	}
	a.toggleWatch()
	// zoom: what's under the pointer stays there
	mx, my := v.view.x+v.view.w*.25, v.view.y+v.view.h*.6
	spot := func() (float64, float64) {
		q := part488(v.bars, &v.zoom, 640, 360)
		return q.x + q.w*.25, q.y + q.h*.6
	}
	x0, y0 := spot()
	for i := 0; i < 5; i++ {
		u.events = append(u.events, event{k: evWheel, x: mx, y: my, d: 1})
		u.frame(c, .016)
		if x, y := spot(); math.Hypot(x-x0, y-y0) > 1e-6 {
			t.Fatal("the spot moved", x-x0, y-y0)
		}
	}
	run(500*time.Millisecond, nil)
	if x, y := spot(); math.Hypot(x-x0, y-y0) > 1e-6 || math.Abs(v.zoom.z-math.Pow(1.25, 5)) > .01 {
		t.Fatal("zoom", v.zoom.z, x-x0, y-y0)
	}
	shot("zoom")
	was := v.paused
	u.events = []event{{k: evDown, x: mx, y: my}, {k: evMove, x: mx + 60, y: my + 10}}
	u.frame(c, .016)
	u.frame(c, .016)
	x1, _ := spot()
	u.events = []event{{k: evUp, x: mx + 60, y: my + 10}}
	u.frame(c, .016)
	if x1 >= x0 || v.paused != was {
		t.Fatal("drag", x0, x1, v.paused)
	}
	for i := 0; i < 12; i++ {
		u.events = append(u.events, event{k: evWheel, x: mx, y: my, d: -1})
	}
	run(600*time.Millisecond, nil)
	if q := part488(v.bars, &v.zoom, 640, 360); v.zoom.level() != 1 || math.Abs(q.x*640-float64(v.bars.l)) > 1e-6 {
		t.Fatal("zoomed out", v.zoom, q)
	}
	// an export: no teal, at the master volume
	res, err := exportTrim488(context.Background(), path, 1, 2, func(int) {}, 0, 0, 150, v.bars.filter(), trim18{}, 100)
	if err != nil {
		t.Fatal(err)
	}
	raw, _ := tool48(context.Background(), "ffmpeg", "-v", "error", "-i", res, "-frames:v", "1", "-pix_fmt", "nv12", "-f", "rawvideo", "pipe:1").Output()
	if len(raw) != 640*360*3/2 || !barAt488(raw, 640, 360, 10, 100, false) || findBars488(raw, 640, 360).teal {
		t.Fatal("export bars", len(raw))
	}
	a.closeWatch()
}

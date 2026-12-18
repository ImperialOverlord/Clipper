package main

import (
	"bytes"
	"context"
	"encoding/json"
	"image"
	pngcodec "image/png"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestSceneTimeline48(t *testing.T) {
	t.Setenv("APPDATA", t.TempDir())
	first := int64(freq48 * 10)
	// Check the saved media epoch independently of the browser clock.
	history48.Lock()
	history48.live = []layer48{{W: .2, Start: 8, From: 9, Path: filepath.Join(t.TempDir(), "overlay.png")}}
	history48.Unlock()
	defer func() { history48.Lock(); history48.live = nil; history48.Unlock() }()
	b, _ := json.Marshal(map[string]any{"savedScene": "clip", "first": first, "last": first + int64(freq48)})
	saveCapture48(b)
	data, err := os.ReadFile(sceneFile48("clip"))
	var sc scene48
	if err != nil || json.Unmarshal(data, &sc) != nil || len(sc.Layers) != 1 || sc.Layers[0].Start != -2 {
		t.Fatal(err, sc)
	}
}
func TestOverlayOutput48(t *testing.T) {
	t.Setenv("APPDATA", t.TempDir())
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	dir := t.TempDir()
	run := func(a ...string) []byte {
		cmd := tool48(ctx, "ffmpeg", append([]string{"-v", "error"}, a...)...)
		var msg bytes.Buffer
		cmd.Stderr = &msg
		b, e := cmd.Output()
		if e != nil {
			t.Fatalf("%v %s", e, msg.String())
		}
		return b
	}
	base := filepath.Join(dir, "test clip.mkv")
	png := filepath.Join(dir, "image.png")
	gif := filepath.Join(dir, "motion.gif")
	video := filepath.Join(dir, "video.mp4")
	run("-f", "lavfi", "-i", "color=black:s=320x180:r=30:d=1", "-f", "lavfi", "-i", "sine=d=1", "-vf", "tmix=frames=4", "-c:v", "libx264", "-c:a", "aac", base)
	run("-f", "lavfi", "-i", "color=red:s=64x64", "-frames:v", "1", png)
	for _, p := range []string{gif, video} {
		run("-f", "lavfi", "-i", "color=blue:s=64x64:r=10:d=1", "-vf", "drawbox=color=lime:t=fill:enable='gte(t,0.5)'", p)
	}
	audio := func() []byte { return run("-i", base, "-map", "0:a", "-c", "copy", "-f", "adts", "-") }
	original := audio()
	id := strings.Repeat("a", 24)
	if err := os.MkdirAll(webDir48(id), 0700); err != nil {
		t.Fatal(err)
	}
	var shots []shot48
	for i, stamp := range []float64{0, .5, 1.01} {
		im := image.NewNRGBA(image.Rect(0, 0, 800, 450))
		for y := 300; y < 400; y++ {
			for x := 0; x < 90; x++ {
				p := im.PixOffset(x, y)
				im.Pix[p+3] = 255
				if i == 1 {
					im.Pix[p+2] = 255
				} else {
					im.Pix[p] = 255
				}
			}
		}
		file := strings.Repeat(itoa(i), 64)
		f, e := os.Create(filepath.Join(webDir48(id), file+".png"))
		if e != nil {
			t.Fatal(e)
		}
		if e = pngcodec.Encode(f, im); e != nil {
			t.Fatal(e)
		}
		f.Close()
		shots = append(shots, shot48{stamp, file})
	}
	sc := scene48{Layers: []layer48{{Path: png, W: .2}, {Path: gif, W: .2, X: .5}, {Path: video, W: .2, X: 1}, {Web: id, W: 1, Y: 1}}, Web: map[string][]shot48{id: shots}}
	if err := sc.render(ctx, base, .25, 0); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(original, audio()) {
		t.Fatal("audio changed")
	}
	b := run("-i", base, "-fps_mode", "passthrough", "-pix_fmt", "rgb24", "-f", "rawvideo", "-")
	if len(b) != 320*180*3*30 {
		t.Fatal("frame count", len(b))
	}
	for _, f := range []int{2, 12, 26} {
		for _, x := range []int{20, 150, 275} {
			off := (f*320*180 + 20*320 + x) * 3
			rgb := b[off : off+3]
			ch := 0
			if x > 20 {
				ch = 2
				if f == 12 {
					ch = 1
				}
			}
			if rgb[ch] < 200 || rgb[(ch+1)%3] > 55 || rgb[(ch+2)%3] > 55 {
				t.Fatalf("frame %d at %d: %v", f, x, rgb)
			}
		}
		if (b[(f*320*180+140*320+8)*3+2] > 160) != (f >= 8 && f < 23) {
			t.Fatal("browser timing", f)
		}
	}
	for _, p := range []string{png, gif, video} {
		d := &decoder48{req: make(chan float64, 1)}
		d.req <- .25
		done := make(chan struct{})
		go func() { defer close(done); d.run(layer48{Path: p}, nil) }()
		for {
			d.Lock()
			pic, bad := d.frame, d.bad
			d.Unlock()
			if bad || ctx.Err() != nil {
				t.Fatalf("preview failed %s", p)
			}
			if pic != nil {
				if p != png && pic.Seq == 1 {
					select {
					case d.req <- .75:
					default:
					}
					time.Sleep(time.Millisecond * 10)
					continue
				}
				d.Lock()
				if d.req != nil {
					close(d.req)
				}
				d.Unlock()
				<-done
				break
			}
			time.Sleep(15 * time.Millisecond)
		}
	}
}
func TestScreenDuringBlur48(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageClips
	u.set.ClipOnly = false
	u.set.InlineLive = "yes"
	u.set.LiveMs = 30
	u.eng.st.q.Items[0].St = 1
	u.eng.st.q.Items[0].Blur = 1
	u.eng.st.misc.Clip = 1
	u.eng.frames[2] = &Frame{W: 400, H: 225, SW: 1280, SH: 720, Pix: make([]byte, 400*225*4)}
	for i := 0; i < 4; i++ {
		u.frame(c, .016)
	}
	click := func(id string) {
		u.events = append(u.events, point32(t, u, id, evDown), point32(t, u, id, evUp))
		u.frame(c, .016)
		u.frame(c, .016)
	}
	if !u.ui.inlineLive() {
		t.Fatal("expected blur")
	}
	click("scene:screen")
	if !u.ui.capOn || u.ui.inlineLive() || u.ui.capSent != 1 {
		t.Fatal("screen did not supersede blur")
	}
	click("scene:add")
	if u.pop == nil {
		t.Fatal("missing add overlay popup")
	}
	u.closePopup()
	s := &u.ui.layers
	feeds48.Store("test", &webFeed48{pic: &Frame{W: 800, H: 450, Pix: make([]byte, 800*450*4)}})
	defer feeds48.Delete("test")
	s.Layers = []layer48{{Web: "test", X: .2, Y: .3, W: .3}}
	s.selected = 0
	for i := 0; i < 30; i++ {
		u.frame(c, .016)
	}
	down := point32(t, u, "screen48:overlay:0", evDown)
	move := down
	move.k = evMove
	move.x += 60
	up := move
	up.k = evUp
	u.events = append(u.events, down, move, up)
	u.frame(c, .016)
	if s.Layers[0].X < .35 {
		t.Fatal("drag failed", s.Layers)
	}
	s.Layers = nil
	s.commit(u)
	click("scene:screen")
	if u.ui.capOn || !u.ui.inlineLive() || u.ui.capSent != 0 {
		t.Fatal("blur view not restored")
	}
}

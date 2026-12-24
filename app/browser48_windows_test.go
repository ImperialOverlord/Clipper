package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func TestBrowserTransparency48(t *testing.T) {
	if os.Getenv("CLIPPER_BROWSER_TEST") == "" {
		t.Skip("opt-in browser test")
	}
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprint(w, `<body style="margin:0;background:white"><div style="width:120px;height:120px;background:red"></div><script>setInterval(()=>{let b=document.querySelector('div');b.style.background=b.style.background==='blue'?'red':'blue'},300)</script>`)
	}))
	defer srv.Close()
	for attempt := range browsers483() {
		ctx, cancel := context.WithTimeout(context.Background(), 23*time.Second)
		defer cancel()
		red, blue := false, false
		done := errors.New("done")
		var calls int
		err := runBrowser483(ctx, srv.URL, false, func(b []byte, premul bool) error {
			calls++
			p, e := pngFrame48(b, 1, premul)
			if e != nil {
				return e
			}
			i := (800*10 + 10) * 4
			if p.Pix[len(p.Pix)-1] != 0 {
				return errors.New("background not transparent")
			}
			if p.Pix[i+2] > 240 {
				red = true
			}
			if p.Pix[i] > 240 {
				blue = true
			}
			if red && blue {
				return done
			}
			return nil
		}, attempt)
		cancel()
		if err != done {
			t.Fatal(attempt, err, calls)
		}
	}
}
func TestBrowserReplay48(t *testing.T) {
	if os.Getenv("CLIPPER_BROWSER_TEST") == "" {
		t.Skip("opt-in browser test")
	}
	u, c := fixture36(t)
	u.eng.st.misc.Clip = 1
	u.eng.frames[2] = &Frame{W: 400, H: 225, Pix: make([]byte, 400*225*4)}
	u.page = pageClips
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprint(w, "<body style='margin:0'><div style='background:red;width:240px;height:200px'></div>")
	}))
	defer srv.Close()
	defer func() {
		shutdownWeb48()
		history48.Lock()
		history48.live = nil
		history48.past = nil
		history48.Unlock()
	}()
	u.frame(c, .016)
	press36(t, u, c, "scene:add")
	if u.pop == nil || u.pop.opts[1] != "Web browser" {
		t.Fatal("overlay menu")
	}
	pick := u.pop.pick
	u.closePopup()
	pick(1)
	u.frame(c, .5)
	u.frame(c, .5)
	press36(t, u, c, "scene:url")
	for _, r := range srv.URL + "/?private-token" {
		u.events = append(u.events, event{k: evChar, r: r})
	}
	u.frame(c, .016)
	press36(t, u, c, "scene:connect")
	s := &u.ui.layers
	if len(s.Layers) != 1 || s.Layers[0].Web == "" {
		t.Fatal("not added", s.address, u.toast)
	}
	id := s.Layers[0].Web
	until := time.Now().Add(20 * time.Second)
	for {
		p, msg := s.browserFrame(u, id)
		if p != nil && p.Pix[2] > 240 {
			break
		}
		if time.Now().After(until) {
			t.Fatal(msg)
		}
		time.Sleep(40 * time.Millisecond)
	}
	start := now48()
	time.Sleep(40 * time.Millisecond)
	s.Layers[0].X = 1
	s.commit(u)
	path := filepath.Join(t.TempDir(), "synthetic.mkv")
	b, _ := json.Marshal(map[string]any{"savedScene": path, "first": int64(start * freq48), "last": int64((start + 1) * freq48)})
	saveCapture48(b)
	stopWeb48(id)
	shutdownWeb48()
	protected, e := os.ReadFile(liveFile487())
	if e != nil || bytes.Contains(protected, []byte("private-token")) {
		t.Fatal("live layout protection", e)
	}
	if err := restoreLive487(u); err != nil {
		t.Fatal(err)
	}
	s.load(u, "")
	if len(s.Layers) != 1 || s.Layers[0].X != 1 || s.Layers[0].Web == id {
		t.Fatal("live layout did not reconnect")
	}
	until = time.Now().Add(20 * time.Second)
	for {
		p, msg := s.browserFrame(u, s.Layers[0].Web)
		if p != nil && p.Pix[2] > 240 {
			break
		}
		if time.Now().After(until) {
			t.Fatal(msg)
		}
		time.Sleep(40 * time.Millisecond)
	}
	shutdownWeb48()
	srv.Close()
	data, err := os.ReadFile(sceneFile48(path))
	if err != nil || bytes.Contains(data, []byte("private-token")) {
		t.Fatal(err)
	}
	var sc scene48
	if json.Unmarshal(data, &sc) != nil || len(sc.Web[id]) != 1 || len(sc.Layers) != 2 {
		t.Fatal("layout", string(data))
	}
	ctx, cancel := context.WithTimeout(context.Background(), 40*time.Second)
	defer cancel()
	if out, e := tool48(ctx, "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "color=green:s=320x180:d=1:r=30", "-vf", "tmix=frames=3", "-c:v", "libx264", path).CombinedOutput(); e != nil {
		t.Fatal(e, string(out))
	}
	if e := sc.render(ctx, path, 0, 0); e != nil {
		t.Fatal(e)
	}
	pixels, e := tool48(ctx, "ffmpeg", "-v", "error", "-i", path, "-f", "rawvideo", "-pix_fmt", "rgb24", "-").Output()
	if e != nil || len(pixels) != 320*180*30*3 {
		t.Fatal(e, len(pixels))
	}
	at := func(frame, x, y int) []byte { i := ((frame*180+y)*320 + x) * 3; return pixels[i : i+3] }
	if at(0, 20, 108)[0] < 200 || at(15, 205, 108)[0] < 200 || at(15, 20, 108)[1] < 95 || at(15, 294, 122)[1] < 95 {
		t.Fatal("incorrect position or alpha", at(0, 20, 108), at(15, 205, 108), at(15, 20, 108), at(15, 294, 122))
	}
}

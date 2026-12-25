package main

import (
	"bytes"
	"compress/zlib"
	"context"
	"encoding/base64"
	"errors"
	"fmt"
	"math/rand"
	"net"
	"net/http"
	"net/url"
	"path/filepath"
	"sync"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

const inputLay48 = `[["key_w","W",1,1,56.25,0],["mouse_pad",3,3.25,175,0],["key_a","A",1,1,0,56.25,"top"],["key_space|key_c","SPACE",2,1,56.25,112.5],["scroll_updown","u","d",0.5,1,237.5,0],["mouse_left","M1",1,1.625,181.25,6.25]]`

func inputLinkOf48(port int, more, lay string) string {
	var z bytes.Buffer
	w := zlib.NewWriter(&z)
	fmt.Fprintf(w, "wsauth=secret&activecolor=ff0000&fontcolor=ffffff&speed=130&mousetrailsensitivity=46&mousetrailmode=pan&mousetrailm1highlight=1%s&keyLayout=%s", more, lay)
	w.Close()
	return widgetOrigin48 + "/?cfg=" + base64.RawURLEncoding.EncodeToString(z.Bytes()) + "&ws=localhost:" + itoa(port)
}

// made-up pictures: a flat box for each part, larger and with something round it when pressed
func inputBakeOf48(c *inputCfg48) *inputBake48 {
	b := &inputBake48{V: inputBakeV48, Keys: map[int]string{87: "key_w", 65: "key_a", 32: "key_space", 67: "key_c"}, Buttons: map[int]string{1: "mouse_left"},
		Pad: [3]float64{423.2, 98.2, 1.6}, Clip: [5]float64{423.2, 98.2, 233.6, 253.6, 11.2}, TexW: 16, TexH: 12, TexNW: 16, Tall: 40, Up: [2]float64{490, 50}, Down: [2]float64{590, 220}}
	box := func(x, y, w, h int, r, g, bl, a uint8) sprite48 {
		s := sprite48{X: x, Y: y, W: w, H: h}
		for i := 0; i < w*h; i++ {
			k := uint8(i % 7)
			s.Pix = append(s.Pix, uint8(int(bl)*int(a)/255), uint8(int(g)*int(a)/255), uint8(int(r)*int(a)/255), a-k)
		}
		return s
	}
	at := [][4]int{{230, 95, 80, 80}, {420, 95, 240, 260}, {140, 185, 80, 80}, {230, 275, 160, 80}, {520, 95, 40, 80}, {430, 105, 80, 130}}
	for i, p := range at {
		q := inputPart48{Box: [4]float64{float64(p[0]), float64(p[1]), float64(p[2]), float64(p[3])}, SX: 1.15, SY: 1.15}
		q.Pic[0] = box(p[0], p[1], p[2], p[3], 30, 30, 30, 180)
		for f := 1; f < 4; f++ {
			q.Pic[f] = box(p[0]-20, p[1]-20, p[2]+40, p[3]+40, 200, uint8(20*f), 0, 90)
		}
		if c.els[i].kind == "pad" {
			q.SX, q.SY = 1, 1
		}
		b.Parts = append(b.Parts, q)
	}
	for i := 0; i < b.TexW*b.TexH; i++ {
		b.Tex = append(b.Tex, uint8(i*3), uint8(i*5), uint8(i), 255)
	}
	for i := range b.Digits {
		b.Digits[i], b.Wide[i] = box(2, 2, 18, 34, 255, 255, 255, 240), 22
	}
	return b
}

func TestInputLink48(t *testing.T) {
	c, err := inputLink48(inputLinkOf48(4455, "", inputLay48))
	if err != nil {
		t.Fatal(err)
	}
	if c.host != "localhost:4455" || c.token != "secret" || !c.pan || !c.m1 || c.sens != .46 || c.speed != 130 || c.glow != [3]uint8{255, 0, 0} || c.padW != 150 || c.padH != 162.5 ||
		len(c.els) != 6 || c.els[1].kind != "pad" || !c.els[2].top || len(c.els[3].keys) != 2 || c.els[4].kind != "scroll" || c.fade != 600 || c.long != 150 {
		t.Fatalf("%+v", c)
	}
	if o, err := inputLink48(inputLinkOf48(4455, "&key_animation_speed=80", `[{"type":"key_q","label":"Q","moveToTop":true},{"type":"mouse_pad","w":2,"h":2},{"type":"$"}]`)); err != nil || o.speed != 80 || len(o.els) != 2 || !o.els[0].top || o.padW != 100 {
		t.Fatal(o, err)
	}
	for _, bad := range []string{`[["gp_a","A",1,1,0,0]]`, `[["input_history","key_w;0;200",1,1,0,0]]`, `[["mouse_side","a","b",1,1,0,0]]`, `[]`, `{`, `[["mouse_pad",1,1,0,0],["mouse_pad",1,1,0,0]]`, `[["gp_joystick_ls",1,1,0,0]]`} {
		if _, err := inputLink48(inputLinkOf48(1, "", bad)); !errors.Is(err, errInput48) {
			t.Error(bad, err)
		}
	}
	for _, more := range []string{"&showmousedistance=1", "&mousepadtexture=https%253A%252F%252Fx.y%252Fa.gif", "&speed=0", "&mousepadtexture=https://x.y/a.mp4?b=1"} {
		if _, err := inputLink48(inputLinkOf48(1, more, inputLay48)); more != "&speed=0" && !errors.Is(err, errInput48) {
			t.Error(more, err)
		}
	}
	for s, want := range map[string]float64{`{"dx":-12,"dy":3}`: -12, `{"a":1,"dx": 7.25}`: 7.25, `{"dx":0}`: 0} {
		if v, ok := evNum([]byte(s), `"dx"`); !ok || v != want {
			t.Error(s, v)
		}
	}
	if _, ok := evNum([]byte(`{"x":1}`), `"dx"`); ok {
		t.Error("a number that isn't there")
	}
}

func TestInputBakeKept48(t *testing.T) {
	c, _ := inputLink48(inputLinkOf48(1, "", inputLay48))
	b := inputBakeOf48(c)
	p := filepath.Join(t.TempDir(), "x.bin")
	if err := b.save(p); err != nil {
		t.Fatal(err)
	}
	if g := loadBake48(p, c); g == nil || len(g.Parts) != 6 || !bytes.Equal(g.Parts[3].Pic[1].Pix, b.Parts[3].Pic[1].Pix) || g.Keys[87] != "key_w" {
		t.Fatal("not as it was")
	}
	other, _ := inputLink48(inputLinkOf48(1, "", `[["key_w","W",1,1,0,0]]`))
	if loadBake48(p, other) != nil {
		t.Fatal("pictures of another layout")
	}
	b.Parts[0].Pic[0].W++
	if b.save(p); loadBake48(p, c) != nil {
		t.Fatal("a broken picture")
	}
	l := inputLinkOf48(1, "", inputLay48)
	u, _ := url.Parse(l)
	q := u.Query()
	q.Set("ws", "localhost:99")
	u.RawQuery = q.Encode()
	if inputKey48(l) != inputKey48(u.String()) || inputKey48(l) == inputKey48(inputLinkOf48(1, "&radius=3", inputLay48)) {
		t.Fatal("key")
	}
}

// Only what changed is drawn again: whatever is pressed, scrolled and moved, the picture is the one drawing all of it gives; and at rest
// nothing is drawn at all.
func TestInputOnlyChanges48(t *testing.T) {
	c, _ := inputLink48(inputLinkOf48(1, "", inputLay48))
	b := inputBakeOf48(c)
	for _, pan := range []bool{true, false} {
		c.pan = pan
		v := newInputView48(c, b)
		r := rand.New(rand.NewSource(5))
		now, drawn := 1., 0
		for i := 0; i < 700; i++ {
			switch r.Intn(9) {
			case 0, 1:
				v.key([]int{87, 65, 32, 67}[r.Intn(4)], r.Intn(2) == 0, false, now)
			case 2:
				v.key(1, r.Intn(2) == 0, true, now)
			case 3:
				v.wheel(r.Intn(2)*2-1, now)
			case 4, 5, 6:
				for k := 0; k < 9; k++ {
					v.move(float64(r.Intn(60)-30), float64(r.Intn(60)-30), now)
				}
			}
			now += []float64{4, 17, 17, 40, 130}[r.Intn(5)]
			f, _ := v.next(now)
			if f == nil {
				continue
			}
			drawn++
			had := bytes.Clone(f.Pix)
			v.layers = false
			pop := v.popAt > 0 && now < v.popAt+100
			v.compose(box48{0, 0, inW48, inH48}, now, pop)
			full := make([]byte, len(had))
			straighten48(full, v.cv, box48{0, 0, inW48, inH48})
			n := 0
			for k := range had {
				if d := int(had[k]) - int(full[k]); d > 3 || d < -3 { // (what's under and over the pad put together apart rounds a little differently)
					if a := int(full[k|3]); a > 40 || k&3 == 3 {
						n++
					}
				}
			}
			if n > 0 {
				t.Fatalf("pan %v, step %d: %d values off", pan, i, n)
			}
		}
		if drawn < 300 {
			t.Fatal("hardly anything drawn:", drawn)
		}
		v.letGo(now)
		for i := 0; i < 90; i++ {
			now += 16.7
			v.next(now)
		}
		if f, more := v.next(now + 5000); f != nil || more {
			t.Fatal("still drawing at rest")
		}
	}
}

// the server, as input-overlay-ws is one
type inputServer48 struct {
	mu    sync.Mutex
	conns map[*websocket.Conn]bool
	auth  []string
	port  int
	srv   *http.Server
}

func newInputServer48(t testing.TB) *inputServer48 {
	s := &inputServer48{conns: map[*websocket.Conn]bool{}}
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	s.port = l.Addr().(*net.TCPAddr).Port
	s.srv = &http.Server{Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
		c, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		for {
			_, m, err := c.ReadMessage()
			s.mu.Lock()
			if err != nil {
				delete(s.conns, c)
				s.mu.Unlock()
				return
			}
			s.auth = append(s.auth, string(m))
			s.conns[c] = true
			_ = c.WriteMessage(websocket.TextMessage, []byte(`{"type":"auth_response","status":"success"}`))
			s.mu.Unlock()
		}
	})}
	go s.srv.Serve(l)
	t.Cleanup(func() { s.drop(); s.srv.Close() })
	return s
}
func (s *inputServer48) send(m string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for c := range s.conns {
		_ = c.WriteMessage(websocket.TextMessage, []byte(m))
	}
}
func (s *inputServer48) drop() {
	s.mu.Lock()
	defer s.mu.Unlock()
	for c := range s.conns {
		c.Close()
	}
}
func (s *inputServer48) joined() int { s.mu.Lock(); defer s.mu.Unlock(); return len(s.auth) }

func soon48(t *testing.T, what string, ok func() bool) {
	t.Helper()
	for i := 0; i < 400; i++ {
		if ok() {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatal(what)
}

// From the server's messages to the picture: a key lights up and goes out, a lost connection lets everything go and comes back, analog
// keys are handed to the browser.
func TestInputServer48(t *testing.T) {
	s := newInputServer48(t)
	link := inputLinkOf48(s.port, "", inputLay48)
	c, err := inputLink48(link)
	if err != nil {
		t.Fatal(err)
	}
	var mu sync.Mutex
	n, red := 0, 0
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- runInput48(ctx, c, inputBakeOf48(c), func(f *Frame) error {
			mu.Lock()
			defer mu.Unlock()
			n, red = n+1, int(f.Pix[(135*800+270)*4+2])
			return nil
		}, func(string) {})
	}()
	is := func(ok func() bool) func() bool { return func() bool { mu.Lock(); defer mu.Unlock(); return ok() } }
	soon48(t, "no connection", func() bool { return s.joined() == 1 })
	if s.auth[0] != `{"token":"secret","type":"auth"}`+"\n" {
		t.Fatal("hello:", s.auth[0])
	}
	soon48(t, "no picture", is(func() bool { return n > 0 && red < 40 }))
	s.send(`{"event_type":"key_pressed","rawcode":87,"timestamp":1}`)
	soon48(t, "W stays dark", is(func() bool { return red > 150 }))
	s.send(`{"event_type":"key_released","rawcode":87,"timestamp":1}`)
	soon48(t, "W stays lit", is(func() bool { return red < 40 }))
	time.Sleep(200 * time.Millisecond)
	mu.Lock()
	was := n
	mu.Unlock()
	time.Sleep(300 * time.Millisecond)
	if mu.Lock(); n != was {
		t.Fatal("drawn at rest")
	}
	mu.Unlock()
	s.send(`{"event_type":"key_pressed","rawcode":87,"timestamp":1}`)
	soon48(t, "W stays dark", is(func() bool { return red > 150 }))
	s.drop()
	soon48(t, "W hangs without a connection", is(func() bool { return red < 40 }))
	soon48(t, "not connected again", func() bool { return s.joined() == 2 })
	s.send(`{"event_type":"analog_depth","rawcode":87,"depth":0.5,"timestamp":1}`)
	select {
	case err := <-done:
		if !errors.Is(err, errInput48) {
			t.Fatal(err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("analog keys aren't drawn here")
	}
}

func BenchmarkInputPad48(b *testing.B) {
	c, _ := inputLink48(inputLinkOf48(1, "", inputLay48))
	v := newInputView48(c, inputBakeOf48(c))
	now := 1.
	for i := 0; i < b.N; i++ {
		for k := 0; k < 16; k++ {
			v.move(float64(i%9-4), float64(i%7-3), now)
			now++
		}
		v.next(now)
	}
}

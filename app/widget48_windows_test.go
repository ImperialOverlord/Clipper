package main

import (
	"context"
	"github.com/gorilla/websocket"
	"net"
	"net/http"
	"net/url"
	"os"
	"strings"
	"testing"
	"time"
)

func widgetDialog48(t *testing.T, raw string) (*UI, *mCanvas) {
	u, c := fixture36(t)
	u.eng.st.misc.Clip = 1
	u.eng.frames[2] = &Frame{W: 400, H: 225, Pix: make([]byte, 400*225*4)}
	u.page = pageClips
	u.frame(c, .016)
	press36(t, u, c, "scene:add")
	pick := u.pop.pick
	u.closePopup()
	pick(1)
	u.frame(c, .5)
	u.frame(c, .5)
	press36(t, u, c, "scene:url")
	for _, r := range raw {
		u.events = append(u.events, event{k: evChar, r: r})
	}
	u.frame(c, .016)
	press36(t, u, c, "scene:connect")
	u.frame(c, .5)
	if u.dialog == nil || u.dialog.id != "widgetLocal" || len(u.ui.layers.Layers) != 0 {
		t.Fatal("expected permission before starting")
	}
	t.Cleanup(func() { history48.Lock(); history48.live = nil; history48.past = nil; history48.Unlock() })
	return u, c
}
func TestWidgetConsent48(t *testing.T) {
	raw := widgetOrigin48 + "/?cfg=x&ws=localhost:4455"
	for _, bad := range []string{strings.Replace(raw, ".com/", ".com.example/", 1), strings.Replace(raw, "https", "http", 1), strings.Replace(raw, "localhost", "example.com", 1), raw + "00", strings.Replace(raw, "localhost", "192.168.1.1", 1)} {
		if localWidget48(bad) {
			t.Fatal(bad)
		}
	}
	u, c := widgetDialog48(t, raw)
	press36(t, u, c, "widgetLocal:no")
	if u.dialog != nil || len(u.ui.layers.Layers) != 0 || u.ui.layers.address != raw {
		t.Fatal("cancel")
	}
}

func TestWidgetURL48(t *testing.T) {
	raw := os.Getenv("CLIPPER_TEST_URL")
	if raw == "" {
		t.Skip("optional")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 25*time.Second)
	defer cancel()
	if !localWidget48(raw) {
		t.Fatal("expected supported widget URL")
	}
	ln, e := net.Listen("tcp", "127.0.0.1:0")
	if e != nil {
		t.Fatal(e)
	}
	parsed, _ := url.Parse(raw)
	q := parsed.Query()
	q.Set("ws", ln.Addr().String())
	parsed.RawQuery = q.Encode()
	raw = parsed.String()
	up := websocket.Upgrader{CheckOrigin: func(r *http.Request) bool { return r.Header.Get("Origin") == "https://overlay.girlglock.com" }}
	connected := make(chan struct{}, 1)
	srv := http.Server{Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		ws, e := up.Upgrade(w, r, nil)
		if e != nil {
			return
		}
		defer ws.Close()
		select {
		case connected <- struct{}{}:
		default:
		}
		<-ctx.Done()
	})}
	go srv.Serve(ln)
	defer srv.Close()
	u, c := widgetDialog48(t, raw)
	defer shutdownWeb48()
	press36(t, u, c, "widgetLocal:yes")
	s := &u.ui.layers
	if len(s.Layers) != 1 {
		t.Fatal("missing browser layer")
	}
	for ctx.Err() == nil {
		p, msg := s.browserFrame(u, s.Layers[0].Web)
		if p != nil && len(connected) > 0 {
			visible := 0
			for i := 3; i < len(p.Pix); i += 4 {
				if p.Pix[i] > 0 {
					visible++
				}
			}
			if visible > 15 && visible < 800*450 {
				return
			}
		} else if msg != "" && !strings.Contains(msg, "Connecting") {
			t.Fatal(msg)
		}
		time.Sleep(40 * time.Millisecond)
	}
	t.Fatal("no transparent connected widget")
}

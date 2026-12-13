package main

import (
	"bytes"
	"context"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"reflect"
	"testing"
)

func TestBackdrop34(t *testing.T) {
	u, c := ui32(t)
	for i := 0; i < 20; i++ {
		u.frame(c, .016)
	}
	click := point32(t, u, "editcfg", evDown)
	up := click
	up.k = evUp
	u.events = []event{click, up}
	u.frame(c, .016)
	for i := 0; i < 80; i++ {
		u.frame(c, .016)
	}
	w := u.ui.cfg
	if !w.open {
		t.Fatal("config didn't open")
	}
	r := w.box()
	p := event{k: evDown, x: r.x + r.w - 130, y: r.y + 20}
	u.events = []event{p}
	u.frame(c, .016)
	p.k = evMove
	p.x -= 90
	u.events = []event{p}
	u.frame(c, .016)
	if !w.compose {
		t.Fatal("missing drag")
	}
	expected := make([]byte, len(w.under))
	dimCopy(expected, w.under, u.W, u.H, u.ui.cfgDim())
	for y := int(click.y) - 12; y <= int(click.y)+12; y++ {
		i := (y*u.W + int(click.x) - 80) * 4
		if !bytes.Equal(w.dimU[i:i+640], expected[i:i+640]) {
			for j := i; j < i+640; j++ {
				if expected[j] != w.dimU[j] {
					t.Fatal(y, j%4, expected[j], w.dimU[j], w.op, u.ui.cfgDim(), w.dimDirty, w.presentDirty, w.under[j])
				}
			}
		}
	}
}
func TestUpdateQuestions34(t *testing.T) {
	u, c := ui32(t)
	u.set.Theme = "liquid_blue"
	u.applyTheme()
	u.set.Glass.Motion = .73
	for _, id := range []string{"update", "old"} {
		q := &question{id: id, title: "Update", body: "Keep your settings", no: "No", yes: "Yes", answer: make(chan bool, 1)}
		u.questions <- q
		u.frame(c, .016)
		if len(u.prevHits) != 3 {
			t.Fatal("modal click through", len(u.prevHits))
		}
		key := id + ":yes"
		if id == "old" {
			key = id + ":no"
		}
		p := point32(t, u, key, evDown)
		up := p
		up.k = evUp
		u.events = []event{p, up}
		u.frame(c, .016)
		select {
		case b := <-q.answer:
			if b != (id == "update") {
				t.Fatal(id)
			}
		default:
			t.Fatal("no answer")
		}
	}
	s := loadSettings()
	if s.Theme != u.set.Theme || !reflect.DeepEqual(s.Glass, u.set.Glass) {
		t.Fatal("settings changed")
	}
}
func TestSavedly34(t *testing.T) {
	path := filepath.Join(t.TempDir(), "private.mp4")
	if err := os.WriteFile(path, []byte("raw"), 0600); err != nil {
		t.Fatal(err)
	}
	tr := localTransport(func(r *http.Request) (*http.Response, error) {
		b, err := io.ReadAll(r.Body)
		if err != nil || string(b) != "raw" || r.Header.Get("x-filename") != "clip.mp4" || r.URL.String() != savedBase {
			t.Fatal("body or endpoint")
		}
		w := httptest.NewRecorder()
		io.WriteString(w, `{"id":"abc","url":"https://savedly.net/f/abc"}`)
		return w.Result(), nil
	})
	if _, err := uploadTo(context.Background(), path, nil, tr, false, true); err != nil {
		t.Fatal(err)
	}
}

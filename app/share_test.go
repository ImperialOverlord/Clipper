package main

import (
	"context"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

type localTransport func(*http.Request) (*http.Response, error)

func (fn localTransport) RoundTrip(r *http.Request) (*http.Response, error) {
	defer r.Body.Close()
	return fn(r)
}
func TestCatbox(t *testing.T) {
	p := filepath.Join(t.TempDir(), "private.mp4")
	data := "raw\x00video\xff"
	if err := os.WriteFile(p, []byte(data), 0600); err != nil {
		t.Fatal(err)
	}
	var calls atomic.Int32
	variant := ""
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		calls.Add(1)
		if r.Method != "POST" || r.ContentLength <= 0 || r.FormValue("reqtype") != "fileupload" || r.FormValue("userhash") != "" {
			t.Error("invalid anonymous request")
		}
		f, h, err := r.FormFile("fileToUpload")
		if err != nil {
			t.Error(err)
			w.WriteHeader(500)
			return
		}
		defer f.Close()
		b, err := io.ReadAll(f)
		if err != nil || string(b) != data || h.Filename != "clip.mp4" {
			t.Error("file changed or original name sent")
		}
		switch variant {
		case "/ok":
			io.WriteString(w, "https://files.catbox.moe/abc123.mp4\n")
		case "/err":
			w.WriteHeader(503)
		case "/redirect":
			http.Redirect(w, r, "/ok", 307)
		case "/foreign":
			io.WriteString(w, "https://files.catbox.moe.bad/abc.mp4")
		default:
			io.WriteString(w, "not a valid link")
		}
	})
	tr := localTransport(func(r *http.Request) (*http.Response, error) {
		if r.URL.String() != shareURL {
			t.Fatal(r.URL)
		}
		w := httptest.NewRecorder()
		handler.ServeHTTP(w, r)
		return w.Result(), nil
	})
	for _, path := range []string{"ok", "err", "redirect", "foreign", "bad"} {
		variant = "/" + path
		url, err := uploadTo(context.Background(), p, nil, tr, false, false)
		if path == "ok" {
			if err != nil || url != "https://files.catbox.moe/abc123.mp4" {
				t.Fatal(url, err)
			}
		} else if err == nil {
			t.Fatal(path)
		}
	}
	if err := os.Truncate(p, shareLimit+1); err != nil {
		t.Fatal(err)
	}
	if _, err := uploadTo(context.Background(), p, nil, tr, false, false); err == nil || !strings.Contains(err.Error(), "1 GiB") || calls.Load() != 5 {
		t.Fatal("size check", err)
	}
}
func TestLargeLink(t *testing.T) {
	p := filepath.Join(t.TempDir(), "personal.mp4")
	if err := os.WriteFile(p, []byte("test"), 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.Truncate(p, catboxLimit+1); err != nil {
		t.Fatal(err)
	}
	pct := 0
	tr := localTransport(func(r *http.Request) (*http.Response, error) {
		if r.URL.String() != pomfURL || r.ContentLength <= catboxLimit {
			t.Fatal("routing")
		}
		m, err := r.MultipartReader()
		if err != nil {
			t.Fatal(err)
		}
		part, err := m.NextPart()
		if err != nil || part.FormName() != "files[]" || part.FileName() != "clip.mp4" {
			t.Fatal("multipart", err)
		}
		b := make([]byte, 4)
		if _, err := io.ReadFull(part, b); err != nil || string(b) != "test" {
			t.Fatal("payload")
		}
		if n, err := io.Copy(io.Discard, part); err != nil || n != catboxLimit-3 {
			t.Fatal(n, err)
		}
		if _, err := m.NextPart(); err != io.EOF {
			t.Fatal("unexpected field")
		}
		w := httptest.NewRecorder()
		io.WriteString(w, `{"success":true,"files":[{"url":"https://pomf2.lain.la/f/a1.mp4","size":200000001}]}`)
		return w.Result(), nil
	})
	link, err := uploadTo(context.Background(), p, func(n int) {
		if n != pct+1 {
			t.Fatal(n, pct)
		}
		pct = n
	}, tr, false, false)
	if err != nil || link != "https://pomf2.lain.la/f/a1.mp4" || pct != 100 {
		t.Fatal(link, err, pct)
	}
}
func TestSmallPomf(t *testing.T) {
	p := filepath.Join(t.TempDir(), "private.mp4")
	if err := os.WriteFile(p, []byte("data"), 0600); err != nil {
		t.Fatal(err)
	}
	for _, url := range []string{"https://pomf2.lain.la/f/demo.mp4", "https://evil.example/f/demo.mp4", "https://pomf2.lain.la/f/demo.html", "https://pomf2.lain.la/f/demo.mp4?x"} {
		tr := localTransport(func(r *http.Request) (*http.Response, error) {
			if r.URL.String() != pomfURL {
				t.Fatal(r.URL)
			}
			w := httptest.NewRecorder()
			io.WriteString(w, `{"success":true,"files":[{"url":"`+url+`","size":"4"}]}`)
			return w.Result(), nil
		})
		out, err := uploadTo(context.Background(), p, nil, tr, true, false)
		if (err == nil) != (url == "https://pomf2.lain.la/f/demo.mp4") {
			t.Fatal(url, out, err)
		}
	}
}
func TestLinkSelection(t *testing.T) {
	q := QState{Sel: []int{7}, Items: []QItem{{ID: 7, St: 2, Path: "private", Out: "export"}}}
	if selectedClip(q) != "export" {
		t.Fatal("wrong target")
	}
	q.Items[0].Out = ""
	if selectedClip(q) != "" {
		t.Fatal("original exposed")
	}
	q.Items[0].St = 1
	if selectedClip(q) != "" {
		t.Fatal("unfinished")
	}
	q.Items[0].St = 5
	if selectedClip(q) != "private" {
		t.Fatal("original unavailable")
	}
	if selectedLibrary(LibState{Items: []LibItem{{Sel: 1, P: "a"}, {Sel: 1, P: "b"}}}) != "" {
		t.Fatal("ambiguous selection")
	}
	e := newEngine(nil)
	e.share("never-upload.mp4", true)
	if len(e.links.queue) > 0 {
		t.Fatal("automatic upload enabled by default")
	}
}
func TestAutoLink(t *testing.T) {
	e := newEngine(nil)
	var copied atomic.Bool
	e.links.send = func(_ context.Context, path string, progress func(int)) (string, error) {
		if path != "done.mp4" || progress == nil {
			t.Error("wrong file or endpoint")
		}
		return "https://files.catbox.moe/test.mp4", nil
	}
	e.links.copy = func(_ uintptr, link string) bool {
		copied.Store(link == "https://files.catbox.moe/test.mp4")
		return true
	}
	e.links.auto.Store(true)
	e.share("done.mp4", true)
	for end := time.Now().Add(time.Second); time.Now().Before(end); {
		if copied.Load() {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatal("no clipboard update")
}

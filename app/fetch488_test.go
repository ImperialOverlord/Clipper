package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"math/rand"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

// A download arrives whole whatever the connection does, or not at all.
func TestFetch488(t *testing.T) {
	data := make([]byte, 3<<20+77)
	rand.New(rand.NewSource(1)).Read(data)
	sum := sha256.Sum256(data)
	want := hex.EncodeToString(sum[:])
	var calls atomic.Int32
	how := ""
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n := calls.Add(1)
		cut := func(at int) { // some of it, then the connection breaks
			w.Header().Set("Content-Length", itoa(len(data)))
			w.Write(data[:at])
			w.(http.Flusher).Flush()
			panic(http.ErrAbortHandler)
		}
		switch {
		case how == "breaks" && n == 1:
			cut(1 << 20)
		case how == "breaks" && n == 2: // (and again, further on)
			from := 0
			if r.Header.Get("Range") != "bytes=1048576-" {
				t.Error("asked for", r.Header.Get("Range"))
			}
			from = 1 << 20
			w.Header().Set("Content-Range", "bytes 1048576-/")
			w.Header().Set("Content-Length", itoa(len(data)-from))
			w.WriteHeader(206)
			w.Write(data[from : 2<<20])
			w.(http.Flusher).Flush()
			panic(http.ErrAbortHandler)
		case how == "starts over" && n == 1:
			cut(1 << 20)
		case how == "starts over": // (a server that can't resume)
			w.Header().Set("Content-Length", itoa(len(data)))
			w.Write(data)
		case how == "quiet" && n == 1:
			w.Header().Set("Content-Length", itoa(len(data)))
			w.Write(data[:1<<20])
			w.(http.Flusher).Flush()
			<-r.Context().Done()
		case how == "always breaks":
			cut(100)
		case how == "gone":
			w.WriteHeader(404)
		case how == "busy" && n < 3:
			w.WriteHeader(503)
		default:
			http.ServeContent(w, r, "", time.Time{}, bytes.NewReader(data))
		}
	}))
	defer srv.Close()
	path := filepath.Join(t.TempDir(), "x.part")
	for _, how = range []string{"", "breaks", "starts over", "quiet", "busy", "always breaks", "gone"} {
		calls.Store(0)
		last := int64(0)
		got, err := fetchFile(srv.Client(), srv.URL, path, int64(len(data)), 300*time.Millisecond, time.Millisecond, func(n, of int64) { last = n })
		if how == "always breaks" || how == "gone" {
			var cut cutOff
			if err == nil || errors.As(err, &cut) != (how == "always breaks") {
				t.Error(how, err)
			}
			if _, e := os.Stat(path); e == nil {
				t.Error(how, "left a file")
			}
			if n := calls.Load(); how == "gone" && n != 1 || how == "always breaks" && n != 5 {
				t.Error(how, n, "tries")
			}
			continue
		}
		b, _ := os.ReadFile(path)
		if err != nil || got != want || !bytes.Equal(b, data) || last != int64(len(data)) {
			t.Error(how, err, got == want, len(b), last)
		}
	}
	// a disk that refuses, said as it is
	if _, err := fetchFile(srv.Client(), srv.URL, filepath.Join(path, "no", "such"), 0, time.Second, 0, nil); err == nil {
		t.Error("no folder, no error")
	}
}

// An upload whose connection breaks is tried again; one that's refused isn't.
func TestUploadTries488(t *testing.T) {
	old := uploadPause
	uploadPause = time.Millisecond
	defer func() { uploadPause = old }()
	for _, c := range []struct {
		fail  int
		err   error
		calls int
		ok    bool
	}{{0, nil, 1, true}, {2, cutOff("gone"), 3, true}, {9, cutOff("gone"), 3, false}, {9, errors.New("refused"), 1, false}} {
		n := 0
		v := &sharing{}
		link, err := v.tries(context.Background(), func() (string, error) {
			if n++; n <= c.fail {
				return "", c.err
			}
			return "https://x", nil
		})
		if n != c.calls || (err == nil) != c.ok || c.ok && link == "" {
			t.Error(c, n, link, err)
		}
		if c.calls > 1 && !strings.Contains(v.notice, "again") {
			t.Error("nothing said about it:", v.notice)
		}
	}
}

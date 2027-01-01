package main

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestUWUAsset(t *testing.T) {
	for _, c := range []struct {
		names []string
		want  string
	}{
		{[]string{"UWU-Recovery.exe", "UltimateWindowsUtility.exe"}, "UltimateWindowsUtility.exe"},
		{[]string{"UltimateWindowsUtility-source.zip", "Ultimate Windows Utility 1.2.exe", "UWU-Recovery.exe"}, "Ultimate Windows Utility 1.2.exe"},
		{[]string{"helper.exe", "UltimateWindowsUtility_v3.EXE"}, "UltimateWindowsUtility_v3.EXE"},
		{[]string{"UWU-Recovery.exe", "notes.txt"}, ""},
		{[]string{`..\evil.exe`, "a/b.exe"}, ""},
		{nil, ""},
	} {
		var as []ghAsset
		for _, n := range c.names {
			as = append(as, ghAsset{Name: n})
		}
		if got, ok := uwuAsset(as); got.Name != c.want || ok != (c.want != "") {
			t.Fatal(c.names, got.Name, ok)
		}
	}
}

// The newest release's app, whole, in Downloads; nothing else, and nothing overwritten
func TestUWUDownload(t *testing.T) {
	body := append([]byte("MZ"), make([]byte, 300000)...)
	sum := sha256.Sum256(body)
	rel, status, asked := ghRelease{}, 200, 0
	mux := http.NewServeMux()
	mux.HandleFunc("/repos/"+uwuRepo+"/releases/latest", func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(status)
		json.NewEncoder(w).Encode(rel)
	})
	mux.HandleFunc("/"+uwuRepo+"/releases/download/", func(w http.ResponseWriter, r *http.Request) { asked++; w.Write(body) })
	mux.HandleFunc("/elsewhere/", func(w http.ResponseWriter, r *http.Request) { t.Error("another page's file fetched") })
	srv := httptest.NewServer(mux)
	defer srv.Close()
	dir := t.TempDir()
	get := func() (string, bool, error) {
		return getUWU(srv.Client(), srv.URL, srv.URL, dir, func(float64) {})
	}
	files := func() int { l, _ := os.ReadDir(dir); return len(l) }
	status = 404
	if _, _, err := get(); err != errNotOut18 {
		t.Fatal("not out:", err)
	}
	status = 200
	rel.Assets = []ghAsset{{Name: "UWU-Recovery.exe", URL: srv.URL + "/elsewhere/r.exe"}}
	if _, _, err := get(); err != errNotOut18 {
		t.Fatal("no app in it:", err)
	}
	app := ghAsset{Name: "UltimateWindowsUtility.exe", URL: srv.URL + "/" + uwuRepo + "/releases/download/v1/UltimateWindowsUtility.exe", Size: int64(len(body)), Digest: "sha256:" + hex.EncodeToString(sum[:])}
	rel.Assets = append(rel.Assets, app)
	p, had, err := get()
	if err != nil || had || p != filepath.Join(dir, app.Name) || asked != 1 {
		t.Fatal(p, had, err, asked)
	}
	if b, _ := os.ReadFile(p); string(b) != string(body) {
		t.Fatal("not whole")
	}
	if p2, had, err := get(); err != nil || !had || p2 != p || asked != 1 { // the same one again: not fetched twice
		t.Fatal(p2, had, err, asked)
	}
	os.WriteFile(p, []byte("yours"), 0o644) // another file by that name stays
	p2, had, err := get()
	if b, _ := os.ReadFile(p); err != nil || had || p2 != filepath.Join(dir, "UltimateWindowsUtility (2).exe") || string(b) != "yours" {
		t.Fatal(p2, had, err, string(b))
	}
	n := files()
	rel.Assets[1].Digest = "sha256:" + strings.Repeat("0", 64)
	if _, _, err := get(); err == nil || files() != n {
		t.Fatal("a changed file kept", err, files())
	}
	rel.Assets[1].Digest = ""
	body[0] = 'X'
	if _, _, err := get(); err == nil || files() != n {
		t.Fatal("not an app, kept", err)
	}
	rel.Assets[1].URL = srv.URL + "/elsewhere/UltimateWindowsUtility.exe"
	if _, _, err := get(); err == nil || files() != n {
		t.Fatal("from another page", err)
	}
	srv.Close()
	if _, _, err := get(); err == nil || !strings.Contains(err.Error(), "internet") {
		t.Fatal("offline:", err)
	}
}

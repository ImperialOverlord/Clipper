package main

import (
	"context"
	"fmt"
	"os"
	"path/filepath"
	"sync/atomic"
	"testing"
	"time"
)

// Leftover overlay pictures go; the ones a saved clip's layout uses, and everything when a layout can't be read, stay.
func TestSweepWeb488(t *testing.T) {
	fixture36(t)
	id, live := fmt.Sprintf("%024x", 7), fmt.Sprintf("%024x", 8)
	kept, junk := fmt.Sprintf("%064x", 1), fmt.Sprintf("%064x", 2)
	os.RemoveAll(sceneDir48())
	defer os.RemoveAll(sceneDir48())
	for _, d := range []string{id, live} {
		os.MkdirAll(webDir48(d), 0700)
		for _, k := range []string{kept, junk} {
			os.WriteFile(filepath.Join(webDir48(d), k+".png"), []byte("x"), 0600)
		}
	}
	feeds48.Store(live, &webFeed48{cancel: func() {}})
	defer feeds48.Delete(live)
	if err := write48(`C:\clip.mkv`, scene48{Layers: []layer48{{Web: id}}, Web: map[string][]shot48{id: {{0, kept}}}}); err != nil {
		t.Fatal(err)
	}
	there := func(d, k string) bool { _, err := os.Stat(filepath.Join(webDir48(d), k+".png")); return err == nil }
	bad := filepath.Join(sceneDir48(), "9.json")
	os.WriteFile(bad, []byte("{"), 0600)
	sweepWeb48(-time.Hour)
	if !there(id, junk) {
		t.Fatal("swept with an unreadable layout")
	}
	os.Remove(bad)
	sweepWeb48(-time.Hour)
	if !there(id, kept) || there(id, junk) || !there(live, junk) {
		t.Fatal(there(id, kept), there(id, junk), there(live, junk))
	}
}

// The browser is open only while its overlay shows or can be recorded.
func TestWebWanted488(t *testing.T) {
	u, _ := fixture36(t)
	f := &webFeed48{cancel: context.CancelFunc(func() {})}
	defer webShown48.Store(webShown48.Swap(false))
	defer webNeeded48.Store(webNeeded48.Swap(false))
	if f.wanted(u.eng) {
		t.Fatal("wanted with nothing showing it")
	}
	webShown48.Store(true)
	if !f.wanted(u.eng) {
		t.Fatal("not wanted while shown")
	}
	webShown48.Store(false)
	if !f.wanted(u.eng) {
		t.Fatal("closed the moment another page opens")
	}
	f.until.Store(0)
	webNeeded48.Store(true)
	if !f.wanted(u.eng) {
		t.Fatal("not wanted while recording")
	}
}

// Level meters, the buffer's memory and a live web overlay are kept up to date only where they're on the page.
func TestShown488(t *testing.T) {
	u, c := fixture36(t)
	u.eng.st.ctl[IDC_TRACKS] = Ctl{I: IDC_TRACKS, E: 1, O: []string{"Track 1: Speakers"}}
	defer webShown48.Store(webShown48.Swap(false))
	see := func(page int, query string) int {
		u.page, u.tools.query, u.full = page, query, true
		for i := 0; i < 20; i++ {
			u.frame(c, .1)
		}
		return u.shown488
	}
	if n := see(pageRecording, ""); n&2 == 0 {
		t.Fatal("Recording shows the buffer's memory", n)
	}
	if n := see(pageHome, ""); n != 0 {
		t.Fatal("Home shows none of them", n)
	}
	see(pageRecording, "")
	press36(t, u, c, "sec:audio")
	if n := see(pageRecording, ""); n&1 == 0 {
		t.Fatal("the open mixer shows levels", n)
	}
	if n := see(pageSettings, ""); n&1 != 0 {
		t.Fatal("Settings shows levels", n)
	}
	id := "000000000000000000000001"
	feeds48.Store(id, &webFeed48{cancel: func() {}, pic: &Frame{W: 800, H: 450, Pix: make([]byte, 800*450*4)}})
	defer feeds48.Delete(id)
	history48.Lock()
	history48.live = []layer48{{Web: id, W: .3}}
	history48.Unlock()
	defer func() { history48.Lock(); history48.live = nil; history48.Unlock() }()
	u.ui.layers.loaded = false
	u.ui.capOn = true
	if see(pageHome, ""); !webShown48.Load() {
		t.Fatal("the overlay on Home isn't seen")
	}
	if see(pageThemes, ""); webShown48.Load() {
		t.Fatal("the overlay counts as seen on Themes")
	}
}

// A layer switched off has no browser, whatever else is on (the buffer, a recording, the preview), and nothing of it is kept; switched
// on it's back at once.
func TestWebOff48(t *testing.T) {
	u, _ := fixture36(t)
	if browserPath48() == "" { // (only looked for, never started: browse48 below)
		p := filepath.Join(t.TempDir(), `Google\Chrome\Application\chrome.exe`)
		os.MkdirAll(filepath.Dir(p), 0700)
		os.WriteFile(p, []byte("x"), 0600)
		t.Setenv("LOCALAPPDATA", filepath.Dir(filepath.Dir(filepath.Dir(filepath.Dir(p)))))
	}
	var open, runs atomic.Int32
	old := browse48
	browse48 = func(ctx context.Context, raw string, allow bool, onFrame func([]byte, bool) error) error {
		runs.Add(1)
		open.Add(1)
		defer open.Add(-1)
		b, _ := framePNG48(&Frame{W: 800, H: 450, Pix: make([]byte, 800*450*4)})
		if err := onFrame(b, false); err != nil {
			return err
		}
		<-ctx.Done()
		return ctx.Err()
	}
	defer func() { browse48 = old }()
	defer webShown48.Store(webShown48.Swap(true))
	defer webNeeded48.Store(webNeeded48.Swap(true))
	capturing48.set(true)
	defer capturing48.set(false)
	defer ovEngine48.Store(ovEngine48.Swap(false))
	id, err := openFeed48("https://example.com/", u.eng, false, 0, true)
	if err != nil {
		t.Fatal(err)
	}
	v, _ := feeds48.Load(id)
	f := v.(*webFeed48)
	defer func() { f.cancel(); <-f.done; feeds48.Delete(id); os.RemoveAll(webDir48(id)) }()
	soon := func(what string, ok func() bool) {
		for i := 0; i < 100; i++ {
			if ok() {
				return
			}
			time.Sleep(20 * time.Millisecond)
		}
		t.Fatal(what)
	}
	files := func() int { d, _ := os.ReadDir(webDir48(id)); return len(d) }
	pic := func() bool { f.Lock(); defer f.Unlock(); return f.pic != nil }
	time.Sleep(700 * time.Millisecond)
	if runs.Load() != 0 || files() != 0 {
		t.Fatal("started while switched off:", runs.Load(), files())
	}
	switchWeb48([]layer48{{Web: id}})
	soon("not started when switched on", func() bool { return open.Load() == 1 && pic() })
	n := files()
	switchWeb48([]layer48{{Web: id, Off: true}})
	soon("still open when switched off", func() bool { return open.Load() == 0 && !pic() })
	time.Sleep(700 * time.Millisecond)
	if open.Load() != 0 || runs.Load() != 1 || files() != n {
		t.Fatal("back while switched off:", open.Load(), runs.Load(), files(), n)
	}
	u.eng.hidden.Store(true) // (in the tray with the buffer on: still asleep, not spinning)
	time.Sleep(200 * time.Millisecond)
	switchWeb48([]layer48{{Web: id}})
	soon("not back when switched on", func() bool { return open.Load() == 1 })
	u.eng.hidden.Store(false)
}

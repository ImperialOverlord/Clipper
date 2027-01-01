package main

import (
	"context"
	"os"
	"path/filepath"
	"sync/atomic"
	"testing"
	"time"
)

// An input overlay runs without a browser: its pictures are taken once - ahead of time while it's switched off - and kept for good; it's
// there at once when it's switched on, and only one with something Clipper can't draw gets a browser.
func TestInputFeed48(t *testing.T) {
	u, _ := fixture36(t)
	os.RemoveAll(inputDir48())
	if browserPath48() == "" {
		p := filepath.Join(t.TempDir(), `Google\Chrome\Application\chrome.exe`)
		os.MkdirAll(filepath.Dir(p), 0700)
		os.WriteFile(p, []byte("x"), 0600)
		t.Setenv("LOCALAPPDATA", filepath.Dir(filepath.Dir(filepath.Dir(filepath.Dir(p)))))
	}
	var browsers, taken atomic.Int32
	oldB, oldT, oldW := browse48, takeInput48, aheadWait48
	defer func() { browse48, takeInput48, aheadWait48 = oldB, oldT, oldW }()
	aheadWait48 = 50 * time.Millisecond
	browse48 = func(ctx context.Context, raw string, allow bool, onFrame func([]byte, bool) error) error {
		browsers.Add(1)
		<-ctx.Done()
		return ctx.Err()
	}
	takeInput48 = func(ctx context.Context, raw string, c *inputCfg48, try int) (*inputBake48, error) {
		taken.Add(1)
		return inputBakeOf48(c), nil
	}
	defer webShown48.Store(webShown48.Swap(true))
	defer webNeeded48.Store(webNeeded48.Swap(true))
	capturing48.set(true)
	defer capturing48.set(false)
	defer ovEngine48.Store(ovEngine48.Swap(true))
	s := newInputServer48(t)
	link := inputLinkOf48(s.port, "", inputLay48)
	open := func(off bool) (string, *webFeed48) {
		id, err := openFeed48(link, u.eng, true, 0, off)
		if err != nil {
			t.Fatal(err)
		}
		v, _ := feeds48.Load(id)
		f := v.(*webFeed48)
		t.Cleanup(func() { f.cancel(); <-f.done; feeds48.Delete(id); os.RemoveAll(webDir48(id)) })
		return id, f
	}
	id, f := open(true)
	pic := func() *Frame { f.Lock(); defer f.Unlock(); return f.pic }
	soon48(t, "its pictures aren't taken ahead", func() bool { return taken.Load() == 1 })
	time.Sleep(300 * time.Millisecond)
	if pic() != nil || s.joined() != 0 {
		t.Fatal("running while switched off")
	}
	began := time.Now()
	switchWeb48([]layer48{{Web: id}})
	for pic() == nil {
		if time.Since(began) > 400*time.Millisecond {
			t.Fatal("not there at once")
		}
		time.Sleep(time.Millisecond)
	}
	t.Logf("switched on to its first picture: %.0f ms", float64(time.Since(began).Microseconds())/1000)
	soon48(t, "no connection", func() bool { return s.joined() == 1 })
	was := pic().Seq
	s.send(`{"event_type":"key_pressed","rawcode":87,"timestamp":1}`)
	soon48(t, "nothing pressed", func() bool { p := pic(); return p.Seq > was+3 && p.Pix[(135*800+270)*4+2] > 150 })
	if d, _ := os.ReadDir(webDir48(id)); len(d) != 0 {
		t.Fatal("files written while the engine draws it")
	}
	switchWeb48([]layer48{{Web: id, Off: true}})
	soon48(t, "still there when switched off", func() bool { return pic() == nil })
	soon48(t, "still connected when switched off", func() bool { s.mu.Lock(); defer s.mu.Unlock(); return len(s.conns) == 0 })
	// another one with the same link, and a clip that needs its pictures as files (the engine can't draw them)
	ovEngine48.Store(false)
	id, f = open(false)
	soon48(t, "no picture", func() bool { return pic() != nil })
	soon48(t, "no history", func() bool { d, _ := os.ReadDir(webDir48(id)); return len(d) > 0 })
	if taken.Load() != 1 || browsers.Load() != 0 {
		t.Fatal("a browser for what's kept:", taken.Load(), browsers.Load())
	}
	s.send(`{"event_type":"analog_depth","rawcode":87,"depth":0.5,"timestamp":1}`)
	soon48(t, "analog keys need the browser", func() bool { return browsers.Load() == 1 })
}

// A layer switched on is recorded from then on, whether the screen is shown or not: the engine hears of it with the click.
func TestLayerSwitchTold48(t *testing.T) {
	u, _ := fixture36(t)
	old := ovSnap48.Load()
	defer func() {
		ovSnap48.Store(old)
		history48.Lock()
		history48.live, history48.past = nil, nil
		history48.Unlock()
	}()
	s := &sceneEditor{loaded: true, editWeb: -1}
	s.Layers = []layer48{{Path: `C:\a.png`, W: .3, Off: true}}
	s.commit(u)
	if l := ovSnap48.Load(); l == nil || len(*l) != 1 || !(*l)[0].Off {
		t.Fatal("not told")
	}
	s.Layers[0].Off = false
	s.commit(u)
	if l := ovSnap48.Load(); (*l)[0].Off {
		t.Fatal("still off for the engine")
	}
}

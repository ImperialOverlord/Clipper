package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"os"
	"path/filepath"
	"runtime"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

// Only the user's live scene stores widget URLs. Saved clips keep offline
// image IDs exclusively. Protect live URLs and consent with Windows DPAPI.
type liveLayer487 struct {
	Layer layer48
	URL   string
	Allow bool
}
type blob487 struct {
	size uint32
	data *byte
}

func protect487(b []byte, encrypt bool) ([]byte, error) {
	if len(b) == 0 {
		return nil, errors.New("empty layout")
	}
	proc := "CryptUnprotectData"
	if encrypt {
		proc = "CryptProtectData"
	}
	in := blob487{uint32(len(b)), &b[0]}
	var out blob487
	ok, _, err := syscall.NewLazyDLL("crypt32.dll").NewProc(proc).Call(uintptr(unsafe.Pointer(&in)), 0, 0, 0, 0, 1, uintptr(unsafe.Pointer(&out)))
	runtime.KeepAlive(b)
	if ok == 0 {
		return nil, err
	}
	defer k48.NewProc("LocalFree").Call(uintptr(unsafe.Pointer(out.data)))
	return append([]byte(nil), unsafe.Slice(out.data, int(out.size))...), nil
}
func liveFile487() string { return filepath.Join(sceneDir48(), "live-layout.dat") }
func remember487(layers []layer48) error {
	if len(layers) == 0 {
		err := os.Remove(liveFile487())
		if os.IsNotExist(err) {
			return nil
		}
		return err
	}
	saved := make([]liveLayer487, 0, len(layers))
	for _, l := range layers {
		entry := liveLayer487{Layer: l}
		entry.Layer.Start, entry.Layer.From, entry.Layer.End = 0, 0, 0
		if l.Web != "" {
			if v, ok := feeds48.Load(l.Web); ok {
				f := v.(*webFeed48)
				entry.URL, entry.Allow = f.raw, f.allow
			} else {
				return errors.New("missing live browser")
			}
			entry.Layer.Web = ""
		}
		saved = append(saved, entry)
	}
	b, err := json.Marshal(saved)
	if err != nil {
		return err
	}
	b, err = protect487(b, true)
	if err != nil {
		return err
	}
	if err = os.MkdirAll(sceneDir48(), 0700); err != nil {
		return err
	}
	return publishSettings(liveFile487(), b)
}
func restoreLive487(u *UI) error {
	job48("overlay sweep", func() { sweepWeb48(10 * time.Minute) })
	b, err := os.ReadFile(liveFile487())
	if os.IsNotExist(err) {
		return nil
	}
	if err != nil {
		return err
	}
	b, err = protect487(b, false)
	if err != nil {
		return err
	}
	var saved []liveLayer487
	if err = json.Unmarshal(b, &saved); err != nil {
		return err
	}
	now := now48()
	layers := make([]layer48, 0, len(saved))
	var failed bool
	for _, entry := range saved {
		l := entry.Layer
		l.Start = now
		l.From = now
		l.End = 0
		if entry.URL != "" {
			l.Web, err = openFeed48(entry.URL, u.eng, entry.Allow && localWidget48(entry.URL), 0, l.Off)
			if err != nil {
				// Keep an unavailable layer selectable, removable and retryable.
				failed = true
				l.Web = fmt.Sprintf("%024x", len(layers)+1)
				done := make(chan struct{})
				close(done)
				feeds48.Store(l.Web, &webFeed48{raw: entry.URL, allow: entry.Allow, failure: err, cancel: func() {}, done: done})
			}
		} else if !filepath.IsAbs(l.Path) {
			continue
		}
		layers = append(layers, l)
	}
	history48.Lock()
	history48.live = layers
	history48.Unlock()
	if len(layers) > 0 {
		u.ui.layers.loaded = false // (they are recorded whether Show screen is on or not: it starts off)
	}
	if failed {
		return errors.New("browser unavailable")
	}
	return nil
}

// Only the scene writer touches disk. Preserve ordering for replay extensions
// that replace metadata for the same file, and drain before browser cleanup.
func (e *Engine) sceneWriter487() (func([]byte), func()) {
	burnReply48 = func(token string, ok bool) { e.Send("burned", token, itoa(int(b2f(ok)))) }
	var mu sync.Mutex
	var pending [][]byte
	wake := make(chan struct{}, 1)
	done := make(chan struct{})
	go func() {
		defer close(done)
		for range wake {
			mu.Lock()
			batch := pending
			pending = nil
			mu.Unlock()
			for _, b := range batch {
				func() {
					defer func() {
						if r := recover(); r != nil {
							log.Print("overlay save failed: ", r)
							e.warnScene487()
						}
					}()
					if err := saveCapture48(b); err != nil {
						log.Print(err)
						e.warnScene487()
					}
				}()
				if e.wake != nil {
					e.wake()
				}
			}
		}
	}()
	return func(b []byte) {
		mu.Lock()
		pending = append(pending, append([]byte(nil), b...))
		mu.Unlock()
		select {
		case wake <- struct{}{}:
		default:
		}
	}, func() { close(wake); <-done }
}
func (e *Engine) warnScene487() {
	e.links.mu.Lock()
	e.links.notice = "Video saved, but its overlay could not be saved. Check disk space."
	e.links.mu.Unlock()
}

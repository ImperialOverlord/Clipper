package main

import (
	"context"
	"errors"
	"log"
	"os"
	"path/filepath"
	"sync"
	"time"
)

// inputFeed48: an input overlay's link that Clipper can draw itself
type inputFeed48 struct {
	raw  string
	c    *inputCfg48
	bake *inputBake48
	mu   sync.Mutex // its pictures are being read or taken
}

var bakeOne48 sync.Mutex // one browser at a time

func inputFor48(raw string, allow bool) *inputFeed48 {
	if !allow || !localWidget48(raw) {
		return nil
	}
	c, err := inputLink48(raw)
	if err != nil {
		log.Printf("input overlay: %v", err)
		return nil
	}
	return &inputFeed48{raw: raw, c: c}
}

func inputDir48() string { return filepath.Join(sceneDir48(), "input") }

// takeInput48 opens the page for its pictures (tests: a stand-in)
var takeInput48 = bakeInput48

// look: the overlay's pictures - kept from before, or taken now (its page open for a few seconds, once for each link)
func (o *inputFeed48) look(ctx context.Context) (*inputBake48, error) {
	o.mu.Lock()
	defer o.mu.Unlock()
	if o.bake != nil {
		return o.bake, nil
	}
	path := filepath.Join(inputDir48(), inputKey48(o.raw)+".bin")
	kept := func() *inputBake48 { // (without its mouse pad's picture - it couldn't be loaded -: for a day, then another try)
		b := loadBake48(path, o.c)
		if st, err := os.Stat(path); b != nil && b.TexFailed && err == nil && time.Since(st.ModTime()) > 24*time.Hour {
			return nil
		}
		return b
	}
	if o.bake = kept(); o.bake != nil {
		return o.bake, nil
	}
	bakeOne48.Lock()
	defer bakeOne48.Unlock()
	if o.bake = kept(); o.bake != nil { // (another layer with the same link)
		return o.bake, nil
	}
	var b *inputBake48
	var err error
	began := time.Now()
	for try := 0; try < 2 && ctx.Err() == nil; try++ {
		if b, err = takeInput48(ctx, o.raw, o.c, try); err == nil {
			break
		}
		log.Printf("input overlay's pictures: %v", err)
	}
	if err == nil {
		err = ctx.Err()
	}
	if err != nil {
		return nil, err
	}
	log.Printf("input overlay: its pictures taken in %.1f s; drawn by Clipper from now on", time.Since(began).Seconds())
	o.bake = b
	if err := os.MkdirAll(inputDir48(), 0700); err == nil {
		if err = b.save(path); err != nil {
			log.Printf("input overlay's pictures not kept: %v", err)
		}
	}
	return b, nil
}

// ahead: a switched-off overlay's pictures are taken once too, so it's there the moment it's switched on
func (o *inputFeed48) ahead(ctx context.Context, f *webFeed48) {
	if !f.off.Load() {
		return
	}
	go func() {
		defer caught48("input overlay")
		select {
		case <-ctx.Done():
			return
		case <-f.on.ch(): // (switched on meanwhile: that sees to it)
			return
		case <-time.After(aheadWait48):
		}
		_, _ = o.look(ctx)
	}()
}

var aheadWait48 = 4 * time.Second

func (o *inputFeed48) run(ctx context.Context, show func(*Frame) error, say func(string)) error {
	b, err := o.look(ctx)
	if err != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		return errors.Join(err, errInput48) // (this time in a browser; tried again when Clipper starts)
	}
	return runInput48(ctx, o.c, b, show, say)
}

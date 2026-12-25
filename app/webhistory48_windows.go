package main

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

type shot48 struct {
	T    float64
	File string
}
type webFeed48 struct {
	sync.Mutex
	frames        []shot48
	pic           *Frame
	failure       error
	note          string // why nothing moves on it (its server isn't running)
	raw           string
	allow         bool
	cancel        context.CancelFunc
	done          chan struct{}
	files         map[string]bool // a saved scene owns this image
	disk          sync.Mutex      // (taken before the feed's own) what's written: unsaved, stored
	unsaved       []byte          // the picture showing, not in the history yet
	unsavedPic    *Frame          // the same, of an overlay Clipper draws itself
	stored        int
	unsavedPremul bool
	flush         func()
	until         atomic.Int64   // the browser stays open until then (unix ns)
	off           atomic.Bool    // switched off in Layers: no browser at all, whatever else is on
	on            gate           // (open while it isn't)
	owners        map[string]int // 1.48: how many saved clips still use it (released once drawn into them)
}

var feeds48 sync.Map

func webDir48(id string) string { return filepath.Join(sceneDir48(), "browser", id) }
func hexID48(id string, n int) bool {
	_, err := hex.DecodeString(id)
	return err == nil && len(id) == n
}
func newFeed48(raw string, e *Engine, allow bool) (string, error) {
	return openFeed48(raw, e, allow, 20*time.Second, false) // (just added: opened at once, so a link that doesn't work says so)
}

// openFeed48: keep is how long its browser stays open with nothing showing or recording it
func openFeed48(raw string, e *Engine, allow bool, keep time.Duration, off bool) (string, error) {
	if !validURL48(raw) {
		return "", errors.New("Enter an HTTP or HTTPS widget URL")
	}
	if browserPath48() == "" {
		return "", errors.New("Install Microsoft Edge or Chrome for browser overlays")
	}
	ctx, cancel := context.WithCancel(context.Background())
	id := fmt.Sprintf("%x", sha256.Sum256([]byte(fmt.Sprint(time.Now().UnixNano()))))[:24]
	f := &webFeed48{raw: raw, allow: allow, cancel: cancel, done: make(chan struct{}), files: map[string]bool{}}
	f.until.Store(time.Now().Add(keep).UnixNano())
	f.setOff(off)
	ready := make(chan struct{})
	go func() {
		defer close(f.done)
		defer caught48("web overlay")
		defer cancel()
		dir := webDir48(id)
		var used int64
		var seq uint32
		refs, sizes := map[string]int{}, map[string]int64{}
		wake := func() {
			if !e.hidden.Load() && e.wake != nil {
				e.wake()
			}
		}
		// the history a clip's overlays are drawn from afterwards: only while there's something to record and the engine
		// isn't drawing them into the frames itself (then nothing is hashed, written or kept)
		store := func(b []byte, premul bool) error { // (f.disk held)
			if premul {
				pic, err := pngFrame48(b, 0, true)
				if err == nil {
					b, err = framePNG48(pic)
				}
				if err != nil {
					return err
				}
			}
			t := now48()
			key := fmt.Sprintf("%x", sha256.Sum256(b))
			f.Lock()
			_, exists := f.files[key]
			f.Unlock()
			if !exists {
				if err := os.MkdirAll(dir, 0700); err != nil {
					return err
				}
				if err := os.WriteFile(filepath.Join(dir, key+".png"), b, 0600); err != nil {
					return err
				}
				used += int64(len(b))
				sizes[key] = int64(len(b))
			}
			f.Lock()
			defer f.Unlock()
			if !exists {
				f.files[key] = false
			}
			refs[key]++
			f.frames = append(f.frames, shot48{t, key})
			if f.stored++; f.stored%30 == 0 || used > 384<<20 {
				pruneFeed48(f, dir, t, &used, refs, sizes)
			}
			return nil
		}
		f.flush = func() { // recording began: the picture showing now is the history's first
			f.disk.Lock()
			defer f.disk.Unlock()
			if p := f.unsavedPic; p != nil && !f.off.Load() && keepsWeb48() && ctx.Err() == nil {
				if b, err := framePNG48(p); err == nil && store(b, false) == nil {
					f.unsavedPic = nil
				}
			}
			if b := f.unsaved; b != nil && !f.off.Load() && keepsWeb48() && ctx.Err() == nil {
				f.unsaved = nil
				if err := store(b, f.unsavedPremul); err != nil {
					f.unsaved = b // (tried again with the next picture, which reports it)
				}
			}
		}
		close(ready)
		put := func(pic *Frame) {
			f.Lock()
			first := f.pic == nil || f.pic.W != pic.W || f.pic.H != pic.H
			f.pic = pic
			f.Unlock()
			wakePump48()
			if webShown48.Load() && (first || !(webNeeded48.Load() && ovEngine48.Load())) { // (the engine's picture has it already)
				wake()
			}
		}
		save := func(b []byte, premul bool) error {
			seq++
			pic, err := pngFrame48(b, seq, premul)
			if err != nil {
				return err
			}
			f.disk.Lock()
			f.unsaved, f.unsavedPremul, f.unsavedPic = b, premul, nil
			if keepsWeb48() {
				f.unsaved = nil
				err = store(b, premul)
			}
			f.disk.Unlock()
			if err == nil {
				put(pic)
			}
			return err
		}
		savePic := func(pic *Frame) error { // (drawn by Clipper: a file only where the history needs one)
			seq++
			pic.Seq = seq
			f.disk.Lock()
			f.unsaved, f.unsavedPic = nil, pic
			var err error
			if keepsWeb48() {
				f.unsavedPic = nil
				var b []byte
				if b, err = framePNG48(pic); err == nil {
					err = store(b, false)
				}
			}
			f.disk.Unlock()
			if err == nil {
				put(pic)
			}
			return err
		}
		own := inputFor48(raw, allow)
		if own != nil {
			own.ahead(ctx, f)
		}
		// The browser runs while its frames can be recorded (the buffer or a recording on) or the overlay is on the page the
		// window shows; otherwise it's closed entirely (no process, no memory) after a few seconds, and opened again the
		// moment it's wanted - its last picture stands in until the page is back
		var err error
		var retry time.Duration
		for ctx.Err() == nil {
			for !f.wanted(e) {
				if f.off.Load() { // (asleep until it's switched on)
					select {
					case <-ctx.Done():
						return
					case <-f.on.ch():
					}
					continue
				}
				if e != nil && e.hidden.Load() { // (in the tray and nothing recorded: asleep until one of them changes)
					select {
					case <-ctx.Done():
						return
					case <-e.showing.ch():
					case <-capturing48.ch():
					}
					continue
				}
				select {
				case <-ctx.Done():
					return
				case <-time.After(250 * time.Millisecond):
				}
			}
			run, stopRun := context.WithCancel(ctx)
			paused := make(chan struct{})
			go func() {
				for {
					select {
					case <-run.Done():
						return
					case <-time.After(250 * time.Millisecond):
					}
					if !f.wanted(e) {
						close(paused)
						stopRun()
						return
					}
				}
			}()
			before, began := seq, time.Now()
			if own != nil {
				err = own.run(run, savePic, func(s string) { f.Lock(); f.note = s; f.Unlock(); wake() })
				if errors.Is(err, errInput48) { // (something it can't draw: the page in a browser, as any other)
					log.Printf("input overlay: %v", err)
					own, err = nil, nil
					stopRun()
					continue
				}
			} else {
				err = browse48(run, raw, allow, save)
			}
			// Use the other installed browser on retry, with its own disposable profile.
			var pe *os.PathError
			if own == nil && seq == 0 && run.Err() == nil && err != nil && !errors.As(err, &pe) && !errors.Is(err, errStorage48) && !errors.Is(err, errPermission48) {
				select {
				case <-run.Done():
				case <-time.After(time.Second):
					err = runBrowser483(run, raw, allow, save, 1)
				}
			}
			stopRun()
			select {
			case <-paused: // (not wanted any more: closed, not failed)
				if e.hidden.Load() || f.off.Load() {
					f.Lock()
					f.pic = nil
					f.Unlock()
				}
				continue
			default:
			}
			// 1.48: an overlay that was working and whose browser then quit or stopped answering is started again (the
			// last picture stays meanwhile) - it used to stay dead until the layer was removed and added again
			if ctx.Err() == nil && err != nil && seq > before && !errors.As(err, &pe) && !errors.Is(err, errPermission48) {
				if time.Since(began) > time.Minute {
					retry = 0
				}
				retry = min(retry*2+time.Second, 30*time.Second)
				select {
				case <-ctx.Done():
				case <-time.After(retry):
				}
				continue
			}
			break
		}
		f.Lock()
		if parentErr := ctx.Err(); parentErr == nil && err != nil {
			f.failure = err
			f.frames = append(f.frames, shot48{now48(), ""})
		}
		f.pic = nil
		f.Unlock()
		wake()
	}()
	<-ready
	feeds48.Store(id, f)
	return id, nil
}

// browse48 opens the page in its browser and hands over its pictures (tests: a stand-in)
var browse48 = runPage48

func (f *webFeed48) setOff(off bool) {
	if f.off.Swap(off) != off {
		f.on.set(!off)
	}
}

// switchWeb48: the live layers as they're switched now
func switchWeb48(layers []layer48) {
	for _, l := range layers {
		if v, ok := feeds48.Load(l.Web); ok && l.Web != "" {
			v.(*webFeed48).setOff(l.Off)
		}
	}
}

// wanted: switched on, and capture can record the overlay, or it's on the page being shown (or was a moment ago; or the link was just added)
func (f *webFeed48) wanted(e *Engine) bool {
	if f.off.Load() {
		return false
	}
	now := time.Now().UnixNano()
	if webNeeded48.Load() || e == nil || !e.hidden.Load() && webShown48.Load() {
		f.until.Store(now + int64(20*time.Second))
		return true
	}
	if e.hidden.Load() {
		if t := now + int64(5*time.Second); f.until.Load() > t {
			f.until.Store(t)
		}
	}
	return now < f.until.Load()
}

// keepsWeb48: clips saved now get their overlays from the history
func keepsWeb48() bool { return webNeeded48.Load() && !ovEngine48.Load() }

// keepWeb48: call when that may have begun
func keepWeb48() {
	if keepsWeb48() {
		feeds48.Range(func(_, v any) bool {
			if f := v.(*webFeed48); f.flush != nil {
				f.flush()
			}
			return true
		})
	}
}

// pruneFeed48 (1.48): frames older than any clip can reach, and the oldest ones past the disk budget, are let go of
// (their images deleted unless a saved scene uses them) - the history used to only grow, and the overlay stopped for
// good once 512 MB of frames were written (about a minute and a half of a video widget). Call with f locked.
func pruneFeed48(f *webFeed48, dir string, now float64, used *int64, refs map[string]int, sizes map[string]int64) {
	cut := 0
	for cut < len(f.frames)-1 && (f.frames[cut].T < now-float64(histKeep48.Load()) || *used > 384<<20) {
		k := f.frames[cut].File
		if refs[k]--; refs[k] <= 0 {
			delete(refs, k)
			*used -= sizes[k]
			delete(sizes, k)
			if !f.files[k] {
				delete(f.files, k)
				_ = os.Remove(filepath.Join(dir, k+".png"))
			}
		}
		cut++
	}
	f.frames = f.frames[cut:] // (the dropped front is freed when the slice next grows)
}

// sweepWeb48: overlay pictures that a Clipper which was closed the hard way left behind - every one that no saved clip's
// layout uses. If any layout can't be read, nothing is touched.
func sweepWeb48(age time.Duration) {
	root := filepath.Join(sceneDir48(), "browser")
	dirs, _ := os.ReadDir(root)
	var old []string
	for _, d := range dirs {
		info, err := d.Info()
		if _, live := feeds48.Load(d.Name()); err == nil && d.IsDir() && hexID48(d.Name(), 24) && !live && time.Since(info.ModTime()) > age {
			old = append(old, d.Name())
		}
	}
	if len(old) == 0 {
		return
	}
	scenes, err := filepath.Glob(filepath.Join(sceneDir48(), "*.json"))
	if err != nil {
		return
	}
	used := map[string]bool{}
	for _, name := range scenes {
		if strings.HasPrefix(filepath.Base(name), "burn-") {
			continue
		}
		b, err := os.ReadFile(name)
		var sc scene48
		if err != nil || json.Unmarshal(b, &sc) != nil {
			return
		}
		for id, shots := range sc.Web {
			for _, s := range shots {
				used[id+"/"+s.File] = true
			}
		}
	}
	gone := 0
	for _, id := range old {
		f, err := os.Open(filepath.Join(root, id))
		if err != nil {
			continue
		}
		names, _ := f.Readdirnames(-1)
		f.Close()
		for _, n := range names {
			key, png := strings.CutSuffix(n, ".png")
			if !png || !hexID48(key, 64) || used[id+"/"+key] {
				continue
			}
			if os.Remove(filepath.Join(root, id, n)) == nil {
				if gone++; gone%50 == 0 {
					time.Sleep(20 * time.Millisecond) // (in the background, a little at a time)
				}
			}
		}
		os.Remove(filepath.Join(root, id)) // (only when it's empty)
	}
	if gone > 0 {
		log.Printf("%d leftover overlay pictures removed", gone)
	}
}
func stopWeb48(id string) {
	if v, ok := feeds48.Load(id); ok {
		v.(*webFeed48).cancel()
	}
}
func shutdownWeb48() {
	feeds48.Range(func(k, v any) bool { v.(*webFeed48).cancel(); return true })
	deadline := time.After(3 * time.Second)
	feeds48.Range(func(k, v any) bool {
		f := v.(*webFeed48)
		select {
		case <-f.done:
		case <-deadline:
			return false
		}
		dir := webDir48(k.(string))
		f.Lock()
		for name, keep := range f.files {
			if !keep {
				os.Remove(filepath.Join(dir, name+".png"))
			}
		}
		f.Unlock()
		os.Remove(dir)
		feeds48.Delete(k)
		return true
	})
}
func shotIndex48(frames []shot48, t float64) int {
	return sort.Search(len(frames), func(i int) bool { return frames[i].T > t }) - 1
}

// releaseShots48: a clip's browser frames aren't needed by it any more (drawn into it): they go with the history again
func releaseShots48(sc scene48) {
	for id, shots := range sc.Web {
		if v, ok := feeds48.Load(id); ok {
			f := v.(*webFeed48)
			f.Lock()
			current := map[string]bool{}
			for _, fr := range f.frames {
				current[fr.File] = true
			}
			for _, s := range shots {
				if _, ok := f.files[s.File]; !ok {
					continue
				}
				if f.owners[s.File]--; f.owners[s.File] > 0 {
					continue // (another clip waiting for its overlays uses it too)
				}
				delete(f.owners, s.File)
				if current[s.File] {
					f.files[s.File] = false // (still in the history: pruned with it)
				} else {
					delete(f.files, s.File) // (already gone from the history: nothing else uses it)
					os.Remove(filepath.Join(webDir48(id), s.File+".png"))
				}
			}
			f.Unlock()
		}
	}
}

func captureFrames48(id string, start, end float64) []shot48 {
	v, ok := feeds48.Load(id)
	if !ok {
		return nil
	}
	f := v.(*webFeed48)
	f.Lock()
	defer f.Unlock()
	var result []shot48
	for _, p := range f.frames[max(0, shotIndex48(f.frames, start)):] {
		if p.T >= end {
			break
		}
		if p.File != "" {
			f.files[p.File] = true
			if f.owners == nil {
				f.owners = map[string]int{}
			}
			f.owners[p.File]++
		}
		result = append(result, shot48{max(0, p.T-start), p.File})
	}
	return result
}

// Saved playback reads only local pixels, never reconnecting to a widget.
type webPreview48 struct {
	sync.Mutex
	want, loaded string
	pic          *Frame
	seq          uint32
	busy         bool
}

func (v *webPreview48) frame(path string, wake func()) (*Frame, bool) {
	v.Lock()
	defer v.Unlock()
	v.want = path
	if !v.busy && v.loaded != path {
		v.busy = true
		go func() {
			for {
				v.Lock()
				name := v.want
				v.seq++
				seq := v.seq
				v.Unlock()
				data, err := os.ReadFile(name)
				var p *Frame
				if err == nil {
					p, _ = pngFrame48(data, seq, false)
				}
				v.Lock()
				v.pic, v.loaded = p, name
				again := v.want != name
				v.busy = again
				v.Unlock()
				if wake != nil {
					wake()
				}
				if !again {
					return
				}
			}
		}()
	}
	return v.pic, v.loaded == path && v.pic == nil
}
func (s *sceneEditor) browserFrame(u *UI, id string) (*Frame, string) {
	if s.target == "" {
		u.shows488(4)
		if v, ok := feeds48.Load(id); ok {
			f := v.(*webFeed48)
			f.Lock()
			defer f.Unlock()
			if f.failure != nil {
				return nil, browserMessage48(f.failure)
			}
			if f.pic != nil {
				return f.pic, f.note
			}
		}
		return nil, "Getting the overlay ready…"
	}
	frames := s.Web[id]
	i := shotIndex48(frames, s.clock)
	if i < 0 {
		return nil, ""
	}
	if !hexID48(id, 24) || !hexID48(frames[i].File, 64) {
		return nil, "Invalid browser data"
	}
	if s.cached == nil {
		s.cached = map[string]*webPreview48{}
	}
	if s.cached[id] == nil {
		s.cached[id] = &webPreview48{}
	}
	p, bad := s.cached[id].frame(filepath.Join(webDir48(id), frames[i].File+".png"), u.eng.wake)
	if bad {
		return nil, "Browser image missing"
	}
	return p, ""
}

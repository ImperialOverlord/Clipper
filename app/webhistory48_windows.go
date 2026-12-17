package main

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sort"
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
	frames  []shot48
	pic     *Frame
	failure error
	raw     string
	allow   bool
	cancel  context.CancelFunc
	done    chan struct{}
	files   map[string]bool // a saved scene owns this image
	owners  map[string]int  // 1.48.8: how many saved clips still use it (released once drawn into them)
}

var feeds48 sync.Map

func webDir48(id string) string { return filepath.Join(sceneDir48(), "browser", id) }
func hexID48(id string, n int) bool {
	_, err := hex.DecodeString(id)
	return err == nil && len(id) == n
}
func newFeed48(raw string, e *Engine, allow bool) (string, error) {
	if !validURL48(raw) {
		return "", errors.New("Enter an HTTP or HTTPS widget URL")
	}
	if browserPath48() == "" {
		return "", errors.New("Install Microsoft Edge or Chrome for browser overlays")
	}
	ctx, cancel := context.WithCancel(context.Background())
	id := fmt.Sprintf("%x", sha256.Sum256([]byte(fmt.Sprint(time.Now().UnixNano()))))[:24]
	f := &webFeed48{raw: raw, allow: allow, cancel: cancel, done: make(chan struct{}), files: map[string]bool{}}
	feeds48.Store(id, f)
	go func() {
		defer close(f.done)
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
		save := func(b []byte) error {
			t := now48()
			seq++
			pic, err := pngFrame48(b, seq)
			if err != nil {
				return err
			}
			key := fmt.Sprintf("%x", sha256.Sum256(b))
			f.Lock()
			_, exists := f.files[key]
			f.Unlock()
			if !exists {
				if seq == 1 {
					if err = os.MkdirAll(dir, 0700); err != nil {
						return err
					}
				}
				if err = os.WriteFile(filepath.Join(dir, key+".png"), b, 0600); err != nil {
					return err
				}
				used += int64(len(b))
				sizes[key] = int64(len(b))
			}
			f.Lock()
			if !exists {
				f.files[key] = false
			}
			refs[key]++
			f.frames = append(f.frames, shot48{t, key})
			if seq%30 == 0 || used > 384<<20 {
				pruneFeed48(f, dir, t, &used, refs, sizes)
			}
			f.pic = pic
			f.Unlock()
			wake()
			return nil
		}
		// 1.48.8: the browser runs while its frames can be recorded (the buffer or a recording on) or Clipper's window is
		// open (adding, editing and seeing the overlay); minimized with nothing recording, it's closed entirely (no process,
		// no memory) after a few seconds, and opened again the moment it's wanted
		var err error
		var retry time.Duration
		for ctx.Err() == nil {
			for !feedWanted48(e) {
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
					if !feedWanted48(e) {
						close(paused)
						stopRun()
						return
					}
				}
			}()
			before, began := seq, time.Now()
			err = runPage48(run, raw, allow, save)
			// Use the other installed browser on retry, with its own disposable profile.
			var pe *os.PathError
			if seq == 0 && run.Err() == nil && err != nil && !errors.As(err, &pe) && !errors.Is(err, errStorage48) && !errors.Is(err, errPermission48) {
				select {
				case <-run.Done():
				case <-time.After(time.Second):
					err = runBrowser483(run, raw, allow, save, 1)
				}
			}
			stopRun()
			select {
			case <-paused: // (not wanted any more: closed, not failed)
				f.Lock()
				f.pic = nil
				f.Unlock()
				wake()
				continue
			default:
			}
			// 1.48.8: an overlay that was working and whose browser then quit or stopped answering is started again (the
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
	return id, nil
}

// feedWanted48: capture can record the overlay, or Clipper's window is open (minimized for 5 s with nothing recording: not)
// (1.48.8: it used to also need a live layer already showing this browser - a just-added link has none yet, so its
// browser never started and the layer stayed on "Connecting to browser…")
func feedWanted48(e *Engine) bool {
	if webNeeded48.Load() || e == nil {
		return true
	}
	if !e.hidden.Load() {
		hiddenSince48.Store(0)
		return true
	}
	now := time.Now().UnixNano()
	hiddenSince48.CompareAndSwap(0, now)
	return now-hiddenSince48.Load() < int64(5*time.Second)
}

var hiddenSince48 atomic.Int64

// pruneFeed48 (1.48.8): frames older than any clip can reach, and the oldest ones past the disk budget, are let go of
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
					p, _ = pngFrame48(data, seq)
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
		if v, ok := feeds48.Load(id); ok {
			f := v.(*webFeed48)
			f.Lock()
			defer f.Unlock()
			if f.failure != nil {
				return nil, browserMessage48(f.failure)
			}
			if f.pic != nil {
				return f.pic, ""
			}
		}
		return nil, "Connecting to browser…"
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

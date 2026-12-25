package main

import (
	"context"
	"encoding/json"
	"errors"
	"log"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
	"unicode/utf16"
	"unsafe"
)

type layer48 struct {
	Path       string
	Web        string  `json:",omitempty"`
	X, Y, W    float64 // fractions of free space, width as a fraction of frame
	Start, End float64 // media epoch, visibility end, in source seconds
	From       float64
	Off        bool `json:",omitempty"` // 1.48: switched off in Layers (kept, not shown, not recorded)
}
type scene48 struct {
	Layers []layer48
	Web    map[string][]shot48 `json:",omitempty"`
}

var sceneRevision48 atomic.Uint64

type sceneEditor struct {
	revision uint64
	scene48
	cached    map[string]*webPreview48
	addingWeb bool
	panel     bool // 1.48: the Layers list (a switch per overlay) is open
	anim      bool // it's unrolling or rolling up (the view below is resized every frame then)
	editWeb   int  // the browser layer whose address is being changed (-1 none)
	address   string
	target    string
	loaded    bool
	selected  int
	dx, dy    float64
	dirty     bool
	clock     float64
	dec       map[string]*decoder48
}

var history48 struct {
	sync.Mutex
	live []layer48
	past []layer48
}
var k48 = syscall.NewLazyDLL("kernel32.dll")
var counter48 = k48.NewProc("QueryPerformanceCounter")
var freq48 = func() float64 {
	var n int64
	k48.NewProc("QueryPerformanceFrequency").Call(uintptr(unsafe.Pointer(&n)))
	return float64(n)
}()

func now48() float64 {
	var n int64
	counter48.Call(uintptr(unsafe.Pointer(&n)))
	return float64(n) / freq48
}
func sceneDir48() string { return filepath.Join(filepath.Dir(settingsPath()), "scenes48") }
func sceneHash48(path string) string {
	h := uint64(14695981039346656037)
	for _, c := range utf16.Encode([]rune(path)) {
		h = (h ^ uint64(c)) * 1099511628211
	}
	return filepath.Join(sceneDir48(), strconv.FormatUint(h, 10)+".json")
}

// sceneFile48: a clip's saved overlays. 1.48: found by the path as Windows sees it - letter case, \\?\ and . / ..
// don't matter. They were found by the exact spelling: the engine wrote "...\Roblox\clip.mkv" while the Library listed the
// folder as it is on disk ("...\roblox\..."), so the clip played without its overlays. (Old files: by their old name.)
func sceneFile48(path string) string {
	key := strings.TrimPrefix(path, `\\?\`)
	if a, err := filepath.Abs(key); err == nil {
		key = a
	}
	f := sceneHash48("n:" + strings.ToLower(filepath.Clean(key)))
	if _, err := os.Stat(f); os.IsNotExist(err) {
		if old := sceneHash48(path); old != f {
			if _, err := os.Stat(old); err == nil {
				return old
			}
		}
	}
	return f
}
func init() {
	moveScene488 = func(from, to string) {
		if f := sceneFile48(from); exists488(f) {
			os.Rename(f, sceneFile48(to))
		}
	}
}
func write48(path string, s scene48) error {
	f := sceneFile48(path)
	if len(s.Layers) == 0 {
		err := os.Remove(f)
		if os.IsNotExist(err) {
			return nil
		}
		return err
	}
	b, err := json.Marshal(s)
	if err != nil {
		return err
	}
	if err = os.MkdirAll(sceneDir48(), 0700); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(sceneDir48(), "scene-")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	_, err = tmp.Write(b)
	ce := tmp.Close()
	if err != nil {
		return err
	}
	if ce != nil {
		return ce
	}
	return os.Rename(tmp.Name(), f)
}
func (s *scene48) migrate() {
	var kept []layer48
	for _, l := range s.Layers {
		if l.Web != "" || filepath.IsAbs(l.Path) {
			kept = append(kept, l)
		}
	}
	s.Layers = kept
}
func saveCapture48(data []byte) error {
	var e struct {
		SavedScene  string
		First, Last int64
		Burn        string // 1.48: the engine waits for the overlays to be drawn into this (unpublished) clip
	}
	if json.Unmarshal(data, &e) != nil || e.SavedScene == "" {
		return nil
	}
	start, end := float64(e.First)/freq48, float64(e.Last)/freq48
	var sc scene48
	history48.Lock()
	for _, list := range [][]layer48{history48.past, history48.live} {
		for _, l := range list {
			if l.Off || l.From >= end || (l.End > 0 && l.End <= start) {
				continue
			}
			l.Start -= start
			l.From = max(0, l.From-start)
			if l.End > 0 {
				l.End -= start
			}
			sc.Layers = append(sc.Layers, l)
		}
	}
	history48.Unlock()
	for _, l := range sc.Layers {
		if l.Web == "" {
			continue
		}
		if sc.Web == nil {
			sc.Web = map[string][]shot48{}
		}
		if _, ok := sc.Web[l.Web]; !ok {
			sc.Web[l.Web] = captureFrames48(l.Web, start, end)
		}
	}
	// Never freeze a failed page over subsequent footage.
	kept := sc.Layers[:0]
	for _, l := range sc.Layers {
		if l.Web != "" {
			frames := sc.Web[l.Web]
			if len(frames) == 0 {
				continue
			}
			if last := frames[len(frames)-1]; last.File == "" {
				if last.T <= l.From {
					continue
				}
				if l.End == 0 || l.End > last.T {
					l.End = last.T
				}
			}
		}
		kept = append(kept, l)
	}
	sc.Layers = kept
	if e.Burn != "" { // drawn in before the clip is put in its folder; the engine waits for the answer
		if len(sc.Layers) == 0 {
			burnReply48(e.Burn, true) // (nothing showing during the clip: nothing to draw)
			return nil
		}
		burnQ48 <- burnJob48{e.SavedScene, sc, e.Burn}
		return nil
	}
	if err := write48(e.SavedScene, sc); err != nil {
		return err
	}
	sceneRevision48.Add(1)
	if len(sc.Layers) > 0 {
		burnPending48(e.SavedScene, true)
		burnQ48 <- burnJob48{e.SavedScene, sc, ""}
	}
	return nil
}

// burnReply48: tells the engine a clip's overlays are drawn in (or couldn't be) - set by the engine's reader
var burnReply48 = func(token string, ok bool) {}

// 1.48: overlays are drawn into each new clip (scene48.burn), one clip at a time in the background. Done: the clip has them
// for good and its saved layout is removed (nothing drawn twice); failed: the layout stays beside the clip as before.
var errClipChanged48 = errors.New("the clip changed while its overlays were drawn")

type burnJob48 struct {
	path  string
	sc    scene48
	token string // (the engine waits for this one: answered, never kept as pending)
}

var burnQ48 = func() chan burnJob48 {
	q := make(chan burnJob48, 64)
	loop48("overlays", func() {
		for j := range q {
			jobs48.Add(1)
			func() { defer jobs48.Add(-1); burnOne48(j) }()
		}
	})
	return q
}()

// (a render cut short by Clipper closing is done again at the next start: burnResume48)
var burnCtx48, burnStop48 = context.WithCancel(context.Background())

func burnPending48(path string, add bool) {
	burnMu48.Lock()
	defer burnMu48.Unlock()
	f := filepath.Join(sceneDir48(), "burn-pending.json")
	var list []string
	if b, err := os.ReadFile(f); err == nil {
		json.Unmarshal(b, &list)
	}
	out := list[:0]
	for _, p := range list {
		if p != path {
			out = append(out, p)
		}
	}
	if add {
		out = append(out, path)
	}
	if len(out) == 0 {
		os.Remove(f)
	} else if b, err := json.Marshal(out); err == nil {
		os.WriteFile(f, b, 0o600)
	}
}

var burnMu48 sync.Mutex

// burnResume48: clips whose overlays weren't drawn in yet when Clipper closed (their saved layout is still there)
func burnResume48() {
	b, err := os.ReadFile(filepath.Join(sceneDir48(), "burn-pending.json"))
	if err != nil {
		return
	}
	var list []string
	json.Unmarshal(b, &list)
	for _, p := range list {
		var sc scene48
		if _, e := os.Stat(p); e != nil {
			burnPending48(p, false)
		} else if b, e := os.ReadFile(sceneFile48(p)); e != nil || json.Unmarshal(b, &sc) != nil || len(sc.Layers) == 0 {
			burnPending48(p, false)
		} else {
			burnQ48 <- burnJob48{p, sc, ""}
		}
	}
}

func burnOne48(j burnJob48) {
	if j.token != "" {
		err := burnCtx48.Err()
		if err == nil {
			ctx, cancel := context.WithTimeout(burnCtx48, 25*time.Minute)
			err = j.sc.burn(ctx, j.path)
			cancel()
		}
		if err != nil && !errors.Is(err, errClipChanged48) {
			log.Print("overlays not drawn into a new clip: ", err)
		}
		burnReply48(j.token, err == nil)
		return
	}
	if burnCtx48.Err() != nil {
		return
	}
	ctx, cancel := context.WithTimeout(burnCtx48, time.Hour)
	defer cancel()
	var err error
	for try := 0; try < 3; try++ {
		if err = j.sc.burn(ctx, j.path); err == nil || errors.Is(err, errClipChanged48) || ctx.Err() != nil {
			break // (changed: the newer clip comes with its own job; closing: done at the next start)
		}
		time.Sleep(2 * time.Second)
	}
	if burnCtx48.Err() != nil {
		return
	}
	burnPending48(j.path, false)
	if err != nil {
		if !errors.Is(err, errClipChanged48) {
			log.Print("overlays not drawn into ", j.path, ": ", err)
		}
		return
	}
	os.Remove(sceneFile48(j.path))
	releaseShots48(j.sc)
	sceneRevision48.Add(1)
}

func (s *sceneEditor) commit(u *UI) {
	s.dirty = false
	u.changed = true
	if s.target != "" {
		if write48(s.target, s.scene48) != nil {
			u.say("Could not save overlays")
		}
		return
	}
	history48.Lock()
	t := now48()
	// Commit a complete ordered layout at each edit. A layer move or
	// reorder must not change the z-order of earlier footage.
	for _, old := range history48.live {
		old.End = t
		history48.past = append(history48.past, old)
	}
	for i := range s.Layers {
		s.Layers[i].From = t
	}
	history48.live = append([]layer48(nil), s.Layers...)
	history48.Unlock()
	switchWeb48(s.Layers)
	s.tellEngine() // (at once: it was only told while the screen was shown, and a layer switched on stayed out of what's recorded until then)
	u.keepLive48(s.Layers)
}

var liveSave48 struct {
	sync.Mutex // one is being written
	newest     atomic.Uint64
}

// keepLive48: the live layout to its file, off the window's thread; the newest one counts
func (u *UI) keepLive48(layers []layer48) {
	n := liveSave48.newest.Add(1)
	layers = append([]layer48(nil), layers...)
	job48("live overlays", func() {
		liveSave48.Lock()
		defer liveSave48.Unlock()
		if n != liveSave48.newest.Load() {
			return
		}
		if err := remember487(layers); err != nil {
			log.Print(err)
			u.eng.links.mu.Lock()
			u.eng.links.notice = "Could not save the live overlay layout. Check free space."
			u.eng.links.mu.Unlock()
			if u.eng.wake != nil {
				u.eng.wake()
			}
		}
	})
}
func (s *sceneEditor) load(u *UI, path string) {
	if s.loaded && s.target == path && (path == "" || s.revision == sceneRevision48.Load()) {
		return
	}
	if s.dirty {
		s.commit(u)
	}
	*s = sceneEditor{revision: sceneRevision48.Load(), target: path, loaded: true, selected: -1, editWeb: -1, panel: s.panel, dec: map[string]*decoder48{}}
	if path == "" {
		history48.Lock()
		s.Layers = append(s.Layers, history48.live...)
		history48.Unlock()
	} else if b, err := os.ReadFile(sceneFile48(path)); err == nil {
		if json.Unmarshal(b, &s.scene48) != nil {
			u.say("Cannot read overlays")
		} else {
			s.migrate()
		}
	}
	s.selected = len(s.Layers) - 1
}
func pick48() string {
	var file [32768]uint16
	filter := utf16.Encode([]rune("Pictures, GIFs and video\x00*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif;*.mov;*.mp4;*.mkv;*.avi;*.webm;*.m4v;*.apng\x00All files\x00*.*\x00\x00"))
	var o struct {
		Size                           uint32
		Owner, Instance                uintptr
		Filter, Custom                 *uint16
		MaxCustom, Index               uint32
		File                           *uint16
		Max                            uint32
		Title                          *uint16
		MaxTitle                       uint32
		Dir, Caption                   *uint16
		Flags                          uint32
		Offset, Ext                    uint16
		Default                        *uint16
		Data, Hook, Template, Reserved uintptr
		R, Ex                          uint32
	}
	o.Size = uint32(unsafe.Sizeof(o))
	o.Filter = &filter[0]
	o.Index = 1
	o.File = &file[0]
	o.Max = uint32(len(file))
	o.Flags = 0x180c
	if theWin != nil {
		o.Owner = theWin.hwnd
	}
	if r, _, _ := pGetOpenFileNameW.Call(uintptr(unsafe.Pointer(&o))); r == 0 {
		return ""
	}
	return syscall.UTF16ToString(file[:])
}

// liveLayersOn48 (1.48): an overlay layer is switched on - new clips get it drawn in before they're put in their folder
func liveLayersOn48() bool {
	history48.Lock()
	defer history48.Unlock()
	for _, l := range history48.live {
		if !l.Off {
			return true
		}
	}
	return false
}

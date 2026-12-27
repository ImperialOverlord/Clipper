package main

// What the window showed when Clipper was last open - the settings' controls, their tips, the lists - is kept, so the next start
// has the whole page in its first picture instead of an empty one until the engine has started and answered. The engine's own
// state takes over as soon as it's there. The file is a cache: gone, damaged, from another version or older than the settings
// themselves, it isn't used and the start waits for the engine, as it always did.

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"sync"
)

type lastState struct {
	Version  string
	Settings string // of clipper.ini: changed since (an older Clipper, by hand), and this no longer says how things are
	Ctl      []Ctl
	Tips     map[int]string
	Lib      []LibItem
	Queue    []QItem
	BaseDir  string
	Clip     int
	NoBlur   int
}

const lastClips = 240 // of the library: what the first screen can show, not all of a big one

func lastStatePath() string {
	d := os.Getenv("LOCALAPPDATA")
	if d == "" {
		return ""
	}
	return filepath.Join(d, "Clipper", "cache", "window.dat")
}
func iniSum() string {
	b, _ := os.ReadFile(filepath.Join(filepath.Dir(settingsPath()), "clipper.ini"))
	h := sha256.Sum256(b)
	return hex.EncodeToString(h[:8])
}

// loadLast: into an engine state that nothing has reached yet
func (st *EngineState) loadLast() bool {
	b, err := os.ReadFile(lastStatePath())
	if err != nil || len(b) < 40 || len(b) > 8<<20 {
		return false
	}
	sum := sha256.Sum256(b[32:])
	var l lastState
	if !bytes.Equal(sum[:], b[:32]) || json.Unmarshal(b[32:], &l) != nil || l.Version != appVersion || l.Settings != iniSum() || len(l.Ctl) == 0 {
		return false
	}
	st.mu.Lock()
	defer st.mu.Unlock()
	if st.hellos > 0 {
		return false
	}
	for _, c := range l.Ctl {
		st.ctl[c.I] = c
	}
	if l.Tips != nil {
		st.tips = l.Tips
	}
	st.lib.Items, st.q.Items, st.baseDir = l.Lib, l.Queue, l.BaseDir
	st.misc = Misc{Clip: l.Clip, Starting: l.Clip, NoBlur: l.NoBlur}
	st.last, st.lastQ, st.lastLib = true, true, true
	st.gen.Add(1)
	return true
}

// Ready: the pages can be drawn - by the engine's word, or from last time until it has said something
func (st *EngineState) Ready() (bool, string) {
	st.mu.Lock()
	defer st.mu.Unlock()
	return st.up || st.last && st.hellos == 0 && st.err == "", st.err
}

var lastSaved struct {
	mu  sync.Mutex
	sum [32]byte
}

// saveLast writes the file when what's in it changed
func (st *EngineState) saveLast() {
	p := lastStatePath()
	st.mu.Lock()
	if st.hellos == 0 || p == "" || len(st.ctl) == 0 {
		st.mu.Unlock()
		return
	}
	l := lastState{Version: appVersion, BaseDir: st.baseDir, Clip: st.misc.Clip, NoBlur: st.misc.NoBlur}
	for id, c := range st.ctl {
		if id == IDC_STATUS {
			c.T = ""
		}
		l.Ctl = append(l.Ctl, c)
	}
	l.Lib = append(l.Lib, st.lib.Items[:min(len(st.lib.Items), lastClips)]...)
	for _, q := range st.q.Items {
		if q.St != 1 && len(l.Queue) < lastClips { // (one being blurred isn't, next time)
			l.Queue = append(l.Queue, q)
		}
	}
	tips := make(map[int]string, len(st.tips)) // (the engine may add to its own while this is being written)
	for k, v := range st.tips {
		tips[k] = v
	}
	l.Tips = tips
	st.mu.Unlock()
	sort.Slice(l.Ctl, func(i, j int) bool { return l.Ctl[i].I < l.Ctl[j].I }) // (the same state is the same file: not written again)
	for i := range l.Lib {
		l.Lib[i].Sel = 0
	}
	l.Settings = iniSum()
	b, err := json.Marshal(l)
	if err != nil {
		return
	}
	sum := sha256.Sum256(b)
	lastSaved.mu.Lock()
	defer lastSaved.mu.Unlock()
	if sum == lastSaved.sum {
		return
	}
	os.MkdirAll(filepath.Dir(p), 0o755)
	tmp := p + ".new"
	if os.WriteFile(tmp, append(sum[:], b...), 0o644) == nil && os.Rename(tmp, p) == nil {
		lastSaved.sum = sum
	}
}

// notYet: what may not be sent while a list on the screen is last time's: it names a clip by its place in a list the engine is only
// now making
func (st *EngineState) notYet(f ...string) bool {
	st.mu.Lock()
	defer st.mu.Unlock()
	switch f[0] {
	case "trkadd", "trkdel", "trkmono", "trkmove": // (audio devices and screens: one may have been plugged in or out since)
		return st.last
	case "set":
		return st.last && len(f) > 1 && f[1] == strconv.Itoa(IDC_MON)
	case "lsel", "viewport":
		return st.lastLib
	case "qsel", "qact":
		return st.lastQ
	}
	return false
}

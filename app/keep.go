package main

// The settings, kept safe from older versions. An older Clipper writes the settings it knows and drops the rest, so a
// second copy of them lives in a folder of its own ("Clipper Settings", beside Clipper's), which no older version has
// ever written to or deleted. At the start, what an older version left out or reset comes back from there. What was
// changed on purpose stays: this version marks the files it writes, and a marked file is never touched.

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"log"
	"os"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

const (
	keptSchema = 1
	iniMark    = "saved_by" // (main.cpp's saveSettings writes it too)
)

var keptFiles = []string{"app.json", "library-settings.json", "clipper.ini", "blur-config.cfg", "blur-config-2.cfg", "blur-config-3.cfg", bookFile18}

// (which of them are the blur configs)
var keptConfigs = keptFiles[3:6]

type fileSet map[string][]byte

type keptIndex struct {
	Schema int
	By     string
	Files  map[string]string // name: sha256
}

func settingsDir() string { return filepath.Dir(settingsPath()) }
func keptDir() string     { return filepath.Join(filepath.Dir(settingsDir()), "Clipper Settings") }

type object = map[string]any

func jsonObject(b []byte) object {
	d := json.NewDecoder(bytes.NewReader(b))
	d.UseNumber()
	var o object
	if d.Decode(&o) != nil {
		return nil
	}
	return o
}

// usable: a settings file that can be read back
func usable(name string, b []byte) bool {
	switch filepath.Ext(name) {
	case ".json":
		return jsonObject(b) != nil && json.Valid(b)
	case ".ini":
		_, m := iniRead(b)
		return len(m) > 0
	}
	return cfgValues(b) != nil
}

func readFiles(dir string) fileSet {
	s := fileSet{}
	for _, n := range keptFiles {
		if b, err := os.ReadFile(filepath.Join(dir, n)); err == nil && usable(n, b) {
			s[n] = b
		}
	}
	return s
}

func sumOf(b []byte) string { h := sha256.Sum256(b); return hex.EncodeToString(h[:]) }

// readKept: the newest copy that's whole (nil: there's none)
func readKept(root string) fileSet {
	for _, gen := range []string{"current", "previous"} {
		if dir := filepath.Join(root, gen); wholeCopy(dir) {
			return readFiles(dir)
		} else if _, err := os.Stat(dir); err == nil {
			log.Print("Settings copy damaged: ", dir)
		}
	}
	return nil
}

var keeping sync.Mutex

// keepSettings: the settings as they are now into the copy; the one before it stays as "previous"
func keepSettings(dir, root string) error {
	keeping.Lock()
	defer keeping.Unlock()
	now, old := readFiles(dir), readKept(root)
	next, cur, prev := filepath.Join(root, "next"), filepath.Join(root, "current"), filepath.Join(root, "previous")
	same := old != nil && wholeCopy(cur)
	for _, n := range keptFiles {
		if now[n] == nil && old[n] != nil { // (missing or damaged there: the copy keeps what it has)
			now[n] = old[n]
		}
		same = same && bytes.Equal(now[n], old[n])
	}
	if same || len(now) == 0 {
		return nil
	}
	os.RemoveAll(next)
	if err := os.MkdirAll(next, 0o755); err != nil {
		return err
	}
	ix := keptIndex{keptSchema, appVersion, map[string]string{}}
	for n, b := range now {
		if err := publishSettings(filepath.Join(next, n), b); err != nil {
			return err
		}
		ix.Files[n] = sumOf(b)
	}
	b, _ := json.MarshalIndent(ix, "", "  ")
	if err := publishSettings(filepath.Join(next, "index.json"), b); err != nil {
		return err
	}
	if wholeCopy(cur) { // (a damaged one never takes the good one's place)
		os.RemoveAll(prev)
		if err := os.Rename(cur, prev); err != nil {
			return err
		}
	} else {
		os.RemoveAll(cur)
	}
	return os.Rename(next, cur)
}

func wholeCopy(dir string) bool {
	var ix keptIndex
	b, err := os.ReadFile(filepath.Join(dir, "index.json"))
	if err != nil || json.Unmarshal(b, &ix) != nil || len(ix.Files) == 0 {
		return false
	}
	for n, sum := range ix.Files {
		if f, err := os.ReadFile(filepath.Join(dir, n)); err != nil || sumOf(f) != sum {
			return false
		}
	}
	return true
}

var keepDue atomic.Bool

// keepSoon: something was changed. The copy is brought up to date a moment later, once for all changes until then
func keepSoon() {
	if !keepReady.Load() || !keepDue.CompareAndSwap(false, true) {
		return
	}
	time.AfterFunc(2*time.Second, func() {
		defer caught48("settings copy")
		keepDue.Store(false)
		keepNow()
		if f := stateKept.Load(); f != nil {
			(*f)()
		}
	})
}

var stateKept atomic.Pointer[func()] // (laststate.go)
var keepReady atomic.Bool            // (set once the start has looked at both)

func keepNow() {
	if !keepReady.Load() {
		return
	}
	if err := keepSettings(settingsDir(), keptDir()); err != nil {
		log.Print("Settings copy: ", err)
	}
}

// ---- at the start

// restoreSettings brings back what an older Clipper dropped (before anything reads the settings)
func restoreSettings() []string {
	back := bringBack()
	keepNow()
	return back
}

func bringBack() (back []string) {
	defer caught48("settings copy")
	defer keepReady.Store(true)
	dir, root := settingsDir(), keptDir()
	if kept := readKept(root); kept != nil {
		live := readFiles(dir)
		if live["app.json"] == nil { // damaged or gone: the last good one, if an older Clipper wrote it after the copy was made
			if b, err := os.ReadFile(settingsPath() + ".bak"); err == nil && usable("app.json", b) && jsonObject(b)["savedBy"] == nil && newer(settingsPath()+".bak", filepath.Join(root, "current", "index.json")) {
				live["app.json"] = b
			}
		}
		for n, b := range mergeSettings(live, kept) {
			p := filepath.Join(dir, n)
			if old, err := os.ReadFile(p); err == nil { // (what it replaces stays readable)
				os.MkdirAll(filepath.Join(root, "replaced"), 0o755)
				os.WriteFile(filepath.Join(root, "replaced", n), old, 0o644)
			}
			os.MkdirAll(dir, 0o755)
			if err := publishSettings(p, b); err != nil {
				log.Print("Settings: ", n, " not restored: ", err)
				continue
			}
			back = append(back, n)
		}
		if len(back) > 0 {
			log.Print("Settings brought back after an older version: ", strings.Join(back, ", "))
		}
	}
	return back
}

// mergeSettings: the files that change, with what an older version left out of them (or reset) put back
func mergeSettings(live, kept fileSet) fileSet {
	out := fileSet{}
	app, lib := jsonObject(live["app.json"]), jsonObject(live["library-settings.json"])
	kapp, klib := jsonObject(kept["app.json"]), jsonObject(kept["library-settings.json"])
	inih, ini := iniRead(live["clipper.ini"])
	_, kini := iniRead(kept["clipper.ini"])
	oldApp, oldLib, oldIni := app != nil && app["savedBy"] == nil, lib != nil && lib["SavedBy"] == nil, len(ini) > 0 && ini[iniMark] == ""
	older := oldApp || oldLib || oldIni // an older Clipper has saved something here

	w := writer16{}
	if oldApp {
		w.v48, w.v49 = app["hideHome"] != nil, app["plainCards"] != nil
	}
	w.v15 = w.v49 && (lib != nil && lib["NamesMoved"] == true)
	put := func(name string, o object) {
		if b, err := json.MarshalIndent(o, "", "  "); err == nil {
			out[name] = b
		}
	}
	switch {
	case kapp == nil:
	case app == nil || oldApp && w.changes(app, kapp, jsonOf(defaultSettings()), reflect.TypeOf(Settings{})).reset():
		out["app.json"] = kept["app.json"]
		if klib != nil && (lib == nil || oldLib && emptied(lib, klib)) {
			out["library-settings.json"] = kept["library-settings.json"]
			lib, oldLib = nil, false
		}
	case oldApp:
		if w.fill(app, kapp, reflect.TypeOf(Settings{})) {
			put("app.json", app)
		}
	}
	switch {
	case klib == nil || out["library-settings.json"] != nil:
	case lib == nil:
		out["library-settings.json"] = kept["library-settings.json"]
	case oldLib:
		changed := w.fill(lib, klib, reflect.TypeOf(libraryPreferences{}))
		// every custom game gone at once: wiped, not removed one by one. The only one there was: if the rest of the file went with it
		if a, _ := klib["Profiles"].([]any); emptied(lib, klib) && (len(a) > 1 || w.changes(lib, klib, jsonOf(libraryPreferences{}), reflect.TypeOf(libraryPreferences{})).back > 1) {
			lib["Profiles"], changed = a, true
		}
		if changed {
			put("library-settings.json", lib)
		}
	}
	switch {
	case len(kini) == 0:
	case len(ini) == 0:
		out["clipper.ini"] = kept["clipper.ini"]
	case oldIni:
		var c change
		for k, d := range iniDefaults {
			if v, ok := kini[k]; ok && ini[k] != "" {
				c.add(ini[k] == v, ini[k] == d, v == d)
			}
		}
		if c.reset() {
			out["clipper.ini"] = kept["clipper.ini"]
			break
		}
		add := map[string]string{}
		for k, v := range kini {
			if _, ok := ini[k]; !ok && k != iniMark && !strings.HasPrefix(k, "track") {
				add[k] = v
			}
		}
		if a, b := atoi(ini["settings_rev"]), atoi(kini["settings_rev"]); a < b { // (what was brought up to date once isn't again)
			add["settings_rev"] = kini["settings_rev"]
		}
		if len(add) > 0 {
			out["clipper.ini"] = iniWith(live["clipper.ini"], inih, add)
		}
	}
	if live[bookFile18] == nil && kept[bookFile18] != nil { // (no older version writes it)
		out[bookFile18] = kept[bookFile18]
	}
	for _, n := range keptConfigs {
		if kept[n] == nil {
			continue
		}
		if live[n] == nil || older && !bytes.Equal(live[n], kept[n]) && cfgWasReset(live[n], kept[n]) {
			out[n] = kept[n]
		}
	}
	for n, b := range out {
		if bytes.Equal(b, live[n]) {
			delete(out, n)
		}
	}
	return out
}

func atoi(s string) int { n, _ := strconv.Atoi(strings.TrimSpace(s)); return n }

// writer16: which settings the Clipper that wrote the file knew. A setting it knew and left out was turned off there
type writer16 struct{ v48, v49, v15 bool }

func (w writer16) knew(k string) bool {
	switch k {
	case "pastFolders", "Also", "Capture":
		return w.v48
	case "gameColors", "iconColors", "previewWays":
		return w.v49
	case "noPresence", "discordApp", "nvidiaDir", "nvidiaPrev", "namesMoved", "LastCapture", "NamesMoved":
		return w.v15
	case "builtinGlass", "sharedGlass", "themeGlass", "cfgW", "cfgH", "cfgPW", "cfgPH", "cfgX", "cfgY", "cfgPvLen", "noob", "setupPending":
		return true // (every version has these)
	case "savedBy", "SavedBy":
		return true // (this version's mark: only this version's files have it)
	}
	return false
}

// fill: live gets what kept has and the older version didn't know, also inside the settings that are objects themselves
// and in each custom game. A game, a colour or a theme that's gone from a list the older version knew stays gone
func (w writer16) fill(live, kept object, t reflect.Type) (changed bool) {
	known := jsonFields(t)
	for k, kv := range kept {
		lv, have := live[k]
		if !have || lv == nil && kv != nil && known[k] != nil && known[k].Kind() != reflect.Ptr && known[k].Kind() != reflect.Slice && known[k].Kind() != reflect.Map {
			if !w.knew(k) {
				live[k], changed = kv, true
			}
			continue
		}
		ft := known[k]
		if ft == nil {
			continue
		}
		for ft.Kind() == reflect.Ptr {
			ft = ft.Elem()
		}
		switch la, _ := lv.([]any); ft.Kind() {
		case reflect.Struct:
			if lo, ok := lv.(object); ok {
				if ko, ok := kv.(object); ok && w.fill(lo, ko, ft) {
					changed = true
				}
			}
		case reflect.Array: // (it had fewer of them)
			if ka, _ := kv.([]any); len(ka) > len(la) && len(la) > 0 {
				live[k], changed = append(la, ka[len(la):]...), true
			}
		case reflect.Slice:
			ka, _ := kv.([]any)
			if ft.Elem().Kind() != reflect.Struct {
				continue
			}
			for _, e := range la {
				lo, _ := e.(object)
				for _, e := range ka {
					if ko, _ := e.(object); lo != nil && ko != nil && sameItem(lo, ko) {
						if w.fill(lo, ko, ft.Elem()) {
							changed = true
						}
						break
					}
				}
			}
		}
	}
	return changed
}

func sameItem(a, b object) bool {
	for _, k := range []string{"id", "Key", "Match", "Folder"} { // (a game goes by its program, one without by its folder)
		x, _ := a[k].(string)
		y, _ := b[k].(string)
		if x != "" || y != "" {
			return strings.EqualFold(x, y)
		}
	}
	return false
}

// jsonFields: a struct's settings by their name in the file
func jsonFields(t reflect.Type) map[string]reflect.Type {
	m := map[string]reflect.Type{}
	for i := 0; t.Kind() == reflect.Struct && i < t.NumField(); i++ {
		f := t.Field(i)
		n, _, _ := strings.Cut(f.Tag.Get("json"), ",")
		if n == "" {
			n = f.Name
		}
		if n != "-" && f.IsExported() {
			m[n] = f.Type
		}
	}
	return m
}

func jsonOf(v any) object {
	b, _ := json.Marshal(v)
	return jsonObject(b)
}

// emptied: the custom games that were there are all gone
func emptied(lib, klib object) bool {
	a, _ := lib["Profiles"].([]any)
	b, _ := klib["Profiles"].([]any)
	return len(a) == 0 && len(b) > 0
}

// change: how a file an older Clipper wrote differs from the copy. Of what was set differently from the defaults: how much is as it was,
// how much is back at the default; other: set to something else, or set there first
type change struct{ same, back, other int }

func (c *change) add(same, isDefault, wasDefault bool) {
	switch {
	case same && !wasDefault:
		c.same++
	case !same && isDefault:
		c.back++
	case !same:
		c.other++
	}
}

// reset: all of it is back at the defaults (a few other values may be there: an older version's own defaults, or set since). A change
// made by hand leaves the rest as it was, or isn't a default
func (c change) reset() bool {
	return c.same == 0 && c.back > 0 && (c.other == 0 || c.back >= 3 && c.back >= 2*c.other)
}

func (w writer16) changes(live, kept, def object, t reflect.Type) (c change) {
	for k := range jsonFields(t) {
		switch k {
		case "winX", "winY", "winW", "winH", "maximized", "page", "Recent", "iconColors", "previewWays", "savedBy", "SavedBy", "namesMoved", "NamesMoved", "LastCapture", "setupPending", "noob", "inlineLive":
			continue // (where the window was, what Clipper found out by itself)
		}
		if strings.HasPrefix(k, "cfg") {
			continue
		}
		lv, have := live[k]
		kv, had := kept[k]
		if !have && had && !none(kv) && !w.knew(k) {
			continue // (a setting it didn't know)
		}
		if la, ok := lv.([]any); ok && len(la) > 0 && !none(kv) && !jsonEqual(lv, def[k]) {
			c.same++ // (some of a list is still there)
			continue
		}
		c.add(jsonEqual(lv, kv) || none(lv) && none(kv), jsonEqual(lv, def[k]) || none(lv) && none(def[k]), jsonEqual(kv, def[k]) || none(kv) && none(def[k]))
	}
	return c
}

// none: not there, or an empty list (written as null, [] or not at all)
func none(v any) bool {
	switch v := v.(type) {
	case nil:
		return true
	case []any:
		return len(v) == 0
	case object:
		return len(v) == 0
	}
	return false
}

func newer(a, b string) bool {
	x, err := os.Stat(a)
	y, err2 := os.Stat(b)
	return err == nil && (err2 != nil || x.ModTime().After(y.ModTime()))
}

func jsonEqual(a, b any) bool {
	x, _ := json.Marshal(a)
	y, _ := json.Marshal(b)
	return bytes.Equal(x, y)
}

// keepUnknown: settings of a newer version, in the file on the disk, stay in it when this version saves
func keepUnknown(now, disk object, t reflect.Type) (changed bool) {
	known := jsonFields(t)
	for k, dv := range disk {
		ft := known[k]
		if ft == nil {
			if !knownFold(known, k) {
				now[k], changed = dv, true
			}
			continue
		}
		for ft.Kind() == reflect.Ptr {
			ft = ft.Elem()
		}
		switch ft.Kind() {
		case reflect.Struct:
			no, _ := now[k].(object)
			do, _ := dv.(object)
			if no != nil && do != nil && keepUnknown(no, do, ft) {
				changed = true
			}
		case reflect.Slice:
			if ft.Elem().Kind() != reflect.Struct {
				continue
			}
			na, _ := now[k].([]any)
			da, _ := dv.([]any)
			for _, e := range na {
				no, _ := e.(object)
				for _, e := range da {
					if do, _ := e.(object); no != nil && do != nil && sameItem(no, do) {
						if keepUnknown(no, do, ft.Elem()) {
							changed = true
						}
						break
					}
				}
			}
		}
	}
	return changed
}

func knownFold(m map[string]reflect.Type, k string) bool { // (encoding/json reads a name in any case)
	for n := range m {
		if strings.EqualFold(n, k) {
			return true
		}
	}
	return false
}

// withUnknown: b (this version's settings) with what only disk has
func withUnknown(b, disk []byte, t reflect.Type) []byte {
	now, d := jsonObject(b), jsonObject(disk)
	if now == nil || d == nil || !keepUnknown(now, d, t) {
		return b
	}
	if m, err := json.MarshalIndent(now, "", "  "); err == nil {
		return m
	}
	return b
}

// ---- clipper.ini: one [clipper] section of key=value lines, in the PC's own code page (or UTF-16)

// iniRead: whether it's UTF-16, and the section's settings
func iniRead(b []byte) (wide bool, m map[string]string) {
	wide = bytes.HasPrefix(b, []byte{0xFF, 0xFE})
	if wide {
		b = narrow16(b[2:])
	}
	m = map[string]string{}
	in := false
	for _, l := range strings.Split(string(b), "\n") {
		l = strings.TrimSpace(strings.TrimPrefix(l, "\ufeff"))
		if strings.HasPrefix(l, "[") {
			in = strings.EqualFold(l, "[clipper]")
			continue
		}
		if k, v, ok := strings.Cut(l, "="); in && ok && !strings.HasPrefix(l, ";") {
			m[strings.ToLower(strings.TrimSpace(k))] = strings.TrimSpace(v)
		}
	}
	return wide, m
}

func narrow16(b []byte) []byte {
	o := make([]byte, 0, len(b)/2)
	for i := 0; i+1 < len(b); i += 2 {
		if b[i+1] != 0 {
			o = append(o, 0xFF) // (never matches anything: only plain keys and numbers are looked at)
		} else {
			o = append(o, b[i])
		}
	}
	return o
}

// iniWith: the file with more settings in its section (one that's there is replaced)
func iniWith(b []byte, wide bool, add map[string]string) []byte {
	if wide {
		return b // (Clipper has never written one like this: left as it is)
	}
	var o []string
	in, done := false, false
	put := func() {
		if in && !done {
			for len(o) > 0 && strings.TrimSpace(o[len(o)-1]) == "" {
				o = o[:len(o)-1]
			}
			for k, v := range add {
				o = append(o, k+"="+v+"\r")
			}
			done = true
		}
	}
	for _, l := range strings.Split(string(b), "\n") {
		t := strings.TrimSpace(l)
		if strings.HasPrefix(t, "[") {
			put()
			in = strings.EqualFold(t, "[clipper]")
		} else if k, _, ok := strings.Cut(t, "="); in && ok {
			if _, dup := add[strings.ToLower(strings.TrimSpace(k))]; dup {
				continue
			}
		}
		o = append(o, l)
	}
	put()
	return []byte(strings.Join(append(o, ""), "\n"))
}

// iniDefaults: what the engine takes for a setting that isn't there (main.cpp's loadSettings)
var iniDefaults = map[string]string{"monitor": "0", "width": "0", "height": "0", "fps": "60", "bitrate_mbps": "50", "preset": "1", "clip_seconds": "30", "show_cursor": "1",
	"rate_control": "0", "cq": "24", "buffer_temp_file": "0", "audio_pcm": "0", "delete_originals": "0", "blur_config": "1", "fps_mode": "0", "auto_blur": "1", "smart_blur_quality": "2", "config_chain": "0", "turbo": "0",
	"dynamic_blur": "1", "cam_model": "1", "no_blocks": "1", "export_now_date": "1", "drag_lock": "1", "even_timing": "1", "hud_sharp": "1", "linear_light": "0", "auto_config": "1",
	"path_debug": "0", "av1_output": "0", "rec_h264": "0", "watch_on": "0", "custom_mb": "25", "copy_when_done": "0", "export_4k": "0", "file_type_on": "0", "file_type": "0", "track_wavs": "0",
	"resolve_key": "0", "record_key": "0", "clipping": "1", "capture_method": "1"}

// ---- the Blur configs: "key: value" lines, never marked and never written unless one is gone or was reset

func cfgValues(b []byte) map[string]string {
	var m map[string]string
	for _, l := range strings.Split(string(b), "\n") {
		if k, c := cfgKeyOf(l); c >= 0 {
			if m == nil {
				m = map[string]string{}
			}
			m[k] = strings.TrimSpace(l[c+1:])
		}
	}
	return m
}

// cfgWasReset: nothing that had been set in it is left, and it's back at the defaults
func cfgWasReset(live, kept []byte) bool {
	l, k, def := cfgValues(live), cfgValues(kept), cfgValues([]byte(defaultBlurCfgText))
	var c change
	for _, d := range cfgDefs {
		v, ok := k[d.key]
		dv, listed := def[d.key]
		if !listed {
			dv = d.def
		}
		lv, have := l[d.key]
		if !ok && !have || d.key == "custom ffmpeg filters" {
			continue
		}
		is := func(s string, there bool) bool { return !there || s == dv || s == d.def }
		c.add(ok == have && v == lv, is(lv, have), is(v, ok))
	}
	return c.reset()
}

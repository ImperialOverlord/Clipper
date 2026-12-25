package main

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"regexp"
	"slices"
	"strings"
	"testing"
	"time"
)

const ini16 = "[clipper]\r\nsaved_by=1.6\r\nmonitor=0\r\nfps=240\r\nbitrate_mbps=80\r\nclip_seconds=45\r\nauto_blur=1\r\nsmart_blur_quality=1\r\nsettings_rev=5\r\ncapture_method=0\r\nsave_dir=D:\\Zo\xeb\r\ntrack_count=1\r\ntrack0=out:default\r\n"

func keepFixture(t *testing.T) Settings {
	t.Setenv("APPDATA", t.TempDir())
	keepReady.Store(false)
	t.Cleanup(func() { keepReady.Store(false) })
	os.MkdirAll(settingsDir(), 0o755)
	s := defaultSettings()
	s.Theme, s.LiveMs, s.MasterVol, s.ShowPreview, s.PreviewFPS, s.NoPresence, s.HideHome = "blush_glass", 250, 70, true, 144, true, true
	s.Page = pageClips
	s.Profiles = []gameProfile{{Match: `C:\G\a.exe`, Folder: "Älpha", FPS: 120, Capture: 2, LastCapture: 2, Also: []string{`D:\a.exe`}}, {Match: `C:\G\b.exe`, Folder: "Beta", Rate: 90}, {Match: `C:\G\c.exe`, Folder: "Gamma"}}
	s.GameColors = map[string]string{"Älpha": "#ff0000", "Beta": "#00ff00"}
	s.PastFolders = []string{`E:\old`}
	s.NamesMoved = true
	s.Keys[31] = 77
	if err := writeSettings(settingsPath(), s); err != nil {
		t.Fatal(err)
	}
	put(t, "clipper.ini", ini16)
	for i, n := range keptFiles[3:] {
		put(t, n, strings.Replace(strings.Replace(defaultBlurCfgText, "blur amount: 1", "blur amount: 1.5", 1), "blur output fps: 60", "blur output fps: 1"+itoa(i)+"4", 1))
	}
	if b := restoreSettings(); len(b) > 0 {
		t.Fatal("first start restored", b)
	}
	return loadSettings()
}
func put(t *testing.T, n, s string) {
	t.Helper()
	if err := os.WriteFile(filepath.Join(settingsDir(), n), []byte(s), 0o644); err != nil {
		t.Fatal(err)
	}
}
func get(n string) string { b, _ := os.ReadFile(filepath.Join(settingsDir(), n)); return string(b) }

// oldSave: an older Clipper saves: only the settings it knows, its own library file or none
func oldSave(t *testing.T, drop []string, lib bool, edit func(app, lib object)) {
	t.Helper()
	app, l := jsonObject([]byte(get("app.json"))), jsonObject([]byte(get("library-settings.json")))
	for _, k := range append(drop, "savedBy") {
		delete(app, k)
		if a, _ := app["Profiles"].([]any); a != nil {
			for _, p := range a {
				delete(p.(object), k)
			}
		}
	}
	delete(l, "SavedBy")
	if slices.Contains(drop, "namesMoved") {
		delete(l, "NamesMoved")
	}
	if edit != nil {
		edit(app, l)
	}
	b, _ := json.Marshal(app)
	put(t, "app.json", string(b))
	if lib {
		b, _ = json.Marshal(l)
		put(t, "library-settings.json", string(b))
	}
}

var (
	drop139 = []string{"plainCards", "gameColors", "iconColors", "previewFps", "previewWays", "masterVol", "hideHome", "homeFull", "mixClips", "tracksHidden", "trimFps", "trimFpsOff", "yuv444", "noPresence", "Profiles", "BlurDir", "pastFolders", "namesMoved", "Capture", "LastCapture", "Also"}
	drop149 = []string{"noPresence", "namesMoved", "LastCapture"}
)

func ageIni(t *testing.T, drop ...string) {
	s := get("clipper.ini")
	for _, k := range append(drop, "saved_by") {
		s = regexp.MustCompile(`(?m)^`+k+`=.*\r\n`).ReplaceAllString(s, "")
	}
	put(t, "clipper.ini", s)
}

func same(t *testing.T, what string, a, b any) {
	t.Helper()
	x, _ := json.Marshal(a)
	y, _ := json.Marshal(b)
	if !bytes.Equal(x, y) {
		t.Errorf("%s:\n got %s\nwant %s", what, x, y)
	}
}

// 1.39 and 1.49 save, with a change of their own: everything they dropped is back, their change stays
func TestDowngradeKeepsSettings(t *testing.T) {
	for name, drop := range map[string][]string{"1.39": drop139, "1.49": drop149, "1.5": {}} {
		t.Run(name, func(t *testing.T) {
			want := keepFixture(t)
			ini := get("clipper.ini")
			oldSave(t, drop, name != "1.39", func(app, lib object) { app["liveMs"] = 500 })
			ageIni(t, "smart_blur_quality", "capture_method")
			put(t, "clipper.ini", strings.Replace(strings.Replace(get("clipper.ini"), "settings_rev=5", "settings_rev=2", 1), "clip_seconds=45", "clip_seconds=20", 1))
			back := restoreSettings()
			if len(back) == 0 {
				t.Fatal("nothing came back")
			}
			got := loadSettings()
			want.LiveMs = 500
			want.SavedBy, got.SavedBy = "", ""
			same(t, "settings", got, want)
			_, a := iniRead([]byte(get("clipper.ini")))
			_, b := iniRead([]byte(ini))
			b["clip_seconds"] = "20"
			delete(b, iniMark)
			same(t, "clipper.ini", a, b)
			if !strings.Contains(get("clipper.ini"), "save_dir=D:\\Zo\xeb\r\n") {
				t.Error("a folder's name was changed")
			}
			if len(restoreSettings()) != 0 {
				t.Error("restored twice")
			}
		})
	}
}

// what's changed or removed in this version never comes back from the copy
func TestKeptNeverUndoes(t *testing.T) {
	s := keepFixture(t)
	s.Profiles = s.Profiles[:0]
	s.GameColors, s.PastFolders, s.NoPresence, s.Theme = nil, nil, false, "amoled_dark"
	if err := writeSettings(settingsPath(), s); err != nil {
		t.Fatal(err)
	}
	put(t, "clipper.ini", "[clipper]\r\nsaved_by=1.6\r\nfps=60\r\n")
	put(t, "blur-config-2.cfg", defaultBlurCfgText)
	if b := restoreSettings(); len(b) > 0 { // (it closed before the copy was brought up to date)
		t.Fatal("undone:", b)
	}
	// and an older version after that doesn't bring back what was removed here
	oldSave(t, drop139, false, nil)
	ageIni(t)
	restoreSettings()
	got := loadSettings()
	if len(got.Profiles) != 0 || len(got.GameColors) != 0 || got.NoPresence || got.Theme != "amoled_dark" {
		t.Fatal("removed things are back:", got.Profiles, got.GameColors, got.NoPresence, got.Theme)
	}
	if get("blur-config-2.cfg") != defaultBlurCfgText {
		t.Fatal("a config changed here was undone")
	}
}

// one custom game removed, one colour taken away in 1.5 (which knows them): that stays so too
func TestRemovedInOlder(t *testing.T) {
	keepFixture(t)
	oldSave(t, nil, true, func(app, lib object) {
		app["Profiles"], lib["Profiles"] = lib["Profiles"].([]any)[:2], lib["Profiles"].([]any)[:2]
		delete(app["gameColors"].(object), "Beta")
		delete(app, "pastFolders")
		lib["PastFolders"] = nil
	})
	restoreSettings()
	if got := loadSettings(); len(got.Profiles) != 2 || len(got.GameColors) != 1 || len(got.PastFolders) != 0 || got.Profiles[0].Capture != 2 {
		t.Fatal(got.Profiles, got.GameColors, got.PastFolders)
	}
}

// an older version started over with its defaults (or the files are gone): everything is back
func TestResetByOlder(t *testing.T) {
	def, _ := json.Marshal(defaultSettings())
	defIni := "[clipper]\r\nmonitor=0\r\nfps=60\r\nbitrate_mbps=50\r\nclip_seconds=30\r\nauto_blur=1\r\nsettings_rev=5\r\ncapture_method=1\r\n"
	for name, wipe := range map[string]func(t *testing.T){
		"defaults": func(t *testing.T) {
			put(t, "app.json", string(def))
			put(t, "library-settings.json", `{"Schema":1,"Profiles":null,"PastFolders":null,"SortGames":true}`)
			put(t, "clipper.ini", defIni)
			for _, n := range keptFiles[3:] {
				put(t, n, defaultBlurCfgText)
			}
		},
		"gone": func(t *testing.T) { os.RemoveAll(settingsDir()) },
		"empty": func(t *testing.T) {
			for _, n := range keptFiles {
				put(t, n, "")
			}
		},
		"half": func(t *testing.T) {
			for _, n := range keptFiles[:2] {
				put(t, n, get(n)[:len(get(n))/2])
			}
			os.Remove(filepath.Join(settingsDir(), "clipper.ini"))
		},
	} {
		t.Run(name, func(t *testing.T) {
			want := keepFixture(t)
			var files []string
			for _, n := range keptFiles {
				files = append(files, get(n))
			}
			wipe(t)
			restoreSettings()
			same(t, "settings", loadSettings(), want)
			for i, n := range keptFiles {
				if get(n) != files[i] {
					t.Errorf("%s isn't as it was:\n%s", n, get(n))
				}
			}
			if freshSetup() {
				t.Error("taken for a new installation")
			}
		})
	}
}

// the newest copy damaged: the one before it is used
func TestKeptDamaged(t *testing.T) {
	s := keepFixture(t)
	s.LiveMs = 0
	writeSettings(settingsPath(), s)
	if err := keepSettings(settingsDir(), keptDir()); err != nil {
		t.Fatal(err)
	}
	p := filepath.Join(keptDir(), "current", "app.json")
	b, err := os.ReadFile(p)
	if err != nil {
		t.Fatal(err)
	}
	b[len(b)/2] ^= 1
	os.WriteFile(p, b, 0o644)
	os.RemoveAll(settingsDir())
	restoreSettings()
	if got := loadSettings(); got.LiveMs != 250 || len(got.Profiles) != 3 {
		t.Fatal("not the copy before:", got.LiveMs, len(got.Profiles))
	}
	if !wholeCopy(filepath.Join(keptDir(), "current")) {
		t.Fatal("the damaged copy is still there")
	}
}

// settings of a version to come survive this one
func TestUnknownSettingsStay(t *testing.T) {
	s := keepFixture(t)
	for _, n := range keptFiles[:2] {
		o := jsonObject([]byte(get(n)))
		o["fromTheFuture"] = object{"a": json.Number("1.50"), "b": []any{"x<y"}}
		for _, p := range o["Profiles"].([]any) {
			p.(object)["Nice"] = true
		}
		if g, ok := o["glass"].(object); ok {
			g["sparkle"] = json.Number("3")
		}
		b, _ := json.Marshal(o)
		put(t, n, string(b))
	}
	s = loadSettings()
	s.LiveMs = 1
	s.Profiles = s.Profiles[1:]
	for i := 0; i < 2; i++ {
		if err := writeSettings(settingsPath(), s); err != nil {
			t.Fatal(err)
		}
		for _, n := range keptFiles[:2] {
			b := get(n)
			if !strings.Contains(b, `"fromTheFuture"`) || !strings.Contains(b, "1.50") || strings.Count(b, `"Nice": true`) != 2 || n == "app.json" && !strings.Contains(b, `"sparkle": 3`) {
				t.Fatal(n, b)
			}
		}
	}
	if got := loadSettings(); got.LiveMs != 1 || len(got.Profiles) != 2 {
		t.Fatal("a change wasn't saved")
	}
}

// the engine's own defaults, as this file lists them
func TestIniDefaults(t *testing.T) {
	src, err := os.ReadFile("../src/main.cpp")
	if err != nil {
		t.Skip(err)
	}
	m := map[string]string{}
	for _, x := range regexp.MustCompile(`\bI\(L"([a-z0-9_]+)", (-?\d+)\)`).FindAllStringSubmatch(string(src), -1) {
		m[x[1]] = x[2]
	}
	for _, k := range []string{"settings_rev", "out_preset", "out_preset2", "track_count"} { // (counted up by Clipper itself)
		delete(m, k)
	}
	if !reflect.DeepEqual(m, iniDefaults) {
		t.Fatalf("main.cpp: %v\nkeep.go: %v", m, iniDefaults)
	}
}

// everything that had been set differently is changed again by hand in an older version: not a reset, nothing is undone
func TestChangedInOlder(t *testing.T) {
	keepFixture(t)
	oldSave(t, nil, true, func(app, lib object) {
		app["theme"], app["liveMs"], app["masterVol"], app["previewFps"] = "amoled_dark", 500, 40, 30
		delete(app, "showPreview")
	})
	ageIni(t)
	put(t, "clipper.ini", strings.NewReplacer("fps=240", "fps=120", "bitrate_mbps=80", "bitrate_mbps=150", "clip_seconds=45", "clip_seconds=20", "capture_method=0", "capture_method=1").Replace(get("clipper.ini")))
	cfg := strings.Replace(get("blur-config.cfg"), "blur amount: 1.5", "blur amount: 1", 1)
	cfg = strings.Replace(cfg, "blur output fps: 104", "blur output fps: 240", 1)
	put(t, "blur-config.cfg", cfg)
	ini := get("clipper.ini")
	restoreSettings()
	got := loadSettings()
	if got.Theme != "amoled_dark" || got.LiveMs != 500 || got.MasterVol != 40 || got.PreviewFPS != 30 || len(got.Profiles) != 3 {
		t.Fatal(got.Theme, got.LiveMs, got.MasterVol, got.PreviewFPS, len(got.Profiles))
	}
	_, a := iniRead([]byte(ini))
	_, b := iniRead([]byte(get("clipper.ini")))
	same(t, "clipper.ini", b, a)
	if get("blur-config.cfg") != cfg {
		t.Fatal("a config changed by hand was undone")
	}
}

// hardly anything was set: one custom game with a colour, one value in a config, one recording setting. A reset takes them, they come back
func TestLittleReset(t *testing.T) {
	keepFixture(t)
	s := defaultSettings()
	s.Profiles, s.GameColors, s.NamesMoved = []gameProfile{{Match: `C:\G\a.exe`, Folder: "Älpha"}}, map[string]string{"Älpha": "#ff0000"}, true
	if err := writeSettings(settingsPath(), s); err != nil {
		t.Fatal(err)
	}
	put(t, "clipper.ini", "[clipper]\r\nsaved_by=1.6\r\nfps=240\r\nclip_seconds=30\r\n")
	one := strings.Replace(defaultBlurCfgText, "blur amount: 1", "blur amount: 0.8", 1)
	for _, n := range keptFiles[3:] {
		put(t, n, one)
	}
	if b := restoreSettings(); len(b) > 0 {
		t.Fatal("undone:", b)
	}
	def, _ := json.Marshal(defaultSettings())
	put(t, "app.json", string(def))
	put(t, "library-settings.json", `{"Schema":1,"Profiles":null,"PastFolders":null}`)
	put(t, "clipper.ini", "[clipper]\r\nfps=60\r\nclip_seconds=30\r\n")
	for _, n := range keptFiles[3:] {
		put(t, n, defaultBlurCfgText)
	}
	restoreSettings()
	got := loadSettings()
	if len(got.Profiles) != 1 || got.GameColors["Älpha"] != "#ff0000" {
		t.Fatal(got.Profiles, got.GameColors)
	}
	if _, i := iniRead([]byte(get("clipper.ini"))); i["fps"] != "240" {
		t.Fatal("clipper.ini:", i)
	}
	for _, n := range keptFiles[3:] {
		if get(n) != one {
			t.Fatal(n, "isn't as it was")
		}
	}
}

// the first save of this version left the older one's file as .bak. app.json gone after that: the copy, not that
func TestBackupOlderThanCopy(t *testing.T) {
	want := keepFixture(t)
	past := time.Now().Add(-time.Hour)
	old := defaultSettings()
	old.Theme = "amoled_dark"
	b, _ := json.Marshal(old)
	put(t, "app.json.bak", string(b))
	os.Chtimes(settingsPath()+".bak", past, past)
	os.Remove(settingsPath())
	restoreSettings()
	same(t, "settings", loadSettings(), want)
}

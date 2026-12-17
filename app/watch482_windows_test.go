package main

import (
	"bytes"
	"context"
	"encoding/binary"
	"io"
	"math"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestMigration482(t *testing.T) {
	t.Setenv("APPDATA", t.TempDir())
	p := settingsPath()
	os.MkdirAll(filepath.Dir(p), 0700)
	old := []byte(`{"SortGames":true,"Profiles":[{"Folder":"Desktop"},{"Match":"D:\\Roblox\\Versions\\old\\RobloxPlayerBeta.exe","Folder":"Custom","Parent":"D:\\Replay","FPS":138,"Length":120,"Quality":15,"Rate":55}],"BlurDir":"E:\\Blurs","BlurEnabled":false,"pastFolders":["G:\\Older"]}`)
	if e := os.WriteFile(p, old, 0600); e != nil {
		t.Fatal(e)
	}
	s := loadSettings()
	if e := writeSettings(p, s); e != nil {
		t.Fatal(e)
	}
	if b, _ := os.ReadFile(p + ".pre-1.48.2"); !bytes.Equal(old, b) {
		t.Fatal("missing original")
	}
	for _, bad := range []string{`{"Profiles":[],"BlurDir":""}`, "{"} {
		os.WriteFile(p, []byte(bad), 0600)
		s = loadSettings()
		if len(s.Profiles) != 2 || s.Profiles[1].FPS != 138 || s.Profiles[1].Length != 120 || s.Profiles[1].Parent != "D:\\Replay" || s.Profiles[1].Folder != "Custom" || !s.SortGames || s.BlurDir != "E:\\Blurs" || s.BlurEnabled || len(s.PastFolders) != 1 {
			t.Fatal("migration")
		}
	}
	if matchGame(s.Profiles, "D:\\Roblox\\Versions\\new\\RobloxPlayerBeta.exe") != 1 {
		t.Fatal("updated executable")
	}
	s.BlurEnabled = true
	s.Profiles[1].FPS = 144
	if e := writeSettings(p, s); e != nil {
		t.Fatal(e)
	}
	if v := loadSettings(); v.Profiles[1].FPS != 144 || !v.BlurEnabled {
		t.Fatal("modified preferences")
	}
}
func TestSilentOutput482(t *testing.T) {
	if os.Getenv("CLIPPER_WAVE_TEST") == "" {
		t.Skip("requires audio device")
	}
	ctx, cancel := context.WithTimeout(context.Background(), time.Second*4)
	defer cancel()
	if err := playPCM482(ctx, bytes.NewReader(make([]byte, 38400)), make(chan time.Time, 1)); err != nil {
		t.Fatal(err)
	}
}
func TestScan482(t *testing.T) {
	base := t.TempDir()
	for _, env := range []string{"LOCALAPPDATA", "ProgramFiles", "ProgramFiles(x86)"} {
		t.Setenv(env, base)
	}
	dir := filepath.Join(base, "Roblox", "Versions", "version-test")
	os.MkdirAll(dir, 0700)
	path := filepath.Join(dir, "RobloxPlayerBeta.exe")
	os.WriteFile(path, nil, 0600)
	u := UI{}
	if u.addGames(robloxGames48()) != 1 || u.profile(path) == nil {
		t.Fatal("missing Roblox")
	}
	u.profile(path).FPS = 138
	if u.addGames(robloxGames48()) != 0 || u.profile(path).FPS != 138 {
		t.Fatal("rescan")
	}
}
func TestRename482(t *testing.T) {
	u, c := fixture36(t)
	path := filepath.Join(t.TempDir(), "source.mkv")
	os.WriteFile(path, []byte("original"), 0600)
	os.MkdirAll(sceneDir48(), 0700)
	os.WriteFile(sceneFile48(path), []byte("{}"), 0600)
	conflict := filepath.Join(filepath.Dir(path), "taken.mkv")
	os.WriteFile(conflict, []byte("keep"), 0600)
	for _, name := range []string{"taken", "NUL", "../move", "", "x:y"} {
		if _, e := renameWatch482(path, name); e == nil {
			t.Fatal(name)
		}
	}
	if b, _ := os.ReadFile(conflict); string(b) != "keep" {
		t.Fatal("overwritten")
	}
	u.page = pageLibrary
	u.eng.st.lib.Items = []LibItem{{P: path, X: 1, Sel: 1}}
	u.frame(c, .016)
	press36(t, u, c, "library:Rename")
	if u.edit == nil {
		t.Fatal("rename not editing")
	}
	u.events = []event{{k: evChar, r: 'A'}, {k: evKey, vk: 13}}
	u.frame(c, .016)
	out := filepath.Join(filepath.Dir(path), "A.mkv")
	if b, _ := os.ReadFile(out); string(b) != "original" {
		t.Fatal(u.toast)
	}
	if _, err := os.Stat(sceneFile48(out)); err != nil {
		t.Fatal(err)
	}
}

func TestWatchMedia482(t *testing.T) {
	if os.Getenv("CLIPPER_BROWSER_TEST") == "" {
		t.Skip("opt in")
	}
	u, c := fixture36(t)
	ctx, stop := context.WithTimeout(context.Background(), 40*time.Second)
	defer stop()
	path := filepath.Join(t.TempDir(), "sample.mkv")
	if b, e := tool48(ctx, "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=120:duration=3", "-f", "lavfi", "-i", "sine=f=300:d=3", "-f", "lavfi", "-i", "sine=f=500:d=3", "-map", "0:v", "-map", "1:a", "-map", "2:a", "-c:v", "libx264", "-c:a", "aac", path).CombinedOutput(); e != nil {
		t.Fatal(e, string(b))
	}
	orig, _ := os.ReadFile(path)
	probe := func(ctx context.Context, r io.Reader, start chan<- time.Time) error {
		data, e := io.ReadAll(r)
		if len(data) < 400000 || bytes.Equal(data, make([]byte, len(data))) {
			t.Error("empty PCM")
		}
		return e
	}
	if e := audioWatch482(ctx, path, .2, 2, make(chan time.Time, 1), probe); e != nil {
		t.Fatal(e)
	}
	u.page = pageLibrary
	u.eng.st.lib.Items = []LibItem{{P: path, X: 1, Sel: 1}, {P: path + "X", X: 2}}
	u.frame(c, .016)
	press36(t, u, c, "library:Watch")
	a := u.ui
	defer a.closeWatch()
	if a.watch.path != path {
		t.Fatal("not opened")
	}
	a.watch.mute = true
	a.startWatch(0)
	for end := time.Now().Add(8 * time.Second); ; {
		u.frame(c, .016)
		if a.watch.pos > .1 && a.watch.duration > 0 {
			break
		}
		if time.Now().After(end) {
			t.Fatal("no playback")
		}
		time.Sleep(20 * time.Millisecond)
	}
	u.frame(c, .05) // 1.48.8: the tracks panel is open from the start
	if !a.watch.mixer || len(a.watch.levels.gain) != 2 {
		t.Fatal("tracks panel")
	}
	down := point32(t, u, "watch:level0", evDown)
	move := down
	move.k = evMove
	move.x -= 250
	release := move
	release.k = evUp
	u.events = []event{down, move, release}
	u.frame(c, .016)
	if a.watch.levels.gain[0].Load() != 0 || a.watch.levels.gain[1].Load() != 100 {
		t.Fatal("independent track mute")
	}
	press36(t, u, c, "watch:audio")
	e := point32(t, u, "watch:edge0", evDown)
	mv := e
	mv.k = evMove
	mv.x += 240
	up := mv
	up.k = evUp
	u.events = []event{e, mv, up}
	u.frame(c, .016)
	if a.watch.lo <= 0 {
		t.Fatal("trim handle")
	}
	a.watch.lo = .55
	a.watch.hi = 1.75
	press36(t, u, c, "watch:export")
	if a.trim == nil {
		t.Fatal("no job")
	}
	for a.trim != nil && ctx.Err() == nil {
		time.Sleep(40 * time.Millisecond)
		u.frame(c, .016)
	}
	out := a.watch.result
	if !strings.HasSuffix(out, " (trim).mp4") {
		t.Fatal("no trim", u.toast)
	}
	_, _, d, n, e2 := probeWatch482(ctx, out)
	if e2 != nil || n != 1 || math.Abs(d-1.2) > .08 {
		t.Fatal(d, n, e2)
	}
	// The muted 300 Hz track must be absent from the exported stereo mix.
	samples, e3 := tool48(ctx, "ffmpeg", "-v", "error", "-i", out, "-vn", "-ac", "1", "-ar", "48000", "-f", "s16le", "pipe:1").Output()
	if e3 != nil || len(samples) < 96000 {
		t.Fatal("audio samples")
	}
	power := func(freq float64) float64 {
		var x, y float64
		for i := 0; i < 48000; i++ {
			a := float64(int16(binary.LittleEndian.Uint16(samples[2*i:])))
			phase := float64(i) * 2 * math.Pi * freq / 48000
			x += math.Cos(phase) * a
			y += math.Sin(phase) * a
		}
		return math.Hypot(x, y)
	}
	if power(500) < 1e5 || power(300) > power(500)*.02 {
		t.Fatal("incorrect track mix")
	}
	if data, _ := os.ReadFile(path); !bytes.Equal(data, orig) {
		t.Fatal("source changed")
	}
	sent := make(chan string, 1)
	u.eng.links.send = func(_ context.Context, p string, _ func(int)) (string, error) {
		var info details483
		_, _, d, n, err := probeWatch482(ctx, p, &info)
		if err != nil || info.fps != 60 || n != 1 || math.Abs(d-1) > .08 {
			t.Error("60 FPS share", info.fps, d, n, err)
		}
		if st, e := os.Stat(p); e != nil || st.Size() > 1000000 || filepath.Ext(p) != ".mp4" {
			t.Error("share format or size")
		}
		sent <- p
		return "https://example.test/trim", nil
	}
	u.eng.links.copy = func(uintptr, string) bool { return true }
	press36(t, u, c, "watch:size:on")
	u.set.TrimFPSOff = false // (Custom FPS on at 60: the shared MP4 is 60 FPS)
	if !a.limitShare {
		t.Fatal("share size switch")
	}
	a.shareMB = 1
	a.watch.lo = .75
	press36(t, u, c, "watch:share")
	select {
	case shared := <-sent:
		if shared == path || shared == out {
			t.Fatal("shared wrong video")
		}
	case <-time.After(10 * time.Second):
		t.Fatal("no share")
	}
	press36(t, u, c, "watch:next")
	if a.watch.index != 1 {
		t.Fatal("next")
	}
	press36(t, u, c, "watch:prev")
	if a.watch.index != 0 {
		t.Fatal("previous")
	}
	press36(t, u, c, "watch:back")
	if a.watch.path != "" {
		t.Fatal("exit")
	}
}

package main

import (
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"strings"
	"testing"
	"time"
)

func mk488(t *testing.T, root string, files ...string) {
	t.Helper()
	for _, f := range files {
		p := filepath.Join(root, f)
		if os.MkdirAll(filepath.Dir(p), 0o755) != nil || os.WriteFile(p, []byte(f), 0o644) != nil {
			t.Fatal(p)
		}
	}
}
func ls488(root string) string {
	var out []string
	filepath.WalkDir(root, func(p string, d os.DirEntry, err error) error {
		if err == nil && !d.IsDir() {
			r, _ := filepath.Rel(root, p)
			out = append(out, filepath.ToSlash(r))
		}
		return nil
	})
	sort.Strings(out)
	return strings.Join(out, "|")
}
func want488(t *testing.T, root, want string) {
	t.Helper()
	if got := ls488(root); got != want {
		t.Fatalf("\n got %s\nwant %s", got, want)
	}
}

const d488 = "_2026-11-20_00-47-45"

func renameUI488(t *testing.T) (*UI, string) {
	root := t.TempDir()
	e := newEngine(nil)
	e.st.hellos = 1
	e.st.baseDir = root
	u := newUI(e, defaultSettings())
	u.set.NamesMoved = true
	u.set.Profiles = []gameProfile{{Folder: "Desktop"}, {Match: `C:\mc\javaw.exe`, Folder: "javaw", FPS: 144}, {Match: `C:\G\cs2.exe`, Folder: "Counter-Strike 2"}}
	u.set.BlurDir = filepath.Join(root, "blurs")
	u.tools.base, u.tools.scanned = root, true
	return u, root
}
func settle488(t *testing.T, u *UI) {
	t.Helper()
	for i := 0; i < 600 && u.tools.renamed != nil; i++ {
		u.renameTick488()
		time.Sleep(5 * time.Millisecond)
	}
	if u.tools.renamed != nil {
		t.Fatal("never finished")
	}
}

func TestRenameGame488(t *testing.T) {
	u, root := renameUI488(t)
	scenes := map[string]string{}
	old := moveScene488
	moveScene488 = func(a, b string) { scenes[filepath.Base(a)] = b }
	defer func() { moveScene488 = old }()
	mk488(t, root, "javaw/javaw"+d488+".mkv", "javaw/javaw recording"+d488+".mkv", "javaw/holiday.mkv", "javaw/Audio tracks/javaw"+d488+" Mic.wav",
		"javaw/Desktop"+d488+".mkv", "javaw/javaw"+d488+".mkv.part", "blurs/javaw"+d488+" (blur).mkv", "blurs/Counter-Strike 2"+d488+" (blur).mkv", "Desktop/Desktop"+d488+".mkv")
	u.renameGame488(`C:\mc\javaw.exe`, "Minecraft")
	u.renameGame488(`C:\mc\javaw.exe`, "Other") // (refused while the first runs)
	settle488(t, u)
	want488(t, root, "Desktop/Desktop"+d488+".mkv|Minecraft/Audio tracks/Minecraft"+d488+" Mic.wav|Minecraft/Desktop"+d488+".mkv|Minecraft/Minecraft recording"+d488+".mkv|Minecraft/Minecraft"+d488+".mkv|Minecraft/holiday.mkv|Minecraft/javaw"+d488+".mkv.part|blurs/Counter-Strike 2"+d488+" (blur).mkv|blurs/Minecraft"+d488+" (blur).mkv")
	if p := u.set.Profiles[1]; p.Folder != "Minecraft" || p.FPS != 144 || len(u.set.PastFolders) != 0 {
		t.Fatal(p, u.set.PastFolders)
	}
	if scenes["javaw"+d488+".mkv"] != filepath.Join(root, "Minecraft", "Minecraft"+d488+".mkv") {
		t.Fatal("overlays didn't follow", scenes)
	}
	cmds := strings.TrimSpace(strings.Join(drainAll488(u.eng), ""))
	if !strings.Contains(cmds, "letgo") || !strings.Contains(cmds, "moved\t") || !strings.HasSuffix(cmds, "movedone") {
		t.Fatal(cmds)
	}
	// again: the clips still named after the program, too
	mk488(t, root, "Minecraft/javaw_2026-12-01_10-00-00.mkv")
	u.renameGame488(`C:\mc\javaw.exe`, "MC")
	settle488(t, u)
	if !exists488(filepath.Join(root, "MC", "MC_2026-12-01_10-00-00.mkv")) || exists488(filepath.Join(root, "Minecraft")) {
		t.Fatal(ls488(root))
	}
	// no folder yet, a bad name, Desktop
	u.renameGame488(`C:\G\cs2.exe`, "a/b")
	u.renameGame488(`C:\G\cs2.exe`, "desktop")
	if u.tools.renamed != nil || u.dialog != nil {
		t.Fatal("a bad name was taken")
	}
	u.renameGame488(`C:\G\cs2.exe`, "CS")
	settle488(t, u)
	if u.set.Profiles[2].Folder != "CS" {
		t.Fatal("missing folder", u.set.Profiles[2])
	}
}

func drainAll488(e *Engine) (out []string) {
	for {
		select {
		case l := <-e.out:
			out = append(out, l)
		default:
			return out
		}
	}
}

func TestRenameCollision488(t *testing.T) {
	u, root := renameUI488(t)
	clip := func(n string) string { return n + d488 + ".mkv" }
	mk488(t, root, "javaw/"+clip("javaw"), "Counter-Strike 2/"+clip("Counter-Strike 2"), "MC/"+clip("MC"), "MC/"+clip("javaw"))
	// into another game: asked, Cancel changes nothing
	u.renameGame488(`C:\mc\javaw.exe`, "counter-strike 2")
	if u.dialog == nil || u.dialog.id != "gname" {
		t.Fatal("not asked")
	}
	u.finishQuestion(false)
	if u.tools.renamed != nil || u.set.Profiles[1].Folder != "javaw" {
		t.Fatal("cancel")
	}
	// a folder that's there already: asked, nothing replaced
	u.renameGame488(`C:\mc\javaw.exe`, "MC")
	if u.dialog == nil {
		t.Fatal("not asked")
	}
	u.finishQuestion(true)
	settle488(t, u)
	es, _ := os.ReadDir(filepath.Join(root, "MC"))
	seen := map[string]bool{}
	for _, e := range es {
		b, _ := os.ReadFile(filepath.Join(root, "MC", e.Name()))
		seen[string(b)] = true
		if !strings.HasPrefix(e.Name(), "MC_") {
			t.Fatal(e.Name())
		}
	}
	if len(seen) != 3 || exists488(filepath.Join(root, "javaw")) {
		t.Fatal(seen, ls488(root))
	}
	u.renameGame488(`C:\mc\javaw.exe`, "Counter-Strike 2")
	u.finishQuestion(true)
	settle488(t, u)
	if len(u.set.Profiles) != 2 || matchGame(u.set.Profiles, `C:\mc\javaw.exe`) != 1 || exists488(filepath.Join(root, "MC")) {
		t.Fatal(u.set.Profiles, ls488(root))
	}
	if es, _ = os.ReadDir(filepath.Join(root, "Counter-Strike 2")); len(es) != 4 {
		t.Fatal(ls488(root))
	}
}

// a clip in use: everything stays as it was (Windows: an open file can't be moved)
func TestRenameInUse488(t *testing.T) {
	if runtime.GOOS != "windows" {
		t.Skip("Windows only")
	}
	u, root := renameUI488(t)
	mk488(t, root, "javaw/a.mkv", "javaw/javaw"+d488+".mkv", "MC/b.mkv")
	f, err := os.Open(filepath.Join(root, "javaw", "javaw"+d488+".mkv"))
	if err != nil {
		t.Fatal(err)
	}
	before := ls488(root)
	for _, n := range []string{"MC"} { // (a whole folder with an open file: Windows refuses, Wine moves it)
		u.renameGame488(`C:\mc\javaw.exe`, n)
		if n == "MC" {
			u.finishQuestion(true)
		}
		settle488(t, u)
		if ls488(root) != before || u.set.Profiles[1].Folder != "javaw" {
			t.Fatal(ls488(root), u.set.Profiles[1])
		}
	}
	f.Close()
	u.renameGame488(`C:\mc\javaw.exe`, "Minecraft")
	settle488(t, u)
	want488(t, root, "MC/b.mkv|Minecraft/Minecraft"+d488+".mkv|Minecraft/a.mkv")
}

func TestMigrateNames488(t *testing.T) {
	u, root := renameUI488(t)
	u.set.NamesMoved = false
	u.set.Profiles[1].Folder = "My Minecraft"
	u.set.PastFolders = []string{filepath.Join(root, "javaw"), filepath.Join(root, "gone"), filepath.Join(root, "Old stuff"), filepath.Join(root, "My Minecraft"), root}
	mk488(t, root, "javaw/javaw"+d488+".mkv", "My Minecraft/javaw_2026-12-01_10-00-00.mkv", "My Minecraft/javaw"+d488+".mkv", "Old stuff/party.mkv", "Counter-Strike 2/cs2"+d488+".mkv")
	u.renameTick488()
	settle488(t, u)
	want488(t, root, "Counter-Strike 2/Counter-Strike 2"+d488+".mkv|My Minecraft/My Minecraft"+d488+" (2).mkv|My Minecraft/My Minecraft"+d488+".mkv|My Minecraft/My Minecraft_2026-12-01_10-00-00.mkv|Old stuff/party.mkv")
	if !u.set.NamesMoved || u.set.Profiles[1].Folder != "My Minecraft" || len(u.set.PastFolders) != 1 {
		t.Fatal(u.set.NamesMoved, u.set.Profiles[1], u.set.PastFolders)
	}
	// saved, and never again - also when app.json is lost and only the library's settings are left
	t.Setenv("APPDATA", t.TempDir())
	if err := writeSettings(settingsPath(), u.settingsSnapshot()); err != nil {
		t.Fatal(err)
	}
	if !loadSettings().NamesMoved {
		t.Fatal("flag not saved")
	}
	os.Remove(settingsPath())
	if !loadSettings().NamesMoved {
		t.Fatal("flag lost with app.json")
	}
	mk488(t, root, "My Minecraft/javaw_2026-12-05_10-00-00.mkv")
	for i := 0; i < 5; i++ {
		u.renameTick488()
		if u.tools.renamed != nil {
			t.Fatal("ran again")
		}
	}
}

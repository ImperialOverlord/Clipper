package main

import (
	"encoding/json"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"testing"
	"time"
)

func mk18(t *testing.T, root string, files ...string) {
	t.Helper()
	for i, f := range files {
		p := filepath.Join(root, f)
		if os.MkdirAll(filepath.Dir(p), 0o755) != nil || os.WriteFile(p, []byte(f+strings.Repeat("x", i)), 0o644) != nil {
			t.Fatal(p)
		}
	}
}

func ls18(root string) string { // every file with what's in it
	var out []string
	filepath.WalkDir(root, func(p string, d os.DirEntry, err error) error {
		if err == nil && !d.IsDir() {
			r, _ := filepath.Rel(root, p)
			b, _ := os.ReadFile(p)
			out = append(out, filepath.ToSlash(r)+"="+string(b))
		}
		return nil
	})
	sort.Strings(out)
	return strings.Join(out, "|")
}

const d18 = "_2026-11-20_00-47-45"
const modrinth18 = `C:\Users\e\AppData\Roaming\ModrinthApp\meta\java_versions\zulu21\bin\javaw.exe`
const prism18 = `C:\Users\e\AppData\Roaming\PrismLauncher\java\java-runtime-delta\bin\javaw.exe`

func bookUI18(t *testing.T) (*UI, string) {
	root, err := os.MkdirTemp("", "book")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(root) }) // (the settings are written on a thread of their own)
	t.Setenv("APPDATA", filepath.Join(root, "appdata"))
	keepApart18(nil)
	t.Cleanup(func() { keepReady.Store(false); jobs18(t) })
	e := newEngine(nil)
	e.st.hellos = 1
	e.st.baseDir = filepath.Join(root, "v")
	u := newUI(e, defaultSettings())
	u.set.Profiles = []gameProfile{{Folder: "Desktop"}, {Match: `C:\Java\jre\bin\javaw.exe`, Folder: "javaw", FPS: 144}, {Match: `C:\G\cs2.exe`, Folder: "Counter-Strike 2"}}
	u.set.BlurDir = filepath.Join(root, "v", "blurs")
	u.tools.base, u.tools.scanned = e.st.baseDir, true
	return u, e.st.baseDir
}

func libOf18(t *testing.T, u *UI, root string) map[string]string {
	t.Helper()
	var items []LibItem
	filepath.WalkDir(root, func(p string, d os.DirEntry, err error) error {
		if err == nil && !d.IsDir() {
			s, _ := os.Stat(p)
			items = append(items, LibItem{X: len(items), P: p, Z: s.Size(), M: s.ModTime().Unix()})
		}
		return nil
	})
	u.eng.st.lib = LibState{A: 1, Items: items}
	out := map[string]string{}
	for n := 0; n < 4; n++ { // (the tags come from a thread)
		u.clips488()
		if u.bookAsk.ch != nil {
			got := <-u.bookAsk.ch
			u.bookAsk.ch = make(chan []fileFact18, 1)
			u.bookAsk.ch <- got
		}
	}
	_, games := u.clips488()
	for i, it := range items {
		r, _ := filepath.Rel(root, it.P)
		out[filepath.ToSlash(r)] = games[i].label
	}
	return out
}

func TestRenameKeepsClips18(t *testing.T) {
	u, root := bookUI18(t)
	mk18(t, root, "javaw/javaw"+d18+".mkv", "javaw/holiday.mkv", "blurs/javaw"+d18+" (blur).mp4", "Desktop/Desktop"+d18+".mkv")
	before := ls18(root)
	if g := libOf18(t, u, root); g["javaw/holiday.mkv"] != "javaw" || g["Desktop/Desktop"+d18+".mkv"] != "Desktop" {
		t.Fatal(g)
	}
	id := u.book.of(u.set.Profiles[1]).ID
	u.setGameColor488(colorKey488(&u.set.Profiles[1]), "#112233")
	u.renameGame488(`C:\Java\jre\bin\javaw.exe`, "Minecraft")
	if p := u.set.Profiles[1]; p.Folder != "Minecraft" || p.FPS != 144 || u.book.of(p).ID != id {
		t.Fatal(p)
	}
	if ls18(root) != before {
		t.Fatal("a clip was touched")
	}
	if destination(u.set.Profiles[1], u.tools.base) != filepath.Join(root, "Minecraft") {
		t.Fatal("new clips go somewhere else")
	}
	g := libOf18(t, u, root)
	for p, w := range map[string]string{"javaw/javaw" + d18 + ".mkv": "Minecraft", "javaw/holiday.mkv": "Minecraft", "blurs/javaw" + d18 + " (blur).mp4": "Minecraft"} {
		if g[p] != w {
			t.Errorf("%s: %s", p, g[p])
		}
	}
	// renamed outside Clipper, to another game's name even: still its
	os.Rename(filepath.Join(root, "javaw", "holiday.mkv"), filepath.Join(root, "Desktop", "cs2 ace.mkv"))
	os.Rename(filepath.Join(root, "blurs", "javaw"+d18+" (blur).mp4"), filepath.Join(root, "blurs", "zzz.mp4"))
	if g = libOf18(t, u, root); g["Desktop/cs2 ace.mkv"] != "Minecraft" || g["blurs/zzz.mp4"] != "Minecraft" {
		t.Fatal(g)
	}
	_, games := u.clips488()
	for i, it := range u.eng.st.lib.Items {
		if strings.HasSuffix(it.P, "zzz.mp4") {
			if c, _ := u.gameColor488(games[i].color); c != "#112233" {
				t.Fatal("color", c)
			}
		}
	}
	// written, and read back by the next start
	u.saveBook18(true)
	v, _ := bookUI18Again(t, u)
	if g = libOf18(t, v, root); g["blurs/zzz.mp4"] != "Minecraft" {
		t.Fatal(g)
	}
	// undone: the name goes back, the clips are its under that one
	u.undoBook18()
	if u.set.Profiles[1].Folder != "javaw" {
		t.Fatal(u.set.Profiles[1])
	}
	if g = libOf18(t, u, root); g["blurs/zzz.mp4"] != "javaw" {
		t.Fatal(g)
	}
	for _, bad := range []string{"a/b", "desktop", " "} {
		u.renameGame488(`C:\Java\jre\bin\javaw.exe`, bad)
		if u.set.Profiles[1].Folder != "javaw" {
			t.Fatal("took", bad)
		}
	}
}

func bookUI18Again(t *testing.T, u *UI) (*UI, string) {
	v := newUI(u.eng, u.settingsSnapshot())
	v.tools.base, v.tools.scanned = u.tools.base, true
	return v, u.tools.base
}

func TestJavaIdentity18(t *testing.T) {
	for _, c := range []struct {
		path, cmd, title string
		want             int
	}{
		{modrinth18, "", "", 1},
		{modrinth18, `javaw.exe -Xmx4G -Dminecraft.launcher.brand=theseus com.modrinth.theseus.MinecraftLaunch net.fabricmc.loader.impl.launch.knot.KnotClient --assetIndex 17`, "", 1},
		{`C:\Users\e\AppData\Roaming\.minecraft\runtime\java-runtime-delta\windows-x64\java-runtime-delta\bin\javaw.exe`, "", "Minecraft 1.21.4", 1},
		{`C:\Program Files\Java\jre8\bin\javaw.exe`, `javaw -cp a.jar net.minecraft.client.main.Main --version 1.8.9`, "", 1},
		{`C:\Program Files\Java\jre8\bin\javaw.exe`, "", "Minecraft* 1.20.1 - Singleplayer", 1},
		{`C:\Program Files\Java\jre8\bin\javaw.exe`, "", "", 0},
		{`C:\Program Files\Java\jre8\bin\javaw.exe`, `javaw -jar "C:\tools\Mindustry.jar"`, "Mindustry", -1},
		{`C:\Program Files\Java\jre8\bin\javaw.exe`, `javaw -jar forge-1.20-installer.jar`, "", -1},
		{`C:\Program Files\Java\jre8\bin\javaw.exe`, `java -jar server.jar nogui`, "Minecraft server", -1},
		{`C:\Users\e\curseforge\minecraft\Install\runtime\java-runtime-gamma\bin\javaw.exe`, `javaw -jar forge-1.20-installer.jar`, "", -1},
		{`C:\Program Files\JetBrains\IDEA\jbr\bin\java.exe`, `java -classpath x org.jetbrains.jps.cmdline.Launcher`, "", -1},
		{`C:\G\cs2.exe`, "minecraft", "Minecraft", -1},
	} {
		if got := minecraft18(c.path, c.cmd, c.title); got != c.want {
			t.Errorf("%q %q %q: %d, not %d", c.path, c.cmd, c.title, got, c.want)
		}
	}
}

// the reported case: Minecraft found as javaw and renamed, then the same game in Modrinth's Java: not found, added by hand, a second folder
func TestManyJavas18(t *testing.T) {
	oldFacts, oldPID, oldFG, oldRun, oldAlive := procFacts18, foregroundPID48, foregroundPath, runningGames48, processAlive48
	defer func() {
		procFacts18, foregroundPID48, foregroundPath, runningGames48, processAlive48 = oldFacts, oldPID, oldFG, oldRun, oldAlive
	}()
	facts := map[uint32][2]string{1: {"javaw net.minecraft.client.main.Main", ""}, 2: {"javaw com.modrinth.theseus.MinecraftLaunch", ""}, 3: {`javaw -jar "Mindustry.jar"`, "Mindustry"}, 4: {"", "Minecraft 1.21"}}
	procFacts18 = func(p uint32) (string, string) { return facts[p][0], facts[p][1] }
	alive := map[uint32]bool{1: true, 2: true, 3: true, 4: true}
	processAlive48 = func(p uint32) bool { return alive[p] }
	const plain = `C:\Java\jre\bin\javaw.exe`

	u, root := bookUI18(t)
	u.renameGame488(plain, "Minecraft")
	u.set.Profiles[1].Parent = `D:\mc`
	id := u.book.of(u.set.Profiles[1]).ID
	mk18(t, root, "x.mkv")
	before := ls18(root)
	if i := u.gameOf18(modrinth18, 2); i != 1 || len(u.set.Profiles) != 3 {
		t.Fatal("Modrinth's: ", i, u.set.Profiles)
	}
	if i := u.gameOf18(prism18, 4); i != 1 || len(u.set.Profiles[1].Also) != 2 {
		t.Fatal("Prism's: ", i, u.set.Profiles)
	}
	if i := u.gameOf18(plain, 3); i != -1 {
		t.Fatal("another program in the same Java is Minecraft: ", i)
	}
	if i := u.gameOf18(`C:\Other\javaw.exe`, 3); i != -1 {
		t.Fatal("another Java program: ", i)
	}
	// added by hand under any name of its own: no second entry
	if n := u.addGames([]gameProfile{{Match: `E:\curseforge\minecraft\Install\runtime\x\bin\javaw.exe`, Folder: nameFor18(`E:\curseforge\minecraft\Install\runtime\x\bin\javaw.exe`)}}); n != 0 || len(u.set.Profiles) != 3 {
		t.Fatal(n, u.set.Profiles)
	}
	if p := u.set.Profiles[1]; destination(p, u.tools.base) != filepath.Join(`D:\mc`, "Minecraft") && !strings.Contains(p.Parent, "mc") || u.book.of(p).ID != id {
		t.Fatal(p)
	}

	// what 1.71 left: two entries, one named after the program
	u, _ = bookUI18(t)
	u.set.Profiles = []gameProfile{{Folder: "Desktop"}, {Match: plain, Folder: "Minecraft", FPS: 240}, {Match: modrinth18, Folder: "javaw"}, {Match: `C:\Program Files\Java\jre8\bin\javaw.exe`, Folder: "Mindustry"}}
	u.set.GameColors = map[string]string{strings.ToLower(modrinth18): "#00ff00"}
	u.tidyGames18()
	if len(u.set.Profiles) != 3 || u.set.Profiles[1].Folder != "Minecraft" || u.set.Profiles[1].FPS != 240 || u.set.Profiles[2].Folder != "Mindustry" || u.set.GameColors[strings.ToLower(plain)] != "#00ff00" {
		t.Fatal(u.set.Profiles, u.set.GameColors)
	}
	if !hasFold18(u.set.PastFolders, filepath.Join(u.tools.base, "javaw")) {
		t.Fatal("the second folder isn't in the Library any more", u.set.PastFolders)
	}
	u.undoBook18()
	if len(u.set.Profiles) != 4 || u.set.Profiles[2].Folder != "javaw" || u.set.GameColors[strings.ToLower(plain)] != "" {
		t.Fatal(u.set.Profiles)
	}
	// taken apart by that Undo: not combined again, neither at the next start nor while it runs
	u.tidyGames18()
	if len(u.set.Profiles) != 4 || u.gameOf18(modrinth18, 2) != 2 {
		t.Fatal("combined again after Undo: ", u.set.Profiles)
	}

	// two running at once: the one being captured stays until the other comes to the front
	u, _ = bookUI18(t)
	u.set.Profiles[1].Folder = "Minecraft"
	tl := &u.tools
	running := map[uint32]string{1: plain}
	u.foundGames488(tl, running)
	if tl.lockPID != 1 {
		t.Fatal(tl.lockPID)
	}
	u.foundGames488(tl, map[uint32]string{1: plain, 2: modrinth18, 3: plain})
	if tl.lockPID != 1 || len(u.set.Profiles) != 3 {
		t.Fatal("switched by itself", tl.lockPID, u.set.Profiles)
	}
	alive[1] = false
	u.foundGames488(tl, map[uint32]string{2: modrinth18, 3: plain})
	if tl.lockPID != 2 {
		t.Fatal(tl.lockPID)
	}
	if ls18(root) != before {
		t.Fatal("files changed")
	}
}

func TestSplitMerge18(t *testing.T) {
	u, root := bookUI18(t)
	u.set.Profiles[1] = gameProfile{Match: `C:\Java\jre\bin\javaw.exe`, Folder: "Minecraft", Also: []string{modrinth18}, FPS: 90}
	u.syncBook18()
	id := u.book.of(u.set.Profiles[1]).ID
	u.splitGame18(`C:\Java\jre\bin\javaw.exe`, modrinth18)
	if len(u.set.Profiles) != 4 || u.set.Profiles[2].Match != modrinth18 || u.set.Profiles[2].Folder != "Minecraft 2" || u.set.Profiles[2].FPS != 90 || len(u.set.Profiles[1].Also) != 0 {
		t.Fatal(u.set.Profiles)
	}
	if i := u.gameOf18(modrinth18, 0); i != 2 {
		t.Fatal("joined again: ", i)
	}
	u.tidyGames18()
	if len(u.set.Profiles) != 4 || len(dedupeProfiles48(u.set.Profiles)) != 4 {
		t.Fatal("joined again")
	}
	// a clip of each, by the number in its file
	id2 := u.book.of(u.set.Profiles[2]).ID
	k := &u.book
	k.Files = map[string]string{filePrint18(10, 20): "t:" + id, filePrint18(11, 20): "t:" + id2, filePrint18(12, 20): "t:" + k.foreign18("gffff", "Minecraft"), filePrint18(13, 20): "t:" + k.foreign18("gfffe", "Hollow Knight")}
	u.clips488()
	x := &u.clipIdx
	for z, w := range map[int64]string{10: "Minecraft", 11: "Minecraft 2", 12: "Minecraft", 13: "Hollow Knight"} {
		if g := x.whose(LibItem{P: filepath.Join(root, "Counter-Strike 2"+d18+".mkv"), Z: z, M: 20}); g.label != w {
			t.Errorf("%d: %s", z, g.label)
		}
	}
	// by hand: first of all
	it := LibItem{P: filepath.Join(root, "a.mkv"), Z: 11, M: 20}
	u.assignClips18([]LibItem{it}, "desktop")
	u.clips488()
	if g := x.whose(it); g.label != "Desktop" {
		t.Error(g)
	}
	if g := x.whose(LibItem{P: filepath.Join(root, "renamed.mkv"), Z: 11, M: 20}); g.label != "Desktop" {
		t.Error("renamed after: ", g)
	}
	u.undoBook18()
	u.clips488()
	if g := x.whose(it); g.label != "Minecraft 2" {
		t.Error(g)
	}
	// together again: the number of the second one means the first now
	u.renameGame488(modrinth18, "Minecraft")
	if u.dialog == nil {
		t.Fatal("not asked")
	}
	u.dialog.onAnswer(true)
	u.clips488()
	if g := x.whose(it); g.label != "Minecraft" || len(u.set.Profiles) != 3 || k.isApart(modrinth18) {
		t.Error(g, u.set.Profiles)
	}
	u.saveBook18(true)
	var back gameBook18
	b, err := os.ReadFile(bookPath18())
	if err != nil || json.Unmarshal(b, &back) != nil || back.owner(id2).ID != id {
		t.Fatal(err, back.Games)
	}
	// a damaged list is put aside, its copy used
	k.touch()
	u.saveBook18(true)
	os.WriteFile(bookPath18(), []byte("{oops"), 0o644)
	if r := readBook18(); len(r.Games) == 0 || !exists488(bookPath18()+".damaged") {
		t.Fatal(r)
	}
}

func TestGameLine18(t *testing.T) { // what the engine is told about the clips it works on
	u, root := bookUI18(t)
	mk18(t, root, "Counter-Strike 2/ace.mkv", "Desktop/x.mkv")
	p := filepath.Join(root, "Counter-Strike 2", "ace.mkv")
	u.eng.st.q = QState{Items: []QItem{{ID: 1, Path: p}, {ID: 2, Path: filepath.Join(root, "Desktop", "x.mkv")}}}
	for i := 0; i < 2000 && u.bookAsk.told[p] == ""; i++ {
		u.tellGames18()
		time.Sleep(time.Millisecond)
	}
	if v := u.bookAsk.told[p]; v != u.book.of(u.set.Profiles[2]).ID+"|Counter-Strike 2" {
		t.Fatal(v)
	}
	if len(u.bookAsk.told) != 1 {
		t.Fatal(u.bookAsk.told)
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

func jobs18(t *testing.T) { // (nothing still writes into the test's folder)
	for i := 0; i < 400 && jobs48.Load() > 0; i++ {
		time.Sleep(5 * time.Millisecond)
	}
}

package main

import (
	"bytes"
	"image"
	"image/png"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func exportPanel(t *testing.T, c *mCanvas, name string) {
	dir := os.Getenv("CLIPPER_PANEL_TEST")
	if dir == "" {
		return
	}
	im := image.NewRGBA(image.Rect(0, 0, c.W, c.H))
	for i := 0; i < len(c.Pix); i += 4 {
		im.Pix[i], im.Pix[i+1], im.Pix[i+2], im.Pix[i+3] = c.Pix[i+2], c.Pix[i+1], c.Pix[i], 255
	}
	f, err := os.Create(filepath.Join(dir, name+".png"))
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	if err := png.Encode(f, im); err != nil {
		t.Fatal(err)
	}
}
func TestLibraryFolders43(t *testing.T) {
	u, c := fixture36(t)
	u.set.SortGames = false
	u.page = pageLibrary
	u.tools.base = "C:\\Clips"
	u.frame(c, .016)
	press36(t, u, c, "lib:games")
	u.frame(c, .5)
	if !u.tools.libraryEditor {
		t.Fatal("editor not shown")
	}
	u.tools.scanned = true
	press36(t, u, c, "games:sort")
	if !u.set.SortGames {
		t.Fatal("sorting")
	}
	old := chooseGameFile
	defer func() { chooseGameFile = old }()
	chooseGameFile = func(kind string) string {
		if kind == "exe" {
			return "D:\\Games\\r5apex.exe"
		}
		return "E:\\Highlights"
	}
	press36(t, u, c, "games:add")
	u.frame(c, .5)
	press36(t, u, c, "games:choose")
	u.frame(c, .4)
	if len(u.set.Profiles) != 2 || u.set.Profiles[1].Parent != "E:\\Highlights" {
		t.Fatal(u.set.Profiles)
	}
	press36(t, u, c, "games:default")
	if !u.set.Profiles[1].UseDefault {
		t.Fatal("default")
	}
	press36(t, u, c, "games:default")
	if u.set.Profiles[1].Parent != "E:\\Highlights" || u.set.Profiles[1].UseDefault {
		t.Fatal("restore")
	}
	exportPanel(t, c, "folders43")
	for i := 0; i < 8; i++ { // (further down the list)
		u.events = append(u.events, event{k: evWheel, x: 720, y: 480, d: -3})
		u.frame(c, .1)
	}
	press36(t, u, c, "games:advanced")
	for i := 0; i < 30; i++ {
		u.frame(c, .016)
	}
	if !u.tools.advanced {
		t.Fatal("advanced")
	}
	exportPanel(t, c, "advanced43")
	press36(t, u, c, "games:done")
	u.frame(c, .4)
	if u.tools.libraryEditor {
		t.Fatal("close")
	}
	u.page = pageSettings
	u.full = true
	u.frame(c, .016)
	press36(t, u, c, "settings:search")
	for _, r := range "blur output" {
		u.events = append(u.events, event{k: evChar, r: r})
	}
	u.frame(c, .016)
	if u.tools.query != "blur output" {
		t.Fatal("search", u.tools.query)
	}
	u.frame(c, .016)
	press36(t, u, c, "rec:found:folders") // (it's on Recording: the search leads there)
	for i := 0; i < 6; i++ {
		u.frame(c, .1)
	}
	u.scrollTo("rec", 100000)
	for i := 0; i < 20; i++ {
		u.frame(c, .1)
	}
	press36(t, u, c, "output:custom")
	if !u.set.BlurEnabled || u.set.BlurDir != "" {
		t.Fatal("switch opened picker")
	}
	settle := func() {
		for i := 0; i < 12; i++ {
			u.frame(c, .1)
		}
	}
	picker := chooseGameFile
	chooseGameFile = func(string) string { return "" }
	settle() // (the folder's button is there while the switch is on)
	press36(t, u, c, "output:choose")
	press36(t, u, c, "output:custom")
	if u.set.BlurEnabled {
		t.Fatal("stuck after cancel")
	}
	settle()
	for _, h := range u.hits {
		if h.id == "output:choose" {
			t.Fatal("a folder to choose for something that's off")
		}
	}
	chooseGameFile = picker
	press36(t, u, c, "output:custom")
	settle()
	press36(t, u, c, "output:choose")
	if u.set.BlurDir != "E:\\Highlights" || u.set.blurOutput() != u.set.BlurDir {
		t.Fatal("blur path", u.set.BlurDir)
	}
	press36(t, u, c, "output:custom")
	if u.set.blurOutput() != "" {
		t.Fatal("still used when off")
	}
	press36(t, u, c, "output:custom")
	if u.set.blurOutput() != "E:\\Highlights" {
		t.Fatal("forgot the folder")
	}
	if err := u.saveForUpdate(); err != nil {
		t.Fatal(err)
	}
	copy := loadSettings()
	if copy.BlurDir != u.set.BlurDir || !copy.SortGames || len(copy.Profiles) != 2 {
		t.Fatal("reopen")
	}
	press36(t, u, c, "output:custom")
	if u.set.blurOutput() != "" || u.set.BlurDir != copy.BlurDir || copy.blurOutput() == "" {
		t.Fatal("reset")
	}
	u.saveForUpdate()
	saved := loadSettings()
	if saved.blurOutput() != "" || saved.BlurDir != copy.BlurDir {
		t.Fatal("disabled after restart")
	}
}
func TestRouting43(t *testing.T) {
	u, _ := fixture36(t)
	u.eng.st.hellos = 1
	u.eng.st.baseDir = "C:\\Clips"
	u.eng.hidden.Store(true)
	u.tools.scanned = true
	u.set.SortGames = true
	u.addGames([]gameProfile{{Match: "D:\\Games\\Apex", Folder: "Apex", FPS: 138, Tree: true}, {Match: "D:\\Games\\Apex\\bin\\launcher.exe", Folder: "Launcher", Ignore: true}})
	u.set.Profiles[0].FPS = 60
	u.set.Extend = 12
	u.set.ReplayKeys[0] = replayBind{113, 90}
	orig := foregroundPath
	defer func() { foregroundPath = orig }()
	poll := func(path string) string {
		foregroundPath = func() string { return path }
		u.tools.nextPoll = time.Time{}
		u.studioTick()
		var out string
		for len(u.eng.out) > 0 {
			out += <-u.eng.out
		}
		return out
	}
	got := poll("D:\\Games\\APEX\\bin\\r5apex.exe")
	if !strings.Contains(got, cmdLine("profile", "C:\\Clips\\Apex", "138", "0", "0", "0", "Apex")) || !strings.Contains(got, cmdLine("replaykeys", "12", "113", "90")) {
		t.Fatal(got)
	}
	u.set.Profiles[1].UseDefault = true
	u.profileChanged()
	if got := poll("D:\\Games\\APEX\\bin\\r5apex.exe"); !strings.Contains(got, cmdLine("profile", "C:\\Clips", "138", "0", "0", "0", "Apex")) {
		t.Fatal("default with FPS", got)
	}
	for _, exe := range []string{"D:\\Games\\Apex2\\r.exe", "D:\\Games\\Apex\\bin\\launcher.exe", "C:\\Windows\\explorer.exe"} {
		poll(exe)
		if u.tools.dir != "C:\\Clips\\Desktop" {
			t.Fatal(exe, u.tools.dir)
		}
	}
	if got := poll("C:\\Windows\\explorer.exe"); got != "" {
		t.Fatal("duplicate", got)
	}
	if destination(gameProfile{Folder: ".."}, "C:\\Videos") != "" {
		t.Fatal("path escape")
	}
	if bytes.Equal(cueWAV(4, 11), cueWAV(1, 11)) || alertLabel(4) != "Clip extended" {
		t.Fatal("extension feedback")
	}
	u.set.Keys[6] = 'B'
	if e, ok := u.translateKey(event{vk: 'B'}); !ok || e.vk != 32 {
		t.Fatal("key")
	}
	u.recentConfig(2)
	u.recentConfig(1)
	u.recentConfig(2)
	if u.set.Recent != [3]int{3, 2, 0} {
		t.Fatal("recent")
	}
	u.saveForUpdate()
}

//go:build !windows

package main

import (
	"image"
	"image/png"
	"os"
	"strings"
	"testing"
)

func TestClipGames488(t *testing.T) {
	u, c := gamesUI488(t, 0)
	u.tools.base = `C:\V`
	u.set.BlurDir = `C:\V\blurs`
	u.set.Profiles = []gameProfile{{Folder: "Desktop"},
		{Match: `D:\Steam\steamapps\common\Overwatch`, Folder: "Overwatch", Tree: true},
		{Match: `D:\Steam\steamapps\common\Apex Legends`, Folder: "Apex Legends", Tree: true},
		{Match: `C:\Java\bin\javaw.exe`, Folder: "Minecraft"},
		{Match: `E:\r6\RainbowSix.exe`, Folder: "Siege", Parent: `E:\clips`},
		{Match: `C:\x\cs2.exe`, Folder: "CS", UseDefault: true}}
	for path, want := range map[string]string{
		`C:\V\Overwatch 2_2026-12-20_10-11-12.mkv`:                   "Overwatch",
		`C:\V\Desktop\Overwatch 2_2026-12-20_10-11-12 (blur).mp4`:    "Overwatch",
		`C:\V\Overwatch\Clip_2026-12-20_10-11-12.mkv`:                "Overwatch",
		`C:\V\blurs\Overwatch 2 recording_2026-12-20_10-11-12_2.mkv`: "Overwatch",
		`C:\V\my best overwatch 2 ace.mp4`:                           "Overwatch",
		`C:\V\javaw_2026-12-17_12-27-52.mkv`:                         "Minecraft",
		`E:\clips\Siege\ace.mkv`:                                     "Siege",
		`E:\old\siege\ace.mkv`:                                       "Siege",
		`C:\V\Counter-Strike 2_2026-12-17_12-27-52.mkv`:              "CS",
		`C:\V\discs.mkv`:                                             "Desktop",
		`C:\V\Clip_2026-12-20_10-11-12.mkv`:                          "Desktop",
		`C:\V\Desktop\Desktop_2026-12-20_10-11-12.mkv`:               "Desktop",
		`C:\V\Desktop recording_2026-12-20_10-11-12.mkv`:             "Desktop",
		`C:\V\Recording_2026-12-20_10-11-12.mkv`:                     "Desktop",
		`C:\V\Hades II_2026-12-20_10-11-12.mkv`:                      "Hades II",
	} {
		u.clips488()
		if g := u.clipIdx.of(path); g.label != want {
			t.Errorf("%s: %q, not %q", path, g.label, want)
		}
	}
	// two Overwatches: each its own
	u.set.Profiles = append(u.set.Profiles, gameProfile{Match: `C:\ow2\overwatch.exe`, Folder: "Overwatch 2"})
	u.clips488()
	if g := u.clipIdx.of(`C:\V\Overwatch 2_2026-12-20_10-11-12.mkv`); g.key != "game:overwatch" && g.key != "game:overwatch2" {
		t.Error(g)
	}
	// the Library page: choosing the game shows its clips, whatever folder they're in
	var items []LibItem
	for i, p := range []string{`C:\V\Overwatch 2_2026-12-20_10-11-12.mkv`, `C:\V\Desktop\Clip_2026-12-20_10-11-12.mkv`, `C:\V\Apex Legends\Apex Legends_2026-12-20_10-11-12.mkv`, `C:\V\Desktop\Overwatch 2_2026-12-21_10-11-12.mkv`,
		`E:\clips\Siege\Siege_2026-12-20_10-11-12.mkv`, `C:\V\Minecraft\javaw_2026-12-17_12-27-52.mkv`, `C:\V\Hades II_2026-12-20_10-11-12.mkv`} {
		items = append(items, LibItem{X: i, P: p, Z: 200 << 20, M: 1766200000, D: 30})
	}
	u.set.Profiles = u.set.Profiles[:len(u.set.Profiles)-1]
	u.set.IconColors = map[string]string{`d:\steam\steamapps\common\overwatch`: "#f99e1a", `d:\steam\steamapps\common\apex legends`: "#d8322b", `c:\java\bin\javaw.exe`: "#6aa84f", `e:\r6\rainbowsix.exe`: "#c4c9d2"}
	u.eng.st.lib = LibState{A: 1, Items: items}
	u.page = pageLibrary
	run := func(name string) {
		u.full = true
		for i := 0; i < 40; i++ {
			u.frame(c, .016)
		}
		if d := os.Getenv("SHOTS"); d != "" {
			img := image.NewRGBA(image.Rect(0, 0, c.W, c.H))
			for i := 0; i < len(c.Pix); i += 4 {
				img.Pix[i], img.Pix[i+1], img.Pix[i+2], img.Pix[i+3] = c.Pix[i+2], c.Pix[i+1], c.Pix[i], 255
			}
			f, _ := os.Create(d + "/" + name + ".png")
			png.Encode(f, img)
			f.Close()
		}
	}
	if th := os.Getenv("THEME"); th != "" {
		u.switchTheme(th)
		u.wipe = nil
	}
	run("lib_all")
	u.tools.filter = "game:overwatch"
	run("lib_ow")
	n := 0
	for _, h := range u.prevHits {
		if strings.HasPrefix(h.id, "lib:") && (h.id == "lib:0" || h.id == "lib:3") {
			n++
		} else if h.id == "lib:1" || h.id == "lib:2" {
			t.Error("another game's clip is shown", h.id)
		}
	}
	if n != 2 {
		t.Error("Overwatch clips shown:", n)
	}
	u.setGameColor488("desktop", "#22cc88")
	if h, picked := u.gameColor488("desktop"); h != "#22cc88" || !picked {
		t.Error(h)
	}
	u.tools.filter = ""
	u.page = pageRecording
	st := u.ui.sec("games")
	st.open, st.anim, st.el = true, false, 99999
	u.scrollTo("rec", 0)
	run("games")
	u.openGameEditor()
	u.tools.selected = `D:\Steam\steamapps\common\Overwatch`
	run("menu")
	u.openPicker("games:swatch", rect{700, 400, 56, 28}, "#f99e1a", func(string) {})
	run("picker")
}

func TestMainColor488(t *testing.T) {
	px := func(n int, f func(i int) [4]byte) []byte {
		var b []byte
		for i := 0; i < n; i++ {
			p := f(i)
			b = append(b, p[:]...)
		}
		return b
	}
	or := mainColor488(px(100, func(i int) [4]byte { // white round an orange mark, half of it see-through
		switch {
		case i < 50:
			return [4]byte{}
		case i < 80:
			return [4]byte{255, 255, 255, 255}
		}
		return [4]byte{0x1a, 0x9e, 0xf9, 255}
	}))
	if c := hx(or); c.R < 235 || c.G < 140 || c.G > 175 || c.B > 50 {
		t.Error("orange:", or)
	}
	if g := mainColor488(px(50, func(int) [4]byte { return [4]byte{200, 200, 200, 255} })); g != "#c4c9d2" {
		t.Error("grey:", g)
	}
	if g := mainColor488(make([]byte, 400)); g != "" {
		t.Error("empty:", g)
	}
}

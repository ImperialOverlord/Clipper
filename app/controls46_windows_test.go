package main

import (
	"strings"
	"testing"
	"time"
)

func TestManage46(t *testing.T) {
	u, c := fixture36(t)
	u.noBudget++
	u.page = pageSettings
	u.tools.scanned = true
	u.frame(c, .016)
	press36(t, u, c, "settings:search")
	for _, r := range "games" { // 1.48: games are on the Recording page; the search leads there
		u.events = append(u.events, event{k: evChar, r: r})
	}
	u.frame(c, .016)
	u.frame(c, .5)
	exportPanel(t, c, "manage46")
	press36(t, u, c, "rec:found:games")
	for i := 0; i < 4; i++ {
		u.frame(c, .5)
	}
	u.scrollTo("rec", 100000)
	u.frame(c, .5)
	u.frame(c, .5)
	press36(t, u, c, "rec:manage")
	u.frame(c, .5)
	if !u.tools.libraryEditor {
		t.Fatal("button didn't open")
	}
	press36(t, u, c, "games:done")
	u.frame(c, .5)
	if u.tools.libraryEditor {
		t.Fatal("couldn't close")
	}
	press36(t, u, c, "rec:manage")
	if !u.tools.libraryEditor {
		t.Fatal("couldn't reopen")
	}
	// A control crossing the viewport edge must not carry fixed toolbar pixels with it.
	clear(glassCache)
	u.hclip = &rect{0, 110, 1440, 800}
	u.paintClip = [4]int{0, 0, c.W, c.H}
	u.glassDY = 500
	u.btn(c, "set:manage", rect{375, 92, 690, 36}, "Manage game folders", stGlass, true, "")
	for k := range glassCache {
		if k.y == 592 && k.w == 690 {
			t.Fatal("cached navigation pixels")
		}
	}
	u.saveForUpdate()
}
func TestMono46(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageClips
	u.eng.st.ed = EdState{A: 1, ID: 3, Tr: []Track{{N: 2, Name: "Speakers", Gain: 75, Dc: 1}, {N: 6, Name: "Mic", Dc: 1, Mo: 1, Gain: 100}}}
	u.frame(c, .016)
	u.frame(c, .5)
	press36(t, u, c, "mono:0")
	press36(t, u, c, "mono:1")
	u.ui.restoreEdit(false)
	var got string
	for len(u.eng.out) > 0 {
		got += <-u.eng.out
	}
	for _, want := range []string{cmdLine("mono", "0", "1"), cmdLine("mono", "1", "0"), cmdLine("ed43", "state", "3", "0", "0", "2:75", "-6")} {
		if !strings.Contains(got, want) {
			t.Fatal(got)
		}
	}
}
func TestProfileName46(t *testing.T) {
	u, _ := fixture36(t)
	u.set.SortGames = false
	u.eng.st.hellos = 1
	u.eng.st.misc.Clip = 1
	u.eng.hidden.Store(true)
	old := foregroundPath
	defer func() { foregroundPath = old }()
	poll := func(exe, title string) {
		foregroundPath = func() string { return exe }
		u.tools.nextPoll = time.Time{}
		u.studioTick()
		var got string
		for len(u.eng.out) > 0 {
			got += <-u.eng.out
		}
		if !strings.Contains(got, strings.TrimSuffix(cmdLine("profile", "", "0", "0", "0", "0", title), "\n")+"\t") {
			t.Fatal(exe, got)
		}
	}
	poll("r5apex.exe", "Apex Legends")
	poll("explorer.exe", "")
	u.addGames([]gameProfile{{Match: "example.exe", Folder: "Example Game"}})
	poll("example.exe", "Example Game")
	u.set.Profiles[1].Ignore = true
	poll("example.exe", "")
}

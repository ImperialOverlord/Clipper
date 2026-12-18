package main

import "testing"

func TestDedupeProfiles488(t *testing.T) {
	ps := []gameProfile{
		{Folder: "Desktop"},
		{Match: `C:\Users\a\AppData\Local\Roblox\Versions\v1\RobloxPlayerBeta.exe`, Folder: "Roblox", FPS: 240},
		{Match: `C:\Users\a\AppData\Local\Bloxstrap\Versions\v9\RobloxPlayerBeta.exe`, Folder: "Roblox"},
		{Match: `D:\Other\RobloxPlayerBeta.exe`, Folder: "Roblox Player", Quality: 20},
		{Match: `D:\Games\Apex\r5apex.exe`, Folder: "Apex Legends"},
		{Match: `D:\Games\Apex`, Folder: "apex legends", Tree: true},
		{Match: `C:\x\game.exe`, Folder: "Game A"},
		{Match: `C:\y\game.exe`, Folder: "Game B"},
	}
	out := dedupeProfiles48(ps)
	if len(out) != 5 {
		t.Fatalf("want 5 profiles, got %d: %+v", len(out), out)
	}
	r := out[1]
	if r.Folder != "Roblox" || r.FPS != 240 || r.Quality != 20 || len(r.Also) != 2 {
		t.Fatalf("roblox merge wrong: %+v", r)
	}
	if i := matchGame(out, `E:\Bloxstrap2\Versions\x\RobloxPlayerBeta.exe`); i != 1 {
		t.Fatalf("new roblox install matched %d", i)
	}
	if i := matchGame(out, `C:\y\game.exe`); i != 4 {
		t.Fatalf("unknown exe names stay separate, got %d", i)
	}
	if again := dedupeProfiles48(out); len(again) != len(out) {
		t.Fatal("not idempotent")
	}
	u := &UI{}
	u.set.Profiles = out
	if n := u.addGames([]gameProfile{{Match: `F:\R\RobloxPlayerBeta.exe`, Folder: "Roblox"}}); n != 0 || len(u.set.Profiles) != 5 {
		t.Fatalf("addGames made a duplicate: %d %d", n, len(u.set.Profiles))
	}
}

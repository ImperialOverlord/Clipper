package main

import (
	"image"
	"image/color"
	"image/png"
	"os"
	"path/filepath"
	"testing"
)

// CLIPPER_ICON: a program with an icon
func TestIconColor488(t *testing.T) {
	exe := os.Getenv("CLIPPER_ICON")
	if exe == "" {
		t.Skip("no program given")
	}
	px := iconPixels488(exe, 48)
	if px == nil {
		t.Fatal("no icon read")
	}
	seen := 0
	for i := 3; i < len(px); i += 4 {
		if px[i] > 100 {
			seen++
		}
	}
	c := iconColor488(exe)
	t.Log(c, seen, "opaque pixels")
	if seen < 200 || len(c) != 7 {
		t.Error("not the icon")
	}
	if got := findExes488(dirOf488(exe), "Clipper"); len(got) == 0 || got[0] != exe {
		t.Error(got)
	}
	if iconColor488(`C:\nothing\here.exe`) != "" {
		t.Error("a colour for nothing")
	}
}

// a game's folder with its program after thousands of other files, and a store game with only a logo to go by
func TestFindIcons488(t *testing.T) {
	d := t.TempDir()
	big := filepath.Join(d, "Content", "Images")
	os.MkdirAll(big, 0o755)
	for i := 0; i < 7000; i++ {
		os.WriteFile(filepath.Join(big, "f"+itoa(i)+".xnb"), nil, 0o644)
	}
	exe := filepath.Join(d, "Terraria.exe")
	os.WriteFile(exe, []byte("MZ"), 0o644)
	if got := findExes488(d, "Terraria"); len(got) == 0 || got[0] != exe {
		t.Fatal(got)
	}
	s := t.TempDir()
	os.MkdirAll(filepath.Join(s, "Content"), 0o755)
	img := image.NewNRGBA(image.Rect(0, 0, 100, 100))
	for i := 0; i < 100*60; i++ {
		img.Set(i%100, i/100, color.NRGBA{40, 170, 60, 255})
	}
	f, _ := os.Create(filepath.Join(s, "Content", "StoreLogo.png"))
	png.Encode(f, img)
	f.Close()
	c := profileIcon488(gameProfile{Match: s, Folder: "Minecraft for Windows", Tree: true})
	if h := hx(c); c == "" || h.G < 140 || h.R > 80 {
		t.Fatal("logo colour", c)
	}
}

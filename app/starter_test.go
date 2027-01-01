package main

import (
	"os"
	"path/filepath"
	"testing"
)

func TestStarter(t *testing.T) {
	put := func(p, s string) {
		os.MkdirAll(filepath.Dir(p), 0o755)
		if err := os.WriteFile(p, []byte(s), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	fresh := func(name string, prep func(ad string), want bool) {
		t.Run(name, func(t *testing.T) {
			ad := t.TempDir()
			t.Setenv("APPDATA", ad)
			if prep != nil {
				prep(ad)
			}
			if got := seedStarter(); got != want {
				t.Fatalf("seeded %v, want %v", got, want)
			}
			n := 0
			for i := 1; i <= 3; i++ {
				if b, err := os.ReadFile(blurCfgPath(i)); err == nil && string(b) == starterCfg {
					n++
				}
			}
			if want != (n == 3) || !want && n > 0 {
				t.Fatalf("%d slots have the starter config", n)
			}
			if want && seedStarter() {
				t.Fatal("a second start isn't a new user")
			}
		})
	}
	fresh("new", nil, true)
	fresh("only the log is there", func(ad string) { put(filepath.Join(ad, "Clipper", "app.log"), "x") }, true)
	fresh("settings", func(ad string) { put(filepath.Join(ad, "Clipper", "app.json"), "{}") }, false)
	fresh("a backup only", func(ad string) { put(filepath.Join(ad, "Clipper", "app.json.bak"), "{}") }, false)
	fresh("one config left", func(ad string) { put(filepath.Join(ad, "Clipper", "blur-config-2.cfg"), "- blur") }, false)
	fresh("engine settings", func(ad string) { put(filepath.Join(ad, "Clipper", "clipper.ini"), "[a]") }, false)
	fresh("settings copy", func(ad string) { put(filepath.Join(ad, "Clipper Settings", "current", "index.json"), "{}") }, false)
	fresh("Blur's config", func(ad string) { put(filepath.Join(ad, "blur", ".blur-config.cfg"), "- blur") }, false)
	fresh("a folder that can't be read", func(ad string) { put(filepath.Join(ad, "Clipper"), "not a folder") }, false)
}

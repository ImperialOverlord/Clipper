package main

// What someone who has never had Clipper before starts with: the same blur config in all three slots. It is put there
// once and only for them. An update, another folder for the exe or a new PC with the settings copied over is not a new
// user, and settings that can't be read just now are no proof of one either: then nothing is written, and what's
// missing comes back from the settings copy (keep.go) or as it always did.

import (
	_ "embed"
	"log"
	"os"
	"path/filepath"
	"strings"
)

//go:embed starter.cfg
var starterCfg string

// usedBefore: anything at all that says Clipper (or Blur, whose config is taken over) has been here. Only "there is no
// such file" counts as no; whatever else goes wrong counts as yes
func usedBefore() bool {
	dir := settingsDir()
	at := []string{keptDir(), filepath.Join(filepath.Dir(dir), "blur", ".blur-config.cfg")}
	if exe, err := os.Executable(); err == nil {
		at = append(at, filepath.Join(filepath.Dir(exe), "clipper.ini"))
	}
	for _, p := range at {
		if _, err := os.Lstat(p); !os.IsNotExist(err) {
			return true
		}
	}
	l, err := os.ReadDir(dir)
	if os.IsNotExist(err) {
		return false
	}
	if err != nil {
		return true
	}
	for _, f := range l {
		n := strings.ToLower(f.Name())
		for _, k := range []string{"app.json", "library-settings.json", "clipper.ini", "blur-config"} { // (with their .bak and .tmp and whatever else hangs on them)
			if strings.HasPrefix(n, k) {
				return true
			}
		}
	}
	return false
}

// seedStarter: before anything has written a file
func seedStarter() bool {
	if usedBefore() {
		return false
	}
	if err := os.MkdirAll(settingsDir(), 0o755); err != nil {
		log.Print("Starter config: ", err)
		return false
	}
	for i := 1; i <= 3; i++ {
		f, err := os.OpenFile(blurCfgPath(i), os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0o644) // (never over one that's there)
		if err != nil {
			log.Print("Starter config: ", err)
			return false
		}
		_, err = f.WriteString(starterCfg)
		if e := f.Close(); err == nil {
			err = e
		}
		if err != nil {
			log.Print("Starter config: ", err)
			return false
		}
	}
	return true
}

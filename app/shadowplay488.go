package main

import "strings"

// shadowDir488: where NVIDIA ShadowPlay saves (its own setting, else its default)
var shadowDir488 = func() string { return `C:\Videos` }

// shadowToggle488 (Simple setup): clips go where ShadowPlay puts them - its folder, one subfolder per game; off: back to the folder before
func (u *UI) shadowToggle488() {
	now := strings.TrimSpace(u.ui.ctl(IDC_DIR).T)
	if u.set.NvidiaDir = !u.set.NvidiaDir; u.set.NvidiaDir {
		dir := shadowDir488()
		if !strings.EqualFold(now, dir) {
			u.set.NvidiaPrev = now
		}
		u.set.SortGames = true
		u.ensureDesktop()
		u.eng.Set(IDC_DIR, dir)
	} else if u.set.NvidiaPrev != "" {
		if strings.EqualFold(now, shadowDir488()) { // (a folder chosen since then stays)
			u.eng.Set(IDC_DIR, u.set.NvidiaPrev)
		}
		u.set.NvidiaPrev = ""
	}
	u.profileChanged()
}

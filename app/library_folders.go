package main

import (
	"math"
	"path/filepath"
	"strings"
)

func (u *UI) keepFolder(p gameProfile) {
	d := destination(p, u.tools.base)
	if d == "" {
		return
	}
	for _, path := range u.set.PastFolders {
		if strings.EqualFold(path, d) {
			return
		}
	}
	u.set.PastFolders = append(u.set.PastFolders, d)
}
func (u *UI) folderChoices() {
	t := &u.tools
	watch := u.ui.ctl(IDC_WATCHDIR).T
	key := t.base + "|" + u.set.BlurDir + "|" + itoa(len(u.set.Profiles)) + "|" + watch
	if t.folderKey == key {
		return
	}
	t.folderKey = key
	t.libraryDirs = []string{""}
	t.libraryLabels = []string{"All folders"}
	seen := map[string]bool{}
	add := func(path, name string) {
		if path == "" || seen[strings.ToLower(path)] {
			return
		}
		seen[strings.ToLower(path)] = true
		t.libraryDirs = append(t.libraryDirs, path)
		t.libraryLabels = append(t.libraryLabels, name)
	}
	add(t.base, "Recording folder")
	add(u.set.BlurDir, "Blur output")
	if filepath.IsAbs(watch) {
		add(watch, "Watch folder")
	}
	for _, p := range u.set.Profiles {
		add(destination(p, t.base), p.Folder)
	}
	for _, d := range u.set.PastFolders {
		add(d, filepath.Base(d)+" · Previous")
	}
	add(t.filter, filepath.Base(t.filter))
}
func (u *UI) openGameEditor() {
	t := &u.tools
	u.ensureDesktop()
	for _, p := range u.set.Profiles {
		if t.filter != "" && strings.EqualFold(destination(p, t.base), t.filter) {
			t.selected = p.Match
			break
		}
	}
	t.libraryEditor = true
	t.advanced = false
	u.changed = true
	u.full = true
	delete(u.scroll, "game:scroll")
}
func (u *UI) closeGameEditor() {
	u.commitEdit()
	u.closePopup()
	u.tools.libraryEditor = false
	u.changed = true
	u.full = true
}
func (u *UI) gameSummary(c *mCanvas, x, y, w float64) float64 {
	h := u.sortToggle(c, "set:sort", x, y, w)
	if u.btn(c, "set:manage", rect{x, y + h, w, 36 * u.s}, "Manage game folders and profiles…", stGlass, true, "Also available in Library.") {
		u.openGameEditor()
	}
	return h + 42*u.s
}
func (u *UI) drawLibraryEditor(c *mCanvas) {
	s := u.s
	W, H := float64(u.W), float64(u.H)
	w, h := math.Min(600*s, W-32*s), math.Min(638*s, H-32*s)
	x, y := (W-w)/2, (H-h)/2
	u.trackModal("libraryEditor", rect{x, y, w, h}, 128)
	if u.rec {
		u.hits = u.hits[:0]
	}
	u.addHit("games:shade", rect{0, 0, W, H}, false, "")
	u.mark("games:panel", rect{0, 0, W, H}, newH().s(u.tools.selected).b(u.tools.advanced).b(u.set.SortGames).b(u.tools.scan != nil).h)
	if !c.NoDraw {
		rrFill(c, 0, 0, W, H, 0, c8(0, 0, 0, 128), nil, 0)
		u.menuBody(c, x, y, w, h, 22*s)
		drawGlyph(c, "folder", x+38*s, y+34*s, 21*s, u.accent, s)
		u.textAt(c, x+60*s, y+34*s, "Game folders and profiles", 19, textC(), true)
	}
	panel := rect{x + 28*s, y + 68*s, w - 56*s, h - 140*s}
	u.scrollArea(c, "game:scroll", panel, func(c *mCanvas, oy float64) float64 {
		return u.profileControls(c, panel.x, panel.y+oy, panel.w) + 8*s
	})
	if u.rec && u.tools.scrollAdvanced {
		u.tools.scrollAdvanced = false
		u.scrollTo("game:scroll", 100000)
		u.busy = true
	}
	top := y + h - 55*s
	if !c.NoDraw {
		u.textFit(c, panel.x, top+18*s, panel.w-130*s, "Changes save automatically", 13, muted(), false)
	}
	if u.btn(c, "games:done", rect{panel.x + panel.w - 112*s, top, 112 * s, 36 * s}, "Done", stPrimary, true, "Close game folders") {
		u.closeGameEditor()
	}
}
func (u *UI) libraryToolbar(c *mCanvas, r rect) float64 {
	t, s := &u.tools, u.s
	u.folderChoices()
	y := r.y + 4*s
	compact := r.w < 880*s
	width := math.Min(320*s, r.w-642*s)
	if compact {
		width = r.w - 262*s
	}
	u.placeholder = "Search clips"
	u.ui.cEdit(c, IDL_SEARCH, rect{r.x, y, width, 34 * s})
	u.placeholder = ""
	x := r.x + width + 8*s
	if compact {
		x = r.x
		y += 42 * s
	}
	selected := 0
	for i, d := range t.libraryDirs {
		if strings.EqualFold(t.filter, d) {
			selected = i
			break
		}
	}
	paths := t.libraryDirs
	right := r.x + r.w
	if !compact {
		right -= 262 * s
	}
	u.dropdown(c, "lib:folder", rect{x, y, right - x - 160*s, 34 * s}, t.libraryLabels, selected, true, "Filter by the folder where clips are stored.", func(i int) {
		t.filter = paths[i]
		u.eng.Send("libfolder", t.filter)
		delete(u.scroll, "lib")
		u.changed = true
		u.full = true
	})
	if u.btn(c, "lib:games", rect{right - 152*s, y, 152 * s, 34 * s}, "Game folders…", stGlass, true, "Choose where each game saves clips and edit recording settings.") {
		u.openGameEditor()
	}
	u.ui.cBtn(c, IDL_REFRESH, rect{r.x + r.w - 102*s, r.y + 4*s, 102 * s, 34 * s}, stGlass, "Refresh")
	u.ui.cBtn(c, IDL_CLEARWAVS, rect{r.x + r.w - 254*s, r.y + 4*s, 144 * s, 34 * s}, stQuiet, "Clear all WAVs")
	return y - r.y + 48*s
}

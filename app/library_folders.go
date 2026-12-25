package main

import (
	"math"
	"strings"
)

// keepFolder: a game's clips save somewhere else from now on. The ones already in d stay there and stay in the Library.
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
func (u *UI) openGameEditor() {
	t := &u.tools
	u.ensureDesktop()
	if !t.libraryEditor {
		u.frozen.take(u, guideShade/255.)
	}
	for _, p := range u.set.Profiles {
		if t.filter != "" && (t.filter == gameKey488+norm488(p.Folder) || strings.EqualFold(destination(p, t.base), t.filter)) {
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
	u.frozen.drop()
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
	w, h := math.Min(560*s, W-32*s), math.Min(690*s, H-32*s)
	x, y := (W-w)/2, (H-h)/2
	left, wide := x+28*s, w-56*s
	done, lines := u.guideFrame(c, "games", "libraryEditor", rect{x, y, w, h}, "folder", "Library   /   Games", "Game folders and profiles",
		"Pick a game or add its .exe. Clips from other apps go in Desktop. Renaming a game renames its folder and its clips too.", "Close. Changes are already saved.", func() {
			rrFill(c, left, y+55*s, wide, 3*s, 1.5*s, ink(32), nil, 0)
		})
	top := y + (133+18*float64(lines-1))*s
	panel := rect{left, top, wide, y + h - 83*s - top}
	u.scrollArea(c, "game:scroll", panel, func(c *mCanvas, oy float64) float64 {
		return u.profileControls(c, panel.x, panel.y+oy+6*s, panel.w) + 14*s
	})
	if u.rec && u.tools.scrollAdvanced {
		u.tools.scrollAdvanced = false
		u.scrollTo("game:scroll", 100000)
		u.busy = true
	}
	by := y + h - 65*s
	if !c.NoDraw {
		u.textFit(c, left, by+20*s, wide-170*s, "Changes save automatically", 13, muted(), false)
	}
	if u.btn(c, "games:done", rect{left + wide - 157*s, by, 157 * s, 40 * s}, "Done", stPrimary, true, "Close game folders") || done {
		u.closeGameEditor()
	}
}
func (u *UI) libraryToolbar(c *mCanvas, r rect) float64 {
	t, s := &u.tools, u.s
	u.clips488()
	y := r.y + 4*s
	compact := r.w < 980*s
	const right0 = 318 // Refresh and the share size switch
	width := math.Min(320*s, r.w-(right0+160+240)*s)
	if compact {
		width = r.w - (right0+8)*s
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
	paths, labels := u.clipIdx.dirs, u.clipIdx.labels
	for i, d := range paths {
		if strings.EqualFold(t.filter, d) {
			selected = i
			break
		}
	}
	right := r.x + r.w
	if !compact {
		right -= (right0 + 8) * s
	}
	u.dropdown(c, "lib:folder", rect{x, y, right - x - 160*s, 34 * s}, labels, selected, true, "Show one game's clips, wherever they are saved, or one folder.", func(i int) {
		t.filter = paths[i]
		t.filterName = labels[i]
		if k := strings.LastIndex(t.filterName, "  ·  "); k > 0 {
			t.filterName = t.filterName[:k]
		}
		u.eng.Send("lsel") // (nothing out of sight stays selected)
		delete(u.scroll, "lib")
		u.changed = true
		u.full = true
	})
	if u.btn(c, "lib:games", rect{right - 152*s, y, 152 * s, 34 * s}, "Game folders…", stGlass, true, "Choose where each game saves clips and edit recording settings.") {
		u.openGameEditor()
	}
	u.ui.cBtn(c, IDL_REFRESH, rect{r.x + r.w - 102*s, r.y + 4*s, 102 * s, 34 * s}, stGlass, "Refresh")
	return y - r.y + 48*s + u.ui.shareSize486(c, rect{r.x + r.w - right0*s, r.y + 4*s, 208 * s, 34 * s}, rect{r.x, y + 42*s, math.Min(r.w, 490*s), 34 * s})
}

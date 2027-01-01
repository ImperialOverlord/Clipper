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
		u.frozen.drop()
		u.frozen.at = u.t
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
		"Pick a game or add its .exe. Clips from other apps go in Desktop. Clips you already have never move.", "Close. Changes are already saved.", func() {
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

// libSideW: the list of games and folders at the Library's left takes this much (0: no room for it, they're in a menu over the clips)
func (u *UI) libSideW(w float64) float64 {
	if w < 1040*u.s {
		return 0
	}
	return clampF(w*.13, 196*u.s, 250*u.s)
}

// libFilter: the Library shows one game's clips, one folder's, or all of them (0)
func (u *UI) libFilter(i int) {
	t, x := &u.tools, &u.clipIdx
	if i < 0 || i >= len(x.dirs) || strings.EqualFold(t.filter, x.dirs[i]) {
		return
	}
	t.filter, t.filterName = x.dirs[i], x.labels[i]
	if k := strings.LastIndex(t.filterName, "  ·  "); k > 0 {
		t.filterName = t.filterName[:k]
	}
	u.eng.Send("lsel") // (nothing out of sight stays selected)
	delete(u.scroll, "lib")
	u.changed = true
	u.full = true
}

// libPicked: which of them it shows now
func (u *UI) libPicked() int {
	for i, d := range u.clipIdx.dirs {
		if strings.EqualFold(u.tools.filter, d) {
			return i
		}
	}
	return 0
}

const gamesTip18 = "Choose where each game saves clips and edit recording settings."

// librarySide: every game with clips and every folder, one click each
func (u *UI) librarySide(c *mCanvas, r rect) {
	s := u.s
	u.clips488()
	x := &u.clipIdx
	u.mark("lib:side", r, newH().f(r.w, r.h).h)
	if !c.NoDraw {
		u.noPiece++
		u.card(c, r.x, r.y, r.w, r.h, 20*s, 11, false)
		u.noPiece--
	}
	if u.btn(c, "lib:games", rect{r.x + 10*s, r.y + r.h - 44*s, r.w - 20*s, 34 * s}, "Game folders…", stGlass, true, gamesTip18) {
		u.openGameEditor()
	}
	area := rect{r.x + 8*s, r.y + 10*s, r.w - 16*s, r.h - 62*s}
	rowH := 36 * s
	picked := u.libPicked()
	u.scrollArea(c, "libside", area, func(c *mCanvas, oy float64) float64 {
		row := func(i int) rect { return rect{area.x, area.y + oy + float64(i)*rowH, area.w, rowH - 3*s} }
		n := len(x.dirs)
		g := &u.ui.sideGlow
		if u.rec {
			on := -1
			for i := range n {
				if u.hovered("lib:f:" + itoa(i)) {
					on = i
				}
			}
			at := func(i int) rect { return rect{area.x, float64(i) * rowH, area.w, rowH - 3*s} }
			u.glide(g, "libside", n, at, on, func(i int) (float64, rect) { return u.anim["lib:f:"+x.dirs[i]+"#s"], at(i) })
		}
		if g.alpha > .004 {
			gr := rect{area.x, area.y + oy + g.y, area.w, rowH - 3*s}
			u.mark("libside:glow", gr, newH().f(g.alpha).h)
			if !c.NoDraw {
				c.fill([][]mPt{roundRect(gr.x, gr.y, gr.w, gr.h, 12*s)}, solid(ink(14*g.alpha)))
			}
		}
		for i := range n {
			rr, id := row(i), "lib:f:"+itoa(i)
			if rr.y > area.y+area.h || rr.y+rr.h < area.y {
				continue
			}
			name, count := strings.TrimPrefix(x.labels[i], "Folder:  "), ""
			if k := strings.LastIndex(name, "  ·  "); k > 0 {
				name, count = name[:k], name[k+len("  ·  "):]
			}
			sk := u.ease("lib:f:"+x.dirs[i]+"#s", b2f(i == picked), 18)
			game := x.tints[i] != ""
			u.mark(id, rr, newH().s(name, count).f(sk).h)
			u.addHit(id, rr, true, map[bool]string{true: "This game's clips, wherever they are saved", false: x.dirs[i]}[game || i == 0])
			if u.clicked == id {
				u.libFilter(i)
			}
			if c.NoDraw {
				continue
			}
			if sk > .01 {
				c.fill([][]mPt{roundRect(rr.x, rr.y, rr.w, rr.h, 12*s)}, solid(withA(u.accent, .22*sk)))
			}
			tx := rr.x + 32*s
			switch {
			case game:
				hex, _ := u.gameColor488(x.tints[i])
				c.fill([][]mPt{circlePoly(rr.x+17*s, rr.cy(), 4.5*s)}, solid(hx(hex)))
			case i == 0:
				drawGlyph(c, "grid", rr.x+17*s, rr.cy(), 14*s, withA(textC(), .75), s)
			default:
				drawGlyph(c, "folder", rr.x+17*s, rr.cy(), 15*s, withA(textC(), .75), s)
			}
			cw := 0.0
			if count != "" {
				cw = u.tw(count, 12, false) + 10*s
				u.textAt(c, rr.x+rr.w-cw, rr.cy(), count, 12, muted(), false)
			}
			u.textFit(c, tx, rr.cy(), rr.x+rr.w-cw-tx-6*s, name, 13, textC(), sk > .5)
		}
		return float64(n) * rowH
	})
}

// libraryToolbar: over the clips: search, how links are made, Refresh; and, with no room for the list at the left, the menu of games and folders
func (u *UI) libraryToolbar(c *mCanvas, r rect, side bool) float64 {
	s := u.s
	u.clips488()
	const right0 = 318 // Refresh and the share size switch
	y := r.y
	u.placeholder = "Search clips"
	u.ui.cEdit(c, IDL_SEARCH, rect{r.x, y, r.w - (right0+8)*s, 34 * s})
	u.placeholder = ""
	if !side {
		y += 42 * s
		u.dropdown(c, "lib:folder", rect{r.x, y, r.w - 160*s, 34 * s}, u.clipIdx.labels, u.libPicked(), true, "Show one game's clips, wherever they are saved, or one folder.", u.libFilter)
		if u.btn(c, "lib:games", rect{r.x + r.w - 152*s, y, 152 * s, 34 * s}, "Game folders…", stGlass, true, gamesTip18) {
			u.openGameEditor()
		}
	}
	u.ui.cBtn(c, IDL_REFRESH, rect{r.x + r.w - 102*s, r.y, 102 * s, 34 * s}, stGlass, "Refresh")
	return y - r.y + 48*s + u.ui.shareSize486(c, rect{r.x + r.w - right0*s, r.y, 208 * s, 34 * s}, rect{r.x, y + 42*s, math.Min(r.w, 490*s), 34 * s})
}

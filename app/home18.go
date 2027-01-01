package main

// Home: your screen, as large as it fits, and beside it, exactly as tall, what saves it.

import (
	"math"
	"strings"
)

func (a *appUI) home(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	gap := 14 * s
	side := panelW18(r.w, s)
	// the screen with Clips' own overlay toolbar (Show screen, Add overlay, Layers): the live screen viewer, with the buffer on or off, and the
	// same live layers; the running game's own settings in a card under it
	game := 0.0
	if h := a.gameCardH488(); h > 0 {
		game = h + 12*s
	}
	bar := 36 * s // (the toolbar over both)
	lw := math.Floor(math.Min(r.w-side-gap, math.Max(320*s, (r.h-bar-game)*16/9)))
	w := lw + gap + side
	x := math.Round(r.x + (r.w-w)/2)
	vr := rect{x, r.y, w, r.h}
	a.layers.toolbar(a, c, &vr, EdState{})
	vr.w, vr.h = lw, math.Floor(math.Min(r.y+r.h-vr.y-game, math.Max(lw*9/16, 600*s))) // (in a narrow window taller than the picture, for the panel's sake)
	if a.capOn {
		a.view(c, "screen48", vr, 2, "", "", false)
	} else {
		u.addHit("home:screen", vr, true, "")
		hv := u.ease("home:screen#h", b2f(u.hot == "home:screen"), 16)
		u.mark("home:screen", vr, newH().f(vr.w, vr.h, hv).h)
		if !c.NoDraw {
			if a.layers.anim {
				rrFill(c, vr.x, vr.y, vr.w, vr.h, 18*s, ink(14), nil, 0)
			} else {
				u.card(c, vr.x, vr.y, vr.w, vr.h, 18*s, 11, false)
			}
			drawGlyph(c, "monitor", vr.cx(), vr.cy()-22*s, 38*s, withA(textC(), .35+.5*hv), s)
			u.textC(c, rect{vr.x, vr.cy() + 8*s, vr.w, 24 * s}, "Click to see your screen", 14, mixC(muted(), textC(), hv), false)
		}
		if u.clicked == "home:screen" {
			a.flipScreen()
		}
	}
	y := vr.y + vr.h
	if game > 0 {
		a.gameCard488(c, x, y+12*s, lw)
		y += game
	}
	a.homePanel(c, rect{x + w - side, vr.y, side, y - vr.y})
}

// homePanel: what's being recorded and the two buttons, the frame rate and the clips' length. With "Save folder and audio devices on Home" on, the save folder
// and the audio devices too. One card, as tall as what's beside it: what doesn't fit is scrolled to
func (a *appUI) homePanel(c *mCanvas, r rect) {
	u, s := a.u, a.u.s
	misc := u.eng.st.Misc()
	u.mark("home:panel", r, newH().f(r.w, r.h).h)
	if !c.NoDraw {
		u.card(c, r.x, r.y, r.w, r.h, 18*s, 11, false)
	}
	u.scrollArea(c, "home:side", rect{r.x, r.y + s, r.w, r.h - 2*s}, func(c *mCanvas, oy float64) float64 {
		x, w := r.x+20*s, r.w-40*s
		top := r.y + oy
		y := top + 20*s
		st := amp(a.ctl(IDC_RECSTATE).T)
		if st == "" {
			st = map[bool]string{true: "Replay buffer on", false: "Replay buffer off"}[misc.Clip == 1]
		}
		more := ""
		if i := strings.IndexAny(st, ":."); i > 0 { // (what it does large, the rest under it)
			st, more = st[:i], strings.TrimSpace(st[i+1:])
		}
		y += u.para(c, "home:st", x, y, w, st, 17, textC()) + 2*s
		if more != "" {
			y += u.para(c, "home:more:st", x, y, w, more, 13, muted())
		}
		y = math.Round(y + 16*s)
		a.saveClip18(c, "home:clip", rect{x, y, w, 56 * s})
		y += 66 * s
		label, style := "Record", stGlass
		if misc.Pending == 1 {
			label = "Starting…"
		}
		if misc.Rec == 1 {
			label, style = "Stop recording", stDanger
		}
		if u.btn(c, "home:rec", rect{x, y, w, 56 * s}, label, style, true, a.recordTip(misc)) {
			u.eng.Click(IDC_RECORD)
		}
		y += 70 * s
		if keys := a.homeKeys(); keys != "" {
			y += u.para(c, "home:keys", x, y, w, keys, 12, muted()) + 6*s
		}
		y += 12 * s
		y += a.section(c, "home:rate", x, y, w, "Frame rate")
		// the wheel, its rows showing above and below it, and beside it Apply
		y = math.Round(y + 26*s)
		a.homeRate(c, rect{x, y, w - 84*s, 44 * s})
		a.homeApply(c, rect{x + w - 76*s, y, 76 * s, 44 * s})
		y += 44*s + 30*s
		if misc.Rec == 1 {
			y += a.hintLine(c, "home:stop", x, y, w, "Changes are used when the recording stops.") + 8*s
		}
		y += a.section(c, "home:len", x, y, w, "Clip length (seconds)") + 6*s
		a.cEdit(c, IDC_LEN, rect{x, y, w, 36 * s})
		y += 52 * s
		if u.set.HomeFull {
			y += a.section(c, "home:folder", x, y+6*s, w, "Save folder") + 6*s
			y += a.hintLine(c, "home:dir", x, y, w, a.ctl(IDC_DIR).T)
			a.cBtn(c, IDC_BROWSE, rect{x, y, w, 34 * s}, stGlass, "Choose folder…")
			y += 48 * s
			y += a.section(c, "home:devices", x, y+6*s, w, "Audio devices") + 6*s
			y += a.audioTracks(c, x, y, w) + 16*s
		}
		y = math.Round(math.Max(y, top+r.h-58*s)) // (at the card's foot as long as there's room)
		if u.btn(c, "home:more", rect{x, y, w, 36 * s}, "All recording settings", stGlass, true, "Quality, audio, hotkeys, folders and games: the Recording page") {
			a.goPage(pageRecording)
		}
		return y + 54*s - top
	})
}

// saveClip18: the Save clip button: solid white while the replay buffer is on, plain glass while there's nothing to save
func (a *appUI) saveClip18(c *mCanvas, id string, r rect) {
	if a.u.btn(c, id, r, "Save clip", stPrimary, a.ctl(IDC_CLIP).E != 0, a.u.eng.st.Tip(IDC_CLIP)) {
		a.u.eng.Click(IDC_CLIP)
	}
}

// homeKeys: the two hotkeys, for the ones that have one
func (a *appUI) homeKeys() string {
	say := ""
	for _, k := range []struct {
		id   int
		what string
	}{{IDC_HK, "saves a clip"}, {IDC_RECKEY, "starts and stops recording"}} {
		if code := a.ctl(k.id).P; code != 0 {
			if say != "" {
				say += "  ·  "
			}
			say += hotkeyName(code) + " " + k.what
		}
	}
	return say
}

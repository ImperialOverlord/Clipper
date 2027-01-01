package main

import (
	"encoding/json"
	"math"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

func freshSetup() bool {
	exe, _ := os.Executable()
	for _, p := range []string{settingsPath(), filepath.Join(filepath.Dir(settingsPath()), "clipper.ini"), filepath.Join(filepath.Dir(exe), "clipper.ini")} {
		if _, err := os.Stat(p); !os.IsNotExist(err) {
			return false
		}
	}
	return true
}
func (e *Engine) captureMessage(b []byte) {
	var m struct {
		CaptureEvent             int
		Confirm, Action, Message string
	}
	if json.Unmarshal(b, &m) != nil {
		return
	}
	if m.Confirm != "" {
		q := &question{id: "files", token: m.Confirm, title: m.Action + "?", body: m.Message, no: "Cancel", yes: m.Action}
		select {
		case <-e.confirmations: // Only the engine's latest token is valid.
		default:
		}
		e.confirmations <- q
	} else if m.CaptureEvent >= 1 && m.CaptureEvent <= 6 {
		select {
		case e.signals <- m.CaptureEvent:
		default:
			return
		}
	}
	if e.wake != nil {
		e.wake()
	}
}
func (u *UI) offerSetup() bool {
	if !u.set.SetupPending || !u.startupDone.Load() || updBusy.Load() || u.dialog != nil || u.ui.ctl(IDC_FPS).E == 0 || u.eng.st.Misc().Rec != 0 {
		return false
	}
	u.dialog = &question{id: "setup", title: "Set up Clipper?", body: "Choose where to save videos, what to capture and which shortcuts to use. You can run this guide again in Settings.", no: "Skip for now", yes: "Simple setup"}
	return true
}
func (u *UI) openSetup() {
	u.setup = 1
	u.eng.Send("hold", "1") // (its choices are used together, when it closes)
	u.guideBar = navDock{}
	u.setupError = ""
	u.changed = true
	u.full = true
	u.set.SetupPending = false
	u.closePopup()
}

var guide = []struct{ title, hint, glyph string }{
	{"Where should videos go?", "Pick a folder with room for recordings and clips.", "folder"},
	{"What should Clipper capture?", "Choose your screen and output size. Graphics Capture follows screen updates.", "monitor"},
	{"How smooth should it be?", "60 FPS is a good start. Higher rates need a faster encoder.", "gauge"},
	{"How much should a clip save?", "The replay buffer keeps recent footage so you can save it after it happens.", "clock"},
	{"Choose your shortcuts", "Click a shortcut and press the keys you want. Use different keys for each action.", "key"},
	{"What should people hear?", "Press + to add speakers or a microphone. Drag the main track to the top. No tracks means silent video.", "music"},
	{"Choose recording quality", "Keep the defaults if unsure. Lower CQ means higher quality and bigger files.", "film"},
	{"Sounds and save alerts", "Choose a sound for each event, or leave it off. Preview your choices here.", "sparkle"},
	{"Ready to capture?", "Apply saves your recording settings and starts using them. You can change these choices later.", "capture"},
}

func (u *UI) validateStep() string {
	a := u.ui
	number := func(id, max int) bool {
		v, err := strconv.Atoi(strings.TrimSpace(a.ctl(id).T))
		return err == nil && v > 0 && v <= max
	}
	switch u.setup {
	case 1:
		if !filepath.IsAbs(strings.TrimSpace(a.ctl(IDC_DIR).T)) {
			return "Choose a full folder path."
		}
	case 3:
		if !number(IDC_FPS, 1000) {
			return "Enter a frame rate from 1 to 1000."
		}
	case 4:
		if !number(IDC_LEN, 1800) {
			return "Enter 1 to 1800 seconds."
		}
	case 5:
		if v := a.ctl(IDC_HK).P; v != 0 && v == a.ctl(IDC_RECKEY).P {
			return "Use two different shortcuts."
		}
	case 7:
		if !number(IDC_BR, 1000) {
			return "Enter a bitrate from 1 to 1000 Mbps."
		}
		if a.ctl(IDC_RC).S != 1 && !number(IDC_CQ, 51) {
			return "Enter a quality level from 1 to 51."
		}
	}
	return ""
}

// guideFrame: a window over the page - the simple setup and the game folders look the same: glass, a small line that says what this is, ×,
// a title and what to do here. What's behind is shaded. lines: how many the hint takes; true: × was pressed
func (u *UI) guideFrame(c *mCanvas, id, modal string, b rect, glyph, small, title, hint, closeTip string, bar func()) (closeIt bool, lines int) {
	s := u.s
	W, H := float64(u.W), float64(u.H)
	if u.rec {
		u.hits = u.hits[:0]
	}
	if u.rec && modal == "libraryEditor" {
		u.frozen.due(u)
	}
	u.trackModal(modal, b, guideShade, 22*s)
	u.mark(id, rect{0, 0, W, H}, newH().s(small, title, hint).f(b.w, b.h).h)
	u.addHit(id+":shade", rect{0, 0, W, H}, false, "")
	hints := u.wrap(hint, 13, b.w-56*s, false)
	if !c.NoDraw {
		if !u.frozen.on(u) {
			rrFill(c, 0, 0, W, H, 0, c8(0, 0, 0, guideShade), nil, 0)
		}
		u.menuBody(c, b.x, b.y, b.w, b.h, 22*s)
		drawGlyph(c, glyph, b.x+38*s, b.y+32*s, 20*s, u.accent, s)
		u.textAt(c, b.x+58*s, b.y+32*s, small, 13, muted(), true)
		bar()
		u.textAt(c, b.x+28*s, b.y+86*s, title, 21, textC(), true)
		for i, line := range hints {
			u.textAt(c, b.x+28*s, b.y+(115+float64(i)*18)*s, line, 13, muted(), false)
		}
	}
	return u.btn(c, id+":close", rect{b.x + b.w - 56*s, b.y + 14*s, 34 * s, 32 * s}, "×", stQuiet, true, closeTip), len(hints)
}

const guideShade = 124

func (u *UI) drawSetup(c *mCanvas) {
	a, s := u.ui, u.s
	step := u.setup
	g := guide[step-1]
	W, H := float64(u.W), float64(u.H)
	w, h := math.Min(560*s, W-32*s), math.Min(482*s, H-32*s)
	x, y := (W-w)/2, (H-h)/2
	gap := (w - 56*s) / float64(len(guide))
	bx, by := x+28*s, y+55*s
	l, r := u.guideBar.travel(u, step-1, rect{bx + float64(step-1)*gap, by, gap - 4*s, 3 * s})
	u.mark("guide:bar", rect{bx, by - 2*s, w - 56*s, 7 * s}, newH().f(l, r).h)
	closeIt, _ := u.guideFrame(c, "guide", "setup", rect{x, y, w, h}, g.glyph, "Simple setup   /   "+itoa(step)+" of "+itoa(len(guide)), g.title, g.hint, "Exit setup. What you chose so far is kept.", func() {
		for i := range guide {
			rrFill(c, bx+float64(i)*gap, by, gap-4*s, 3*s, 1.5*s, ink(32), nil, 0)
		}
		rrFill(c, l, by, r-l, 3*s, 1.5*s, u.accent, nil, 0)
	})
	u.mark("guide:error", rect{x + 28*s, y + h - 99*s, w - 56*s, 24 * s}, newH().s(u.setupError).h)
	if !c.NoDraw && u.setupError != "" {
		u.textFit(c, x+28*s, y+h-87*s, w-56*s, u.setupError, 13, textC(), true)
	}
	left, wide := x+28*s, w-56*s
	area := rect{left, y + 151*s, wide, h - 252*s}
	if step == 8 {
		area.h += 10 * s
	}
	u.bleed = 26 * s // (the dialog's own margin: a switch's glow has room)
	u.scrollArea(c, "setup"+itoa(step), area, func(c *mCanvas, oy float64) float64 {
		top := area.y + oy + 6*s
		yy := top
		field := func(id int, label string) rect {
			r := a.field(c, "guide"+itoa(id), left, yy, wide, label, 178*s)
			yy += 45 * s
			return r
		}
		line := func(label string) {
			yy += u.para(c, "summary"+itoa(int(yy)), left, yy, wide, label, 14, textC()) + 12*s
		}
		switch step {
		case 1:
			a.cEdit(c, IDC_DIR, rect{left, yy, wide, 38 * s})
			yy += 49 * s
			a.cBtn(c, IDC_BROWSE, rect{left, yy, wide, 38 * s}, stGlass, "Choose folder…")
			yy += 52 * s
			yy += u.sortToggle(c, "guide:games", left, yy, wide)
			if u.toggle(c, "guide:shadowplay", rect{left, yy, wide, 32 * s}, "Save where NVIDIA ShadowPlay does", u.set.NvidiaDir, true, "Uses ShadowPlay's videos folder ("+shadowDir488()+") and its game subfolders, so old and new clips sit together.") {
				u.shadowToggle488()
			}
			yy += 39 * s
			yy += u.para(c, "guide:gameshint", left, yy, wide, "Recognized games get their own folders. Other clips go into Desktop. Set custom locations and recording profiles under Recording, Games.", 13, muted())
		case 2:
			a.cCombo(c, IDC_MON, field(IDC_MON, "Screen"))
			a.cCombo(c, IDC_CAPMETHOD, field(IDC_CAPMETHOD, "Capture method"))
			a.cCombo(c, IDC_RES, field(IDC_RES, "Resolution"))
			a.cToggle(c, IDC_CURSOR, rect{left, yy, wide, 34 * s}, "Show mouse cursor")
			yy += 42 * s
		case 3:
			a.cEdit(c, IDC_FPS, field(IDC_FPS, "Recording FPS"))
			for i, n := range []string{"60", "120", "144", "240", "360"} {
				ww := (wide + 8*s) / 5
				if u.btn(c, "guide:fps"+n, rect{left + float64(i)*ww, yy, ww - 8*s, 35 * s}, n, stGlass, true, "Frames per second") {
					u.eng.Set(IDC_FPS, n)
				}
			}
			yy += 46 * s
		case 4:
			if u.toggle(c, "guide:buffer", rect{left, yy, wide, 32 * s}, "Keep a replay buffer", u.eng.st.Misc().Clip == 1, true, "Keep this on for instant clips.") {
				u.eng.Click(IDC_CLIPONOFF)
			}
			yy += 42 * s
			a.cEdit(c, IDC_LEN, field(IDC_LEN, "Clip length (seconds)"))
		case 5:
			a.cHotkey(c, IDC_HK, field(IDC_HK, "Save a clip"))
			a.cHotkey(c, IDC_RECKEY, field(IDC_RECKEY, "Start / stop recording"))
		case 6:
			a.cCombo(c, IDC_AFMT, field(IDC_AFMT, "Audio format"))
			yy += u.clipMixControl(c, left, yy, wide, "guide:mix")
			yy += a.audioTracks(c, left, yy, wide)
		case 7:
			a.cCombo(c, IDC_CODEC, field(IDC_CODEC, "Video codec"))
			a.cCombo(c, IDC_RC, field(IDC_RC, "Rate control"))
			if a.ctl(IDC_RC).S != 1 {
				a.cEdit(c, IDC_CQ, field(IDC_CQ, "Quality (CQ)"))
			}
			a.cEdit(c, IDC_BR, field(IDC_BR, "Bitrate (Mbps)"))
			a.cCombo(c, IDC_PRESET, field(IDC_PRESET, "Encoder preset"))
		case 8:
			yy += u.feedbackControls(c, left, yy, wide)
			if u.toggle(c, "guide:discord", rect{left, yy, wide, 32 * s}, "Show Clipper on Discord", !u.set.NoPresence, true, presenceTip488()) {
				u.set.NoPresence = !u.set.NoPresence
				u.save()
			}
			yy += 40 * s
		case 9:
			line("Save to   " + a.ctl(IDC_DIR).T)
			line(a.ctl(IDC_FPS).T + " FPS    ·    " + a.ctl(IDC_LEN).T + " seconds per clip    ·    " + itoa(len(a.ctl(IDC_TRACKS).O)) + " audio tracks")
			line("Clip   " + hotkeyName(a.ctl(IDC_HK).P) + "      Record   " + hotkeyName(a.ctl(IDC_RECKEY).P))
			if u.autoStart != nil && u.setAutoStart != nil {
				auto := u.autoStart()
				if u.toggle(c, "guide:startup", rect{left, yy, wide, 32 * s}, "Start Clipper with Windows", auto, true, "Have your shortcuts ready when you sign in.") {
					u.setAutoStart(!auto, u.set.StartShown)
					u.changed = true
				}
				yy += 40 * s
			}
		}
		return yy - top + 14*s
	})
	by = y + h - 65*s
	if u.btn(c, "guide:back", rect{left, by, 114 * s, 40 * s}, "Back", stGlass, step > 1, "") {
		u.setup--
		u.setupError = ""
		u.changed = true
	}
	label := "Next"
	if step == len(guide) {
		label = "Apply"
	}
	tip := ""
	if u.eng.st.Misc().Rec != 0 {
		tip = "Stop recording before applying capture changes."
	}
	if u.btn(c, "guide:next", rect{left + wide - 157*s, by, 157 * s, 40 * s}, label, stPrimary, a.ctl(IDC_APPLY).E == 1 && u.eng.st.Misc().Rec == 0, tip) {
		u.changed = true
		if u.setupError = u.validateStep(); u.setupError == "" {
			if step < len(guide) {
				u.setup++
			} else {
				closeIt = true
				u.say("Applying capture settings…")
				a.goPage(pageRecording)
			}
		}
	}
	if closeIt {
		u.commitEdit()
		u.eng.Send("hold", "0")
		u.setup = 0
		u.changed = true
		u.full = true
		u.save()
	}
}

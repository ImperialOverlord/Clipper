package main

import (
	"math"
	"strconv"
	"strings"
)

func (u *UI) replayControls(c *mCanvas, x, y, w float64) float64 {
	s, top := u.s, y
	for i, b := range u.set.ReplayKeys {
		id := "replay:" + itoa(i)
		r := u.ui.field(c, id, x, y, w, "Replay "+itoa(i+1), 100*s)
		sec := b.Seconds
		if sec == 0 {
			sec = []int{15, 30, 60, 90, 120, 180, 240, 300}[i]
		}
		r.w -= 125 * s
		u.hotkeyBox(c, id, r, b.Key, true, "One more shortcut that saves a clip, this many seconds long (a longer one needs a larger buffer). Backspace clears it.", func(code int) {
			if code != 0 {
				for j, o := range u.set.ReplayKeys {
					if j != i && code == o.Key {
						u.say("Already assigned to another replay")
						return
					}
				}
				for _, ctl := range []int{IDC_HK, IDC_RECKEY, IDC_RESKEY} {
					if u.ui.ctl(ctl).P == code {
						u.say("Already assigned to a recording shortcut")
						return
					}
				}
			}
			u.set.ReplayKeys[i] = replayBind{code, sec}
			u.sendBindings()
			u.save()
			u.changed = true
		})
		u.textBox(c, id+"length", rect{x + w - 116*s, y, 78 * s, 34 * s}, itoa(sec), true, true, "1 to 1800 seconds", func(v string) {
			n, _ := strconv.Atoi(v)
			if n < 1 || n > 1800 {
				u.say("Choose 1 to 1800 seconds")
				return
			}
			u.set.ReplayKeys[i].Seconds = n
			u.sendBindings()
			u.save()
			u.changed = true
		})
		if !c.NoDraw {
			u.textAt(c, x+w-30*s, y+17*s, "sec", 13, muted(), false)
		}
		y += 42 * s
		if b.Key == 0 { // (the ones in use, and one to fill in)
			more := false
			for _, other := range u.set.ReplayKeys[i+1:] {
				more = more || other.Key != 0
			}
			if !more {
				break
			}
		}
	}
	r := u.ui.field(c, "extend", x, y, w, "Extend repeated saves", 190*s)
	r.w -= 47 * s
	if !c.NoDraw {
		u.textAt(c, x+w-30*s, y+17*s, "sec", 13, muted(), false)
	}
	u.textBox(c, "replay:extend", r, itoa(u.set.Extend), true, true, "Saving again within this time makes the same clip longer instead of a second one. 0: every save is its own clip. Up to 120 seconds (the buffer is that much longer).", func(v string) {
		n, err := strconv.Atoi(v)
		if err != nil || n < 0 || n > 120 {
			u.say("Choose 0 to 120 seconds")
			return
		}
		u.set.Extend = n
		u.sendBindings()
		u.save()
		u.changed = true
	})
	y += 38 * s
	return y - top
}

type shortcut struct {
	name       string
	page, code int
}

var shortcuts = []shortcut{
	{"Tab 1", -1, 0x231}, {"Tab 2", -1, 0x232}, {"Tab 3", -1, 0x233}, {"Tab 4", -1, 0x234}, {"Tab 5", -1, 0x235}, {"Tab 6", -1, 0x236},
	{"Play or pause", pageClips, 32}, {"Previous frame", pageClips, 37}, {"Next frame", pageClips, 39}, {"Back one second", pageClips, 0x125}, {"Forward one second", pageClips, 0x127}, {"Back ten seconds", pageClips, 0x225}, {"Forward ten seconds", pageClips, 0x227},
	{"Jump to start", pageClips, 36}, {"Jump to end", pageClips, 35}, {"Trim start", pageClips, 'I'}, {"Trim end", pageClips, 'O'}, {"Preview", pageClips, 'P'}, {"Queue export", pageClips, 'A'}, {"Remove from Clips", pageClips, 46}, {"Copy to Resolve", pageClips, 0x243}, {"Undo", pageClips, 0x25a}, {"Redo", pageClips, 0x259},
	{"Refresh Library", pageLibrary, 0x74}, {"Open video", pageLibrary, 13}, {"Recycle selection", pageLibrary, 46},
	{"One frame back", pageClips, 'Q'}, {"One frame forward", pageClips, 'E'}, {"Slower playback", pageClips, 0xDB}, {"Faster playback", pageClips, 0xDD}, {"Mute playback", pageClips, 'M'},
}

func (u *UI) keyAt(i int) int {
	if k := u.set.Keys[i]; k != 0 {
		return k
	}
	return shortcuts[i].code
}
func (u *UI) shortcutControls(c *mCanvas, x, y, w float64) float64 {
	s := u.s
	var labels []string
	for _, k := range shortcuts {
		labels = append(labels, k.name)
	}
	i := u.tools.keyIndex
	u.dropdown(c, "keys:action", rect{x, y, w, 34 * s}, labels, i, true, "Choose an action to change.", func(j int) { u.tools.keyIndex = j; u.changed = true })
	y += 43 * s
	k := shortcuts[i]
	set := func(code int) {
		if code == 0 {
			code = k.code
		}
		for j, other := range shortcuts {
			if j != i && (k.page < 0 || other.page < 0 || other.page == k.page) && u.keyAt(j) == code {
				u.say("Already used by " + other.name)
				return
			}
		}
		u.set.Keys[i] = code
		u.changed = true
		u.save()
	}
	u.hotkeyBox(c, "keys:bind", rect{x, y, w - 92*s, 34 * s}, u.keyAt(i), true, "Click and press a shortcut.", set)
	if u.btn(c, "keys:reset", rect{x + w - 84*s, y, 84 * s, 34 * s}, "Reset", stGlass, u.keyAt(i) != k.code, "Back to this action's own shortcut.") {
		set(0)
	}
	return 83 * s
}
func (u *UI) translateKey(e event) (event, bool) {
	code := int(e.vk) | int((e.mods&1)<<1|(e.mods&2)>>1|(e.mods&4))<<8
	blocked := false
	for i, k := range shortcuts {
		if k.page >= 0 && k.page != u.page {
			continue
		}
		if u.keyAt(i) == code {
			e.vk = uintptr(k.code & 255)
			m := uintptr(k.code >> 8)
			e.mods = (m&1)<<1 | (m&2)>>1 | m&4
			return e, true
		}
		blocked = blocked || k.code == code || k.code&255 == int(e.vk) && k.code != u.keyAt(i)
	}
	return e, !blocked
}

// configNames: as every list of the three configs shows them
func (a *appUI) configNames() []string {
	names := append([]string(nil), a.ctl(IDC_CFGSEL).O...)
	if len(names) != 3 {
		names = []string{"Config 1", "Config 2", "Config 3"}
	}
	for i := range names {
		if a.u.set.Favorites[i] {
			names[i] = "★ " + names[i]
		}
	}
	return names
}

// configWheel18: the wheel over the config's name (or over 1 2 3 in the config window): up the one before, down the next, one a notch. Finer
// wheels and trackpads send parts of a notch: they add up, and a pause or the other way starts over. True: it was over one of those, and
// nothing else gets it (at the first and the last too: the page doesn't jump away)
func (a *appUI) configWheel18(id string, d float64) bool {
	name, tabs := id == "c"+itoa(IDC_CFGSEL), strings.HasPrefix(id, "cfg:cs")
	if !name && !tabs || d == 0 {
		return false
	}
	u, k := a.u, a.ctl(IDC_CFGSEL)
	n := &a.cfgNotch
	if (n.sum > 0) != (d > 0) || u.t-n.t > .35 {
		n.sum = 0
	}
	n.sum, n.t = n.sum+d, u.t
	step := int(n.sum) // (whole notches)
	n.sum -= float64(step)
	if step == 0 || k.E == 0 {
		return true
	}
	if tabs {
		if a.cfg != nil && a.cfg.liveNow {
			a.cfgSwitch(clampI(a.cfg.idx-step, 0, 2))
		}
		return true
	}
	if i := clampI(k.S-step, 0, max(0, len(k.O)-1)); i != k.S && len(k.O) == 3 {
		u.eng.Set(IDC_CFGSEL, itoa(i))
		u.changed = true
	}
	return true
}

// configs: config 1, 2 and 3, always in that order; a star marks the ones pinned
func (a *appUI) configs(c *mCanvas, r rect) {
	u := a.u
	k := a.ctl(IDC_CFGSEL)
	if len(k.O) != 3 {
		a.cCombo(c, IDC_CFGSEL, r)
		return
	}
	names := a.configNames()
	r.w -= 42 * u.s
	u.dropdown(c, "c"+itoa(IDC_CFGSEL), r, names, k.S, k.E != 0, "Your three Blur configs.", func(i int) { u.eng.Set(IDC_CFGSEL, itoa(i)) })
	n := clampI(k.S, 0, 2)
	star := "☆"
	if u.set.Favorites[n] {
		star = "★"
	}
	if u.btn(c, "cfg:favorite", rect{r.x + r.w + 8*u.s, r.y, 34 * u.s, r.h}, star, stGlass, k.E != 0, "Star this config, or take its star away.") {
		u.set.Favorites[n] = !u.set.Favorites[n]
		u.save()
		u.changed = true
	}
}
func (u *UI) meter(c *mCanvas, r trackRow, rr rect, id string) {
	u.shows488(1)
	st := u.eng.st
	st.mu.Lock()
	value := 0
	if r.idx < len(st.levels) {
		value = st.levels[r.idx]
	}
	st.mu.Unlock()
	s := u.s
	level := u.ease(id+":level", clampF(float64(value)/100, 0, 1), 25)
	bar := rect{rr.x + 66*s, rr.y + rr.h - 6*s, math.Max(1, u.trackText488(rr.w)), 3 * s}
	u.mark(id+":meter", bar, newH().f(level).h)
	if !c.NoDraw {
		rrFill(c, bar.x, bar.y, bar.w, bar.h, 1.5*s, ink(35), nil, 0)
		if level > .01 {
			col := T.green
			if level > .95 {
				col = T.danger
			}
			rrFill(c, bar.x, bar.y, bar.w*level, bar.h, 1.5*s, col, nil, 0)
		}
	}
}
func (u *UI) setGain(key string, n int) {
	if n == u.gainFor(key) {
		return
	}
	updated := false
	for i, g := range u.set.Gains {
		if g.Key == key {
			u.set.Gains[i].Percent = n
			updated = true
		}
	}
	if !updated {
		u.set.Gains = append(u.set.Gains, deviceGain{key, n})
	}
	u.save()
	u.changed = true
}
func (u *UI) outputControls(c *mCanvas, x, y, w float64) float64 {
	s := u.s
	update := func() {
		u.tools.profileCmd = ""
		u.eng.Send("blurdir", u.set.blurOutput())
		u.save()
		u.changed = true
	}
	if u.toggle(c, "output:custom", rect{x, y, w, 32 * s}, "Save blurred videos to a custom folder", u.set.BlurEnabled, true, "Off saves beside the original video and keeps your folder choice.") {
		u.set.BlurEnabled = !u.set.BlurEnabled
		update()
	}
	label, tip := u.set.BlurDir, "New exports go here. Click to choose another folder."
	if label == "" {
		label, tip = "Choose a folder…", "Until you choose one, blurred videos are saved beside the original."
	}
	return 32*s + u.unfold(c, "output:choose", u.set.BlurEnabled, x, y+32*s, w, func(y float64) float64 {
		if u.btn(c, "output:choose", rect{x, y + 8*s, w, 34 * s}, label, stGlass, true, tip) {
			if d := chooseGameFile("folder"); d != "" {
				u.set.BlurDir = d
				update()
			}
		}
		return 42 * s
	})
}

var settingWords = map[string]string{
	"set:feedback": "sound effects preview notification saved recording clip alert position feedback notifications",
	"set:app":      "app startup start windows tray close exit quit",
	"set:home":     "noob simple home clean layout panels status bottom text line views progress show numbers blur preview open recording audio devices",
	"set:share":    "share link links legacy catbox pomf savedly upload public",
	"set:uwu":      "ultimate windows utility uwu optimize faster fps performance download windows 11 pc",
	"set:engine":   "restart update settings folder files",
	"set:bindings": "keyboard shortcuts keys editing undo redo tabs navigation",
}

func (u *UI) matchesSetting(id, title string) bool {
	text := strings.ToLower(title + " " + settingWords[id])
	for _, word := range strings.Fields(strings.ToLower(u.tools.query)) {
		if !strings.Contains(text, word) {
			return false
		}
	}
	return true
}
func (u *UI) settingsSearch(c *mCanvas, r rect, w float64) rect {
	s := u.s
	id := "settings:search"
	x := r.cx() - w/2
	q := u.tools.query
	if u.edit != nil && u.edit.id == id {
		q = string(u.edit.text)
	}
	side := 132 * s // beside the box: Simple setup, or what clears the search
	if q != "" {
		side = 36 * s
	}
	u.placeholder = "Search settings, also the ones on the Recording page"
	u.textBox(c, id, rect{x, r.y, w - side - 8*s, 34 * s}, u.tools.query, false, true, "Finds a setting by its name or by what it does, here and on the Recording page.", func(v string) { u.tools.query = v })
	u.placeholder = ""
	if br := (rect{x + w - side, r.y, side, 34 * s}); q != "" {
		if u.btn(c, "settings:clear", br, "×", stGlass, true, "Clear search") {
			q = ""
		}
	} else if u.btn(c, "set:guide", br, "Simple setup", stGlass, u.eng.st.Misc().Rec == 0, "Walk through capture, audio, shortcuts and save alerts.") {
		u.openSetup()
	}
	if q != u.tools.query {
		u.tools.query = q
		u.changed = true
		u.full = true
		if sc := u.scroll["settings"]; sc != nil {
			sc.target, sc.pos, sc.v = 0, 0, 0
		}
	}
	r.y += 46 * s
	r.h -= 46 * s
	return r
}

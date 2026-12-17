package main

import (
	"math"
	"strconv"
	"strings"
)

func (u *UI) replayControls(c *mCanvas, x, y, w float64) float64 {
	s, top := u.s, y
	y += u.para(c, "replay:hint", x, y, w, "Choose additional global shortcuts and how many seconds each saves. Longer clips use a larger buffer.", 13, muted()) + 8*s
	for i, b := range u.set.ReplayKeys {
		id := "replay:" + itoa(i)
		r := u.ui.field(c, id, x, y, w, "Replay "+itoa(i+1), 100*s)
		sec := b.Seconds
		if sec == 0 {
			sec = []int{15, 30, 60, 90, 120, 180, 240, 300}[i]
		}
		r.w -= 125 * s
		u.hotkeyBox(c, id, r, b.Key, true, "Press Backspace to clear.", func(code int) {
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
		if b.Key == 0 && i >= 2 {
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
	u.textBox(c, "replay:extend", r, itoa(u.set.Extend), true, true, "0 disables extension. Up to 120 seconds.", func(v string) {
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
	y += 41 * s
	y += u.para(c, "replay:extend:tip", x, y, w, "Seconds after the first save when repeating the same length can extend that clip. Zero keeps saves separate. Extension reserves extra buffer time.", 13, muted()) + 6*s
	y += u.para(c, "replay:est", x, y, w, u.estimate(), 13, textC())
	return y - top
}

type shortcut struct {
	name       string
	page, code int
}

var shortcuts = []shortcut{
	{"Tab 1", -1, 0x231}, {"Tab 2", -1, 0x232}, {"Tab 3", -1, 0x233}, {"Tab 4", -1, 0x234}, {"Tab 5", -1, 0x235}, {"Tab 6", -1, 0x236},
	{"Play or pause", pageClips, 32}, {"Previous frame", pageClips, 37}, {"Next frame", pageClips, 39}, {"Back one second", pageClips, 0x125}, {"Forward one second", pageClips, 0x127}, {"Back ten seconds", pageClips, 0x225}, {"Forward ten seconds", pageClips, 0x227},
	{"Jump to start", pageClips, 36}, {"Jump to end", pageClips, 35}, {"Trim start", pageClips, 'I'}, {"Trim end", pageClips, 'O'}, {"Preview", pageClips, 'P'}, {"Queue export", pageClips, 'Q'}, {"Remove from Clips", pageClips, 46}, {"Copy to Resolve", pageClips, 0x243}, {"Undo", pageClips, 0x25a}, {"Redo", pageClips, 0x259},
	{"Refresh Library", pageLibrary, 0x74}, {"Open video", pageLibrary, 13}, {"Recycle selection", pageLibrary, 46},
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
	u.hotkeyBox(c, "keys:bind", rect{x, y, w - 132*s, 34 * s}, u.keyAt(i), true, "Click and press a shortcut.", set)
	if u.btn(c, "keys:reset", rect{x + w - 124*s, y, 124 * s, 34 * s}, "Restore default", stGlass, true, "Restore this shortcut.") {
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
func (u *UI) recentConfig(n int) {
	if n < 0 || n > 2 {
		return
	}
	out := [3]int{n + 1}
	i := 1
	for _, v := range u.set.Recent {
		if v != 0 && v != n+1 && i < 3 {
			out[i] = v
			i++
		}
	}
	u.set.Recent = out
	u.save()
	u.changed = true
}
func (a *appUI) configs(c *mCanvas, r rect) {
	u := a.u
	k := a.ctl(IDC_CFGSEL)
	if len(k.O) != 3 {
		a.cCombo(c, IDC_CFGSEL, r)
		return
	}
	ids := []int{}
	add := func(n int) {
		if n < 0 || n > 2 {
			return
		}
		for _, v := range ids {
			if n == v {
				return
			}
		}
		ids = append(ids, n)
	}
	for i, b := range u.set.Favorites {
		if b {
			add(i)
		}
	}
	for _, n := range u.set.Recent {
		add(n - 1)
	}
	for i := 0; i < 3; i++ {
		add(i)
	}
	var names []string
	sel := 0
	for j, i := range ids {
		label := k.O[i]
		if u.set.Favorites[i] {
			label = "★ " + label
		} else if u.set.Recent[0] == i+1 {
			label += " · Recent"
		}
		if i == k.S {
			sel = j
		}
		names = append(names, label)
	}
	r.w -= 42 * u.s
	u.dropdown(c, "c"+itoa(IDC_CFGSEL), r, names, sel, k.E != 0, "Favorites first, then recent configs.", func(i int) { a.u.eng.Set(IDC_CFGSEL, itoa(ids[i])); u.recentConfig(ids[i]) })
	n := clampI(k.S, 0, 2)
	star := "☆"
	if u.set.Favorites[n] {
		star = "★"
	}
	if u.btn(c, "cfg:favorite", rect{r.x + r.w + 8*u.s, r.y, 34 * u.s, r.h}, star, stGlass, k.E != 0, "Pin or unpin this config.") {
		u.set.Favorites[n] = !u.set.Favorites[n]
		u.save()
		u.changed = true
	}
}
func (u *UI) meter(c *mCanvas, r trackRow, rr rect, id string) {
	st := u.eng.st
	st.mu.Lock()
	value := 0
	if r.idx < len(st.levels) {
		value = st.levels[r.idx]
	}
	st.mu.Unlock()
	s := u.s
	level := u.ease(id+":level", clampF(float64(value)/100, 0, 1), 25)
	bar := rect{rr.x + 66*s, rr.y + rr.h - 6*s, math.Max(1, rr.w-246*s), 3 * s}
	if u.onHome() && u.setup == 0 {
		bar.w = math.Max(1, rr.w-118*s)
	}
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
func (u *UI) gainControls(c *mCanvas, x, y, w float64) float64 {
	s, top := u.s, y
	y += u.para(c, "gain:info", x, y, w, "Capture volume (%) per device for clips and recordings. 100 is unchanged and 0 mutes.", 13, muted()) + 6*s
	for _, r := range parseTracks(u.ui.ctl(IDC_TRACKS).O) {
		id := "vol:" + r.key
		u.ui.field(c, id+":name", x, y, w, r.name, w)
		u.meter(c, r, rect{x - 66*s, y, w + 246*s, 39 * s}, id)
		y += 40 * s
		setGain := func(n int) {
			if n == u.gainFor(r.key) {
				return
			}
			updated := false
			for i, g := range u.set.Gains {
				if g.Key == r.key {
					u.set.Gains[i].Percent = n
					updated = true
				}
			}
			if !updated {
				u.set.Gains = append(u.set.Gains, deviceGain{r.key, n})
			}
			u.save()
			u.changed = true
		}
		bw := 84 * s
		u.slider(c, id+":slider", rect{x, y, w - bw - 8*s, 34 * s}, float64(u.gainFor(r.key)), 0, 300, true, "Drag to adjust capture volume", func(v float64) { setGain(int(math.Round(v))) })
		u.textBox(c, id, rect{x + w - bw, y, bw - 30*s, 34 * s}, itoa(u.gainFor(r.key)), true, true, "0 to 300 percent", func(v string) {
			n, err := strconv.Atoi(v)
			if err != nil || n < 0 || n > 300 {
				u.say("Choose 0 to 300 percent")
				return
			}
			setGain(n)
		})
		u.textC(c, rect{x + w - 30*s, y, 30 * s, 34 * s}, "%", 13, muted(), false)
		y += 44 * s
	}
	return y - top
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
	if u.btn(c, "output:choose", rect{x, y + 40*s, w, 34 * s}, "Choose location…", stGlass, true, "Choose a folder without changing the switch.") {
		if d := chooseGameFile("folder"); d != "" {
			u.set.BlurDir = d
			update()
		}
	}
	label := "Saving beside the original video."
	if u.set.BlurDir != "" {
		if u.set.BlurEnabled {
			label = "New exports go to   " + u.set.BlurDir
		} else {
			label += "   Saved location   " + u.set.BlurDir
		}
	} else if u.set.BlurEnabled {
		label = "Saving beside the original until you choose a folder."
	}
	return 82*s + u.para(c, "output:path", x, y+82*s, w, label, 13, muted())
}

var settingWords = map[string]string{
	"set:feedback": "sound effects preview notification saved recording clip alert position feedback mix audio separate track",
	"set:app":      "app startup start windows tray close exit quit",
	"set:home":     "noob simple home clean layout panels status bottom text line clipping only beginner",
	"set:share":    "share link links legacy catbox pomf savedly upload public",
	"set:views":    "preview live progress status show numbers view blur open",
	"set:engine":   "restart update settings folder files",
	"set:keys":     "hotkeys shortcuts keys recording fps clip length resolution save start stop davinci apply",
	"set:games":    "game profile apps desktop folder path scan custom fps quality bitrate per app",
	"set:replay":   "multiple replay hotkeys shortcut length duration extend extension memory disk time size",
	"set:bindings": "keyboard shortcuts keys editing undo redo tabs navigation",
	"set:gain":     "volume device audio mixer microphone gain levels",
	"set:blurdir":  "blurred output render export save folder path location custom",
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
func (u *UI) settingsSearch(c *mCanvas, r rect) rect {
	s := u.s
	id := "settings:search"
	w := math.Min(r.w, 720*s)
	x := r.cx() - w/2
	u.placeholder = "Search settings"
	u.textBox(c, id, rect{x, r.y, w - 44*s, 34 * s}, u.tools.query, false, true, "Filter Settings by name or feature.", func(v string) { u.tools.query = v })
	u.placeholder = ""
	q := u.tools.query
	if u.edit != nil && u.edit.id == id {
		q = string(u.edit.text)
	}
	if u.btn(c, "settings:clear", rect{x + w - 36*s, r.y, 36 * s, 34 * s}, "×", stGlass, q != "", "Clear search") {
		q = ""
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

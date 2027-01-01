package main

import (
	"math"
	"strconv"
	"time"
)

// 1.48: everything about recording lives on the Recording page. Folders with a free-form body measure themselves
// (as Audio tracks always has) so they open to the right height.
func (a *appUI) bodyRow488(id string, draw func(c *mCanvas, x, y, w float64) float64) tweakRow {
	u := a.u
	s := u.s
	key := id + "#h"
	h := u.anim[key]
	if h == 0 {
		var mc mCanvas
		mc.NoDraw = true
		rec := u.rec
		u.rec = false // (measured only: no marks or hits)
		h = draw(&mc, 0, 0, math.Min(1180*s, float64(u.W)-64*s)-60*s) + 16*s
		u.rec = rec
		u.anim[key] = h
	}
	return tweakRow{id: id, h: h, body: func(c *mCanvas, x, y, w float64) float64 {
		nh := draw(c, x, y+8*s, w) + 16*s
		if (u.rec || u.warming) && math.Abs(nh-h) > .5 {
			u.anim[key] = nh
			u.changed = true
			u.warmAgain = true
		}
		return nh
	}}
}

var gameCols488 = []struct {
	head  string
	limit int
}{{"FPS", 1000}, {"Clip s", 1800}, {"Mbps", 1000}, {"CQ", 51}}

// gameTable: every game Clipper knows (and Desktop for everything else) with its own FPS, clip length, bitrate and
// quality; blank uses the Recording defaults
// gameBox488: one of a game's own settings (column j of gameCols488: FPS, clip length, bitrate, quality), blank = the default
func (u *UI) gameBox488(c *mCanvas, id string, p *gameProfile, key, name string, j int, r rect) {
	if p == nil {
		return
	}
	col := gameCols488[j]
	v := []int{p.FPS, p.Length, p.Rate, p.Quality}[j]
	val := ""
	if v > 0 {
		val = itoa(v)
	}
	u.placeholder = "Default"
	u.textBox(c, id, r, val, true, true, col.head+" for "+name+" (blank: the default; up to "+itoa(col.limit)+")", func(v string) {
		n, err := strconv.Atoi(v)
		if v != "" && (err != nil || n < 1 || n > col.limit) {
			u.say("Choose 1 to " + itoa(col.limit))
			return
		}
		g := u.profile(key)
		if g == nil {
			return
		}
		switch j {
		case 0:
			g.FPS = n
		case 1:
			g.Length = n
		case 2:
			g.Rate = n
		case 3:
			g.Quality = n
		}
		u.profileChanged()
	})
	u.placeholder = ""
}

var captureModes488 = []string{"Off", "Window", "Hook"}

// setCapture488 (1.48): a game's Game Capture. The hook loads Clipper's code into the game: two warnings first, each
// with its accept button held for 5 seconds; cancel works at once and changes nothing.
func (u *UI) setCapture488(key string, mode int) {
	p := u.profile(key)
	if p == nil || p.Match == "" || p.Capture == mode {
		return
	}
	set := func() {
		if g := u.profile(key); g != nil {
			g.Capture = mode
			if mode != 0 {
				g.LastCapture = mode
			}
			u.profileChanged()
		}
	}
	if mode != 2 {
		set()
		return
	}
	name := p.Folder
	second := func(yes bool) {
		if !yes {
			return
		}
		u.dialog = &question{id: "gcap2", title: "Last warning: risk of a ban", body: "Games with anti-cheat (Valorant, Fortnite, CS2, Apex, Roblox and many more) treat code loaded into them as cheating and may ban your account, permanently.\nOnly use Hook for games without anti-cheat, like Minecraft. Window capture is safe for any game.", no: "Cancel", yes: "Use Hook anyway", holdUntil: time.Now().Add(5 * time.Second), onAnswer: func(yes bool) {
			if yes {
				set()
			}
		}}
		u.changed = true
	}
	u.dialog = &question{id: "gcap1", title: "Load Game Capture into " + name + "?", body: "Hook captures " + name + " by loading Clipper's code into the game itself (like OBS Game Capture).\nIn a game with anti-cheat, this will likely get you banned.", no: "Cancel", yes: "I understand", holdUntil: time.Now().Add(5 * time.Second), onAnswer: second}
	u.changed = true
}

// gameCardH488: the Home card's height (0: no game with its own settings running). It opens when one starts, closes when it ends, and folds to
// one line while its settings are hidden (Hide settings)
func (a *appUI) gameCardH488() float64 {
	u := a.u
	want := 0.0
	if a.gameShown18() != nil {
		want = 150 * u.s
		if u.set.HideGameBox {
			want = 48 * u.s
		}
	}
	h := u.ease("home:game#h", want, 16)
	if math.Abs(h-want) < .4 {
		h = want
		u.anim["home:game#h"] = h
	}
	return h
}

// gameShown18: the running game with settings of its own (nil: none)
func (a *appUI) gameShown18() *gameProfile {
	p := a.u.profile(a.u.tools.lockMatch)
	if a.u.tools.lockMatch == "" || p == nil || p.Ignore {
		return nil
	}
	return p
}

// gameCard488 (1.48): under the screen on Home while a game with its own settings runs - its FPS, clip length, bitrate,
// quality and Game Capture, changed right there (the same settings as Recording > Games). Returns its height.
func (a *appUI) gameCard488(c *mCanvas, x, y, w float64) float64 {
	u := a.u
	s := u.s
	h := a.gameCardH488()
	p := a.gameShown18()
	if h < 4*s || p == nil {
		return h
	}
	shown := clampF((h/s-48)/102, 0, 1) // how far it's open
	key := u.tools.lockMatch
	card := rect{x, y, w, h}
	u.mark("home:game", card, newH().s(p.Folder).f(w, float64(p.Capture)).h)
	pad := 16 * s
	if !c.NoDraw {
		u.card(c, card.x, card.y, card.w, card.h, 14*s, 11, false)
	}
	if h < 150*s { // (what's in it comes up out of its edge, and goes back into it)
		cc := *c
		cc.setClip(math.Max(card.x, float64(c.clip[0])), math.Max(card.y, float64(c.clip[1])), math.Min(card.x+card.w, float64(c.clip[2])), math.Min(card.y+card.h, float64(c.clip[3])))
		c = &cc
	}
	if !c.NoDraw {
		drawGlyph(c, "folder", x+pad+9*s, y+24*s, 18*s, withA(u.accent, .95), s)
		tw := u.tw(p.Folder, 15, true)
		u.textFit(c, x+pad+26*s, y+24*s, w-310*s, p.Folder, 15, textC(), true)
		u.textFit(c, x+pad+26*s+tw+10*s, y+24*s, w-tw-350*s, "running · recording at its own settings", 12.5, muted(), false)
	}
	hide := "Hide settings"
	if u.set.HideGameBox {
		hide = "Show settings"
	}
	if u.btn(c, "home:game:hide", rect{x + w - pad - 108*s, y + 10*s, 108 * s, 28 * s}, hide, stGlass, true, "The settings Clipper uses while this game runs. Hidden, they still apply.") {
		u.set.HideGameBox = !u.set.HideGameBox
		u.save()
		u.changed = true
	}
	if shown <= .02 {
		return h
	}
	if u.btn(c, "home:game:all", rect{x + w - pad - 218*s, y + 10*s, 104 * s, 28 * s}, "All games…", stQuiet, shown > .5, "Every game's own recording settings (Recording > Games)") {
		u.page = pageRecording
		u.changed = true
	}
	in := w - 2*pad
	gap := 10 * s
	colW := (in - 3*gap) / 4
	for j, col := range gameCols488 {
		bx := x + pad + float64(j)*(colW+gap)
		if !c.NoDraw {
			u.textAt(c, bx+2*s, y+56*s, col.head, 11.5, muted(), false)
		}
		u.gameBox488(c, "home:game:"+itoa(j), p, key, p.Folder, j, rect{bx, y + 66*s, colW, 30 * s})
	}
	// Game Capture: on/off, and how
	ry := y + 106*s
	half := (in - gap) / 2
	if u.toggle(c, "home:game:cap", rect{x + pad, ry, half, 32 * s}, "Use Game Capture", p.Capture != 0, true, "While "+p.Folder+" is in front, capture only the game (not the screen). Window: safe with any game. Hook: loads into the game - never with anti-cheat.") {
		if p.Capture != 0 {
			u.setCapture488(key, 0)
		} else {
			u.setCapture488(key, max(p.LastCapture, 1)) // (the way it was; Hook asks again, as it was off)
		}
	}
	sel := max(p.Capture, 1) - 1
	if p.Capture == 0 && p.LastCapture != 0 {
		sel = p.LastCapture - 1
	}
	u.dropdown(c, "home:game:capmode", rect{x + pad + half + gap, ry, half, 32 * s}, []string{"Window (safe)", "Hook (loads into the game)"}, sel, p.Capture != 0, "How "+p.Folder+" is captured", func(i int) { u.setCapture488(key, i+1) })
	// 1.48: what capture is taking right now, as a light beside "Use Game Capture"
	if p.Capture != 0 {
		label, col := u.gcapState488(p)
		lx := x + pad + 200*s
		u.mark("home:game:light", rect{lx, ry, half - 200*s, 32 * s}, newH().s(label).f(col.R, col.G).h)
		if !c.NoDraw && half > 260*s {
			rrFill(c, lx, ry+11*s, 10*s, 10*s, 5*s, col, nil, 0)
			u.textFit(c, lx+16*s, ry+16*s, half-220*s, label, 12, muted(), false)
		}
	}
	return h
}

func (u *UI) gameTable(c *mCanvas, x, y, w float64) float64 {
	s, top := u.s, y
	y += u.sortToggle(c, "rec:sort", x, y, w)
	y += u.colorToggle488(c, "rec:colors", x, y, w)
	u.ensureDesktop()
	if !u.tools.scanned && u.rec && !u.warming {
		u.startScan()
	}
	y += u.para(c, "rec:games:hint", x, y, w, "Blank uses the settings above. A game's own FPS, bitrate or quality apply the moment it starts and stay while it runs, in front or not; footage from before it started joins its clips as one file.", 13, muted()) + 8*s
	colW, gap := math.Min(96*s, w*.13), 8*s
	capW := math.Min(110*s, w*.15)
	nameW := math.Max(80*s, w-4*(colW+gap)-capW-gap)
	u.mark("rec:games:head", rect{x, y, w, 20 * s}, newH().f(w).h)
	if !c.NoDraw {
		u.textAt(c, x, y+10*s, "Game", 12, muted(), true)
		for i, col := range gameCols488 {
			u.textAt(c, x+nameW+gap+float64(i)*(colW+gap)+6*s, y+10*s, col.head, 12, muted(), true)
		}
		u.textAt(c, x+nameW+gap+4*(colW+gap)+6*s, y+10*s, "Game Capture", 12, muted(), true)
	}
	y += 24 * s
	// only the rows on screen are laid out and drawn (a hundred games scroll like ten)
	seen0, seen1 := math.Inf(-1), math.Inf(1)
	if u.hclip != nil {
		seen0, seen1 = u.hclip.y-40*s, u.hclip.y+u.hclip.h
	}
	if !c.NoDraw {
		seen0, seen1 = math.Max(seen0, float64(c.clip[1])-40*s), math.Min(seen1, float64(c.clip[3]))
	}
	u.flatGlass++ // (dozens of glass menus moving at once: their plain look)
	defer func() { u.flatGlass-- }()
	lead := 30 * s // (the clip colour, left of the name)
	if u.set.PlainCards {
		lead = 0
	}
	for i := range u.set.Profiles {
		if y < seen0 || y > seen1 {
			y += 40 * s
			continue
		}
		p := u.set.Profiles[i]
		name := p.Folder
		if i == 0 {
			name = "Desktop · every other app"
		} else if p.Ignore {
			name += " · uses Desktop"
		}
		front := p.Match == u.tools.active
		// the name is a box to type in while the pointer is on it (quick rename)
		nameID, nameR := "rec:g:"+itoa(i)+":name", rect{x + lead - 4*s, y, nameW - lead - 2*s, 34 * s}
		naming := i > 0 && (u.edit != nil && u.edit.id == nameID || u.hovered(nameID) || u.clicked == nameID)
		u.mark("rec:g:"+itoa(i), rect{x, y, nameW, 34 * s}, newH().s(name).b(front).b(naming).h)
		if !c.NoDraw {
			col := textC()
			if front {
				col = u.accent
			}
			if !naming {
				u.textFit(c, x+lead, y+17*s, nameW-lead-10*s, name, 13.5, col, front)
			}
		}
		if naming {
			u.textBox(c, nameID, nameR, p.Folder, false, true, "What the game is called, and the folder its next clips go to. Enter saves, Esc cancels.", func(v string) { u.renameGame488(p.Match, v) })
		} else if i > 0 {
			u.addHit(nameID, nameR, true, "Click to rename "+p.Folder)
		}
		if lead > 0 {
			u.gameSwatch488(c, "rec:g:"+itoa(i)+":color", rect{x, y + 7*s, 20 * s, 20 * s}, colorKey488(&u.set.Profiles[i]))
		}
		for j := range gameCols488 {
			u.gameBox488(c, "rec:g:"+itoa(i)+":"+itoa(j), &u.set.Profiles[i], p.Match, name, j, rect{x + nameW + gap + float64(j)*(colW+gap), y, colW, 34 * s})
		}
		if i > 0 { // (Desktop is the screen: no Game Capture)
			key := p.Match
			u.dropdown(c, "rec:g:"+itoa(i)+":cap", rect{x + nameW + gap + 4*(colW+gap), y, capW, 34 * s}, captureModes488, p.Capture, !p.Ignore, "Game Capture while "+p.Folder+" is in front: Off (the screen), Window (only the game's window, safe), Hook (loads into the game - never with anti-cheat)", func(k int) { u.setCapture488(key, k) })
		}
		y += 40 * s
	}
	label := "Scan, add apps and choose folders…"
	if u.tools.scan != nil {
		label = "Scanning for games…"
	}
	if u.btn(c, "rec:manage", rect{x, y + 2*s, w, 36 * s}, label, stGlass, true, "Find installed games, add an app's .exe, choose where a game's clips go, combine or split games.") {
		u.openGameEditor()
	}
	return y - top + 44*s
}

// gcapState488 (1.48): Game Capture's light - green: the game is being captured the chosen way (hook in, or its window);
// amber: the hook is loading, or failed and its window is used; grey: the game isn't in front (the screen is captured)
func (u *UI) gcapState488(p *gameProfile) (string, mCol) {
	green, amber, grey := c8(52, 199, 89, 255), c8(255, 179, 64, 255), c8(140, 140, 140, 255)
	switch g := u.eng.st.Misc().GCap; {
	case g == 2:
		return "Hook active", green
	case g == 3:
		return "Hook loading…", amber
	case g == 1 && p.Capture == 2:
		return "Hook failed · window capture", amber
	case g == 1:
		return "Window capture active", green
	default:
		return "Waiting for " + p.Folder + " in front", grey
	}
}

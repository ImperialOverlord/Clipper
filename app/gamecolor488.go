package main

// Whose clip is it, and that game's colour. A clip belongs to a game by the name it was saved under ("Overwatch 2_2026-…"),
// by the folder it's in, or by the game's name anywhere in a renamed file - so the Library's game filter finds every clip
// of a game wherever it is. A game's colour is its .exe icon's main colour, or the one picked by hand.

import (
	"math"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"unicode"
	"unsafe"
)

const gameKey488 = "game:"

var stamp488 = regexp.MustCompile(`\d{4}-\d\d-\d\d_\d\d-\d\d-\d\d`)

// norm488: letters and digits only, lower case ("Overwatch® 2" and "overwatch_2" are the same game)
func norm488(s string) string {
	return strings.Map(func(r rune) rune {
		if unicode.IsLetter(r) || unicode.IsDigit(r) {
			return unicode.ToLower(r)
		}
		return -1
	}, s)
}

// words488: the same, as words: " overwatch 2 " (so "cs" isn't found inside "discs")
func words488(s string) string {
	return " " + strings.Join(strings.FieldsFunc(strings.ToLower(s), func(r rune) bool { return !unicode.IsLetter(r) && !unicode.IsDigit(r) }), " ") + " "
}

// title488: what a clip was saved as, before its date ("" when it has no date of Clipper's in its name)
func title488(name string) (string, bool) {
	at := stamp488.FindStringIndex(name)
	if at == nil {
		return "", false
	}
	t := strings.Trim(name[:at[0]], " _-")
	if l := strings.ToLower(t); strings.HasSuffix(l, " recording") {
		t = t[:len(t)-len(" recording")]
	}
	return t, true
}

func generic488(n string) bool {
	switch n {
	case "", "clip", "recording", "desktop", "sequence", "recoveredclip", "montage":
		return true
	}
	return false
}

func lower488(p string) string { return strings.ToLower(strings.TrimRight(p, `\/`)) }

// (both kinds of slash: file names come from Windows, tests run anywhere)
func dirOf488(p string) string {
	if i := strings.LastIndexAny(p, `\/`); i >= 0 {
		return p[:i]
	}
	return ""
}

// clipGame488: a game as the Library knows it
type clipGame488 struct {
	key   string // its filter: "game:…"
	label string
	color string // whose colour (see gameColor488)
	id    string // its number (gamebook.go; "": the desktop, or a name only)
}
type profNames488 struct {
	game  clipGame488
	names []string // everything it's called, normalised
	words []string // and as words
	dirs  []string // its folder, and those it saved to before
}
type clipIndex488 struct {
	ids      *gameBook18
	byID     map[string]clipGame488
	sure     map[string]bool // clips whose name or folder says it outright (not a word somewhere in it)
	learn    [][2]string
	sig      uint64
	profs    []profNames488
	byPath   map[string]clipGame488
	src      *LibItem // what the views below were made from
	n        int
	filter   string
	items    []LibItem
	games    []clipGame488 // the shown items'
	dirs     []string
	labels   []string
	tints    []string // and the colour each game has (as gameColor488 takes it; "": no game)
	orphans  map[string]clipGame488
	desktop  clipGame488
	baseDir  string
	prepared bool
}

func (u *UI) indexSig488() uint64 {
	h := newH().s(u.tools.base, u.set.BlurDir, u.ui.ctl(IDC_WATCHDIR).T).f(float64(len(u.set.PastFolders))).f(float64(u.book.rev))
	for i := range u.set.Profiles {
		p := &u.set.Profiles[i]
		h = h.s(p.Match, p.Folder, p.Parent).b(p.UseDefault).b(p.Tree).f(float64(len(p.Also)))
	}
	return h.h
}

func (x *clipIndex488) rebuild(u *UI) {
	x.byPath = map[string]clipGame488{}
	x.orphans = map[string]clipGame488{}
	x.sure = map[string]bool{}
	x.profs = x.profs[:0]
	x.baseDir = lower488(u.tools.base)
	x.desktop = clipGame488{key: gameKey488 + "desktop", label: "Desktop", color: "desktop"}
	for i := range u.set.Profiles {
		p := &u.set.Profiles[i]
		d := lower488(destination(*p, u.tools.base))
		if p.Match == "" {
			if p.Folder != "" {
				x.desktop.label = p.Folder
			}
			continue
		}
		pn := profNames488{game: clipGame488{key: gameKey488 + norm488(p.Folder), label: p.Folder, color: strings.ToLower(p.Match)}}
		if d != "" && !p.UseDefault && d != x.baseDir {
			pn.dirs = []string{d}
		}
		add := func(s string) {
			n := norm488(s)
			if generic488(n) {
				return
			}
			for _, o := range pn.names {
				if o == n {
					return
				}
			}
			pn.names = append(pn.names, n)
			if len([]rune(n)) >= 3 {
				pn.words = append(pn.words, words488(s))
			}
		}
		add(p.Folder)
		for _, m := range append([]string{p.Match}, p.Also...) {
			b := exeBase48(strings.TrimRight(m, `\/`))
			if t := knownGames[strings.ToLower(b)]; t != "" {
				add(t)
			}
			if strings.HasSuffix(strings.ToLower(b), ".exe") {
				b = b[:len(b)-4]
			}
			add(b)
		}
		x.profs = append(x.profs, pn)
	}
	x.book(u)
}

// bare488: a name without a number at its end ("overwatch2": "overwatch", true)
func bare488(n string) (string, bool) {
	t := strings.TrimRight(n, "0123456789")
	return t, t != n && t != ""
}

func (x *clipIndex488) of(path string) clipGame488 {
	if g, ok := x.byPath[path]; ok {
		return g
	}
	g := x.find(path)
	x.byPath[path] = g
	return g
}

func (x *clipIndex488) find(path string) clipGame488 {
	name := exeBase48(path)
	if i := strings.LastIndexByte(name, '.'); i > 0 {
		name = name[:i]
	}
	title, dated := title488(name)
	n := norm488(title)
	// 1. the game's name it was saved under
	if !generic488(n) {
		for i := range x.profs {
			for _, a := range x.profs[i].names {
				if a == n {
					x.sure[path] = dated
					return x.profs[i].game
				}
			}
		}
	}
	// 2. the folder it's in: a game's own
	dir := dirOf488(path)
	ld, ln := lower488(dir), norm488(exeBase48(dir))
	for i := range x.profs {
		for _, d := range x.profs[i].dirs {
			if d == ld {
				x.sure[path] = true
				return x.profs[i].game
			}
		}
	}
	// 3. a game's name anywhere in it (a renamed clip): the longest one
	w, best, bl := words488(name), -1, 0
	for i := range x.profs {
		for _, a := range x.profs[i].words {
			if len(a) > bl && strings.Contains(w, a) {
				best, bl = i, len(a)
			}
		}
	}
	if best >= 0 {
		return x.profs[best].game
	}
	// 4. the same game under a sequel's number or without it: "Overwatch" and "Overwatch 2"
	if !generic488(n) {
		nb, nn := bare488(n)
		for i := range x.profs {
			for _, a := range x.profs[i].names {
				if ab, an := bare488(a); nn != an && ab == nb {
					return x.profs[i].game
				}
			}
		}
		if dated { // 5. a game with no profile any more: its own entry
			g, ok := x.orphans[n]
			if !ok {
				g = clipGame488{key: gameKey488 + n, label: title, color: "name:" + n}
				x.orphans[n] = g
			}
			return g
		}
	}
	// 6. a folder named after a game, wherever it is (an old recording folder)
	if ld != x.baseDir && !generic488(ln) {
		for i := range x.profs {
			for _, a := range x.profs[i].names {
				if a == ln {
					return x.profs[i].game
				}
			}
		}
	}
	return x.desktop
}

// clips488: the Library's list as it's shown: the clips of the chosen game (or folder), and whose each is
func (u *UI) clips488() (LibState, []clipGame488) {
	x := &u.clipIdx
	lib := u.eng.st.Lib()
	u.syncBook18()
	sig := u.indexSig488()
	src := unsafe.SliceData(lib.Items)
	f := u.tools.filter
	u.readTags18(lib.Items)
	if x.prepared && x.sig == sig && x.src == src && x.n == len(lib.Items) && x.filter == f {
		lib.Items = x.items
		return lib, x.games
	}
	if !x.prepared || x.sig != sig {
		x.rebuild(u)
	}
	x.prepared, x.sig, x.src, x.n, x.filter = true, sig, src, len(lib.Items), f
	x.items, x.games = nil, make([]clipGame488, 0, len(lib.Items))
	count := map[string]int{}
	seen := map[string]clipGame488{}
	fdir := ""
	if f != "" && !strings.HasPrefix(f, gameKey488) {
		fdir = lower488(f)
	}
	for _, it := range lib.Items {
		g := x.whose(it)
		count[g.key]++
		seen[g.key] = g
		if fdir != "" && lower488(dirOf488(it.P)) != fdir || fdir == "" && f != "" && g.key != f {
			continue
		}
		if f != "" {
			x.items = append(x.items, it)
		}
		x.games = append(x.games, g)
	}
	if f == "" {
		x.items = lib.Items
	}
	// the choices: all, every game with clips here, the desktop, then plain folders
	x.dirs, x.labels, x.tints = []string{""}, []string{"All clips"}, []string{""}
	if len(lib.Items) > 0 {
		x.labels[0] += "  ·  " + itoa(len(lib.Items))
	}
	if strings.HasPrefix(f, gameKey488) && count[f] == 0 { // (the chosen one stays, whatever is left of it)
		g := clipGame488{key: f, label: "Desktop"}
		for i := range x.profs {
			if x.profs[i].game.key == f {
				g = x.profs[i].game
			}
		}
		if g.label == "Desktop" && f != x.desktop.key {
			g.label = u.tools.filterName
		}
		seen[f] = g
	}
	var games []clipGame488
	for _, g := range seen {
		if g.key != x.desktop.key {
			games = append(games, g)
		}
	}
	sort.Slice(games, func(i, j int) bool { return strings.ToLower(games[i].label) < strings.ToLower(games[j].label) })
	for _, g := range append(games, x.desktop) {
		x.dirs = append(x.dirs, g.key)
		x.tints = append(x.tints, g.color)
		x.labels = append(x.labels, g.label+"  ·  "+itoa(count[g.key]))
	}
	had := map[string]bool{}
	folder := func(path, name string) {
		if k := lower488(path); k != "" && !had[k] {
			had[k] = true
			x.dirs = append(x.dirs, path)
			x.tints = append(x.tints, "")
			x.labels = append(x.labels, "Folder:  "+name)
		}
	}
	folder(u.tools.base, "Recording folder")
	folder(u.set.BlurDir, "Blur output")
	if w := u.ui.ctl(IDC_WATCHDIR).T; filepath.IsAbs(w) {
		folder(w, "Watch folder")
	}
	if fdir != "" {
		folder(f, filepath.Base(f))
	}
	lib.Items = x.items
	u.learned18()
	return lib, x.games
}

// ---- colours

var iconColor488 = func(exe string) string { return "" } // (gamecolor488_windows.go)
var gameExes488 = func(dir, name string) []string { return nil }

const noIcon488 = "none2" // (older marks are looked at again)
// (its program has no icon to read: not looked for again until the next scan)
const desktopHex488 = "#8a94a6"

// nameHex488: a steady colour of its own for a game whose program can't be read
func nameHex488(s string) string {
	h := uint32(2166136261)
	for i := 0; i < len(s); i++ {
		h = (h ^ uint32(s[i])) * 16777619
	}
	return hexOf(hsv2rgb(float64(h%360), .55, .85))
}

// gameColor488: a game's colour (picked by hand, else its icon's), and whether it was picked
func (u *UI) gameColor488(key string) (string, bool) {
	if c := u.set.GameColors[key]; c != "" {
		return c, true
	}
	if key == "desktop" {
		return desktopHex488, false
	}
	if c := u.set.IconColors[key]; strings.HasPrefix(c, "#") {
		return c, false
	}
	if i := strings.LastIndexAny(key, `\/:`); i >= 0 {
		return nameHex488(key[i+1:]), false
	}
	return nameHex488(key), false
}
func (u *UI) setGameColor488(key, hex string) {
	u.set.GameColors = with488(u.set.GameColors, key, hex)
	u.changed, u.full = true, true
	u.save()
}

// with488: a map with one entry changed (a new one: the old may be being written to disk)
func with488(m map[string]string, key, v string) map[string]string {
	out := make(map[string]string, len(m)+1)
	for k, o := range m {
		out[k] = o
	}
	if v == "" {
		delete(out, key)
	} else {
		out[key] = v
	}
	return out
}
func colorKey488(p *gameProfile) string {
	if p.Match == "" {
		return "desktop"
	}
	return strings.ToLower(p.Match)
}

type colorFound488 struct{ key, hex string }

// readIcons488: the icons of games with no colour yet are read on a thread of their own, once each, and remembered
func (u *UI) readIcons488() {
	for more := u.iconCh != nil; more; {
		select {
		case g, ok := <-u.iconCh:
			if !ok {
				u.iconCh, more = nil, false
				u.save()
				break
			}
			if g.hex == "" {
				g.hex = noIcon488
			}
			u.set.IconColors = with488(u.set.IconColors, g.key, g.hex)
			u.changed, u.full = true, true
		default:
			more = false
		}
	}
	if u.iconCh != nil || u.set.PlainCards {
		return
	}
	var todo []gameProfile
	for i := range u.set.Profiles {
		p := &u.set.Profiles[i]
		k := strings.ToLower(p.Match)
		if k == "" || strings.HasPrefix(u.set.IconColors[k], "#") || u.set.IconColors[k] == noIcon488 || u.iconTried[k] {
			continue
		}
		if u.iconTried == nil {
			u.iconTried = map[string]bool{}
		}
		u.iconTried[k] = true
		q := *p
		q.Also = append([]string{}, p.Also...)
		todo = append(todo, q)
	}
	if len(todo) == 0 {
		return
	}
	u.findIcons488(todo)
}

// playedIcon488: a game with no colour yet is running: its own program is known now, wherever its folder keeps it
func (u *UI) playedIcon488(p gameProfile, exe string) {
	k := strings.ToLower(p.Match)
	if k == "" || u.iconCh != nil || u.set.PlainCards || strings.HasPrefix(u.set.IconColors[k], "#") || u.iconTried["run:"+k] || !strings.HasSuffix(strings.ToLower(exe), ".exe") {
		return
	}
	if u.iconTried == nil {
		u.iconTried = map[string]bool{}
	}
	u.iconTried["run:"+k], u.iconTried[k] = true, true
	p.Also = append([]string{exe}, p.Also...)
	u.findIcons488([]gameProfile{p})
}

func (u *UI) findIcons488(todo []gameProfile) {
	ch := make(chan colorFound488, len(todo))
	u.iconCh = ch
	wake := u.eng.wake
	job48("game icons", func() {
		defer func() {
			close(ch)
			if wake != nil {
				wake()
			}
		}()
		for _, p := range todo {
			ch <- colorFound488{strings.ToLower(p.Match), profileIcon488(p)}
			if wake != nil {
				wake()
			}
		}
	})
}

func profileIcon488(p gameProfile) string {
	for _, m := range append([]string{altKey48(p)}, p.Also...) {
		exes := []string{m}
		if strings.HasSuffix(m, `\`) {
			exes = gameExes488(strings.TrimRight(m, `\`), p.Folder)
		}
		for _, e := range exes {
			if c := iconColor488(e); c != "" {
				return c
			}
		}
	}
	return ""
}

// mainColor488: a picture's main colour (BGRA, straight alpha): its strongest hue, else - a black and white logo - a light grey
func mainColor488(px []byte) string {
	const bins = 36
	var wt, r, g, b [bins]float64
	opaque := 0.0
	for i := 0; i+3 < len(px); i += 4 {
		a := float64(px[i+3]) / 255
		if a < .3 {
			continue
		}
		opaque += a
		h, s, v := rgb2hsv(float64(px[i+2]), float64(px[i+1]), float64(px[i]))
		w := a * s * v
		if s < .2 || v < .15 {
			continue
		}
		k := int(math.Mod(h, 360)/360*bins) % bins
		wt[k] += w
		r[k] += w * float64(px[i+2])
		g[k] += w * float64(px[i+1])
		b[k] += w * float64(px[i])
	}
	if opaque == 0 {
		return ""
	}
	best, bw := -1, 0.0
	for k := 0; k < bins; k++ {
		if w := wt[k] + .8*(wt[(k+1)%bins]+wt[(k+bins-1)%bins]); w > bw {
			best, bw = k, w
		}
	}
	if best < 0 || bw < opaque*.015 {
		return "#c4c9d2"
	}
	var R, G, B, W float64
	for _, k := range []int{(best + bins - 1) % bins, best, (best + 1) % bins} {
		R, G, B, W = R+r[k], G+g[k], B+b[k], W+wt[k]
	}
	h, s, v := rgb2hsv(R/W, G/W, B/W)
	return hexOf(hsv2rgb(h, clampF(s, .35, 1), clampF(v, .6, 1))) // (a dark logo still tints)
}

// ---- where they're chosen

func (u *UI) colorToggle488(c *mCanvas, id string, x, y, w float64) float64 {
	if u.toggle(c, id, rect{x, y, w, 32 * u.s}, "Color clips by game", !u.set.PlainCards, true, "A faint background behind each clip in the Library, in the color of its game's icon. Pick another color for any game.") {
		u.set.PlainCards = !u.set.PlainCards
		u.changed, u.full = true, true
		u.save()
	}
	return 39 * u.s
}
func (u *UI) gameSwatch488(c *mCanvas, id string, r rect, key string) {
	hex, _ := u.gameColor488(key)
	u.ui.swatch(c, id, r, hx(hex), func(h string) { u.setGameColor488(key, h) })
}

func first488(l LibState, _ []clipGame488) LibState { return l }
func hasClip488(items []LibItem, path string) bool {
	for _, it := range items {
		if it.P == path {
			return true
		}
	}
	return false
}

// retryIcons488: a scan looks again for the icons that weren't found
func (u *UI) retryIcons488() {
	for k, v := range u.set.IconColors {
		if !strings.HasPrefix(v, "#") {
			u.set.IconColors = with488(u.set.IconColors, k, "")
			delete(u.iconTried, k)
		}
	}
}

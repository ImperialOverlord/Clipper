package main

import (
	"math"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"time"
)

type gameProfile struct {
	Match, Folder, Parent      string
	Tree, Ignore, UseDefault   bool
	FPS, Rate, Quality, Length int
	// 1.48: other places the same game runs from (another install, Bloxstrap, a moved copy; a trailing
	// separator marks an install folder). One game is one profile and one folder.
	Also []string `json:",omitempty"`
	// 1.48 Game Capture while this game is in front: 0 off (the screen), 1 its window, 2 its own frames (hook48.dll)
	Capture int `json:",omitempty"`
}

// sameExe: the same known game started from somewhere else (RobloxPlayerBeta.exe from any install)
func sameExe48(a, b string) bool {
	if a == "" || b == "" {
		return false
	}
	if strings.EqualFold(a, b) || samePlayer48(a, b) {
		return true
	}
	base := strings.ToLower(exeBase48(a))
	return knownGames[base] != "" && strings.EqualFold(base, exeBase48(b))
}

func exeBase48(p string) string { return p[strings.LastIndexAny(p, `\/`)+1:] }

// sameGame48: two profiles for one game - the same executable, or the same folder name (two folders that would
// be one on disk)
func sameGame48(a, b gameProfile) bool {
	if a.Match == "" || b.Match == "" {
		return a.Match == b.Match
	}
	if strings.EqualFold(strings.TrimSpace(safeGameName(a.Folder)), strings.TrimSpace(safeGameName(b.Folder))) && a.Folder != "" {
		return true
	}
	for _, x := range append([]string{a.Match}, a.Also...) {
		for _, y := range append([]string{b.Match}, b.Also...) {
			xt, yt := strings.HasSuffix(x, `\`) || x == a.Match && a.Tree, strings.HasSuffix(y, `\`) || y == b.Match && b.Tree
			if xt == yt && (xt && strings.EqualFold(strings.TrimRight(x, `\`), strings.TrimRight(y, `\`)) || !xt && sameExe48(x, y)) {
				return true
			}
		}
	}
	return false
}

func altKey48(p gameProfile) string {
	if p.Tree {
		return strings.TrimRight(p.Match, `\`) + `\`
	}
	return p.Match
}

// mergeGame48: src's places and any settings dst leaves blank go into dst
func mergeGame48(dst *gameProfile, src gameProfile) {
	have := map[string]bool{strings.ToLower(altKey48(*dst)): true}
	for _, a := range dst.Also {
		have[strings.ToLower(a)] = true
	}
	for _, a := range append([]string{altKey48(src)}, src.Also...) {
		if a != "" && !have[strings.ToLower(a)] {
			have[strings.ToLower(a)] = true
			dst.Also = append(dst.Also, a)
		}
	}
	if dst.FPS == 0 {
		dst.FPS = src.FPS
	}
	if dst.Rate == 0 {
		dst.Rate = src.Rate
	}
	if dst.Quality == 0 {
		dst.Quality = src.Quality
	}
	if dst.Length == 0 {
		dst.Length = src.Length
	}
	if dst.Parent == "" {
		dst.Parent = src.Parent
	}
}

// dedupeProfiles48 folds duplicates into the first profile of each game (Desktop stays first)
func dedupeProfiles48(ps []gameProfile) []gameProfile {
	out := ps[:0:0]
	for _, p := range ps {
		merged := false
		for i := range out {
			if sameGame48(out[i], p) {
				mergeGame48(&out[i], p)
				merged = true
				break
			}
		}
		if !merged {
			out = append(out, p)
		}
	}
	return out
}

type replayBind struct{ Key, Seconds int }
type deviceGain struct {
	Key     string
	Percent int
}
type studioState struct {
	libraryEditor      bool
	filter, filterName string // the Library: "" all, "game:…", or a folder
	advanced           bool
	scrollAdvanced     bool

	selected                                            string
	scan                                                chan []gameProfile
	scanned                                             bool
	foreground, active, dir, base, profileCmd, trackCmd string
	nextPoll, nextSpace                                 time.Time
	layersOn                                            int    // 1.48: what the engine was last told (-1: not yet)
	lockPID                                             uint32 // 1.48: the running game capture is locked to (0: none)
	lockMatch                                           string
	lockCheck                                           time.Time
	nextProcScan                                        time.Time
	gsPid                                               uint32 // 1.48 Game Capture: the game's process sent to the engine
	gsCmd                                               string
	gsHellos                                            int
	procs                                               map[uint32]bool // the game processes seen at the last scan
	procsSeen                                           bool
	disk                                                chan int64
	free                                                int64
	hello                                               int
	helloAt                                             time.Time
	query                                               string
	manualScan                                          bool
	keyIndex                                            int
	meters                                              int
}

var foregroundPath = func() string { return "" }

// the foreground window's process, and whether a process still runs (games_windows.go)
var foregroundPID48 = func() uint32 { return 0 }

// runningGames48: the running processes whose program file name (lower case) is in names: pid -> full path
var runningGames48 = func(names map[string]bool) map[uint32]string { return nil }
var processAlive48 = func(pid uint32) bool { return false }

// fgKeep488: foregroundPath's answer while no window is in front (between two): the last one stays
const fgKeep488 = "\x00keep"

var ffmpegForEngine = func() string { return "" } // (Windows: the bundled FFmpeg, unpacked once, for stitching across a capture restart)
var chooseGameFile = func(string) string { return "" }
var scanLibrary = func() []gameProfile { return nil }
var spaceLeft = func(string) int64 { return -1 }
var knownGames = map[string]string{
	"r5apex.exe": "Apex Legends", "r5apex_dx12.exe": "Apex Legends", "valorant-win64-shipping.exe": "VALORANT", "fortniteclient-win64-shipping.exe": "Fortnite", "cs2.exe": "Counter-Strike 2", "overwatch.exe": "Overwatch 2", "league of legends.exe": "League of Legends", "rocketleague.exe": "Rocket League", "gta5.exe": "Grand Theft Auto V", "gta5_enhanced.exe": "Grand Theft Auto V", "cod.exe": "Call of Duty", "rainbowsix.exe": "Rainbow Six Siege", "robloxplayerbeta.exe": "Roblox", "tslgame.exe": "PUBG", "minecraft.windows.exe": "Minecraft", "deadlock.exe": "Deadlock", "destiny2.exe": "Destiny 2", "escapefromtarkov.exe": "Escape from Tarkov", "rustclient.exe": "Rust",
}

func safeGameName(s string) string {
	s = strings.Map(func(r rune) rune {
		if r < 32 || strings.ContainsRune("<>:\"/\\|?*", r) {
			return '-'
		}
		return r
	}, s)
	s = strings.Trim(s, " .")
	if !filepath.IsLocal(s) {
		s = "Game " + s
	}
	if len([]rune(s)) > 90 {
		s = string([]rune(s)[:90])
	}
	return strings.TrimRight(s, " .")
}

// Roblox moves its executable under a new Versions subdirectory on update.
func samePlayer48(a, b string) bool {
	if !strings.EqualFold(filepath.Base(a), "RobloxPlayerBeta.exe") || !strings.EqualFold(filepath.Base(b), "RobloxPlayerBeta.exe") {
		return false
	}
	root := filepath.Dir(filepath.Dir(a))
	return strings.EqualFold(filepath.Base(root), "Versions") && strings.EqualFold(filepath.Base(filepath.Dir(root)), "Roblox") && strings.EqualFold(root, filepath.Dir(filepath.Dir(b)))
}
func matchGame(profiles []gameProfile, path string) int {
	if path == "" {
		return -1
	}
	best := -1
	for i, p := range profiles {
		if p.Match == "" {
			continue
		}
		if !p.Tree && strings.EqualFold(path, p.Match) {
			return i
		}
		for _, a := range p.Also {
			if !strings.HasSuffix(a, `\`) && strings.EqualFold(path, a) {
				return i
			}
		}
	}
	for i, p := range profiles {
		if p.Match == "" {
			continue
		}
		if !p.Tree && sameExe48(p.Match, path) {
			best = i
			continue
		}
		for _, a := range p.Also {
			if strings.HasSuffix(a, `\`) {
				if d := strings.TrimRight(a, `\`); len(path) > len(d) && os.IsPathSeparator(path[len(d)]) && strings.EqualFold(path[:len(d)], d) && best < 0 {
					best = i
				}
			} else if sameExe48(a, path) {
				best = i
			}
		}
		if p.Tree && len(path) > len(p.Match) && os.IsPathSeparator(path[len(p.Match)]) && strings.EqualFold(path[:len(p.Match)], p.Match) && (best < 0 || len(p.Match) > len(profiles[best].Match)) {
			best = i
		}
	}
	return best
}
func (u *UI) profile(key string) *gameProfile {
	for i, p := range u.set.Profiles {
		if strings.EqualFold(p.Match, key) || (!p.Tree && key != "" && sameExe48(p.Match, key)) {
			return &u.set.Profiles[i]
		}
		for _, a := range p.Also {
			if key != "" && (strings.EqualFold(strings.TrimRight(a, `\`), key) || sameExe48(a, key)) {
				return &u.set.Profiles[i]
			}
		}
	}
	return nil
}
func (u *UI) ensureDesktop() {
	if u.profile("") == nil {
		u.set.Profiles = append([]gameProfile{{Folder: "Desktop"}}, u.set.Profiles...)
	}
}
func (u *UI) addGames(ps []gameProfile) int {
	u.ensureDesktop()
	n := 0
	for _, p := range ps {
		if p.Match == "" || u.profile(p.Match) != nil {
			continue
		}
		dup := false
		for i := range u.set.Profiles {
			if sameGame48(u.set.Profiles[i], p) { // (the same game found again elsewhere: one folder)
				mergeGame48(&u.set.Profiles[i], p)
				dup = true
				break
			}
		}
		if !dup {
			u.set.Profiles = append(u.set.Profiles, p)
			n++
		}
	}
	if n != 0 {
		sort.SliceStable(u.set.Profiles[1:], func(i, j int) bool {
			return strings.ToLower(u.set.Profiles[i+1].Folder) < strings.ToLower(u.set.Profiles[j+1].Folder)
		})
	}
	return n
}
func (u *UI) startScan() {
	if u.tools.scan != nil {
		return
	}
	ch := make(chan []gameProfile, 1)
	u.tools.scan = ch
	u.tools.scanned = true
	go func() {
		ch <- scanLibrary()
		if u.eng.wake != nil {
			u.eng.wake()
		}
	}()
}
func destination(p gameProfile, base string) string {
	if p.UseDefault {
		if filepath.IsAbs(base) {
			return base
		}
		return ""
	}
	if p.Parent != "" {
		base = p.Parent
	}
	if !filepath.IsAbs(base) || p.Folder == "" || p.Folder != safeGameName(p.Folder) {
		return ""
	}
	return filepath.Join(base, p.Folder)
}
func (u *UI) sendBindings() {
	args := []string{"replaykeys", itoa(u.set.Extend)}
	for _, b := range u.set.ReplayKeys {
		if b.Key != 0 && b.Seconds > 0 {
			args = append(args, itoa(b.Key), itoa(b.Seconds))
		}
	}
	u.eng.Send(args...)
}
func (u *UI) gainFor(key string) int {
	for _, g := range u.set.Gains {
		if g.Key == key {
			return g.Percent
		}
	}
	return 100
}
func (u *UI) profileChanged() {
	u.tools.profileCmd = ""
	u.tools.nextPoll = time.Time{}
	u.changed = true
	u.save()
}
func (u *UI) studioTick() {
	t := &u.tools
	now := time.Now()
	select {
	case games := <-t.scan:
		t.scan = nil
		n := u.addGames(games)
		if n > 0 {
			u.profileChanged()
		}
		if t.manualScan {
			t.manualScan = false
			u.say(itoa(n) + " new profiles found")
		}
	default:
	}
	select {
	case t.free = <-t.disk:
		t.disk = nil
	default:
	}
	if now.Before(t.nextPoll) {
		return
	}
	// (a window coming to the front polls at once - fgHook488; this is the fallback. Minimized with nothing to record:
	// every 2 s - next to nothing runs while Clipper sits in the tray)
	if !u.eng.hidden.Load() {
		u.readIcons488()
	}
	if u.eng.hidden.Load() && !webNeeded48.Load() {
		t.nextPoll = now.Add(2 * time.Second)
	} else {
		t.nextPoll = now.Add(300 * time.Millisecond)
	}
	st := u.eng.st
	h := st.Hellos()
	if h == 0 {
		return
	}
	if h != t.hello {
		t.hello = h
		t.helloAt = now
		t.profileCmd = ""
		t.trackCmd = ""
		u.sendBindings()
		u.eng.Send("blurdir", u.set.blurOutput())
		u.eng.Send("libfolder", "")
		u.eng.Send("yuv444", itoa(int(b2f(u.set.Yuv444))))
		t.meters = 0
		t.layersOn = -1
		go func(e *Engine) {
			if p := ffmpegForEngine(); p != "" {
				e.Send("ffmpeg", p)
			}
		}(u.eng)
	}
	if on := int(b2f(liveLayersOn48())); on != t.layersOn { // (the engine draws them into new clips: see burnOverlays48)
		t.layersOn = on
		u.eng.Send("layerson", itoa(on))
	}
	misc := st.Misc()
	if u.eng.resumeRec.Load() && now.Sub(t.helloAt) > 2*time.Second && misc.Starting == 0 {
		u.eng.resumeRec.Store(false)
		if misc.Rec == 0 && misc.Pending == 0 {
			u.eng.Click(IDC_RECORD)
			u.say("The engine restarted - the recording carries on in a new file")
		}
	}
	need := misc.Clip == 1 || misc.Rec == 1 || misc.Pending == 1
	// 1.48: the buffer just went off while Clipper is hidden (the tray's menu): the memory capture used goes back at once
	if was := webNeeded48.Swap(need); was && !need && u.eng.hidden.Load() {
		trimHidden488()
	} else if !was && need {
		go keepWeb48()
		t.nextProcScan = time.Time{}
	}
	meters := 0 // what's on the page right now: level meters (1), the buffer's memory in use (2)
	if !u.eng.hidden.Load() {
		meters = u.shown488
	}
	if meters != t.meters {
		u.eng.Send("meters", itoa(meters))
		t.meters = meters
	}
	st.mu.Lock()
	base := st.baseDir
	st.mu.Unlock()
	if base == "" {
		base = u.ui.ctl(IDC_DIR).T
	}
	if t.base != base {
		t.base = base
		t.profileCmd = ""
	}
	args := []string{"gains"}
	for _, row := range parseTracks(u.ui.ctl(IDC_TRACKS).O) {
		args = append(args, itoa(u.gainFor(row.key)))
	}
	if line := cmdLine(args...); line != t.trackCmd {
		u.eng.Send(args...)
		t.trackCmd = line
	}
	if (u.set.SortGames || u.page == pageLibrary) && !t.scanned {
		u.startScan()
	}
	if u.set.SortGames || len(u.set.Profiles) > 1 || st.Misc().Clip == 1 {
		// (Clipper's own window counts as the desktop: a clip saved by clicking in it is a desktop clip)
		if fg := foregroundPath(); fg != fgKeep488 {
			t.foreground = fg
		}
	} else {
		t.foreground = ""
	}
	title := knownGames[strings.ToLower(filepath.Base(t.foreground))]
	i := matchGame(u.set.Profiles, t.foreground)
	if i < 0 && u.set.SortGames {
		if title != "" {
			u.addGames([]gameProfile{{Match: t.foreground, Folder: title}})
			i = matchGame(u.set.Profiles, t.foreground)
			u.profileChanged()
		}
	}
	if i >= 0 && !u.eng.hidden.Load() {
		u.playedIcon488(u.set.Profiles[i], t.foreground)
	}
	p := gameProfile{Folder: "Desktop"}
	if desktop := u.profile(""); desktop != nil {
		p = *desktop
	}
	if i >= 0 {
		if u.set.Profiles[i].Ignore {
			title = ""
		} else {
			p = u.set.Profiles[i]
			if title == "" && p.Match != "" {
				title = p.Folder
			}
		}
	}
	if title != "" {
		title = safeGameName(title)
	}
	dir := ""
	if u.set.SortGames {
		dir = destination(p, base)
	}
	t.active = p.Match
	if t.dir != dir {
		t.dir = dir
		t.nextSpace = time.Time{}
	}
	if t.profileCmd == "" {
		longest := 0 // the buffer holds the longest clip any game asks for: switching games never restarts it for that
		for _, g := range u.set.Profiles {
			if !g.Ignore && g.Length > longest {
				longest = g.Length
			}
		}
		u.eng.Send("profilemax", itoa(longest))
		clipLen, _ := strconv.Atoi(strings.TrimSpace(u.ui.ctl(IDC_LEN).T))
		histKeep48.Store(int64(max(longest, clipLen, 30) + 30)) // (overlay frames: as far back as any clip reaches)
		dirs := []string{"profiledirs"}
		seen := map[string]bool{}
		for _, d := range append([]string{u.set.BlurDir}, u.set.PastFolders...) {
			if filepath.IsAbs(d) && !seen[d] {
				dirs = append(dirs, d)
				seen[d] = true
			}
		}
		for _, g := range u.set.Profiles {
			if d := destination(g, base); d != "" && !seen[d] {
				dirs = append(dirs, d)
				seen[d] = true
			}
		}
		u.eng.Send(dirs...)
	}
	// 1.48: capture is locked to a game's own settings for as long as the game runs - from the moment it's first in front
	// until its process ends (or another game with its own settings comes to the front). Tabbing out to the desktop, Clipper
	// or another app doesn't switch the encoder: no restarts, no conversions, every clip whole at the game's settings.
	// (Where a clip goes still follows what's in front when it's saved: the game's folder, or the desktop's.)
	if i >= 0 && !u.set.Profiles[i].Ignore && u.set.Profiles[i].Match != "" {
		if pid := foregroundPID48(); pid != 0 && (pid != t.lockPID || t.lockMatch != u.set.Profiles[i].Match) {
			t.lockPID, t.lockMatch, t.lockCheck = pid, u.set.Profiles[i].Match, now.Add(time.Second)
		}
	}
	// 1.48: and whether it's in front or not - a game is found the moment its process starts (the running programs are
	// looked at once a second while capturing, every 3 s otherwise and the moment capture starts: Clipper opened while Roblox runs, or Roblox launched, uses its settings at once)
	if now.After(t.nextProcScan) {
		t.nextProcScan = now.Add(3 * time.Second)
		if need {
			t.nextProcScan = now.Add(time.Second)
		}
		u.scanGames488(t)
	}
	if t.lockPID != 0 && now.After(t.lockCheck) {
		t.lockCheck = now.Add(time.Second)
		if !processAlive48(t.lockPID) { // the game closed: back to the desktop's settings
			t.lockPID, t.lockMatch = 0, ""
		}
	}
	cp := p
	if t.lockPID != 0 {
		found := false
		for _, g := range u.set.Profiles {
			if g.Match == t.lockMatch && !g.Ignore {
				cp, found = g, true
				break
			}
		}
		if !found { // (its profile was removed or set to ignore)
			t.lockPID, t.lockMatch = 0, ""
		}
	}
	// 1.48 Game Capture: the locked game's choice and its process in front (the engine itself switches the moment it's
	// in front or not - each capture loop - so tabbing needs no word from here)
	gs := []string{"gamesrc", "0", "0"}
	if t.lockPID != 0 && cp.Capture != 0 && cp.Match != "" {
		pid := t.gsPid
		if fp := foregroundPID48(); fp != 0 && i >= 0 && u.set.Profiles[i].Match == cp.Match {
			pid = fp // (the game's window belongs to this process - a game can run several)
		}
		if pid == 0 {
			pid = t.lockPID
		}
		t.gsPid = pid
		gs = []string{"gamesrc", itoa(cp.Capture), itoa(int(pid))}
	} else {
		t.gsPid = 0
	}
	if key := cmdLine(gs...); t.gsCmd != key || u.eng.st.Hellos() != t.gsHellos {
		u.eng.Send(gs...)
		t.gsCmd, t.gsHellos = key, u.eng.st.Hellos()
	}
	args = []string{"profile", dir, itoa(cp.FPS), itoa(cp.Rate), itoa(cp.Quality), itoa(cp.Length), title}
	if key := cmdLine(args...); t.profileCmd != key {
		u.eng.Send(args...)
		t.profileCmd = key
	}
	if !u.eng.hidden.Load() && (u.page == pageRecording || u.page == pageSettings || u.setup > 0) && t.disk == nil && now.After(t.nextSpace) {
		t.nextSpace = now.Add(10 * time.Second)
		ch := make(chan int64, 1)
		t.disk = ch
		dir = base
		go func() { ch <- spaceLeft(dir) }()
	}
}
func (u *UI) sortToggle(c *mCanvas, id string, x, y, w float64) float64 {
	if u.toggle(c, id, rect{x, y, w, 32 * u.s}, "Organize clips by game", u.set.SortGames, true, "Use the foreground game’s folder. Other apps use Desktop.") {
		u.set.SortGames = !u.set.SortGames
		u.ensureDesktop()
		u.profileChanged()
	}
	return 39 * u.s
}
func (u *UI) profileControls(c *mCanvas, x, y, w float64) float64 {
	t, s, top := &u.tools, u.s, y
	y += u.sortToggle(c, "games:sort", x, y, w)
	y += u.colorToggle488(c, "games:colors", x, y, w)
	y += u.para(c, "games:explain", x, y, w, "Pick a game or add its .exe. Clips from other apps go in Desktop. Changing a folder affects future saves only.", 13, muted()) + 8*s
	bw := (w - 8*s) / 2
	label := "Scan installed games"
	if t.scan != nil {
		label = "Scanning…"
	}
	if u.btn(c, "games:scan", rect{x, y, bw, 34 * s}, label, stGlass, t.scan == nil, "Scan Roblox, Steam, Epic and common game folders.") {
		t.manualScan = true
		u.retryIcons488()
		u.startScan()
	}
	if u.btn(c, "games:add", rect{x + bw + 8*s, y, bw, 34 * s}, "Add app…", stGlass, true, "Choose the game's running executable.") {
		if path := chooseGameFile("exe"); path != "" {
			name := knownGames[strings.ToLower(filepath.Base(path))]
			if name == "" {
				name = safeGameName(stem(path))
			}
			u.addGames([]gameProfile{{Match: path, Folder: name}})
			t.selected = u.profile(path).Match
			u.profileChanged()
		}
	}
	y += 44 * s
	u.ensureDesktop()
	var labels, keys []string
	selected := 0
	for i, g := range u.set.Profiles {
		name := g.Folder
		if i == 0 {
			name += " · Desktop default"
		} else {
			name += " · " + filepath.Base(g.Match)
		}
		if g.Ignore {
			name += " (ignored)"
		}
		labels = append(labels, name)
		keys = append(keys, g.Match)
		if g.Match == t.selected {
			selected = i
		}
	}
	y += u.para(c, "games:which", x, y, w, "Choose a game or Desktop", 14, textC()) + 4*s
	u.dropdown(c, "games:select", rect{x, y, w, 34 * s}, labels, selected, true, "Configure a game before opening it.", func(i int) { t.selected = keys[i]; u.full = true; u.changed = true })
	y += 43 * s
	p := &u.set.Profiles[selected]
	key := "game:" + p.Match
	if p.Match != "" {
		y += u.para(c, "games:match", x, y, w, p.Match, 12, muted()) + 6*s
		if u.toggle(c, "games:ignore", rect{x, y, w, 30 * s}, "Use Desktop settings for this app", p.Ignore, true, "Ignore this match without losing its profile.") {
			p.Ignore = !p.Ignore
			u.profileChanged()
		}
		y += 36 * s
	}
	if !u.set.PlainCards {
		ck := colorKey488(p)
		_, picked := u.gameColor488(ck)
		u.mark("games:color", rect{x, y, w, 34 * s}, newH().h)
		if !c.NoDraw {
			u.textAt(c, x, y+17*s, "Clip color", 13.5, textC(), false)
		}
		u.gameSwatch488(c, "games:swatch", rect{x + 140*s, y + 3*s, 56 * s, 28 * s}, ck)
		if u.btn(c, "games:autocolor", rect{x + 208*s, y, w - 208*s, 34 * s}, "Use the icon's color", stGlass, picked, "Back to the color of the game's own icon.") {
			u.set.IconColors = with488(u.set.IconColors, ck, "") // (read again: the icon may have changed)
			delete(u.iconTried, ck)
			u.setGameColor488(ck, "")
		}
		y += 42 * s
	}
	if u.toggle(c, "games:default", rect{x, y, w, 32 * s}, "Use default save location", p.UseDefault, true, "Save directly in the main recording folder without a game subfolder. Your custom location is remembered.") {
		u.keepFolder(*p)
		p.UseDefault = !p.UseDefault
		u.profileChanged()
	}
	y += 38 * s
	if !p.UseDefault {
		fr := u.ui.field(c, "foldername", x, y, w, "Folder name", 140*s)
		u.textBox(c, key+":name", fr, p.Folder, false, true, "Changes the destination for new clips. Existing files stay in place.", func(v string) {
			if v == "" || safeGameName(v) != v {
				u.say("Choose a valid Windows folder name")
				return
			}
			if g := u.profile(keys[selected]); g != nil {
				u.keepFolder(*g)
				g.Folder = v
				u.profileChanged()
			}
		})
		y += 43 * s
		if u.btn(c, "games:choose", rect{x, y, bw, 34 * s}, "Choose location…", stGlass, true, "Save inside a different drive or directory.") {
			if d := chooseGameFile("folder"); d != "" {
				u.keepFolder(*p)
				p.Parent = d
				u.profileChanged()
			}
		}
		if u.btn(c, "games:reset", rect{x + bw + 8*s, y, bw, 34 * s}, "Reset parent folder", stGlass, p.Parent != "", "Keep the named subfolder under the main recording folder.") {
			u.keepFolder(*p)
			p.Parent = ""
			u.profileChanged()
		}
		y += 40 * s
	}
	dest := destination(*p, t.base)
	if dest == "" {
		dest = "Recording folder"
		if !p.UseDefault {
			dest = filepath.Join(dest, p.Folder)
		}
	}
	preview := "New clips go to   " + dest
	if !u.set.SortGames {
		preview = "Turn on Organize clips by game to use   " + dest
	}
	y += u.para(c, "games:path", x, y, w, preview, 13, textC()) + 14*s
	label = "Customize recording settings"
	if t.advanced {
		label = "Hide recording settings"
	}
	if u.btn(c, "games:advanced", rect{x, y, w, 36 * s}, label, stGlass, true, "Change capture settings when this app is in front.") {
		t.advanced = !t.advanced
		u.changed = true
		u.full = true
		if t.advanced {
			t.scrollAdvanced = true
		}
	}
	y += 44 * s
	if !t.advanced {
		return y - top
	}
	y += u.para(c, "games:inherit", x, y, w, "Blank uses Recording defaults. Switching apps can restart the buffer. An active full recording keeps its starting settings.", 13, muted()) + 6*s
	for j, f := range []struct {
		name     string
		v, limit int
	}{{"Recording FPS", p.FPS, 1000}, {"Clip seconds", p.Length, 1800}, {"Bitrate (Mbps)", p.Rate, 1000}, {"Quality (CQ)", p.Quality, 51}} {
		id := key + itoa(j)
		r := u.ui.field(c, id, x, y, w, f.name, 158*s)
		v := ""
		if f.v > 0 {
			v = itoa(f.v)
		}
		u.placeholder = "Default"
		u.textBox(c, id, r, v, true, true, "Up to "+itoa(f.limit), func(v string) {
			n, err := strconv.Atoi(v)
			if v != "" && (err != nil || n < 1 || n > f.limit) {
				u.say("Choose 1 to " + itoa(f.limit))
				return
			}
			if g := u.profile(keys[selected]); g != nil {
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
			}
		})
		u.placeholder = ""
		y += 41 * s
	}
	return y - top
}
func (u *UI) estimate() string {
	get := func(id, fallback int) int {
		n, _ := strconv.Atoi(u.ui.ctl(id).T)
		if n < 1 {
			return fallback
		}
		return n
	}
	secs, rate := get(IDC_LEN, 30), get(IDC_BR, 50)
	for _, p := range u.set.Profiles {
		if p.Match == u.tools.active {
			if p.Length > 0 {
				secs = p.Length
			}
			if p.Rate > 0 {
				rate = p.Rate
			}
			break
		}
	}
	for _, b := range u.set.ReplayKeys {
		if b.Key != 0 {
			secs = max(secs, b.Seconds)
		}
	}
	secs += u.set.Extend
	bytes := int64(rate)*125000 + int64(len(u.ui.ctl(IDC_TRACKS).O))*192000
	s := "About " + fmtSize(bytes*60) + "/min  ·  " + fmtSize(bytes*int64(secs)) + " replay data"
	st := u.eng.st
	st.mu.Lock()
	u.shows488(2)
	mem := st.ramBytes
	st.mu.Unlock()
	if mem > 0 {
		s += "  ·  " + fmtSize(mem) + " RAM in use"
	} else if mem < 0 {
		s += "  ·  disk buffer"
	}
	if u.tools.free > 0 {
		s += "  ·  " + itoa(int(math.Floor(float64(u.tools.free)/float64(bytes)/60))) + " min on recording drive"
	}
	if u.ui.ctl(IDC_RC).S != 1 {
		s += " (rough estimate at " + itoa(rate) + " Mbps, quality mode varies)"
	}
	return s
}

// scanGames488: the running games with their own settings (or known games, when games get their own folders). One that
// started since the last look takes the lock (the newest launch wins); with none locked, any running one does.
func (u *UI) scanGames488(t *studioState) {
	names := map[string]bool{}
	for _, g := range u.set.Profiles {
		if g.Match != "" && !g.Ignore {
			names[strings.ToLower(filepath.Base(g.Match))] = true
			for _, a := range g.Also {
				names[strings.ToLower(filepath.Base(a))] = true
			}
		}
	}
	if u.set.SortGames {
		for exe := range knownGames {
			names[exe] = true
		}
	}
	running := runningGames48(names)
	seen := map[uint32]bool{}
	var pick uint32
	var pickPath string
	for pid, path := range running {
		seen[pid] = true
		if t.procsSeen && !t.procs[pid] { // launched since the last look
			pick, pickPath = pid, path
		}
	}
	if pick == 0 && (t.lockPID == 0 || !seen[t.lockPID] && !processAlive48(t.lockPID)) {
		for pid, path := range running { // nothing locked: any game that's running
			pick, pickPath = pid, path
			break
		}
	}
	t.procs, t.procsSeen = seen, true
	if pick == 0 || pick == t.lockPID {
		return
	}
	i := matchGame(u.set.Profiles, pickPath)
	if bare := !strings.ContainsAny(pickPath, `\/`); i < 0 && bare { // (its path withheld: by the program's name)
		for k, g := range u.set.Profiles {
			if g.Match != "" && strings.EqualFold(exeBase48(g.Match), pickPath) {
				i = k
				break
			}
		}
	}
	if i < 0 && u.set.SortGames && strings.ContainsAny(pickPath, `\/`) {
		if title := knownGames[strings.ToLower(filepath.Base(pickPath))]; title != "" {
			u.addGames([]gameProfile{{Match: pickPath, Folder: title}})
			i = matchGame(u.set.Profiles, pickPath)
			u.profileChanged()
		}
	}
	if i >= 0 && !u.set.Profiles[i].Ignore && u.set.Profiles[i].Match != "" {
		t.lockPID, t.lockMatch, t.lockCheck = pick, u.set.Profiles[i].Match, time.Now().Add(time.Second)
	}
}

package main

// What a running program is. The file's name is only a hint: Minecraft runs in whatever Java its launcher brings, from a different place
// for every launcher and version, and other programs run in Java too. So a Java program is asked what it's running (its command line, then
// its window's title); where nothing says so it stays unknown, and only what was chosen by hand counts. One function (gameOf18) answers for
// the game's folder, its settings, the hook and Discord alike.

import (
	"strings"
	"time"
)

// procFacts18: a running program's command line and the title of its largest window ("" : not known) (games_windows.go)
var procFacts18 = func(pid uint32) (cmd, title string) { return "", "" }

func isJava18(path string) bool {
	b := strings.ToLower(exeBase48(path))
	return b == "javaw.exe" || b == "java.exe"
}

// where the launchers keep the Java they bring: it runs Minecraft and nothing else
var mcHomes18 = []string{
	`\modrinthapp\`, `\com.modrinth.theseus\`, `\theseus\`, `\curseforge\minecraft\`, `\prismlauncher\`, `\multimc\`, `\polymc\`, `\pollymc\`,
	`\.minecraft\runtime\`, `\minecraft launcher\runtime\`, `\minecraft\runtime\`, `\microsoft.4297127d64ec6_`, `\atlauncher\`, `\gdlauncher`, `\.lunarclient\`, `\lunarclient\`,
	`\.feather\`, `\feather\`, `\badlion client\`, `\blclient\`, `\.tlauncher\`, `\.technic\`, `\ftba\`, `\ftb-app\`, `\hmcl\`, `\labymod`, `\sklauncher\`,
}

// what's in Minecraft's own command line, with any launcher and mod loader
var mcSigns18 = []string{
	"net.minecraft.client", "net.minecraft.launchwrapper", "net.fabricmc.loader", "org.quiltmc.loader", "cpw.mods.bootstraplauncher", "cpw.mods.modlauncher",
	"net.minecraftforge", "net.neoforged", "-dminecraft.", "--assetindex", "org.prismlauncher.entrypoint", "org.multimc.entrypoint", "com.modrinth.theseus.minecraftlaunch",
	"com.moonsworth.lunar", "minecraft.jar",
}
var mcNot18 = []string{"net.minecraft.server", "installer", "server.jar", " nogui"}

func inMinecraftHome18(path string) bool {
	p := strings.ToLower(path)
	for _, h := range mcHomes18 {
		if strings.Contains(p, h) {
			return true
		}
	}
	return false
}

// minecraft18: 1 Minecraft, -1 another program, 0 nothing says which
func minecraft18(path, cmd, title string) int {
	if !isJava18(path) {
		return -1
	}
	c, t := strings.ToLower(cmd), strings.ToLower(strings.TrimSpace(title))
	has := func(l []string) bool {
		for _, s := range l {
			if strings.Contains(c, s) {
				return true
			}
		}
		return false
	}
	switch {
	case has([]string{"net.minecraft.client", "--assetindex"}):
		return 1
	case has(mcNot18):
		return -1
	case has(mcSigns18):
		return 1
	case strings.HasPrefix(t, "minecraft") && !strings.Contains(t, "launcher") && !strings.Contains(t, "server") && !strings.Contains(t, "installer"):
		return 1
	case inMinecraftHome18(path):
		if c == "" || t != "" && !strings.Contains(t, "launcher") {
			return 1
		}
		return 0
	case c != "" && (strings.Contains(c, "-jar") || strings.Contains(c, "-cp") || strings.Contains(c, "-classpath")):
		return -1 // (it says what it runs, and it isn't Minecraft)
	}
	return 0
}

const mcName18 = "Minecraft"

// isMinecraft18: an entry of the games list that stands for Minecraft (Java): named so, or running from a launcher's own Java
func isMinecraft18(p gameProfile) bool {
	java, home := false, false
	for _, a := range places18(p) {
		if isJava18(a) {
			java, home = true, home || inMinecraftHome18(a)
		}
	}
	return java && (home || strings.Contains(norm488(p.Folder), "minecraft"))
}

// ownName18: named by hand (not after its program, or by Clipper)
func ownName18(p gameProfile) bool {
	n := norm488(p.Folder)
	if generic488(n) || n == norm488(mcName18) {
		return false
	}
	for _, a := range places18(p) {
		b := strings.ToLower(exeBase48(strings.TrimRight(a, `\`)))
		if n == norm488(strings.TrimSuffix(b, ".exe")) || knownGames[b] != "" && n == norm488(knownGames[b]) {
			return false
		}
	}
	return true
}

type javaSeen18 struct {
	path string
	kind int
	next time.Time
	n    int
}

// kindOf18: minecraft18 for a running program, remembered while it runs (one that doesn't say yet is asked again: its window comes later)
func (u *UI) kindOf18(path string, pid uint32) int {
	if !isJava18(path) {
		return -1
	}
	if pid == 0 {
		return minecraft18(path, "", "")
	}
	t := &u.tools
	s, ok := t.java[pid]
	if ok && s.path == path && (s.kind != 0 || time.Now().Before(s.next)) {
		return s.kind
	}
	if !ok || s.path != path {
		s = javaSeen18{path: path}
	}
	if len(t.java) > 200 {
		t.java = nil
	}
	if t.java == nil {
		t.java = map[uint32]javaSeen18{}
	}
	cmd, title := procFacts18(pid)
	s.kind = minecraft18(path, cmd, title)
	s.n++
	s.next = time.Now().Add(time.Duration(min(2*s.n, 20)) * time.Second)
	t.java[pid] = s
	return s.kind
}

func (u *UI) minecraftEntry18() int {
	best := -1
	for i := 1; i < len(u.set.Profiles); i++ {
		if p := u.set.Profiles[i]; isMinecraft18(p) && !u.book.isApart(altKey48(p)) && (best < 0 || !strings.EqualFold(u.set.Profiles[best].Folder, mcName18) && strings.EqualFold(p.Folder, mcName18)) {
			best = i
		}
	}
	return best
}

// gameOf18: which entry of the games list a running program is (-1: none). What was put there by hand comes first.
func (u *UI) gameOf18(path string, pid uint32) int {
	i := matchGame(u.set.Profiles, path)
	if !isJava18(path) {
		return i
	}
	if i >= 0 {
		p := u.set.Profiles[i]
		for _, a := range places18(p) {
			if strings.EqualFold(a, path) && u.book.isApart(a) {
				return i
			}
		}
	}
	mc := u.minecraftEntry18()
	switch k := u.kindOf18(path, pid); {
	case k > 0 && mc >= 0:
		if i < 0 { // (a new version, another launcher: the same game from one more place)
			u.addPlace18(mc, path)
			return mc
		}
		if i != mc && !ownName18(u.set.Profiles[i]) { // (added by hand before anything said what it is: named after its program)
			name := u.set.Profiles[mc].Match
			u.mergeGames18(mc, i)
			return u.profileIndex488(name)
		}
		return i
	case k > 0 && i >= 0:
		if !ownName18(u.set.Profiles[i]) && u.gameNamed18(mcName18) < 0 && norm488(u.set.Profiles[i].Folder) != norm488(mcName18) {
			u.renameGame488(u.set.Profiles[i].Match, mcName18)
		}
		return i
	case k < 0 && i >= 0 && i == mc: // (the same Java runs something else)
		return -1
	}
	return i
}

func (u *UI) addPlace18(i int, path string) {
	ps := append([]gameProfile(nil), u.set.Profiles...)
	for _, a := range places18(ps[i]) {
		if strings.EqualFold(a, path) {
			return
		}
	}
	ps[i].Also = append(append([]string(nil), ps[i].Also...), path)
	u.set.Profiles = ps
	u.gamesChanged18()
}

// knownTitle18: the name a program's game goes by, for one that has no entry yet
func (u *UI) knownTitle18(path string, pid uint32) string {
	if t := knownGames[strings.ToLower(exeBase48(path))]; t != "" {
		return t
	}
	if u.kindOf18(path, pid) > 0 {
		return mcName18
	}
	return ""
}

// nameFor18: what a program added by hand is called to begin with
func nameFor18(path string) string {
	if t := knownGames[strings.ToLower(exeBase48(path))]; t != "" {
		return t
	}
	if minecraft18(path, "", "") > 0 {
		return mcName18
	}
	return safeGameName(stem(exeBase48(path)))
}

// tidyGames18: entries that are certainly one game - Minecraft in the Java of two launchers, one of them named after the program - become
// one, once. Nothing is moved, both folders stay in the Library, and it can be undone.
func (u *UI) tidyGames18() {
	for again := true; again; {
		again = false
		mc := u.minecraftEntry18()
		for j := 1; mc > 0 && j < len(u.set.Profiles); j++ {
			p := u.set.Profiles[j]
			if j == mc || !isMinecraft18(p) || ownName18(p) || p.Ignore != u.set.Profiles[mc].Ignore {
				continue
			}
			apart := false
			for _, a := range places18(p) {
				apart = apart || u.book.isApart(a)
			}
			if !apart {
				a := u.set.Profiles[mc].Folder
				u.mergeGames18(mc, j)
				u.say(p.Folder + " is " + a + " too: they share one folder now. Undo is in Game folders")
				again = true
				break
			}
		}
	}
}

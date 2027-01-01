package main

// Renaming a game changes what it's called and the folder its next clips go to. The clips it has stay where they are, under the names they
// have, and stay its (gamebook.go).

import (
	"os"
	"strings"
)

func isDir488(p string) bool { s, err := os.Stat(p); return err == nil && s.IsDir() }
func exists488(p string) bool {
	_, err := os.Lstat(p)
	return err == nil
}

func (u *UI) profileIndex488(match string) int {
	for i := range u.set.Profiles {
		if u.set.Profiles[i].Match == match {
			return i
		}
	}
	return -1
}

// renameGame488: called when the name's box is left or Enter is pressed. Asks only when two games would become one.
func (u *UI) renameGame488(match, name string) {
	name = strings.TrimSpace(name)
	i := u.profileIndex488(match)
	if i < 0 || name == u.set.Profiles[i].Folder {
		return
	}
	p := u.set.Profiles[i]
	switch {
	case name == "" || safeGameName(name) != name:
		u.say("Choose a valid Windows folder name")
		return
	case strings.EqualFold(name, "Desktop") && p.Match != "":
		u.say("Desktop is for clips from other apps. Choose another name")
		return
	}
	if j := u.gameNamed18(name); j >= 0 && j != i {
		if o := u.set.Profiles[j]; o.Match == "" || p.Match == "" {
			u.say("Another folder has that name")
		} else {
			u.askMerge18(o.Match, p.Match)
		}
		return
	}
	u.syncBook18()
	un := u.before18(p.Folder + " renamed to " + name)
	u.leaveFolder18(i)
	was := gameKey488 + norm488(p.Folder)
	ps := append([]gameProfile(nil), u.set.Profiles...)
	ps[i].Folder = name
	u.set.Profiles = ps
	if u.tools.filter == was {
		u.tools.filter, u.tools.filterName = gameKey488+norm488(name), name
	}
	u.book.push(un)
	u.gamesChanged18()
	u.say(p.Folder + " is now " + name + ". Its clips stay where they are")
}

// askMerge18: match becomes one with into, after a yes
func (u *UI) askMerge18(into, match string) {
	i, j := u.profileIndex488(into), u.profileIndex488(match)
	if i < 1 || j < 1 || i == j {
		return
	}
	a, b := u.set.Profiles[i].Folder, u.set.Profiles[j].Folder
	u.dialog = &question{id: "gname", title: "Combine with " + a + "?", body: b + " and " + a + " become one game. New clips go to " + a + "'s folder.\nNo clip is moved. You can undo this.", no: "Cancel", yes: "Combine", onAnswer: func(yes bool) {
		if yes {
			u.mergeGames18(u.profileIndex488(into), u.profileIndex488(match))
			u.say(b + " is now part of " + a)
		}
	}}
	u.changed = true
}

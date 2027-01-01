package main

// The tags in the Library's files, read a few at a time on a thread of their own and remembered (games.json), and the engine told whose
// each opened clip is, so what's made from it carries the same tag.

import (
	"os"
	"strings"
	"time"
)

type fileFact18 struct {
	print, path string
	id, name    string
	it          LibItem
	clip        bool // asked for tellGames18
}
type bookAsk18 struct {
	ch    chan []fileFact18
	src   *LibItem
	n     int
	rev   uint64
	facts map[string]LibItem // the clips opened: their size and date
	told  map[string]string
	hello int
}

const tagBatch18 = 64

// readTags18: the next clips of the Library whose tag hasn't been looked at yet
func (u *UI) readTags18(items []LibItem) {
	a, k := &u.bookAsk, &u.book
	u.gotTags18()
	if a.ch != nil || len(items) == 0 || (a.src == &items[0] && a.n == len(items) && a.rev == k.rev) {
		return
	}
	var ask []fileFact18
	for _, it := range items {
		f := filePrint18(it.Z, it.M)
		if f == "" || k.Files[f] != "" {
			continue
		}
		if ask = append(ask, fileFact18{print: f, path: it.P}); len(ask) >= tagBatch18 {
			break
		}
	}
	if len(ask) == 0 {
		a.src, a.n, a.rev = &items[0], len(items), k.rev
		return
	}
	u.askTags18(ask)
}

func (u *UI) askTags18(ask []fileFact18) {
	ch := make(chan []fileFact18, 1)
	u.bookAsk.ch = ch
	busy := webNeeded48.Load()
	look48("clip tags", func() {
		defer func() {
			ch <- ask
			if u.eng.wake != nil {
				u.eng.wake()
			}
		}()
		for i := range ask {
			q := &ask[i]
			if q.clip {
				if s, err := os.Stat(q.path); err == nil {
					q.it = LibItem{P: q.path, Z: s.Size(), M: s.ModTime().Unix()}
					q.print = filePrint18(q.it.Z, q.it.M)
				}
			}
			q.id, q.name = readGameTag18(q.path)
			if busy { // (recording: the disk is its)
				time.Sleep(15 * time.Millisecond)
			}
		}
	})
}

func (u *UI) gotTags18() {
	a, k := &u.bookAsk, &u.book
	select {
	case got := <-a.ch:
		a.ch = nil
		m := make(map[string]string, len(k.Files)+len(got))
		for f, v := range k.Files {
			m[f] = v
		}
		for _, q := range got {
			if q.clip {
				if a.facts == nil {
					a.facts = map[string]LibItem{}
				}
				a.facts[lower488(q.path)] = q.it
			}
			switch {
			case q.print == "":
			case q.id != "":
				m[q.print] = "t:" + k.foreign18(q.id, q.name)
			case m[q.print] == "":
				m[q.print] = "n"
			}
		}
		if len(m) > bookFiles18 { // (thousands of clips long gone: only what's in the Library now is kept)
			keep := map[string]string{}
			for _, it := range u.eng.st.Lib().Items {
				if f := filePrint18(it.Z, it.M); m[f] != "" {
					keep[f] = m[f]
				}
			}
			for _, q := range got {
				if m[q.print] != "" {
					keep[q.print] = m[q.print]
				}
			}
			m = keep
		}
		k.Files = m
		k.touch()
		u.clipIdx.prepared = false
		u.changed = true
	default:
	}
}

// tellGames18: whose the clips in the list and the one open are, for the engine (it writes that into what it makes of them)
func (u *UI) tellGames18() {
	a := &u.bookAsk
	u.gotTags18()
	if h := u.eng.st.Hellos(); h != a.hello {
		a.hello, a.told = h, map[string]string{}
	}
	if a.told == nil {
		a.told = map[string]string{}
	}
	var ask []fileFact18
	line := []string{"gameof"}
	one := func(p string) {
		if p == "" {
			return
		}
		it, ok := a.facts[lower488(p)]
		if !ok {
			if len(ask) < tagBatch18 {
				ask = append(ask, fileFact18{path: p, clip: true})
			}
			return
		}
		id, name := u.clipGameID18(it)
		if v, had := a.told[p]; v != id+"|"+name && (had || id != "") && len(line) < 90 {
			a.told[p] = id + "|" + name
			line = append(line, p, id, name)
		}
	}
	for _, q := range u.eng.st.Queue().Items {
		one(q.Path)
		if q.St == 2 && q.Out != "" && !strings.EqualFold(q.Out, q.Path) {
			one(q.Out)
			u.madeOf18(q)
		}
	}
	one(u.eng.st.Ed().Path)
	if len(line) > 1 {
		u.eng.Send(line...)
	}
	if len(ask) > 0 && a.ch == nil {
		u.askTags18(ask)
	}
}

// clipGameID18: the number and name a clip's game has now ("" : none)
func (u *UI) clipGameID18(it LibItem) (id, name string) {
	x := &u.clipIdx
	u.syncBook18()
	if sig := u.indexSig488(); x.byPath == nil || x.sig != sig {
		x.rebuild(u)
		x.sig, x.prepared = sig, false
	}
	g := x.whose(it)
	if g.id == "" {
		return "", ""
	}
	return g.id, g.label
}

// gameLine18: what a file made from a Library clip says in its comment: whose it is now, as the engine writes it ("": no game)
func (a *appUI) gameLine18(path string) string {
	for _, it := range a.u.eng.st.Lib().Items {
		if strings.EqualFold(it.P, path) {
			if id, name := a.u.clipGameID18(it); id != "" {
				return "Game: " + name + " " + gameMark18 + id + "]"
			}
			break
		}
	}
	return ""
}

// madeOf18: a finished export in a format that can't keep the tag: the Library remembers whose it is by its size and date, so it stays so
// when it's renamed
func (u *UI) madeOf18(q QItem) {
	a, k := &u.bookAsk, &u.book
	src, ok := a.facts[lower488(q.Path)]
	out, ok2 := a.facts[lower488(q.Out)]
	f := filePrint18(out.Z, out.M)
	if !ok || !ok2 || f == "" || k.Files[f] != "n" {
		return
	}
	if id, _ := u.clipGameID18(src); id != "" {
		m := make(map[string]string, len(k.Files))
		for a, b := range k.Files {
			m[a] = b
		}
		m[f] = "h:" + id
		k.Files = m
		k.touch()
	}
}

func (x *clipIndex488) book(u *UI) {
	x.byID, x.ids = map[string]clipGame488{}, &u.book
	k := &u.book
	at := map[string]int{} // entry -> its place in profs
	for i := range x.profs {
		at[x.profs[i].game.color] = i
	}
	for i := range k.Games {
		g := &k.Games[i]
		if g.Into != "" {
			continue
		}
		if n, ok := at[g.Match]; ok && g.Match != "" {
			p := &x.profs[n]
			p.game.id = g.ID
			for _, s := range g.Names {
				if c := norm488(s); !generic488(c) {
					p.names = append(p.names, c)
				}
			}
			for _, d := range g.Dirs {
				p.dirs = append(p.dirs, lower488(d))
			}
			x.byID[g.ID] = p.game
			continue
		}
		n := norm488(g.Name)
		if generic488(n) {
			continue
		}
		found := false
		for j := range x.profs { // (it has an entry again, under the same name)
			if x.profs[j].game.key == gameKey488+n {
				x.byID[g.ID], found = x.profs[j].game, true
			}
		}
		if !found {
			x.byID[g.ID] = clipGame488{gameKey488 + n, g.Name, "name:" + n, g.ID}
		}
	}
	for i := range k.Games {
		if g := &k.Games[i]; g.Into != "" {
			if o := k.owner(g.ID); o != nil {
				if c, ok := x.byID[o.ID]; ok {
					x.byID[g.ID] = c
				}
			}
		}
	}
	// a name two games go by says nothing
	seen := map[string]int{}
	for i := range x.profs {
		for _, a := range x.profs[i].names {
			if j, ok := seen[a]; ok && j != i {
				seen[a] = -1
			} else if !ok {
				seen[a] = i
			}
		}
	}
	for i := range x.profs {
		own := norm488(x.profs[i].game.label)
		var keep []string
		for _, a := range x.profs[i].names {
			if seen[a] >= 0 || a == own {
				keep = append(keep, a)
			}
		}
		x.profs[i].names = keep
	}
}

// whose: the game a clip belongs to. Set by hand first, then the tag inside the file, then what it was known as before it was renamed, and
// only then its name and folder.
func (x *clipIndex488) whose(it LibItem) clipGame488 {
	if x.ids != nil {
		if id := x.ids.clipID18(it); id == "desktop" {
			return x.desktop
		} else if id != "" {
			if g, ok := x.byID[id]; ok {
				return g
			}
		}
	}
	g := x.of(it.P)
	if x.ids != nil && g.id != "" && x.sure[it.P] {
		if f := filePrint18(it.Z, it.M); f != "" && x.ids.Files[f] == "n" { // (no tag inside: remembered, for the day it's renamed)
			x.learn = append(x.learn, [2]string{f, "h:" + g.id})
		}
	}
	return g
}

// learned18: what the last look at the Library found out about files without a tag
func (u *UI) learned18() {
	x, k := &u.clipIdx, &u.book
	if len(x.learn) == 0 {
		return
	}
	m := make(map[string]string, len(k.Files))
	for f, v := range k.Files {
		m[f] = v
	}
	for _, l := range x.learn {
		if v := m[l[0]]; v == "n" {
			m[l[0]] = l[1]
		} else if v != l[1] { // (two files alike in size and date, of two games: their names keep telling)
			m[l[0]] = "-"
		}
	}
	x.learn = nil
	k.Files = m
	k.touch()
}

// gameChoices18: the games a clip can be given to by hand: their numbers and names, the desktop last
func (u *UI) gameChoices18() (ids, names []string) {
	u.syncBook18()
	for _, p := range u.set.Profiles {
		if g := u.book.of(p); g != nil {
			ids, names = append(ids, g.ID), append(names, p.Folder)
		}
	}
	for _, g := range u.book.Games {
		if g.Match == "" && g.Into == "" && g.Name != "" && u.gameNamed18(g.Name) < 0 && !hasFold18(names, g.Name) {
			ids, names = append(ids, g.ID), append(names, g.Name)
		}
	}
	desk := "Desktop"
	if len(u.set.Profiles) > 0 && u.set.Profiles[0].Match == "" && u.set.Profiles[0].Folder != "" {
		desk = u.set.Profiles[0].Folder
	}
	return append(ids, "desktop"), append(names, desk)
}

func hasFold18(l []string, s string) bool {
	for _, o := range l {
		if strings.EqualFold(o, s) {
			return true
		}
	}
	return false
}

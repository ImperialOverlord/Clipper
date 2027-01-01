package main

// Which game is which. A game is one entry with a number of its own that never changes: its name, colour, folder and the places it runs
// from hang on that. The entries live in games.json beside the settings (an older Clipper never opens that file, so nothing here is lost
// by going back to one), the games' recording settings stay where they were.
//
// Nothing here moves, renames or writes to a clip. Renaming, combining and splitting games change this list only, and can be undone.

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"log"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

type bookGame18 struct {
	ID    string
	Name  string   // as it's called now (or was, when it has no entry any more)
	Match string   `json:",omitempty"` // its entry in the settings (gameProfile.Match), lower case
	Names []string `json:",omitempty"` // what its clips were saved as before: "javaw"
	Dirs  []string `json:",omitempty"` // folders of its clips that it doesn't save to any more
	Into  string   `json:",omitempty"` // combined with this one
}
type bookUndo18 struct {
	What     string
	Profiles []gameProfile
	Games    []bookGame18
	Apart    []string          `json:",omitempty"`
	Past     []string          `json:",omitempty"`
	Clips    map[string]string `json:",omitempty"` // (only the ones changed: what they were)
	Colors   map[string]string `json:",omitempty"`
}
type gameBook18 struct {
	V     int
	Games []bookGame18
	Clips map[string]string `json:",omitempty"` // set by hand: "p:" path, "f:" size and date -> game ("desktop": none)
	Files map[string]string `json:",omitempty"` // what's known of a file, by size and date: "t:" its own tag, "h:" from its name and folder before it was renamed, "n" no tag
	Apart []string          `json:",omitempty"` // places split off by hand: never combined again by themselves
	Undo  []bookUndo18      `json:",omitempty"`

	loaded bool
	dirty  bool
	rev    uint64
	saveAt time.Time
}

const (
	bookFile18  = "games.json"
	bookFiles18 = 30000 // files remembered, at most
)

var bookWrite18 struct {
	sync.Mutex
	seq, done uint64
	failed    atomic.Bool
}

func bookPath18() string { return filepath.Join(settingsDir(), bookFile18) }

func newGameID18() string {
	var b [6]byte
	if _, err := rand.Read(b[:]); err != nil {
		return "g" + strconv.FormatInt(time.Now().UnixNano(), 36)
	}
	return "g" + hex.EncodeToString(b[:])
}

// readBook18: the list, or the copy written before it. One that can't be read is put aside, never written over.
func readBook18() gameBook18 {
	p := bookPath18()
	for _, n := range []string{p, p + ".bak"} {
		b, err := os.ReadFile(n)
		if err != nil {
			continue
		}
		var k gameBook18
		if json.Unmarshal(b, &k) == nil && k.V >= 1 {
			k.loaded = true
			return k
		}
		log.Print("Game list unreadable: ", n)
		if n == p {
			os.Rename(p, p+".damaged")
		}
	}
	return gameBook18{V: 1, loaded: true}
}

// readApart18: the places split off by hand (asked for before the window is there)
func readApart18() []string {
	var k struct{ Apart []string }
	if b, err := os.ReadFile(bookPath18()); err != nil || json.Unmarshal(b, &k) != nil {
		return nil
	}
	return k.Apart
}

func (k *gameBook18) touch() {
	k.rev++
	if !k.dirty {
		k.dirty, k.saveAt = true, time.Now().Add(1500*time.Millisecond)
	}
}

// saveBook18: written a moment after the last change (now: at once, and waited for - on the way out)
func (u *UI) saveBook18(now bool) {
	k := &u.book
	if bookWrite18.failed.Swap(false) { // (a full disk, a file held by another program: again in a while)
		k.dirty, k.saveAt = true, time.Now().Add(5*time.Second)
	}
	if !k.dirty || !now && time.Now().Before(k.saveAt) {
		return
	}
	k.dirty = false
	b, err := json.Marshal(k)
	if err != nil {
		return
	}
	bookWrite18.Lock()
	bookWrite18.seq++
	seq := bookWrite18.seq
	bookWrite18.Unlock()
	p := bookPath18()
	write := func() {
		bookWrite18.Lock()
		defer bookWrite18.Unlock()
		if seq < bookWrite18.done { // (a newer one is there already)
			return
		}
		bookWrite18.done = seq
		if old, err := os.ReadFile(p); err == nil && json.Valid(old) {
			publishSettings(p+".bak", old)
		}
		os.MkdirAll(filepath.Dir(p), 0o755)
		if err := publishSettings(p, b); err != nil {
			log.Print("Game list not saved: ", err)
			bookWrite18.failed.Store(true)
		}
	}
	if now {
		write()
	} else {
		job48("game list", write)
	}
}

func (k *gameBook18) at(id string) *bookGame18 {
	for i := range k.Games {
		if k.Games[i].ID == id {
			return &k.Games[i]
		}
	}
	return nil
}

// owner: the game an ID stands for now (through whatever it was combined with)
func (k *gameBook18) owner(id string) *bookGame18 {
	g := k.at(id)
	for n := 0; g != nil && g.Into != "" && n < 32; n++ {
		next := k.at(g.Into)
		if next == nil {
			break
		}
		g = next
	}
	return g
}

func addWord18(list *[]string, s string) bool {
	if s = strings.TrimSpace(s); s == "" {
		return false
	}
	for _, o := range *list {
		if strings.EqualFold(o, s) {
			return false
		}
	}
	*list = append((*list)[:len(*list):len(*list)], s)
	return true
}

func places18(p gameProfile) []string {
	if p.Match == "" {
		return nil
	}
	return append([]string{altKey48(p)}, p.Also...)
}

// of: the game an entry in the settings is (its number is made the first time)
func (k *gameBook18) of(p gameProfile) *bookGame18 {
	if p.Match == "" {
		return nil
	}
	m := strings.ToLower(p.Match)
	for i := range k.Games {
		if k.Games[i].Match == m && k.Games[i].Into == "" {
			return &k.Games[i]
		}
	}
	for _, a := range p.Also { // (its first place gave way to another: an older Clipper did that)
		a = strings.ToLower(strings.TrimRight(a, `\`))
		for i := range k.Games {
			if g := &k.Games[i]; g.Into == "" && g.Match == a {
				g.Match = m
				k.touch()
				return g
			}
		}
	}
	if n := norm488(p.Folder); !generic488(n) { // (known by its name so far)
		for i := range k.Games {
			if g := &k.Games[i]; g.Into == "" && g.Match == "" && norm488(g.Name) == n {
				g.Match = m
				k.touch()
				return g
			}
		}
	}
	k.Games = append(k.Games, bookGame18{ID: newGameID18(), Name: p.Folder, Match: m})
	k.touch()
	return &k.Games[len(k.Games)-1]
}

// named: the number of a game that has no entry in the settings (its clips are named after it all the same)
func (k *gameBook18) named(name string) string {
	n := norm488(name)
	if generic488(n) {
		return ""
	}
	for i := range k.Games {
		if g := &k.Games[i]; norm488(g.Name) == n {
			return g.ID
		}
	}
	k.Games = append(k.Games, bookGame18{ID: newGameID18(), Name: name})
	k.touch()
	return k.Games[len(k.Games)-1].ID
}

// syncBook18: every game in the settings has its number, and the name it goes by now
func (u *UI) syncBook18() {
	k := &u.book
	if !k.loaded {
		*k = readBook18()
	}
	h := newH()
	for i := range u.set.Profiles {
		p := &u.set.Profiles[i]
		h = h.s(p.Match, p.Folder).f(float64(len(p.Also)))
	}
	if h.h == u.bookSig && u.bookSig != 0 {
		return
	}
	u.bookSig = h.h
	for i := range u.set.Profiles {
		p := u.set.Profiles[i]
		if g := k.of(p); g != nil && g.Name != p.Folder {
			if g.Name != "" { // (renamed by an older version: its clips still carry the old name)
				addWord18(&g.Names, g.Name)
			}
			g.Name = p.Folder
			k.touch()
		}
	}
}

// ---- clips

func filePrint18(size, mod int64) string {
	if size <= 0 || mod <= 0 {
		return ""
	}
	return strconv.FormatInt(size, 36) + "." + strconv.FormatInt(mod, 36)
}

// clipID18: the game a clip is known to belong to: set by hand, by its own tag, or from before it was renamed ("" : ask its name)
func (k *gameBook18) clipID18(it LibItem) string {
	if v := k.Clips["p:"+lower488(it.P)]; v != "" {
		return v
	}
	f := filePrint18(it.Z, it.M)
	if f == "" {
		return ""
	}
	if v := k.Clips["f:"+f]; v != "" {
		return v
	}
	if v := k.Files[f]; len(v) > 2 {
		return v[2:]
	}
	return ""
}

// foreign18: a tag read from a file: its number if it's one of this list's, else the game here that has its name, else an entry of its own
func (k *gameBook18) foreign18(id, name string) string {
	if k.at(id) != nil {
		return id
	}
	n := norm488(name)
	for i := range k.Games {
		g := &k.Games[i]
		same := g.Into == "" && g.Match != "" && !generic488(n) && norm488(g.Name) == n
		for _, o := range g.Names {
			same = same || g.Into == "" && !generic488(n) && norm488(o) == n
		}
		if same { // (the list was lost, or the clip comes from another PC: that number means this game from now on)
			k.Games = append(k.Games, bookGame18{ID: id, Name: name, Into: g.ID})
			k.touch()
			return id
		}
	}
	k.Games = append(k.Games, bookGame18{ID: id, Name: name})
	k.touch()
	return id
}

// assignClips18: these clips are that game's, whatever they're called ("desktop": none's). The files aren't touched.
func (u *UI) assignClips18(items []LibItem, id string) {
	if len(items) == 0 {
		return
	}
	k := &u.book
	un := bookUndo18{What: "Clip moved to another game", Clips: map[string]string{}}
	if len(items) > 1 {
		un.What = itoa(len(items)) + " clips moved to another game"
	}
	m := make(map[string]string, len(k.Clips)+2*len(items))
	for a, b := range k.Clips {
		m[a] = b
	}
	for _, it := range items {
		keys := []string{"p:" + lower488(it.P)}
		if f := filePrint18(it.Z, it.M); f != "" {
			keys = append(keys, "f:"+f)
		}
		for _, key := range keys {
			un.Clips[key] = m[key]
			m[key] = id
		}
	}
	k.Clips = m
	k.push(un)
}

func (k *gameBook18) push(un bookUndo18) {
	if k.Undo = append(k.Undo, un); len(k.Undo) > 12 {
		k.Undo = append([]bookUndo18(nil), k.Undo[len(k.Undo)-12:]...)
	}
	k.touch()
}

// ---- games: combining, splitting, renaming

// before18: everything a change to the games could touch, as it is now
func (u *UI) before18(what string) bookUndo18 {
	k := &u.book
	un := bookUndo18{What: what, Games: append([]bookGame18(nil), k.Games...), Apart: append([]string(nil), k.Apart...), Past: append([]string(nil), u.set.PastFolders...), Colors: map[string]string{}}
	for _, p := range u.set.Profiles {
		p.Also = append([]string(nil), p.Also...)
		un.Profiles = append(un.Profiles, p)
	}
	for a, b := range u.set.GameColors {
		un.Colors[a] = b
	}
	return un
}

// mergeGames18: game j becomes one with game i, which keeps its name, colour, settings and folder. j's clips stay where they are.
func (u *UI) mergeGames18(i, j int) {
	ps := u.set.Profiles
	if i == j || i < 1 || j < 1 || i >= len(ps) || j >= len(ps) {
		return
	}
	u.syncBook18()
	k := &u.book
	un := u.before18(ps[j].Folder + " combined with " + ps[i].Folder)
	u.leaveFolder18(j)
	a, b := *k.of(ps[i]), *k.of(ps[j])
	for n := range k.Games {
		switch g := &k.Games[n]; g.ID {
		case a.ID:
			addWord18(&g.Names, b.Name)
			for _, o := range b.Names {
				addWord18(&g.Names, o)
			}
			for _, o := range k.at(b.ID).Dirs {
				addWord18(&g.Dirs, o)
			}
		case b.ID:
			g.Into, g.Match = a.ID, ""
		}
	}
	ck, cj := colorKey488(&ps[i]), colorKey488(&ps[j])
	if c := u.set.GameColors[cj]; c != "" && u.set.GameColors[ck] == "" {
		u.set.GameColors = with488(u.set.GameColors, ck, c)
	}
	if c := u.set.IconColors[cj]; strings.HasPrefix(c, "#") && !strings.HasPrefix(u.set.IconColors[ck], "#") {
		u.set.IconColors = with488(u.set.IconColors, ck, c)
	}
	for _, q := range places18(ps[j]) { // (put together by hand: no longer apart)
		k.apart(q, false)
	}
	dst := ps[i]
	dst.Also = append([]string(nil), dst.Also...)
	mergeGame48(&dst, ps[j])
	was := u.tools.filter == gameKey488+norm488(ps[j].Folder)
	next := append([]gameProfile(nil), ps...)
	next[i] = dst
	u.set.Profiles = append(next[:j:j], next[j+1:]...)
	if u.tools.selected == ps[j].Match {
		u.tools.selected = dst.Match
	}
	if was {
		u.tools.filter, u.tools.filterName = gameKey488+norm488(dst.Folder), dst.Folder
	}
	k.push(un)
	u.gamesChanged18()
}

// splitGame18: one of a game's places becomes a game of its own, and stays one
func (u *UI) splitGame18(match, place string) {
	i := u.profileIndex488(match)
	if i < 1 {
		return
	}
	u.syncBook18()
	k, p := &u.book, u.set.Profiles[i]
	all := places18(p)
	if len(all) < 2 {
		return
	}
	un := u.before18("Split from " + p.Folder)
	var rest []string
	for _, a := range all {
		if !strings.EqualFold(a, place) {
			rest = append(rest, a)
		}
	}
	if len(rest) != len(all)-1 {
		return
	}
	g := k.of(p)
	name := safeGameName(p.Folder)
	for n := 2; ; n++ {
		t := name + " " + itoa(n)
		if u.gameNamed18(t) < 0 {
			name = t
			break
		}
	}
	own := func(q gameProfile, at string) gameProfile { // (an install folder is marked by the separator at its end)
		q.Tree = strings.HasSuffix(at, `\`)
		q.Match = at
		if q.Tree {
			q.Match = strings.TrimRight(at, `\`)
		}
		return q
	}
	q := own(p, place)
	q.Also, q.Folder = nil, name
	old := colorKey488(&p)
	p = own(p, rest[0])
	p.Also = append([]string(nil), rest[1:]...)
	if ck := colorKey488(&p); ck != old { // (its colour goes by its first place)
		if c := u.set.GameColors[old]; c != "" {
			u.set.GameColors = with488(u.set.GameColors, ck, c)
		}
		if c := u.set.IconColors[old]; c != "" {
			u.set.IconColors = with488(u.set.IconColors, ck, c)
		}
		u.set.GameColors = with488(u.set.GameColors, old, "")
	}
	g.Match = strings.ToLower(p.Match)
	k.apart(place, true)
	next := append([]gameProfile(nil), u.set.Profiles...)
	next[i] = p
	u.set.Profiles = append(next[:i+1:i+1], append([]gameProfile{q}, next[i+1:]...)...)
	k.of(q)
	u.tools.selected = q.Match
	k.push(un)
	u.gamesChanged18()
}

func (k *gameBook18) apart(place string, on bool) {
	place = strings.ToLower(place)
	var out []string
	for _, a := range k.Apart {
		if a != place {
			out = append(out, a)
		}
	}
	if on {
		out = append(out, place)
	}
	k.Apart = out
	keepApart18(out)
	k.touch()
}

func (k *gameBook18) isApart(place string) bool {
	for _, a := range k.Apart {
		if strings.EqualFold(a, place) {
			return true
		}
	}
	return false
}

func (u *UI) gameNamed18(name string) int {
	for i, p := range u.set.Profiles {
		if strings.EqualFold(p.Folder, name) {
			return i
		}
	}
	return -1
}

// leaveFolder18: game i saves somewhere else from now on. The clips in its folder stay there, and stay its.
func (u *UI) leaveFolder18(i int) {
	p := u.set.Profiles[i]
	d := destination(p, u.tools.base)
	if d == "" || p.UseDefault {
		return
	}
	if g := u.book.of(p); g != nil && addWord18(&g.Dirs, d) {
		u.book.touch()
	}
	u.keepFolder(p)
}

func (u *UI) gamesChanged18() {
	u.bookSig = 0
	u.syncBook18()
	u.profileChanged()
	u.full = true
}

// undoBook18: the last change to the games or to whose a clip is, taken back
func (u *UI) undoBook18() {
	k := &u.book
	n := len(k.Undo) - 1
	if n < 0 {
		return
	}
	un := k.Undo[n]
	k.Undo = k.Undo[:n:n]
	if un.Profiles != nil {
		// (settings changed since stay: only which games there are, their names and places go back)
		cur := map[string]gameProfile{}
		for _, p := range u.set.Profiles {
			for _, a := range places18(p) {
				cur[strings.ToLower(a)] = p
			}
		}
		for i := range un.Profiles {
			if c, ok := cur[strings.ToLower(altKey48(un.Profiles[i]))]; ok {
				q := &un.Profiles[i]
				q.FPS, q.Rate, q.Quality, q.Length, q.Capture, q.LastCapture = c.FPS, c.Rate, c.Quality, c.Length, c.Capture, c.LastCapture
			}
		}
		had := map[string]bool{} // (games found since the change stay too)
		for _, p := range un.Profiles {
			for _, a := range places18(p) {
				had[strings.ToLower(a)] = true
			}
		}
		ps := un.Profiles
		for _, p := range u.set.Profiles {
			known := p.Match == ""
			for _, a := range places18(p) {
				known = known || had[strings.ToLower(a)]
			}
			if !known {
				ps = append(ps, p)
			}
		}
		for _, g := range k.Games { // (numbers given since: kept)
			seen := false
			for _, o := range un.Games {
				seen = seen || o.ID == g.ID
			}
			for _, p := range ps { // (one that was found since has an entry: its number stays too)
				if !seen && (g.Match == "" || strings.EqualFold(p.Match, g.Match)) {
					un.Games = append(un.Games, g)
					break
				}
			}
		}
		// games taken apart again stay apart: what Clipper combined by itself, it would combine again
		var split []string
		for _, c := range u.set.Profiles {
			home := -1
			for j, p := range un.Profiles {
				if c.Match != "" && slices.ContainsFunc(places18(p), func(a string) bool { return strings.EqualFold(a, c.Match) }) {
					home = j
				}
			}
			for j, p := range un.Profiles {
				for _, a := range places18(p) {
					if home >= 0 && j != home && slices.ContainsFunc(places18(c), func(b string) bool { return strings.EqualFold(a, b) }) {
						split = append(split, a)
					}
				}
			}
		}
		u.set.Profiles, k.Games, k.Apart, u.set.PastFolders, u.set.GameColors = ps, un.Games, un.Apart, un.Past, un.Colors
		for _, a := range split {
			k.apart(a, true)
		}
		keepApart18(k.Apart)
		if u.profileIndex488(u.tools.selected) < 0 {
			u.tools.selected = ""
		}
	}
	if len(un.Clips) > 0 {
		m := make(map[string]string, len(k.Clips))
		for a, b := range k.Clips {
			m[a] = b
		}
		for a, b := range un.Clips {
			if b == "" {
				delete(m, a)
			} else {
				m[a] = b
			}
		}
		k.Clips = m
	}
	k.touch()
	u.gamesChanged18()
	u.say("Undone: " + un.What)
}

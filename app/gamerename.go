package main

// Renaming a game: its name in the app, its folder on disk and the game's name at the front of its clips
// ("javaw_2026-11-20_…" -> "Minecraft_2026-11-20_…") change together or not at all. The disk's part runs in the background; what
// refers to a clip by its path (saved overlays, the engine's clip list) is told what moved. Nothing watches the folders afterwards.

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"time"
)

// moveScene488: a clip's saved overlays go with it (overlay_windows.go)
var moveScene488 = func(from, to string) {}

const audioDir488 = "Audio tracks" // (each clip's WAVs, beside it, named after it)

type movedClip488 struct{ from, to string }
type renameDone488 struct {
	match, folder string // the profile, and its new name ("" : the one-time migration)
	into          string // combined with this other profile
	moved         []movedClip488
	past          []string
	err           error
}

// gameAliases488: the names clips of this game were saved under: its folder's, its program's, the known title. Not the ones another
// game goes by too.
func gameAliases488(ps []gameProfile, i int) map[string]bool {
	names := func(p gameProfile) map[string]bool {
		out := map[string]bool{}
		add := func(s string) {
			if n := norm488(s); !generic488(n) {
				out[n] = true
			}
		}
		if p.Match == "" {
			return out
		}
		add(p.Folder)
		for _, m := range append([]string{p.Match}, p.Also...) {
			b := exeBase48(strings.TrimRight(m, `\/`))
			add(knownGames[strings.ToLower(b)])
			if strings.HasSuffix(strings.ToLower(b), ".exe") {
				b = b[:len(b)-4]
			}
			add(b)
		}
		return out
	}
	out := names(ps[i])
	for j := range ps {
		if j != i {
			for n := range names(ps[j]) {
				delete(out, n)
			}
		}
	}
	return out
}

func isDir488(p string) bool { s, err := os.Stat(p); return err == nil && s.IsDir() }
func exists488(p string) bool {
	_, err := os.Lstat(p)
	return err == nil
}

// moveFile488: a rename that never replaces anything ("name (2).mkv" when it's taken); a file in use for a moment is waited for
func moveFile488(from, to string, tries int) (string, error) {
	if from == to {
		return to, nil
	}
	dst, ext := to, filepath.Ext(to)
	if !strings.EqualFold(from, to) {
		for n := 2; exists488(dst); n++ {
			dst = strings.TrimSuffix(to, ext) + " (" + itoa(n) + ")" + ext
		}
	}
	var err error
	for t := 0; t < tries; t++ {
		if err = os.Rename(from, dst); err == nil || os.IsNotExist(err) {
			break
		}
		time.Sleep(time.Duration(min(40<<t, 400)) * time.Millisecond)
	}
	return dst, err
}

// retitle488: the clips in dir saved under one of the old names get the new one in its place; everything after it (date, "recording",
// "(blur)") stays, and so does a file that's in use
func retitle488(dir string, old map[string]bool, name string) (moved []movedClip488) {
	es, err := os.ReadDir(dir)
	if err != nil {
		return nil
	}
	for _, e := range es {
		n := e.Name()
		if e.IsDir() || !e.Type().IsRegular() || strings.HasPrefix(n, ".") || strings.HasSuffix(strings.ToLower(n), ".part") {
			continue
		}
		title, dated := title488(n)
		if !dated || title == "" || title == name || !strings.HasPrefix(n, title) || !old[norm488(title)] {
			continue
		}
		from := filepath.Join(dir, n)
		if to, err := moveFile488(from, filepath.Join(dir, name+n[len(title):]), 2); err == nil {
			moved = append(moved, movedClip488{from, to})
		}
	}
	return moved
}

var errInUse488 = errors.New("in use")

// moveFolder488: a game's folder to its new name; into a folder that's there already, file by file. All of it or, when something in it is
// in use, nothing.
func moveFolder488(from, to string) (moved []movedClip488, err error) {
	if from == to || !isDir488(from) {
		return nil, nil
	}
	list := func(root string, f func(rel string)) {
		filepath.WalkDir(root, func(p string, d os.DirEntry, err error) error {
			if err == nil && !d.IsDir() {
				if rel, e := filepath.Rel(root, p); e == nil {
					f(rel)
				}
			}
			return nil
		})
	}
	if !exists488(to) || strings.EqualFold(from, to) {
		if _, err = moveFile488(from, to, 10); err != nil {
			return nil, errInUse488
		}
		list(to, func(rel string) {
			moved = append(moved, movedClip488{filepath.Join(from, rel), filepath.Join(to, rel)})
		})
		return moved, nil
	}
	if !isDir488(to) {
		return nil, errors.New("a file has that name")
	}
	var rels []string
	list(from, func(rel string) { rels = append(rels, rel) })
	for _, rel := range rels {
		a, b := filepath.Join(from, rel), filepath.Join(to, rel)
		if err = os.MkdirAll(filepath.Dir(b), 0o755); err == nil {
			b, err = moveFile488(a, b, 6)
		}
		if err != nil {
			for i := len(moved) - 1; i >= 0; i-- { // (back as it was)
				os.Rename(moved[i].to, moved[i].from)
			}
			return nil, errInUse488
		}
		moved = append(moved, movedClip488{a, b})
	}
	os.Remove(filepath.Join(from, audioDir488)) // (only when empty)
	os.Remove(from)
	return moved, nil
}

// follow488: a file moved twice is one move
func follow488(a, b []movedClip488) []movedClip488 {
	at := map[string]int{}
	for i, m := range a {
		at[m.to] = i
	}
	for _, m := range b {
		if i, ok := at[m.from]; ok {
			a[i].to = m.to
		} else {
			a = append(a, m)
		}
	}
	return a
}

// renameOnDisk488: profile i of ps from its folder to name's, the clips in it (and its blurred ones in blur) retitled
func renameOnDisk488(ps []gameProfile, i int, name, base, blur string) ([]movedClip488, error) {
	p := ps[i]
	from := destination(p, base)
	p.Folder = name
	to := destination(p, base)
	if from == "" || to == "" {
		return nil, nil
	}
	moved, err := moveFolder488(from, to)
	if err != nil {
		return nil, err
	}
	if p.Match == "" { // (Desktop: the folder's name only - its clips say "Desktop")
		return moved, nil
	}
	old := gameAliases488(ps, i)
	for _, d := range []string{to, filepath.Join(to, audioDir488), blur, filepath.Join(blur, audioDir488)} {
		if filepath.IsAbs(d) {
			moved = follow488(moved, retitle488(d, old, name))
		}
	}
	return moved, nil
}

// migrateNames488: once, for folders renamed in an older version. What was left in a game's old folders joins its folder, and the clips in
// each game's folder get the folder's name. Returns the old folders that couldn't be placed (another drive, no such game): still scanned.
func migrateNames488(ps []gameProfile, past []string, base, blur string) (moved []movedClip488, keep []string) {
	used := map[string]bool{lower488(base): true, lower488(blur): true}
	for _, p := range ps {
		used[lower488(destination(p, base))] = true
	}
	for _, d := range past {
		if used[lower488(d)] || !isDir488(d) {
			continue // (scanned anyway, or gone)
		}
		at := -1
		for i := range ps {
			if ps[i].Match != "" && !ps[i].UseDefault && gameAliases488(ps, i)[norm488(filepath.Base(d))] {
				at = i
			}
		}
		if at < 0 {
			at = clipsOwner488(ps, d)
		}
		if at >= 0 && filepath.IsAbs(destination(ps[at], base)) {
			os.MkdirAll(filepath.Dir(destination(ps[at], base)), 0o755)
			if m, err := moveFolder488(d, destination(ps[at], base)); err == nil {
				moved = follow488(moved, m)
				continue
			}
		}
		if es, _ := os.ReadDir(d); len(es) > 0 {
			keep = append(keep, d)
		}
	}
	for i, p := range ps {
		d := destination(p, base)
		if p.Match == "" || p.Folder == "" || p.Folder != safeGameName(p.Folder) || d == "" {
			continue
		}
		old := gameAliases488(ps, i)
		for _, dir := range []string{d, filepath.Join(d, audioDir488)} {
			moved = follow488(moved, retitle488(dir, old, p.Folder))
		}
	}
	return moved, keep
}

// clipsOwner488: the game that every clip in d was saved by, else -1 (a folder whose name says nothing)
func clipsOwner488(ps []gameProfile, d string) int {
	es, _ := os.ReadDir(d)
	owner := -1
	for _, e := range es {
		title, dated := title488(e.Name())
		if e.IsDir() || !dated {
			continue
		}
		at := -1
		for i := range ps {
			if gameAliases488(ps, i)[norm488(title)] {
				at = i
			}
		}
		if at < 0 || owner >= 0 && at != owner {
			return -1
		}
		owner = at
	}
	return owner
}

// ---- in the app

// renameGame488: called when the name's box is left or Enter is pressed. Asks only when two folders would become one.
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
	case u.tools.renamed != nil:
		u.say("Still renaming. Try again in a moment")
		return
	case u.tools.base == "" && !p.UseDefault:
		u.say("Clipper is still starting. Try again in a moment")
		return
	}
	into, title, body := "", "", ""
	for j, o := range u.set.Profiles {
		if j != i && strings.EqualFold(o.Folder, name) {
			if o.Match == "" || p.Match == "" {
				u.say("Another folder has that name")
				return
			}
			into, name = o.Match, o.Folder
			title, body = "Combine with "+o.Folder+"?", p.Folder+" and "+o.Folder+" become one game with one folder. "+o.Folder+"'s recording settings are kept.\nNo clip is replaced."
		}
	}
	q := p
	q.Folder = name
	if to := destination(q, u.tools.base); into == "" && !p.UseDefault && !strings.EqualFold(name, p.Folder) && exists488(to) {
		title, body = "Use the folder "+name+"?", "There is already a folder with this name. "+p.Folder+"'s clips are moved into it.\nNo file is replaced."
	}
	if title == "" {
		u.startRename488(match, name, into)
		return
	}
	u.dialog = &question{id: "gname", title: title, body: body, no: "Cancel", yes: "Combine", onAnswer: func(yes bool) {
		if yes {
			u.startRename488(match, name, into)
		}
	}}
	u.changed = true
}

func (u *UI) profileIndex488(match string) int {
	for i := range u.set.Profiles {
		if u.set.Profiles[i].Match == match {
			return i
		}
	}
	return -1
}

func (u *UI) startRename488(match, name, into string) {
	i := u.profileIndex488(match)
	if i < 0 || u.tools.renamed != nil {
		return
	}
	ps := append([]gameProfile(nil), u.set.Profiles...)
	base, blur := u.tools.base, u.set.BlurDir
	if j := u.profileIndex488(into); into != "" && j >= 0 { // into another game's folder: both games' names give way to that one's
		u.renameJob488(renameDone488{match: match, folder: name, into: into}, func(r *renameDone488) {
			from, to := destination(ps[i], base), destination(ps[j], base)
			if from != base { // (its clips may lie in the recording folder itself, with everything else)
				if r.moved, r.err = moveFolder488(from, to); r.err != nil {
					return
				}
			}
			old := gameAliases488(ps, i)
			for n := range gameAliases488(ps, j) {
				old[n] = true
			}
			for _, d := range []string{to, filepath.Join(to, audioDir488), blur} {
				if filepath.IsAbs(d) {
					r.moved = follow488(r.moved, retitle488(d, old, name))
				}
			}
		}, destination(ps[i], base))
		return
	}
	u.renameJob488(renameDone488{match: match, folder: name}, func(r *renameDone488) { r.moved, r.err = renameOnDisk488(ps, i, name, base, blur) }, destination(ps[i], base))
}

// renameJob488: work in the background; the engine lets go of the folder's clip first, and gets what moved afterwards
func (u *UI) renameJob488(r renameDone488, work func(r *renameDone488), dir string) {
	ch := make(chan renameDone488, 1)
	u.tools.renamed = ch
	if dir != "" {
		u.eng.Send("letgo", dir)
	}
	job48("rename", func() {
		r := r
		r.err = errors.New("something went wrong. Details are in app.log")
		defer func() { // (whatever happens: the result, so the next one can start)
			ch <- r
			if u.eng.wake != nil {
				u.eng.wake()
			}
		}()
		got := r
		got.err = nil
		work(&got)
		for _, m := range got.moved {
			if m.from != m.to {
				moveScene488(m.from, m.to)
			}
		}
		r = got
	})
}

// renameTick488: from studioTick - the migration's one run, and a finished job's result
func (u *UI) renameTick488() {
	t := &u.tools
	select {
	case r := <-t.renamed:
		t.renamed = nil
		u.renameOver488(r)
	default:
	}
	if u.set.NamesMoved || t.moveFailed || t.renamed != nil || u.eng.st.Hellos() == 0 || !filepath.IsAbs(t.base) {
		return
	}
	ps, past, base, blur := append([]gameProfile(nil), u.set.Profiles...), append([]string(nil), u.set.PastFolders...), t.base, u.set.BlurDir
	u.renameJob488(renameDone488{}, func(r *renameDone488) { r.moved, r.past = migrateNames488(ps, past, base, blur) }, "")
}

func (u *UI) renameOver488(r renameDone488) {
	defer func() { u.changed, u.full = true, true }()
	if r.folder == "" { // the migration: done for good
		if r.err != nil { // (tried again at the next start)
			u.tools.moveFailed = true
			return
		}
		u.set.PastFolders, u.set.NamesMoved = r.past, true
	} else {
		i := u.profileIndex488(r.match)
		if r.err != nil || i < 0 {
			if r.err == errInUse488 {
				u.say("Not renamed: a clip in that folder is in use. Finish the recording, blur or export and try again")
			} else if r.err != nil {
				u.say("Not renamed: " + r.err.Error())
			}
			u.eng.Send("movedone")
			return
		}
		was := u.set.Profiles[i].Folder
		if j := u.profileIndex488(r.into); r.into != "" && j >= 0 {
			mergeGame48(&u.set.Profiles[j], u.set.Profiles[i])
			u.set.Profiles = append(u.set.Profiles[:i:i], u.set.Profiles[i+1:]...)
			u.tools.selected = r.into
		} else {
			u.set.Profiles[i].Folder = r.folder
		}
		if u.tools.filter == gameKey488+norm488(was) {
			u.tools.filter, u.tools.filterName = gameKey488+norm488(r.folder), r.folder
		}
		u.say(was + " is now " + r.folder)
	}
	u.profileChanged()
	line := []string{"moved"}
	for _, m := range r.moved {
		if m.from != m.to {
			if line = append(line, m.from, m.to); len(line) > 80 {
				u.eng.Send(line...)
				line = []string{"moved"}
			}
		}
	}
	if len(line) > 1 {
		u.eng.Send(line...)
	}
	u.eng.Send("movedone")
}

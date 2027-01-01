package main

import "strings"

// requestThumbs: the pictures of these clips are wanted, and no others. The engine is told which are here already ("+")
func (u *UI) requestThumbs(items []LibItem, gen int) {
	st := u.eng.st
	var b strings.Builder
	for i := range items {
		b.WriteString(itoa(items[i].X))
		b.WriteByte(',')
	}
	key := b.String()
	st.mu.Lock()
	if st.lib.Gen != gen || st.viewport == key {
		st.mu.Unlock()
		return
	}
	st.viewport = key
	st.viewIDs = make(map[int]bool, len(items))
	var look []fileKey18 // (kept on the disk, perhaps: looked for there first)
	args := []string{"viewport", itoa(gen)}
	for i := range items {
		id := items[i].X
		st.viewIDs[id] = true
		if k := keyOf18(items[i]); st.thumbs[id] == nil && !st.looked18[k] {
			look = append(look, k)
			continue
		}
		if st.thumbs[id] != nil {
			args = append(args, "+"+itoa(id))
		} else {
			args = append(args, itoa(id))
		}
	}
	// (the pictures of clips just scrolled past stay a while: the ones seen longest ago go first)
	st.thumbTurn++
	for id := range st.viewIDs {
		if t := st.thumbs[id]; t != nil {
			t.seen = st.thumbTurn
		}
	}
	gone := st.thinThumbs(keepThumbBytes)
	st.look18(look, u.eng.wake)
	st.mu.Unlock()
	if len(gone) > 0 { // (the others' scaled copies stay)
		for k := range scaleCache {
			for _, g := range gone {
				if strings.HasPrefix(k, g) {
					delete(scaleCache, k)
				}
			}
		}
	}
	u.eng.Send(args...)
}

// keepThumbBytes: how much of them is kept beside the ones in view; mostThumbBytes: in all
const keepThumbBytes, mostThumbBytes = 20 << 20, 32 << 20

// thinThumbs: no more than most of them, but every one in view. Says whose scaled copies can go. (st.mu held)
func (st *EngineState) thinThumbs(most int) (gone []string) {
	for st.thumbBytes > most {
		old, at := -1, st.thumbTurn+1
		for id, t := range st.thumbs {
			if !st.viewIDs[id] && t.seen < at {
				old, at = id, t.seen
			}
		}
		if old < 0 {
			break
		}
		t := st.thumbs[old]
		delete(st.thumbs, old)
		st.thumbBytes -= len(t.Pix)
		gone = append(gone, itoa(int(uintptrOf(t.Pix)))+":")
	}
	return
}

// askThumbs: the page is back: what it shows is asked for again, less what's still here
func (st *EngineState) askThumbs() {
	st.mu.Lock()
	st.viewport = ""
	st.mu.Unlock()
}

func (st *EngineState) dropThumbs() {
	st.mu.Lock()
	defer st.mu.Unlock()
	st.viewport = ""
	st.viewIDs = map[int]bool{}
	st.thumbBytes = 0
	clear(st.thumbs)
	clear(scaleCache)
}

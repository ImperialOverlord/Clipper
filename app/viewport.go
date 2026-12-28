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
	args := []string{"viewport", itoa(gen)}
	for i := range items {
		id := items[i].X
		st.viewIDs[id] = true
		if st.thumbs[id] != nil && items[i].D > 0 {
			args = append(args, "+"+itoa(id))
		} else {
			args = append(args, itoa(id))
		}
	}
	var gone []string
	for id, t := range st.thumbs {
		if !st.viewIDs[id] {
			delete(st.thumbs, id)
			st.thumbBytes -= len(t.Pix)
			gone = append(gone, itoa(int(uintptrOf(t.Pix)))+":")
		}
	}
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
func (st *EngineState) dropThumbs() {
	st.mu.Lock()
	defer st.mu.Unlock()
	st.viewport = ""
	st.viewIDs = map[int]bool{}
	st.thumbBytes = 0
	clear(st.thumbs)
	clear(scaleCache)
}

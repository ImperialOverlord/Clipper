package main

import "strings"

func (u *UI) requestThumbs(ids []int, gen int) {
	st := u.eng.st
	var b strings.Builder
	args := []string{"viewport"}
	for _, id := range ids {
		n := itoa(id)
		args = append(args, n)
		b.WriteString(n)
		b.WriteByte(',')
	}
	key := b.String()
	st.mu.Lock()
	if st.lib.Gen != gen || st.viewport == key {
		st.mu.Unlock()
		return
	}
	st.viewport = key
	st.viewIDs = make(map[int]bool, len(ids))
	for _, id := range ids {
		st.viewIDs[id] = true
	}
	for id, t := range st.thumbs {
		if !st.viewIDs[id] {
			delete(st.thumbs, id)
			st.thumbBytes -= len(t.Pix)
		}
	}
	st.mu.Unlock()
	clear(scaleCache)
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

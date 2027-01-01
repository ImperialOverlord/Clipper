package main

import (
	"math"
	"slices"
	"strconv"
	"time"
)

type cutState struct {
	order  []int
	source EdState
}
type cutSession struct {
	cutState
	undo, redo []cutState
	expanded   bool
	rows       []string // (the rows shown last, by clip and how many times it's there)
	rate       renderRate
}
type renderRate struct {
	id                     int
	since, last            time.Time
	start, progress, speed float64
}

func (r *renderRate) estimate(it QItem, now time.Time) string {
	if it.St != 1 || it.Prog >= 1 {
		if r.id == it.ID {
			*r = renderRate{}
		}
		return ""
	}
	if it.ID != r.id || it.Prog < r.progress {
		*r = renderRate{id: it.ID, since: now, last: now, start: it.Prog, progress: it.Prog}
	}
	if elapsed := now.Sub(r.last).Seconds(); elapsed >= 1 && it.Prog > r.progress {
		speed := (it.Prog - r.progress) / elapsed
		if r.speed == 0 {
			r.speed = speed
		} else {
			r.speed = .75*r.speed + .25*speed
		}
		r.progress, r.last = it.Prog, now
	}
	if r.speed <= 0 || it.Prog-r.start < .005 || now.Sub(r.since) < 2*time.Second || now.Sub(r.last) > 6*time.Second {
		return ""
	}
	sec := math.Ceil((1 - it.Prog) / r.speed)
	if sec > 86400 {
		return ""
	}
	return "≈ " + fmtTime(sec) + " left"
}
func (a *appUI) estimate(it QItem) string { return a.cuts.rate.estimate(it, time.Now()) }
func (s *cutSession) snapshot(ed EdState) cutState {
	ed.Tr = slices.Clone(ed.Tr)
	return cutState{slices.Clone(s.order), ed}
}
func (a *appUI) rememberClip(ed EdState) {
	s := &a.cuts
	if len(s.undo) >= 64 {
		s.undo = s.undo[1:]
	}
	s.undo = append(s.undo, s.snapshot(ed))
	s.redo = nil
}
func (a *appUI) restoreEdit(redo bool) {
	s := &a.cuts
	from, to := &s.undo, &s.redo
	if redo {
		from, to = to, from
	}
	if len(*from) == 0 {
		return
	}
	prev := (*from)[len(*from)-1]
	ed := prev.source
	current := EdState{}
	u := a.u
	if ed.ID != 0 {
		current = u.eng.st.Ed()
		if current.ID != ed.ID || ed.Path != current.Path || current.A != 1 {
			u.say("Open " + stem(ed.Path) + " to restore its edits")
			return
		}
		for _, it := range u.eng.st.Queue().Items {
			if it.ID == ed.ID && it.St == 1 {
				u.say("Wait for this export to finish")
				return
			}
		}
		delete(u.strs, "pending:level")
		u.eng.Send(stateArgs43(ed)...)
		if ed.CustomName != current.CustomName {
			u.eng.Send("filename", itoa(ed.ID), "="+ed.CustomName)
		}
	}
	*to = append(*to, s.snapshot(current))
	*from = (*from)[:len(*from)-1]
	s.order = prev.order
	u.changed = true
}
func (s *cutSession) args(order []int) []string {
	args := []string{"ed43", "render"}
	for _, id := range order {
		args = append(args, itoa(id))
	}
	return args
}

func (a *appUI) trackSlider(c *mCanvas, x, y, w float64, ed EdState, index int, t Track, name string, enabled bool) float64 {
	u := a.u
	k := u.s
	n := strconv.FormatUint(t.N, 10)
	id := "level:" + itoa(ed.ID) + ":" + n
	v := t.Gain
	if v == 0 {
		v = 100
	}
	if t.M != 0 {
		v = 0
	}
	hint := name + " · 0% removes this track. 100% keeps its original level."
	hi := 200.
	if t.Dc == 0 {
		hi = 100
		hint = name + " · This codec can only be kept or removed."
	}
	if u.strs["pending:level"] == id {
		target := int(u.anim["drag:level"])
		if u.pressed(id) || (target != v && u.t < u.anim["level:until"]) {
			v = target
		} else {
			delete(u.strs, "pending:level")
		}
	}
	if !u.down {
		delete(u.strs, "drag:level")
	}
	style := stQuiet
	if t.Mo == 1 {
		style = stOn
	}
	if u.btn(c, "mono:"+itoa(index), rect{x + w - 60*k, y + 19*k, 60 * k, 24 * k}, "Mono", style, enabled && t.Dc == 1 && v > 0, "Export this track with the same sound in both ears.") {
		a.rememberClip(ed)
		u.eng.Send("mono", itoa(index), itoa(1-t.Mo))
	}
	sw := w - 68*k
	found := a.micLate18(ed.Path, index, len(ed.Tr))
	if show := u.ease(id+"#sync", b2f(t.La > 0 || found > 0), 14); show > .01 {
		st := stGlass
		if t.La > 0 {
			st = stOn
		}
		if u.btn(c, "sync:"+itoa(index), rect{x + w - 126*k, y + 19*k, 60 * k, 24 * k}, "Sync", st, enabled && t.Dc == 1 && v > 0, syncTip18(max(t.La, found), t.La > 0)) {
			a.rememberClip(ed)
			us := found
			if t.La > 0 {
				us = 0
			}
			u.eng.Send("ed43", "late", itoa(ed.ID), n, itoa(us))
		}
		sw -= 66 * k * show
	}
	u.slider(c, id, rect{x, y + 19*k, sw, 24 * k}, float64(v), 0, hi, enabled, hint, func(value float64) {
		next := int(math.Round(value))
		if t.Dc == 0 {
			if value < 50 {
				next = 0
			} else {
				next = 100
			}
		}
		if next == v {
			return
		}
		if u.strs["drag:level"] != id {
			a.rememberClip(ed)
		}
		u.strs["drag:level"] = id
		u.strs["pending:level"] = id
		u.anim["level:until"] = u.t + .45
		u.anim["drag:level"] = float64(next)
		v = next
		u.eng.Send("ed43", "gain", itoa(ed.ID), n, itoa(v))
		u.changed = true
	})
	label := itoa(v) + "%"
	u.mark(id+":label", rect{x, y, w, 19 * k}, newH().s(name).s(label).f(w).h)
	if !c.NoDraw {
		u.textFit(c, x, y+10*k, w-50*k, name, 13, textC(), false)
		u.textAt(c, x+w-u.tw(label, 12, false), y+10*k, label, 12, muted(), false)
	}
	return 46 * k
}

func (a *appUI) sequenceRows(c *mCanvas, x, y, w float64, ed EdState, q QState) float64 {
	u, s := a.u, &a.cuts
	k, top := u.s, y
	h := 30 * k
	ids := slices.Clone(q.Sel)
	if len(ids) == 0 && ed.A == 1 {
		ids = []int{ed.ID}
	}
	if u.btn(c, "cut:add", rect{x, y, w, h}, "Add selected  ·  "+itoa(len(ids)), stGlass, len(ids) > 0 && len(s.order)+len(ids) <= 128, "Append selected clips in list order, up to 128 entries") {
		a.rememberClip(EdState{})
		s.order = append(s.order, ids...)
		u.changed = true
	}
	y += 36 * k
	src := map[int]QItem{}
	running := false
	for _, it := range q.Items {
		src[it.ID] = it
		running = running || it.St == 1
	}
	valid := len(s.order) >= 2 && !running
	// a row goes to its new place when one's added, taken out or moved; a new one comes in
	times, rows := map[int]int{}, make([]string, len(s.order))
	for i, id := range s.order {
		times[id]++
		rows[i] = itoa(id) + "." + itoa(times[id])
		if u.rec && !slices.Contains(s.rows, rows[i]) {
			u.anim["cut:in:"+rows[i]] = 0
		}
	}
	if u.rec {
		s.rows = rows
	}
	for i, id := range s.order {
		place := rows[i]
		in, home := u.ease("cut:in:"+place, 1, 14), y
		y = top + u.slideTo("cut:y:"+place, "", y-top, false)
		oa := c.Alpha
		c.Alpha = oa * in
		item, ok := src[id]
		valid = valid && ok
		key := "cut:row" + itoa(i)
		name := stem(item.Path)
		if !ok {
			name = "Removed"
		}
		if u.btn(c, key, rect{x, y, w - 91*k, h}, itoa(i+1)+"  "+name, stQuiet, ok, item.Path) {
			u.eng.Send("qsel", itoa(id))
		}
		change := -2
		if u.btn(c, key+"up", rect{x + w - 89*k, y, 27 * k, h}, "↑", stGlass, i > 0, "Move earlier") {
			change = -1
		}
		if u.btn(c, key+"down", rect{x + w - 59*k, y, 27 * k, h}, "↓", stGlass, i+1 < len(s.order), "Move later") {
			change = 1
		}
		if u.btn(c, key+"drop", rect{x + w - 29*k, y, 27 * k, h}, "×", stQuiet, true, "Remove from sequence only") {
			change = 0
		}
		if change != -2 {
			a.rememberClip(EdState{})
			if change == 0 {
				s.order = slices.Delete(s.order, i, i+1)
			} else {
				s.order[i], s.order[i+change] = s.order[i+change], s.order[i]
			}
			u.changed = true
			change = 2
		}
		c.Alpha = oa
		if change == 2 {
			return home - top + 40*k
		}
		y = home + 35*k
	}
	if u.btn(c, "cut:save", rect{x, top + u.slideTo("cut:save", "", y-top, false), w, h}, "Export sequence", stPrimary, valid, "Combine two or more clips of the same resolution. Saved in the recording folder.") {
		u.eng.Send(s.args(s.order)...)
	}
	return y - top + 38*k
}

// stateArgs43: the clip's edits as the engine takes them (op ed43 state)
func stateArgs43(ed EdState) []string {
	args := []string{"ed43", "state", itoa(ed.ID), itoa(int(math.Round(ed.In * 1e6))), itoa(int(math.Round(ed.Out * 1e6)))}
	for _, t := range ed.Tr {
		n := strconv.FormatUint(t.N, 10)
		if t.M == 1 {
			args = append(args, n)
		} else if t.Gain > 0 && t.Gain != 100 {
			args = append(args, n+":"+itoa(t.Gain))
		}
		if t.Mo == 1 {
			args = append(args, "-"+n)
		}
		if t.La > 0 {
			args = append(args, n+"@"+itoa(t.La))
		}
	}
	return args
}

// trimOf: the kept part of the open clip: what's being dragged, what was just set, else what the engine has
func (a *appUI) trimOf(ed EdState) (float64, float64) {
	if a.trimHeld != 0 || time.Now().Before(a.trimUntil) && a.trimID == ed.ID {
		return a.trimLo, a.trimHi
	}
	lo, hi := math.Max(0, ed.In), ed.Out
	if hi <= 0 || hi > ed.Dur {
		hi = ed.Dur
	}
	return lo, hi
}

// setTrim: from the timeline's handles, Set start, Set end or Clear trim (Ctrl+Z takes it back)
func (a *appUI) setTrim(ed EdState, lo, hi float64) {
	lo, hi = clampF(lo, 0, ed.Dur), clampF(hi, 0, ed.Dur)
	a.rememberClip(ed)
	a.trimLo, a.trimHi, a.trimID, a.trimUntil = lo, hi, ed.ID, time.Now().Add(700*time.Millisecond)
	ed.In, ed.Out = lo, hi
	if lo <= .0001 {
		ed.In = -1
	}
	if hi >= ed.Dur-.0001 {
		ed.Out = -1
	}
	a.u.eng.Send(stateArgs43(ed)...)
	a.u.changed = true
}

// trimAt: the shown frame becomes the first (or the last) one kept
func (a *appUI) trimAt(ed EdState, end bool) {
	if ed.A != 1 || ed.R <= 0 {
		return
	}
	pos := float64(ed.Pos) / ed.R
	if a.clipsSolo(ed) {
		pos = a.clipsPos()
	}
	lo, hi := a.trimOf(ed)
	if end {
		if hi = pos + 1/ed.R; hi <= lo+.05 {
			lo = 0
		}
	} else if lo = pos; hi <= lo+.05 {
		hi = ed.Dur
	}
	if hi <= lo+.05 {
		a.u.say("The kept part is too short")
		return
	}
	a.setTrim(ed, lo, hi)
}

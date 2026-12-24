package main

import (
	"math"
	"strings"
	"time"
)

func (u *UI) chooseLive(choice string) {
	u.set.InlineLive = choice
	if choice == "yes" && u.set.LiveMs < 0 {
		u.set.LiveMs = 0
	}
	u.ui.askLive = false
	u.changed = true
	u.save()
}

type question struct {
	token                    string
	id, title, body, no, yes string
	answer                   chan bool
	onAnswer                 func(bool)
	holdUntil                time.Time // 1.48: the yes button can't be pressed before this (a countdown on it)
}

func (u *UI) askUpdate(q question) bool {
	q.answer = make(chan bool, 1)
	u.questions <- &q
	if u.eng.wake != nil {
		u.eng.wake()
	}
	return <-q.answer
}
func (u *UI) finishQuestion(yes bool) {
	q := u.dialog
	if q == nil {
		return
	}
	if q.id == "old" {
		u.commitEdit()
		if err := u.saveForUpdate(); err != nil {
			u.say("Could not save settings. Check disk space and try again.")
			if !strings.HasPrefix(q.body, "Save failed") {
				q.body = "Save failed. Check disk space and permissions.\n" + q.body
			}
			return
		}
	}
	u.dialog = nil
	u.changed = true
	switch {
	case q.onAnswer != nil:
		q.onAnswer(yes)
	case q.id == "setup":
		u.set.SetupPending = false
		u.save()
		if yes {
			u.openSetup()
		}
	case q.token != "":
		reply := "no"
		if yes {
			reply = "yes"
		}
		u.eng.Send("confirm", q.token, reply)
	default:
		q.answer <- yes
	}
}
func (u *UI) liveQuestion(c *mCanvas) {
	q := question{id: "live", title: "Show live renders in Clips?", body: "Watch the blur in the player while it renders.\nYou can change this with the list beside Layers.", no: "No, keep the editor", yes: "Yes, show preview"}
	if u.dialog != nil {
		q = *u.dialog
	}
	s := u.s
	w := math.Min(470*s, float64(u.W)-32*s)
	lines := u.wrap(q.body, 13, w-48*s, false)
	h := (132 + 21*float64(len(lines))) * s
	x, y := (float64(u.W)-w)/2, (float64(u.H)-h)/2
	screen := rect{0, 0, float64(u.W), float64(u.H)}
	if u.rec {
		u.hits = u.hits[:0]
	}
	u.trackModal(q.id+q.token, rect{x, y, w, h}, 128)
	u.addHit(q.id+":shade", screen, false, "")
	u.mark(q.id+":question", screen, newH().s(q.title, q.body).f(x, y, w, h).h)
	if !c.NoDraw {
		rrFill(c, 0, 0, screen.w, screen.h, 0, c8(0, 0, 0, 128), nil, 0)
		u.menuBody(c, x, y, w, h, 18*s)
		u.textC(c, rect{x, y + 17*s, w, 26 * s}, q.title, 18, textC(), true)
		for i, line := range lines {
			u.textC(c, rect{x, y + float64(52+i*21)*s, w, 21 * s}, u.fit(line, 13, w-40*s, false), 13, muted(), false)
		}
	}
	bw := (w - 52*s) / 2
	style := stPrimary
	if q.id == "old" || q.token != "" {
		style = stDanger
	}
	no := u.btn(c, q.id+":no", rect{x + 20*s, y + h - 58*s, bw, 38 * s}, q.no, stGlass, true, "")
	yesLbl, yesOn := q.yes, true
	if left := time.Until(q.holdUntil); left > 0 {
		yesLbl, yesOn = q.yes+" ("+itoa(int(math.Ceil(left.Seconds())))+")", false
		u.changed = true
		if w := u.eng.wake; w != nil && u.waking488.CompareAndSwap(false, true) {
			time.AfterFunc(250*time.Millisecond, func() { u.waking488.Store(false); w() })
		}
	}
	if q.id == "old" || q.token != "" || !q.holdUntil.IsZero() {
		style = stDanger
	}
	yes := u.btn(c, q.id+":yes", rect{x + 32*s + bw, y + h - 58*s, bw, 38 * s}, yesLbl, style, yesOn, strings.ReplaceAll(q.body, "\n", " "))
	if no || yes {
		if u.dialog != nil {
			u.finishQuestion(yes)
		} else if yes {
			u.chooseLive("yes")
		} else {
			u.chooseLive("no")
		}
	}
}

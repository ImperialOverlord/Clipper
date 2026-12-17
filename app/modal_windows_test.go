package main

import "testing"

func TestModalOpenClose43(t *testing.T) {
	u, c := fixture36(t)
	u.frame(c, .016)
	u.dialog = &question{id: "confirm", title: "Confirm", yes: "Yes", no: "No", answer: make(chan bool, 1)}
	u.frame(c, .016)
	if !u.modal.animating || len(u.modal.under) == 0 {
		t.Fatal("enter")
	}
	u.frame(c, .4)
	if u.modal.animating || u.modal.under != nil {
		t.Fatal("retained")
	}
	press36(t, u, c, "confirm:no")
	if u.dialog != nil || !u.modal.closing || u.modal.piece.px == nil {
		t.Fatal("close action")
	}
	u.frame(c, .25)
	if u.modal.closing || u.modal.animating || u.modal.piece.px != nil {
		t.Fatal("exit cleanup")
	}
	u.openSetup()
	u.frame(c, .01)
	if !u.modal.animating {
		t.Fatal("setup")
	}
	u.frame(c, .4)
	press36(t, u, c, "guide:next")
	if u.modal.animating || u.setup != 2 {
		t.Fatal("replayed on Next")
	}
	press36(t, u, c, "guide:close")
	if !u.modal.closing {
		t.Fatal("setup close")
	}
}

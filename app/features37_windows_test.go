package main

import (
	"bytes"

	"testing"
)

func TestCueOptions37(t *testing.T) {
	if len(instruments[0]) != 21 || len(instruments[1]) != 11 || len(instruments[2]) != 11 || cachedCue(2, 11) != nil || cachedCue(1, 21) != nil {
		t.Fatal("clip-only sounds")
	}
	if len(cachedCue(1, 20)) == 0 {
		t.Fatal("last clip cue")
	}
}
func TestGlass37(t *testing.T) {
	u, c := fixture36(t)
	u.frame(c, .016)
	tm := &trayMenu{w: 286, h: 94, m: 13}
	draw := func() []byte {
		b := make([]byte, 286*94*4)
		u.applyTheme()
		renderAlertGlass(u, tm, b)
		if a := b[(47*286+142)*4+3]; a == 0 || a == 255 {
			t.Fatal("opacity", a)
		}
		return b
	}
	u.set.Theme = "liquid_blue"
	a := draw()
	u.set.Glass.Clarity = 1
	u.set.Glass.Glass = 1
	b := draw()
	u.set.Theme = "minimal_light"
	if bytes.Equal(a, b) || bytes.Equal(b, draw()) {
		t.Fatal("glass did not follow style")
	}
}

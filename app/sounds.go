package main

import (
	"encoding/binary"
	"math"
)

// Three motifs per instrument. Attacks, overtone ratios, pitch sweeps,
// note spacing and decay are independent to keep each cue recognizable.
type voice struct {
	name                                         string
	hz, decay, attack, ratio, harm, sweep, space float64
}

var voices = []voice{
	{"Crystal", 880, .125, .003, 2.71, .21, .006, .072},
	{"Droplet", 570, .069, .002, 2, .12, -.53, .075},
	{"Walnut", 392, .051, .001, 3.87, .39, .09, .059},
	{"Velvet", 349.23, .155, .026, 2, .20, -.018, .104},
	{"Orbit", 659.26, .112, .008, 1.5, .26, -.15, .089},
	{"Quartz", 1174.66, .079, .002, 2.38, .27, .024, .061},
	{"Pulse", 261.63, .075, .003, 2, .35, .65, .08},
	{"Marimba", 523.25, .092, .002, 4.02, .24, .022, .095},
	{"Aurora", 739.99, .178, .018, 1.998, .31, -.06, .12},
	{"Switch", 493.88, .043, .001, 5.2, .34, .37, .047},
}

// Clip-only variations use their own registers and rhythms.
var clipVoices = []voice{
	{"Walnut Low", 392, .060, .001, 3.87, .39, .09, .059},
	{"Teak", 246.94, .074, .002, 3.41, .31, .11, .084},
	{"Chestnut", 220, .063, .0015, 4.08, .28, .18, .062},
	{"Bamboo", 329.63, .042, .001, 2.82, .27, -.05, .046},
	{"Cedar", 196, .092, .003, 3.91, .19, .07, .11},
	{"Oak", 174.61, .059, .002, 2.15, .31, .23, .072},
	{"Rosewood", 293.66, .114, .004, 4.01, .23, .025, .096},
	{"Ember", 207.65, .108, .009, 2.01, .29, -.08, .077},
	{"Slate", 261.63, .053, .001, 5.06, .22, .14, .047},
	{"Mahogany", 185, .127, .005, 3.76, .24, .08, .086},
}
var clipNotes = [][]float64{{-5, 0, 7}, {0, 5}, {3, -2, 5}, {0, 12, 7}, {-3, 4}, {5, 0}, {0, 4, 12}, {0, 7, 3}, {7, 0, 3}, {-2, 5, 10}}
var positions = []string{"Top left", "Middle left", "Bottom left", "Top right", "Middle right", "Bottom right"}
var eventNames = []string{"Clip saved", "Recording started", "Recording saved"}

func soundNames(extra []voice) []string {
	names := []string{"Off"}
	for _, v := range voices {
		names = append(names, v.name)
	}
	for _, v := range extra {
		names = append(names, v.name)
	}
	return names
}

var instruments = [3][]string{soundNames(clipVoices), soundNames(nil), soundNames(nil)}

func alertLabel(kind int) string {
	switch kind {
	case 4:
		return "Clip extended"
	case 5:
		return "Clip not saved"
	case 6:
		return "Recording stopped"
	}
	return eventNames[kind-1]
}
func validCue(kind, choice int) bool {
	if kind == 4 {
		kind = 1
	}
	return kind >= 1 && kind <= 3 && choice > 0 && choice < len(instruments[kind-1])
}
func cueWAV(kind, choice int) []byte {
	if !validCue(kind, choice) {
		return nil
	}
	extended := kind == 4
	if extended {
		kind = 1
	}
	var v voice
	notes := [][]float64{{7, 12}, {-5, 0, 7}, {7, 2, -5}}[kind-1]
	if choice > len(voices) {
		i := choice - len(voices) - 1
		v, notes = clipVoices[i], clipNotes[i]
	} else {
		v = voices[choice-1]
	}
	if extended {
		notes = []float64{notes[0], notes[len(notes)-1], notes[len(notes)-1] + 5}
		v.space *= .8
	}
	const rate = 44100
	count := int((v.decay*5 + v.space*float64(len(notes)-1)) * rate)
	data := make([]byte, 44+count*2)
	put := func(at, val int) { binary.LittleEndian.PutUint32(data[at:], uint32(val)) }
	copy(data, "RIFF")
	put(4, len(data)-8)
	copy(data[8:], "WAVEfmt ")
	put(16, 16)
	put(20, 65537)
	put(24, rate)
	put(28, rate*2)
	put(32, 2|16<<16)
	copy(data[36:], "data")
	put(40, count*2)
	samples := make([]float64, count)
	for j, n := range notes {
		f := v.hz * math.Exp2(n/12)
		start := int(float64(j) * v.space * rate)
		for i := start; i < count; i++ {
			t := float64(i-start) / rate
			env := (1 - math.Exp(-t/v.attack)) * math.Exp(-t/v.decay)
			ph := 2 * math.Pi * f * (t + v.sweep*.019*(1-math.Exp(-t/.019)))
			wave := math.Sin(ph) + v.harm*math.Sin(ph*v.ratio)*math.Exp(-t*19) + .065*math.Sin(ph*.5)
			samples[i] += env * wave
		}
	}
	peak := .01
	for _, x := range samples {
		peak = math.Max(peak, math.Abs(x))
	}
	for i, x := range samples {
		end := math.Min(1, float64(count-1-i)/500)
		binary.LittleEndian.PutUint16(data[44+2*i:], uint16(int16(10200*x/peak*end)))
	}
	return data
}

func (u *UI) clipMixControl(c *mCanvas, x, y, w float64, key string) float64 {
	s, top := u.s, y
	if u.toggle(c, key, rect{x, y, w, 32 * s}, "Mix replay clips into one audio track", u.set.MixClips, true, "Off: each device stays a track of its own, to edit later. On: everything in one track, for players that only play the first; it can't be taken apart later. Full recordings always keep separate tracks.") {
		u.set.MixClips = !u.set.MixClips
		u.eng.Send("mixclips", itoa(int(b2f(u.set.MixClips))))
		u.changed = true
		u.save()
	}
	y += 34 * s
	if key == "audio:mix" { // (on the Recording page the tip says it)
		return y - top
	}
	hint := "Off keeps each device separate for editing. Some players play only one track."
	if u.set.MixClips {
		hint = "On combines all devices for playback. You can't adjust them separately later."
	}
	lines := u.wrap(hint, 13, w, false)
	u.mark(key+":hint", rect{x, y, w, float64(len(lines)) * 18 * s}, newH().s(hint).h)
	for _, line := range lines {
		if !c.NoDraw {
			u.textAt(c, x, y+9*s, line, 13, muted(), false)
		}
		y += 18 * s
	}
	return y - top + 10*s
}

func (u *UI) feedbackControls(c *mCanvas, x, y, w float64) float64 {
	s, top := u.s, y
	preview := func(kind int) {
		if u.previewEffect != nil {
			u.previewEffect(kind, true)
		}
	}
	for i, name := range eventNames {
		key := "cue" + itoa(i)
		r := u.ui.field(c, key, x, y, w-160*s, name, 140*s)
		list := instruments[i]
		selected := clampI(u.set.Sounds[i], 0, len(list)-1)
		choose := func(p int) {
			u.set.Sounds[i] = p
			u.changed = true
			u.save()
			if p != 0 {
				preview(i + 1)
			}
		}
		u.dropdownField(c, &u.feedbackGlass[i], key, r, list, selected, true, "Choose a sound. Off keeps this event silent.", choose)
		if u.btn(c, key+":prev", rect{x + w - 154*s, y, 31 * s, 34 * s}, "‹", stGlass, true, "Previous sound") {
			choose((selected + len(list) - 1) % len(list))
		}
		if u.btn(c, key+":next", rect{x + w - 117*s, y, 31 * s, 34 * s}, "›", stGlass, true, "Next sound") {
			choose((selected + 1) % len(list))
		}
		if u.btn(c, key+":play", rect{x + w - 80*s, y, 80 * s, 34 * s}, "Preview", stGlass, u.set.Sounds[i] != 0 || u.set.ShowSave, "Preview the sound and enabled screen alert.") {
			preview(i + 1)
		}
		y += 43 * s
	}
	if u.toggle(c, "alerts:on", rect{x, y, w, 32 * s}, "Show when a clip or recording is saved", u.set.ShowSave, true, "Also show a red recording light when recording starts.") {
		u.set.ShowSave = !u.set.ShowSave
		u.changed = true
		u.save()
		if u.set.ShowSave {
			preview(1)
		}
	}
	y += 39 * s
	y += u.unfold(c, "alerts:position", u.set.ShowSave, x, y, w, func(y float64) float64 {
		u.dropdownField(c, &u.feedbackGlass[3], "alerts:position", u.ui.field(c, "position", x, y, w, "Screen position", 174*s), positions, clampI(u.set.SavePosition, 0, 5), true, "The notification slides in from the selected edge.", func(p int) { u.set.SavePosition = p; u.save(); preview(1) })
		return 44 * s
	})
	return y - top
}

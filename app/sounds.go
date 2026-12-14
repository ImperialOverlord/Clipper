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

func validCue(kind, choice int) bool {
	return kind >= 1 && kind <= 3 && choice > 0 && choice < len(instruments[kind-1])
}
func cueWAV(kind, choice int) []byte {
	if !validCue(kind, choice) {
		return nil
	}
	var v voice
	notes := [][]float64{{7, 12}, {-5, 0, 7}, {7, 2, -5}}[kind-1]
	if choice > len(voices) {
		i := choice - len(voices) - 1
		v, notes = clipVoices[i], clipNotes[i]
	} else {
		v = voices[choice-1]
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

func (u *UI) feedbackControls(c *mCanvas, x, y, w float64) float64 {
	s, top := u.s, y
	preview := func(kind int) {
		if u.previewEffect != nil {
			u.previewEffect(kind, true)
		}
	}
	for i, name := range eventNames {
		key := "cue" + itoa(i)
		r := u.ui.field(c, key, x, y, w-88*s, name, 174*s)
		u.dropdownField(c, &u.feedbackGlass[i], key, r, instruments[i], clampI(u.set.Sounds[i], 0, len(instruments[i])-1), true, "Choose a sound. Off keeps this event silent.", func(p int) {
			u.set.Sounds[i] = p
			u.changed = true
			u.save()
			if p != 0 {
				preview(i + 1)
			}
		})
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
	if u.set.ShowSave {
		u.dropdownField(c, &u.feedbackGlass[3], "alerts:position", u.ui.field(c, "position", x, y, w, "Screen position", 174*s), positions, clampI(u.set.SavePosition, 0, 5), true, "The notification slides in from the selected edge.", func(p int) { u.set.SavePosition = p; u.save(); preview(1) })
		y += 44 * s
	}
	return y - top
}

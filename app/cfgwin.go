package main

// The config window: Blur configs edited inside Clipper. Edit config opens a floating glass window in the middle of
// the app (it rises from 92% size with a little overshoot while the app dims behind it). Every Blur setting is a row;
// a row opens a wheel of every value the setting takes, scrolled like an iOS picker - endless (it wraps round), the
// mouse wheel moves one value a notch, a drag flings it with momentum and it settles on a value. Every change is
// written to the config file at once (the same Blur-format files as before, so Blur itself can still read them).
// With a clip open, Preview blur grows the window into two panes: the settings on the left, a 3 or 5 second blurred
// preview on the right that renders again by itself a moment after a setting changes. The window moves by its
// title, resizes from any edge or corner, and goes full size from its button (or a double click on the title).

import (
	"bytes"
	"math"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

// ---- the config file: Blur's own format ("- section", then "key: value" lines), kept line for line

type cfgFile struct {
	path  string
	lines []string
	crlf  bool
	mod   time.Time
	dirty bool
}

func blurCfgPath(i int) string {
	d := os.Getenv("APPDATA")
	if d == "" {
		d, _ = os.UserConfigDir()
	}
	name := "blur-config.cfg"
	if i > 1 {
		name = "blur-config-" + itoa(i) + ".cfg"
	}
	return filepath.Join(d, "Clipper", name)
}

// (the engine writes these when it starts, for this PC's GPU; this is only for a file that isn't there yet)
const defaultBlurCfgText = "- blur\nblur: true\nblur amount: 1\nblur output fps: 60\nblur weighting: gaussian_sym\n\n" +
	"- interpolation\ninterpolate: true\ninterpolated fps: 1920\n\n" +
	"- rendering\nquality: 0\npreview: false\ndetailed filenames: true\n\n" +
	"- timescale\ninput timescale: 1\noutput timescale: 1\nadjust timescaled audio pitch: false\n\n" +
	"- filters\nbrightness: 1\nsaturation: 1\ncontrast: 1\n\n" +
	"- advanced rendering\ngpu: true\ngpu type (nvidia/amd/intel): nvidia\ndeduplicate: false\n" +
	"custom ffmpeg filters: -c:v hevc_nvenc -preset slow -rc cbr -b:v 300M -maxrate 300M -bufsize 300M -c:a copy\n\n" +
	"- advanced blur\nblur weighting gaussian std dev: 2\nblur weighting triangle reverse: false\nblur weighting bound: [0,2]\n\n" +
	"- advanced interpolation\ninterpolation program (svp/rife/rife-ncnn): svp\ninterpolation speed: faster\ninterpolation tuning: weak\ninterpolation algorithm: 13\n"

func loadCfgFile(i int) *cfgFile {
	p := blurCfgPath(i)
	b, err := os.ReadFile(p)
	if err != nil {
		b = []byte(defaultBlurCfgText)
		os.MkdirAll(filepath.Dir(p), 0o755)
		os.WriteFile(p, b, 0o644)
	}
	f := &cfgFile{path: p}
	t := string(b)
	f.crlf = strings.Contains(t, "\r\n")
	t = strings.ReplaceAll(t, "\r\n", "\n")
	f.lines = strings.Split(t, "\n")
	if st, err := os.Stat(p); err == nil {
		f.mod = st.ModTime()
	}
	return f
}

// cfgKeyOf: a line's key (lower case) and where its colon is (-1: not a setting)
func cfgKeyOf(l string) (string, int) {
	t := strings.TrimSpace(l)
	if t == "" || t[0] == '-' || t[0] == '#' || t[0] == '[' {
		return "", -1
	}
	c := strings.Index(l, ":")
	if c < 0 {
		return "", -1
	}
	return strings.ToLower(strings.TrimSpace(l[:c])), c
}

func (f *cfgFile) get(key string) (string, bool) {
	for _, l := range f.lines {
		if k, c := cfgKeyOf(l); c >= 0 && k == key {
			return strings.TrimSpace(l[c+1:]), true
		}
	}
	return "", false
}

// set: the value in place (the key keeps its spelling); a setting the file doesn't have goes under its section
func (f *cfgFile) set(key, sec, val string) {
	for i, l := range f.lines {
		if k, c := cfgKeyOf(l); c >= 0 && k == key {
			if strings.TrimSpace(l[c+1:]) == val {
				return
			}
			f.lines[i] = l[:c+1] + " " + val
			f.dirty = true
			return
		}
	}
	hdr := "- " + sec
	at := -1
	for i, l := range f.lines {
		if strings.EqualFold(strings.TrimSpace(l), hdr) {
			at = i
			break
		}
	}
	if at < 0 {
		for len(f.lines) > 0 && strings.TrimSpace(f.lines[len(f.lines)-1]) == "" {
			f.lines = f.lines[:len(f.lines)-1]
		}
		f.lines = append(f.lines, "", hdr, key+": "+val, "")
	} else {
		j := at + 1
		for j < len(f.lines) && strings.TrimSpace(f.lines[j]) != "" && !strings.HasPrefix(strings.TrimSpace(f.lines[j]), "-") {
			j++
		}
		f.lines = append(f.lines[:j], append([]string{key + ": " + val}, f.lines[j:]...)...)
	}
	f.dirty = true
}

func (f *cfgFile) save() {
	if !f.dirty {
		return
	}
	t := strings.Join(f.lines, "\n")
	if f.crlf {
		t = strings.ReplaceAll(t, "\n", "\r\n")
	}
	tmp := f.path + ".tmp"
	if os.WriteFile(tmp, []byte(t), 0o644) == nil {
		if os.Rename(tmp, f.path) != nil { // (the engine reading it this instant): written in place instead
			os.WriteFile(f.path, []byte(t), 0o644)
			os.Remove(tmp)
		}
	}
	f.dirty = false
	keepSoon()
	if st, err := os.Stat(f.path); err == nil {
		f.mod = st.ModTime()
	}
}

// ---- the settings and every value each one takes

type cfgDef struct {
	key, sec, label, tip string
	vals                 []string
	names                map[string]string // what a value is shown as (when it isn't itself)
	def                  string
	num                  bool
	kind                 int // 0 a list, 1 on/off
}

func cfgNums(lo, hi, step float64) []string {
	dec := 0
	for p := step; p < .999 && dec < 4; p *= 10 {
		dec++
	}
	n := int(math.Round((hi - lo) / step))
	out := make([]string, 0, n+1)
	for i := 0; i <= n; i++ {
		out = append(out, cfgFmtNum(lo+float64(i)*step, dec))
	}
	return out
}

func cfgFmtNum(v float64, dec int) string {
	s := strconv.FormatFloat(v, 'f', dec, 64)
	if strings.Contains(s, ".") {
		s = strings.TrimRight(strings.TrimRight(s, "0"), ".")
	}
	if s == "-0" {
		s = "0"
	}
	return s
}

var cfgBoolNames = map[string]string{"true": "On", "false": "Off"}

var cfgDefs = func() []cfgDef {
	b := func(key, sec, label, def, tip string) cfgDef {
		return cfgDef{key: key, sec: sec, label: label, def: def, tip: tip, vals: []string{"true", "false"}, names: cfgBoolNames, kind: 1}
	}
	n := func(key, sec, label, def, tip string, vals []string) cfgDef {
		return cfgDef{key: key, sec: sec, label: label, def: def, tip: tip, vals: vals, num: true}
	}
	e := func(key, sec, label, def, tip string, vals []string, names map[string]string) cfgDef {
		return cfgDef{key: key, sec: sec, label: label, def: def, tip: tip, vals: vals, names: names}
	}
	// interpolated fps: a multiple of the clip's own rate, or a rate
	var ifps []string
	for m := 2; m <= 32; m++ {
		ifps = append(ifps, itoa(m)+"x")
	}
	for f := 60; f <= 3840; f += 60 {
		ifps = append(ifps, itoa(f))
	}
	ifpsNames := map[string]string{}
	for m := 2; m <= 32; m++ {
		ifpsNames[itoa(m)+"x"] = itoa(m) + "× the clip's fps"
	}
	// the encoder: each GPU's encoders at a range of bitrates, and x264 / x265 at a range of qualities
	var enc []string
	encNames := map[string]string{}
	addEnc := func(v, name string) { enc = append(enc, v); encNames[v] = name }
	rates := []int{50, 80, 100, 150, 200, 250, 300, 400, 500}
	for _, g := range []struct{ codec, name, tmpl string }{
		{"hevc_nvenc", "NVIDIA HEVC", "-c:v %e -preset slow -rc cbr -b:v %bM -maxrate %bM -bufsize %bM -c:a copy"},
		{"h264_nvenc", "NVIDIA H.264", "-c:v %e -preset slow -rc cbr -b:v %bM -maxrate %bM -bufsize %bM -c:a copy"},
		{"av1_nvenc", "NVIDIA AV1", "-c:v %e -preset slow -rc cbr -b:v %bM -maxrate %bM -bufsize %bM -c:a copy"},
		{"hevc_amf", "AMD HEVC", "-c:v %e -quality quality -rc cbr -b:v %bM -maxrate %bM -bufsize %bM -c:a copy"},
		{"h264_amf", "AMD H.264", "-c:v %e -quality quality -rc cbr -b:v %bM -maxrate %bM -bufsize %bM -c:a copy"},
		{"av1_amf", "AMD AV1", "-c:v %e -quality quality -rc cbr -b:v %bM -maxrate %bM -bufsize %bM -c:a copy"},
		{"hevc_qsv", "Intel HEVC", "-c:v %e -preset slow -b:v %bM -maxrate %bM -bufsize %bM -c:a copy"},
		{"h264_qsv", "Intel H.264", "-c:v %e -preset slow -b:v %bM -maxrate %bM -bufsize %bM -c:a copy"},
		{"av1_qsv", "Intel AV1", "-c:v %e -preset slow -b:v %bM -maxrate %bM -bufsize %bM -c:a copy"},
	} {
		for _, r := range rates {
			v := strings.ReplaceAll(strings.ReplaceAll(g.tmpl, "%e", g.codec), "%b", itoa(r))
			addEnc(v, g.name+" · "+itoa(r)+" Mb/s")
		}
	}
	for _, x := range []struct{ codec, name string }{{"libx264", "CPU H.264"}, {"libx265", "CPU HEVC"}} {
		for _, q := range []int{10, 12, 14, 16, 18, 20, 23} {
			addEnc("-c:v "+x.codec+" -preset slow -crf "+itoa(q)+" -c:a copy", x.name+" · quality "+itoa(q))
		}
	}
	return []cfgDef{
		b("blur", "blur", "Blur", "true", "Off: the clip is only interpolated, with no frames blended."),
		n("blur amount", "blur", "Blur amount", "1", "How much of each frame's time is blended: 1 is all of it (a 360° shutter), 0.5 half.", cfgNums(0, 5, .05)),
		n("blur output fps", "blur", "Output fps", "60", "The frame rate of the blurred video.", cfgNums(1, 480, 1)),
		e("blur weighting", "blur", "Weighting", "gaussian_sym", "How the blended frames are weighted.",
			[]string{"equal", "gaussian", "gaussian_sym", "gaussian_reverse", "pyramid", "pyramid_sym", "ascending", "descending", "vegas"},
			map[string]string{"equal": "Equal", "gaussian": "Gaussian", "gaussian_sym": "Gaussian (symmetric)", "gaussian_reverse": "Gaussian (reverse)",
				"pyramid": "Pyramid", "pyramid_sym": "Pyramid (symmetric)", "ascending": "Ascending", "descending": "Descending", "vegas": "Vegas"}),
		b("interpolate", "interpolation", "Interpolate", "true", "Make in-between frames first (smoother blur from fewer real frames)."),
		e("interpolated fps", "interpolation", "Interpolated fps", "1920", "The frame rate the clip is interpolated to before blending.", ifps, ifpsNames),
		n("quality", "rendering", "Quality", "16", "Lower is better quality and a bigger file (0 is the best).", cfgNums(0, 51, 1)),
		b("preview", "rendering", "Blur's preview window", "false", "Blur shows a preview while it renders (Clipper's own blender doesn't use it)."),
		b("detailed filenames", "rendering", "Detailed file names", "true", "The blur settings go into the exported file's name."),
		n("input timescale", "timescale", "Input timescale", "1", "The speed the clip was recorded at.", cfgNums(.05, 4, .05)),
		n("output timescale", "timescale", "Output timescale", "1", "The speed it's played at.", cfgNums(.05, 4, .05)),
		b("adjust timescaled audio pitch", "timescale", "Adjust audio pitch", "false", "The audio's pitch follows the speed."),
		n("brightness", "filters", "Brightness", "1", "", cfgNums(0, 3, .05)),
		n("saturation", "filters", "Saturation", "1", "", cfgNums(0, 3, .05)),
		n("contrast", "filters", "Contrast", "1", "", cfgNums(0, 3, .05)),
		b("gpu", "advanced rendering", "GPU", "true", "Render on the graphics card."),
		e("gpu type (nvidia/amd/intel)", "advanced rendering", "GPU type", "nvidia", "", []string{"nvidia", "amd", "intel"}, map[string]string{"nvidia": "NVIDIA", "amd": "AMD", "intel": "Intel"}),
		b("deduplicate", "advanced rendering", "Deduplicate", "false", "Drop repeated frames (a game that stuttered) before interpolating."),
		e("custom ffmpeg filters", "advanced rendering", "Encoder", "", "The encoder and its bitrate (Blur's custom ffmpeg filters).", enc, encNames),
		n("blur weighting gaussian std dev", "advanced blur", "Gaussian spread", "2", "The gaussian weighting's standard deviation.", cfgNums(.1, 5, .1)),
		n("blur weighting gaussian mean", "advanced blur", "Gaussian centre", "2", "The gaussian weighting's mean.", cfgNums(0, 4, .1)),
		b("blur weighting triangle reverse", "advanced blur", "Triangle reverse", "false", "Reverses the triangle weighting."),
		e("blur weighting bound", "advanced blur", "Weighting bound", "[0,2]", "Spreads the weights out.",
			[]string{"[0,1]", "[0,2]", "[0,3]", "[0,4]", "[-1,1]", "[-2,2]", "[-3,3]", "[-1,2]", "[-2,1]"}, nil),
		e("interpolation program (svp/rife/rife-ncnn)", "advanced interpolation", "Interpolation program", "svp", "Blur's interpolator (Clipper's blender uses its own).",
			[]string{"svp", "rife", "rife-ncnn"}, map[string]string{"svp": "SVP", "rife": "RIFE", "rife-ncnn": "RIFE (ncnn)"}),
		e("interpolation speed", "advanced interpolation", "Interpolation speed", "medium", "", []string{"default", "placebo", "medium", "fast", "faster"},
			map[string]string{"default": "Default", "placebo": "Placebo", "medium": "Medium", "fast": "Fast", "faster": "Faster"}),
		e("interpolation tuning", "advanced interpolation", "Interpolation tuning", "smooth", "", []string{"default", "film", "smooth", "animation", "weak"},
			map[string]string{"default": "Default", "film": "Film", "smooth": "Smooth", "animation": "Animation", "weak": "Weak"}),
		e("interpolation algorithm", "advanced interpolation", "Interpolation algorithm", "13", "", []string{"default", "1", "2", "11", "13", "21", "23"}, map[string]string{"default": "Default"}),
	}
}()

var cfgSecNames = map[string]string{"blur": "Blur", "interpolation": "Interpolation", "rendering": "Rendering", "timescale": "Timescale", "filters": "Filters",
	"advanced rendering": "Advanced rendering", "advanced blur": "Advanced blur", "advanced interpolation": "Advanced interpolation", "clipper": "Clipper"}

// the values a wheel shows: the setting's own list, with the file's value in it if it isn't one of them
func (d *cfgDef) valsWith(cur string) ([]string, int) {
	if d.kind == 1 {
		l := strings.ToLower(strings.TrimSpace(cur))
		if l == "1" || l == "yes" || l == "on" || l == "true" {
			return d.vals, 0
		}
		return d.vals, 1
	}
	if d.num {
		if v, err := strconv.ParseFloat(cur, 64); err == nil {
			for i, s := range d.vals {
				if w, _ := strconv.ParseFloat(s, 64); math.Abs(w-v) < 1e-9 {
					return d.vals, i
				}
			}
			out := make([]string, 0, len(d.vals)+1)
			at := -1
			for _, s := range d.vals {
				if w, _ := strconv.ParseFloat(s, 64); at < 0 && w > v {
					at = len(out)
					out = append(out, cur)
				}
				out = append(out, s)
			}
			if at < 0 {
				at = len(out)
				out = append(out, cur)
			}
			return out, at
		}
	}
	for i, s := range d.vals {
		if strings.EqualFold(s, cur) {
			return d.vals, i
		}
	}
	if cur == "" {
		return d.vals, 0
	}
	return append([]string{cur}, d.vals...), 0
}

func (d *cfgDef) name(v string) string {
	if n, ok := d.names[v]; ok {
		return n
	}
	if d.key == "custom ffmpeg filters" && v != "" {
		return "Custom: " + v
	}
	if v == "" {
		return "—"
	}
	return v
}

// ---- the wheel

type cfgWheel struct {
	pos, vel, target float64
	rate             float64
	drag             bool
	grabY, grabPos   float64
	downY            float64
	moved            float64
	smp              [][2]float64
	lastWheel        float64
	idx              int
	n                int
	vals             []string // the values, kept while it's in use (an odd value from the file stays in the list)
	ready            bool
	rowH             float64 // (0: cfgItemH)
}

const (
	cfgItemH = 34.0 // a wheel's row
	cfgStep  = .30  // radians between rows on the drum
	cfgRows  = 5.4  // how many rows tall a wheel is
)

func cfgMod(i, n int) int {
	if n <= 0 {
		return 0
	}
	i %= n
	if i < 0 {
		i += n
	}
	return i
}

// ---- the window

type cfgWin struct {
	rim                    []mPt
	rimScale, rimLens      float64
	sf                     []byte // cfgStandIn's picture at full size, tinted
	sfKey                  uint64
	dimU                   []byte // the page behind, darkened (cfgCompose)
	dimKey                 uint64
	pageGen                uint64
	dimDirty, presentDirty rect
	dimLR                  rect
	lastComposeOK          bool
	half                   []byte // what's behind at half size (dragging: cfgFrost)
	halfW, halfH           int
	halfGen                uint64
	frHalf                 bool
	open, closing          bool
	t0, ct0                float64
	file                   *cfgFile
	idx                    int // the config (0..2)
	switchT                float64
	sel                    string // the open row
	selT                   float64
	scrollTo               string
	wheels                 map[string]*cfgWheel
	preview                bool
	full                   bool
	cur, vel               rect // the box as drawn (it springs to where it should be)
	curOK                  bool
	lastW, lastH           int
	grabbing               string // "move" or the edges being resized ("rs:<flags>")
	grab                   rect
	gx, gy                 float64
	h                      *hasher
	hash                   uint64
	layer                  []byte
	layerHash              uint64
	layerBox               rect
	glass                  *glassPiece
	glassKey               string
	lastWrite              float64
	savedT                 float64
	checkT                 float64
	changeT                float64
	pending                bool // a setting changed with the preview open: it renders again once things are still
	sentPreview            float64
	vr                     rect // the preview's picture
	vrShow                 bool
	moving                 bool
	// drawing
	op, sc, dy          float64 // the entrance / exit now
	compose             bool    // composed over the kept page (opening, closing, moving, resizing)
	restart             bool
	composedOnce        bool
	under               []byte // the page under it, as last repainted
	base                []byte // the dimmed page and the glass, behind the window's own frame (cfgKeepBase)
	baseLR              rect
	baseOK              bool
	onBase              bool // painted on that now
	underOK             bool
	frozen, hadMarks    bool
	fLR, fList          rect
	fHash, fLHash       uint64
	hl                  *hasher // the list's look
	lhash               uint64
	listR               rect
	listLive            bool
	glow                listGlow // the highlight on the row under the pointer
	glowR, fGlow        rect
	fGlowA              float64
	part                int // 1: drawing the frame alone (the list is drawn on its own)
	frame, full1        []byte
	frameHash, fullHash uint64
	frameLR, fullLR     rect
	glassAvg            mCol
	liveNow, vidHas     bool
	underGen            uint64
	fr                  []float32 // the frost (small)
	frW, frH, frF       int
	frR                 rect
	frKey               uint64
	sb                  []float32 // the stand-in's blurred page
	sbW, sbH, sbF       int
	sbKey               uint64
	sbT                 float64
	frGlass             *glassPiece
	frT                 float64
	frBox               rect
	frPiece             []byte
	frPieceKey          uint64
	seekR               rect // the preview's own playback bar
	seekShow            bool
	seekHeld            bool
	seekT               float64
	seekSent            time.Time
	phPos, phT          float64
}

func (a *appUI) cfgw() *cfgWin {
	if a.cfg == nil {
		a.cfg = &cfgWin{wheels: map[string]*cfgWheel{}, savedT: -10, t0: -10}
	}
	return a.cfg
}

func (a *appUI) openConfig() {
	u := a.u
	w := a.cfgw()
	if w.open && !w.closing {
		return
	}
	k := a.ctl(IDC_CFGSEL)
	w.idx = clampI(k.S, 0, 2)
	w.file = loadCfgFile(w.idx + 1)
	w.wheels = map[string]*cfgWheel{}
	w.sel, w.glow = "", listGlow{}
	w.open, w.closing, w.t0 = true, false, u.t
	w.preview, w.full = false, false
	w.curOK = false
	w.glass, w.glassKey = nil, ""
	w.switchT = u.t
	u.closePopup()
	u.busy = true
	u.changed = true
}

func (a *appUI) closeConfig() {
	w := a.cfg
	if w == nil || !w.open || w.closing {
		return
	}
	if w.file != nil {
		w.file.save()
	}
	w.closing, w.ct0 = true, a.u.t
	if w.preview { // a preview still rendering is cancelled (it would start playing once done), one playing stops
		a.u.eng.Send("pvcancel")
		w.preview = false
	}
	a.u.busy = true
	a.u.changed = true
}

func (a *appUI) cfgOpen() bool    { return a.cfg != nil && a.cfg.open }
func (a *appUI) cfgPreview() bool { return a.cfg != nil && a.cfg.open && a.cfg.preview }

func (a *appUI) cfgSwitch(i int) {
	w := a.cfg
	if i == w.idx {
		return
	}
	w.file.save()
	w.idx = i
	w.file = loadCfgFile(i + 1)
	w.wheels = map[string]*cfgWheel{}
	w.switchT = a.u.t
	a.u.eng.Set(IDC_CFGSEL, strconv.Itoa(i))
	a.cfgChanged()
}

func (a *appUI) cfgChanged() {
	w := a.cfg
	w.changeT = a.u.t
	if w.preview {
		w.pending = true
	}
}

// where the window should be: its size for the mode (the user's, or a default), kept inside the app
func (w *cfgWin) target(u *UI) rect {
	s := u.s
	W, H := float64(u.W), float64(u.H)
	if w.full {
		// kept in from the edges by what the glass reads round itself (its rim's bend and the frost): reaching past the
		// window's edge, the glass had nothing real to bend and snapped to a smeared look as it settled
		m := math.Max(24*s, math.Ceil(14*s*1.15*u.gv.lensK+1.2*u.gv.blur*s*1.36+6*s))
		return rect{m, m, W - 2*m, H - 2*m}
	}
	var bw, bh float64
	if w.preview {
		bw, bh = u.set.CfgPW*s, u.set.CfgPH*s
		if bw <= 0 {
			bw = math.Min(1180*s, W-60*s)
		}
		if bh <= 0 {
			bh = math.Min(780*s, H-80*s)
		}
		bw, bh = math.Max(bw, 760*s), math.Max(bh, 460*s)
	} else {
		bw, bh = u.set.CfgW*s, u.set.CfgH*s
		if bw <= 0 {
			bw = 440 * s
		}
		if bh <= 0 {
			bh = math.Min(740*s, H-110*s)
		}
		bw, bh = math.Max(bw, 360*s), math.Max(bh, 380*s)
	}
	bw, bh = math.Min(bw, W-24*s), math.Min(bh, H-24*s)
	cx := W/2 + u.set.CfgX*s
	cy := H/2 + u.set.CfgY*s
	x := clampF(cx-bw/2, 12*s, math.Max(12*s, W-bw-12*s))
	y := clampF(cy-bh/2, 12*s, math.Max(12*s, H-bh-12*s))
	return rect{x, y, bw, bh}
}

// the box springs to its target (critically damped, at the display's rate); a drag puts it there at once
func (w *cfgWin) step(u *UI) bool {
	t := w.target(u)
	if !w.curOK || u.W != w.lastW || u.H != w.lastH || w.grabbing != "" {
		w.cur, w.vel, w.curOK = t, rect{}, true
		w.lastW, w.lastH = u.W, u.H
		return false
	}
	k := speedOf(u.set.Glass.Motion)
	if k <= .001 {
		w.cur, w.vel = t, rect{}
		return false
	}
	om := 15.0 / k
	n := max(1, int(math.Ceil(u.dt*om/.25)))
	dt := u.dt / float64(n)
	moving := false
	sp := func(p, v *float64, to float64) {
		for i := 0; i < n; i++ {
			acc := om*om*(to-*p) - 2*om**v
			*v += acc * dt
			*p += *v * dt
		}
		if math.Abs(to-*p) < .25 && math.Abs(*v) < 4 {
			*p, *v = to, 0
		} else {
			moving = true
		}
	}
	sp(&w.cur.x, &w.vel.x, t.x)
	sp(&w.cur.y, &w.vel.y, t.y)
	sp(&w.cur.w, &w.vel.w, t.w)
	sp(&w.cur.h, &w.vel.h, t.h)
	return moving
}

// How it's drawn. Settled, the window is part of the normal repaint: its frame (glass, body, title, foot, preview) is
// a cached layer, the list is drawn straight onto the window, so a wheel turning repaints only the list. While it
// opens, closes, moves, resizes or changes size, it's composed instead: the page under it (kept, without the window,
// from every repaint) dimmed, and the whole window as one layer on top - scaled and faded while it opens and closes,
// just moved while it's dragged (the layer doesn't change), so each of those frames is two copies.

func (w *cfgWin) box() rect {
	return rect{math.Round(w.cur.x), math.Round(w.cur.y), math.Round(w.cur.w), math.Round(w.cur.h)}
}

func (w *cfgWin) layerRect(b rect, s float64) rect {
	m := math.Ceil(34 * s)
	return rect{b.x - m, b.y - m, b.w + 2*m, b.h + 2*m}
}

func (a *appUI) cfgDim() float64 {
	if T.dark {
		return .40
	}
	return .18
}

// drawConfig: the window over everything (UI.drawOverlays calls it; layout pass and paint passes alike)
func (a *appUI) drawConfig(c *mCanvas) {
	u := a.u
	w := a.cfg
	if w == nil || !w.open {
		return
	}
	s := u.s
	if u.rec {
		k := math.Max(speedOf(u.set.Glass.Motion), 1e-6)
		if speedOf(u.set.Glass.Motion) <= .001 {
			k = 1e-6
		}
		if w.restart { // the first composed frame took a while (the layer, the glass): the animation starts from here
			w.restart = false
			if w.closing {
				w.ct0 = u.t
			} else {
				w.t0 = u.t
			}
		}
		w.op, w.sc, w.dy = 1, 1, 0
		anim := false
		if w.closing && (u.pfx != nil || u.wipe != nil) { // a page change: it's gone at once (the new page comes in undimmed)
			w.ct0 = -1e9
		}
		if w.closing {
			v := cubicBezier(.42, 0, 1, 1, (u.t-w.ct0)/(.18*k))
			w.op, w.sc, w.dy = 1-v, 1-.035*v, 6*s*v
			if u.t-w.ct0 >= .18*k { // (by the clock: the curve only gets within a hair of 1)
				w.open, w.compose, w.frozen = false, false, false
				u.redo = append(u.redo, w.fLR)
				u.changed = true
				return
			}
			anim = true
		} else {
			e := cubicBezier(.2, .9, .3, 1.15, (u.t-w.t0)/(.34*k))
			if u.t-w.t0 >= .34*k {
				e = 1
			}
			w.op, w.sc, w.dy = math.Min(1, e*1.25), .92+.08*e, 12*s*(1-e)
			anim = e < 1
		}
		w.moving = w.step(u)
		a.cfgInput()
		a.cfgTick()
		was := w.compose
		w.compose = anim || w.moving || w.grabbing != ""
		if w.compose {
			u.busy = true
		}
		if was && !w.compose { // back to the normal repaint: where it was and where it is get drawn again
			u.redo = append(u.redo, w.fLR, w.layerRect(w.box(), s))
		}
	}
	box := w.box()
	live := !w.closing && w.op > .98
	sa := a.cfgDim()
	if u.rec && !w.closing {
		top := 60 * s
		if w.full {
			top = 0
		}
		u.addHit("cfg:scrim", rect{0, top, float64(u.W), float64(u.H) - top}, false, "")
		u.addHit("cfg:box", box, false, "")
		if u.clicked == "cfg:scrim" && !w.full {
			a.closeConfig()
		}
	}
	// the edges resize it, the title moves it
	if u.rec && live && !w.full {
		e := 6 * s
		b := box
		for _, z := range []struct {
			f int
			r rect
		}{
			{1, rect{b.x - e, b.y + e, 2 * e, b.h - 2*e}}, {2, rect{b.x + b.w - e, b.y + e, 2 * e, b.h - 2*e}},
			{4, rect{b.x + e, b.y - e, b.w - 2*e, 2 * e}}, {8, rect{b.x + e, b.y + b.h - e, b.w - 2*e, 2 * e}},
			{5, rect{b.x - e, b.y - e, 3 * e, 3 * e}}, {6, rect{b.x + b.w - 2*e, b.y - e, 3 * e, 3 * e}},
			{9, rect{b.x - e, b.y + b.h - 2*e, 3 * e, 3 * e}}, {10, rect{b.x + b.w - 2*e, b.y + b.h - 2*e, 3 * e, 3 * e}},
		} {
			u.addHit("cfg:rs:"+itoa(z.f), z.r, false, "")
		}
	}
	lr := w.layerRect(box, s)
	// laid out: hits, the wheels and what the frame and the list look like (their hashes; the place isn't part of
	// them - the layer is the same wherever it is)
	if c.NoDraw {
		w.h, w.hl = newH(), newH()
		a.cfgBody(c, box, live)
		w.hash = w.h.f(box.w, box.h, b2f(T.dark), float64(u.staticGen)).h
		w.lhash = w.hl.f(w.listR.x-box.x, w.listR.y-box.y, w.listR.w, w.listR.h).h
		full := rect{0, 0, float64(u.W), float64(u.H)}
		if w.compose { // the window's own marks stay as they were (it's composed over the page meanwhile)
			if !w.frozen {
				w.frozen = true
				if !w.hadMarks {
					w.fLR, w.fHash, w.fList, w.fLHash = lr, w.hash, w.listMark(), w.lhash
					w.fGlow, w.fGlowA = w.glowR, w.glow.alpha
				}
			}
			u.mark("cfg:scrim", full, newH().f(sa).h)
			u.mark("cfg", w.fLR, w.fHash)
			u.mark("cfg:list", w.fList, w.fLHash)
			u.mark("cfg:glow", w.fGlow, newH().f(w.fGlowA).h)
		} else {
			w.frozen = false
			u.mark("cfg:scrim", full, newH().f(sa).h)
			u.mark("cfg", lr, newH().f(float64(w.hash), lr.x, lr.y).h)
			u.mark("cfg:list", w.listMark(), newH().f(float64(w.lhash), w.listR.x, w.listR.y).h)
			u.mark("cfg:glow", w.glowR, newH().f(w.glow.alpha).h) // (gliding repaints only the way it went, not the list)
			w.fGlow, w.fGlowA = w.glowR, w.glow.alpha
			w.fLR, w.fHash, w.fList, w.fLHash, w.hadMarks = lr, newH().f(float64(w.hash), lr.x, lr.y).h, w.listMark(), newH().f(float64(w.lhash), w.listR.x, w.listR.y).h, true
			if w.seekShow {
				ed := u.eng.st.Ed()
				_ = ed
			}
			if w.vrShow && w.vr.w > 8 && w.vr.h > 8 { // the preview's picture: a new frame repaints only it
				var seq uint32
				if f := u.eng.FrameOf(1, u.eng.st.Ed().ID, int(w.vr.w), int(w.vr.h)); f != nil {
					seq = f.Seq
				}
				u.mark("cfg:vid", w.vr, newH().f(float64(seq), w.vr.x, w.vr.y, w.vr.w, w.vr.h).h)
			}
		}
		return
	}
	if !w.onBase {
		// a repaint: keep the page as it is under the window, dim it, then (settled) the frame and the list
		a.cfgKeepUnder(c)
		if sa > .002 {
			dimRect(c, sa)
		}
		if w.compose {
			w.baseOK = false
			return // (composed on top of the page by cfgCompose)
		}
		a.cfgFrost(c, box, box, 1)
		a.cfgKeepBase(c, lr)
	}
	a.cfgFrameLayer(box, lr)
	q := glassPiece{int(lr.x), int(lr.y), int(lr.w), int(lr.h), w.frame}
	u.blitPiece(c, &q)
	a.cfgListArea(c)
	a.cfgSeekDraw(c)
	if w.vrShow && live {
		if f := u.eng.FrameOf(1, u.eng.st.Ed().ID, int(w.vr.w), int(w.vr.h)); f != nil && f.W > 0 && f.H > 0 {
			r := w.vr
			blitBGRA(c, f.Pix, f.W, f.H, int(r.x+(r.w-float64(f.W))/2), int(r.y+(r.h-float64(f.H))/2), roundedMask(r, 14*s))
		}
	}
}

// cfgKeepBase: what's behind the settled window's own frame and list, just painted. While nothing under it changes, the window alone is painted
// again on top of this (cfgOnBase): a wheel that turns and a list that's scrolled don't draw the page, the dimming and the glass each time
func (a *appUI) cfgKeepBase(c *mCanvas, lr rect) {
	u, w := a.u, a.cfg
	if n := u.W * u.H * 4; len(w.base) != n {
		w.base, w.baseOK = make([]byte, n), false
	}
	if w.baseLR != lr {
		w.baseLR, w.baseOK = lr, false
	}
	x0, y0, x1, y1 := max(c.clip[0], int(lr.x)), max(c.clip[1], int(lr.y)), min(c.clip[2], int(lr.x+lr.w)), min(c.clip[3], int(lr.y+lr.h))
	if x1 <= x0 {
		return
	}
	for y := y0; y < y1; y++ {
		copy(w.base[(y*u.W+x0)*4:(y*u.W+x1)*4], c.Pix[(y*u.W+x0)*4:(y*u.W+x1)*4])
	}
	if x0 <= max(0, int(lr.x)) && y0 <= max(0, int(lr.y)) && x1 >= min(u.W, int(lr.x+lr.w)) && y1 >= min(u.H, int(lr.y+lr.h)) {
		w.baseOK = true
	}
}

// cfgOnBase: r shows nothing but the window, and what's behind it is kept: put there, ready for the window to be painted on it
func (a *appUI) cfgOnBase(c *mCanvas, r rect) bool {
	u, w := a.u, a.cfg
	if w == nil || !w.open || w.compose || w.closing || !w.baseOK || len(w.base) != len(c.Pix) ||
		u.modal.animating || u.pop != nil || u.picker != nil || u.dialog != nil || u.toastT > 0 || u.tipDue() && u.tipText != "" ||
		r.x < w.baseLR.x || r.y < w.baseLR.y || r.x+r.w > w.baseLR.x+w.baseLR.w || r.y+r.h > w.baseLR.y+w.baseLR.h {
		return false
	}
	for y := int(r.y); y < int(r.y+r.h); y++ {
		o := (y*u.W + int(r.x)) * 4
		copy(c.Pix[o:o+int(r.w)*4], w.base[o:])
	}
	return true
}

func (w *cfgWin) listMark() rect {
	return rect{w.listR.x - 4, w.listR.y - 2, w.listR.w + 30, w.listR.h + 4}
}

// cfgKeepUnder: the page under the window, as just repainted (before the dim): what composing reads
func (a *appUI) cfgKeepUnder(c *mCanvas) {
	u := a.u
	w := a.cfg
	n := u.W * u.H * 4
	if len(w.under) != n {
		w.under = make([]byte, n)
		w.underOK = false
	}
	if c.clip[0] == 0 && c.clip[1] == 0 && c.clip[2] >= u.W && c.clip[3] >= u.H {
		w.underOK = true
	}
	x0, x1 := c.clip[0], c.clip[2]
	changed, pageChanged := false, false
	b := w.box() // (only a change behind the window, or near enough to show in its frost, counts)
	m := 60 * u.s
	cx0, cx1 := max(x0, int(b.x-m)), min(x1, int(b.x+b.w+m))
	cy0, cy1 := int(b.y-m), int(b.y+b.h+m)
	for y := c.clip[1]; y < c.clip[3]; y++ {
		o := (y*u.W + x0) * 4
		if !pageChanged && !bytes.Equal(w.under[o:o+(x1-x0)*4], c.Pix[o:o+(x1-x0)*4]) {
			pageChanged = true
		}
		if !changed && y >= cy0 && y < cy1 && cx1 > cx0 {
			oc := (y*u.W + cx0) * 4
			if !bytes.Equal(w.under[oc:oc+(cx1-cx0)*4], c.Pix[oc:oc+(cx1-cx0)*4]) {
				changed = true
			}
		}
		copy(w.under[o:o+(x1-x0)*4], c.Pix[o:o+(x1-x0)*4])
	}
	if pageChanged {
		w.pageGen++
		w.dimDirty = w.dimDirty.union(rect{float64(x0), float64(c.clip[1]), float64(x1 - x0), float64(c.clip[3] - c.clip[1])})
	}
	if changed { // (the frost is worked out again only when what's under the window really changed)
		w.underGen++
	}
}

// cfgFrost: the window's glass - the same liquid glass as the menus (drawGlass, floating: frost, refraction at the rim,
// the light), made from the page under it as last repainted. Made again whenever that page changes behind it or the
// window moves (while it moves or changes size, at most every other frame: in between the last one is moved along).
func (a *appUI) cfgFrost(dst *mCanvas, box, at rect, alpha float64) {
	u := a.u
	w := a.cfg
	s := u.s
	if !w.underOK || box.w < 8 || box.h < 8 || alpha <= .003 {
		return
	}
	bx, by := math.Floor(box.x), math.Floor(box.y)
	bw, bh := math.Round(box.w), math.Round(box.h)
	key := newH().f(bx, by, bw, bh, float64(w.underGen), float64(u.staticGen), float64(u.W), float64(u.H)).s(T.key).h
	// During resize the moving rim samples a screen-aligned backdrop.
	sizing := w.frGlass != nil && (w.frBox.w != bw || w.frBox.h != bh) && (w.moving && w.grabbing != "cfg:hdr" || w.grabbing != "" && w.grabbing != "cfg:hdr")
	// dragged by its title: the glass made at half size from a half-size copy of what's behind (a quarter of the work, every
	// frame), laid on twice as big; the full glass again once it's let go
	// (off: the half-size glass looked low quality while dragging - the full glass is made for every position instead)
	dragging := halfGlassDrag && w.grabbing == "cfg:hdr" && !sizing
	if dragging && key != w.frKey {
		if len(w.half) == 0 || w.halfGen != w.pageGen || w.halfW != u.W/2 || w.halfH != u.H/2 {
			w.halfW, w.halfH, w.halfGen = u.W/2, u.H/2, w.pageGen
			w.half = halfDown(w.under, u.W, u.H, w.half)
		}
		full := [4]int{0, 0, w.halfW, w.halfH}
		uc := &mCanvas{W: w.halfW, H: w.halfH, Pix: w.half, Alpha: 1, clip: full, base: full}
		oldPC, oldDY, oldS := u.paintClip, u.glassDY, u.s
		u.paintClip, u.glassDY, u.s = full, 0, s/2
		gp := u.glassPieceFor(uc, math.Floor(bx/2), math.Floor(by/2), math.Round(bw/2), math.Round(bh/2), 11*s, u.floatTint())
		u.paintClip, u.glassDY, u.s = oldPC, oldDY, oldS
		if gp != nil {
			w.frGlass, w.frKey, w.frT, w.frHalf = gp, key, u.t, true
			w.frBox = rect{bx, by, bw, bh}
		}
	}
	if key != w.frKey && !sizing && !dragging {
		full := [4]int{0, 0, u.W, u.H}
		uc := &mCanvas{W: u.W, H: u.H, Pix: w.under, Alpha: 1, clip: full, base: full}
		oldPC, oldDY := u.paintClip, u.glassDY
		u.paintClip, u.glassDY = full, 0
		u.reuseGlass = w.frGlass
		gp := u.glassPieceFor(uc, bx, by, bw, bh, 22*s, u.floatTint())
		u.reuseGlass = nil
		u.paintClip, u.glassDY = oldPC, oldDY
		if gp != nil {
			w.frGlass, w.frHalf = gp, false
			w.frKey, w.frT = key, u.t
			w.frBox = rect{bx, by, bw, bh}
		}
	}
	g := w.frGlass
	if g == nil {
		return
	}
	old := dst.Alpha
	dst.Alpha = old * alpha
	ax, ay, aw, ah := math.Floor(at.x), math.Floor(at.y), math.Round(at.w), math.Round(at.h)
	if w.frHalf && w.frBox.w == aw && w.frBox.h == ah { // the half-size glass (dragging), twice as big
		// laid on at the even pixel its half-size samples came from: what's behind stays locked to the screen while the window
		// moves (at an odd x or y it shifted with the window for one pixel, then jumped back: the jitter behind the glass)
		blitScaledFast(dst, g, 2*math.Floor(ax/2), 2*math.Floor(ay/2), 2*math.Round(bw/2), 2*math.Round(bh/2), dst.Alpha)
	} else if w.frBox.w == aw && w.frBox.h == ah { // the same size: laid on where the window is
		q := *g
		q.x0, q.y0 = int(ax), int(ay)
		u.blitPiece(dst, &q)
	} else if sizing { // changing size: refract a cached backdrop along the moving rim.
		a.cfgStandIn(dst, at)
	} else { // opening / closing: the glass, scaled with the window
		blitScaledFast(dst, g, at.x, at.y, at.w, at.h, dst.Alpha)
	}
	dst.Alpha = old
}

// cfgDrawFrame: shadow, glass, body and rim of the window at box (into a layer)
func (a *appUI) cfgDrawFrame(lc *mCanvas, box rect) {
	a.cfgShadow(lc, box)
	a.cfgBodyFill(lc, box)
}

func (a *appUI) cfgShadow(c *mCanvas, box rect) {
	u := a.u
	s := u.s
	rad := 22 * s
	x, y, bw, bh := box.x, box.y, box.w, box.h
	for _, g := range [][2]float64{{12, .025}, {9, .035}, {6, .05}, {3, .07}} { // (the menus' shadow, a little wider)
		gr := g[0] * s
		rrFill(c, x-gr, y-gr+8*s, bw+2*gr, bh+2*gr, rad+gr, withA(T.shadow, clampF(g[1]*T.shadowK, 0, 1)), nil, gr+rad)
	}
}

func (a *appUI) cfgBodyFill(lc *mCanvas, box rect) {
	u := a.u
	s := u.s
	rad := 22 * s
	x, y, bw, bh := box.x, box.y, box.w, box.h
	if lc.OX != 0 || lc.OY != 0 { // in a layer: the shadow stays outside (the glass under the window shows clear)
		rrCut(lc, x, y, bw, bh, rad, rad+40*s)
	}
	// the light from the top, as the menus have it (the glass itself is laid under this: cfgFrost)
	top := bh * .44
	hl := .10 * u.gv.hl
	rrFill(lc, x, y, bw, top, math.Min(rad, top/2), mCol{}, func(yc float64) mCol {
		return withA(c8(255, 255, 255, 255), hl*clampF(1-(yc-y)/top, 0, 1))
	}, 0)
}

func (w *cfgWin) glassKeyFor(u *UI, box rect) string {
	return ftoa(box.x) + "|" + ftoa(box.y) + "|" + ftoa(box.w) + "|" + ftoa(box.h) + "|" + itoa(int(u.staticGen)) + "|" + T.key
}

func layerCanvas(buf *[]byte, lr rect) *mCanvas {
	LW, LH := int(lr.w), int(lr.h)
	if cap(*buf) < LW*LH*4 {
		*buf = make([]byte, LW*LH*4)
	}
	*buf = (*buf)[:LW*LH*4]
	clear(*buf)
	lc := &mCanvas{W: LW, H: LH, Pix: *buf, Alpha: 1, OX: int(lr.x), OY: int(lr.y)}
	lc.clip = [4]int{int(lr.x), int(lr.y), int(lr.x) + LW, int(lr.y) + LH}
	lc.base = lc.clip
	return lc
}

// cfgFrameLayer: the frame without the list (the settled window), redrawn only when it changed
func (a *appUI) cfgFrameLayer(box, lr rect) {
	w := a.cfg
	if w.frameHash == w.hash && w.frameLR == lr && len(w.frame) == int(lr.w*lr.h*4) {
		return
	}
	lc := layerCanvas(&w.frame, lr)
	a.cfgDrawFrame(lc, box)
	w.part = 1
	a.cfgBody(lc, box, !w.closing && w.op > .98)
	w.part = 0
	w.frameHash, w.frameLR = w.hash, lr
}

// cfgFullLayer: the whole window in one layer (composing), redrawn only when it changed; moving it costs nothing
func (a *appUI) cfgFullLayer(box, lr rect) {
	w := a.cfg
	h := newH().f(float64(w.hash), float64(w.lhash), box.w, box.h, w.glow.y, w.glow.alpha).h
	if w.fullHash == h && len(w.full1) == int(lr.w*lr.h*4) {
		if w.fullLR != lr { // only moved: the layer is the same
			w.fullLR = lr
		}
		return
	}
	lc := layerCanvas(&w.full1, lr)
	a.cfgDrawFrame(lc, box)
	a.cfgBody(lc, box, !w.closing && w.op > .98)
	w.fullHash, w.fullLR = h, lr
	if !w.composedOnce {
		w.composedOnce = true
		w.restart = true
	}
}

// cfgComposing / cfgCompose: called by UI.frame - the window over the kept page, straight into the shown frame
func (a *appUI) cfgComposing() bool {
	w := a.cfg
	return w != nil && w.open && w.compose && w.underOK
}

func (a *appUI) cfgCompose(win *mCanvas) (region rect) {
	u := a.u
	w := a.cfg
	s := u.s
	box := w.box()
	lr := w.layerRect(box, s)
	if w.moving && w.grabbing == "" && math.Abs(w.sc-1) < .002 && w.op > .999 {
		// growing to (or shrinking from) the preview's size on its own: the window as it will be is drawn once, at its final
		// size, and each frame only shows as much of it as the box has reached (laying out and drawing the whole body again
		// every frame of the animation made it stutter)
		t := w.target(u)
		tb := rect{math.Round(t.x), math.Round(t.y), math.Round(t.w), math.Round(t.h)}
		tlr := w.layerRect(tb, s)
		a.cfgFullLayer(tb, tlr)
		w.lastComposeOK = false
		copy(win.Pix, a.cfgDimmed(a.cfgDim()))
		win.resetClip()
		a.cfgShadow(win, box)
		a.cfgFrost(win, box, box, 1)
		q := glassPiece{int(tlr.x + box.x - tb.x), int(tlr.y + box.y - tb.y), int(tlr.w), int(tlr.h), w.full1}
		oc := win.clip
		win.setClip(math.Max(box.x, float64(oc[0])), math.Max(box.y, float64(oc[1])), math.Min(box.x+box.w, float64(oc[2])), math.Min(box.y+box.h, float64(oc[3])))
		u.blitPiece(win, &q)
		win.clip = oc
		return
	}
	if w.moving && w.grabbing != "cfg:hdr" && math.Abs(w.sc-1) < .002 && w.op > .999 {
		// changing size: every frame is new, so it's drawn straight onto the window (no layer to clear and copy)
		w.lastComposeOK = false
		copy(win.Pix, a.cfgDimmed(a.cfgDim()))
		win.resetClip()
		a.cfgShadow(win, box)
		a.cfgFrost(win, box, box, 1)
		a.cfgBodyFill(win, box)
		a.cfgBody(win, box, !w.closing)
		a.cfgSeekDraw(win)
		w.fullHash = 0
		return
	}
	oldHash := w.fullHash
	a.cfgFullLayer(box, lr)
	// the darkened page behind: made once and kept (it doesn't change while the window moves); dragged, only where the
	// window was and is now is put back - the rest of the frame is already right
	a.cfgDimmed(a.cfgDim() * w.op)
	pad := 40 * s
	cur := rect{lr.x - pad, lr.y - pad + math.Min(0, w.dy), lr.w + 2*pad, lr.h + 2*pad + math.Abs(w.dy)}
	if prev := w.dimLR; u.cfgComp && w.grabbing == "cfg:hdr" && prev.w > 0 && w.lastComposeOK && math.Abs(w.sc-1) < .002 && w.op == 1 {
		// A held title bar can receive many events at the same physical pixel.
		if w.presentDirty.w == 0 && prev == cur && oldHash == w.fullHash && !w.seekShow && !w.vrShow && w.dy == 0 && w.sc == 1 && !w.moving {
			return rect{w: -1}
		}
		// Restore overlapping pixels once, and present only the area affected.
		prev = prev.union(w.presentDirty)
		x0, y0 := max(0, int(min(prev.x, cur.x))), max(0, int(min(prev.y, cur.y)))
		x1, y1 := min(u.W, int(math.Ceil(max(prev.x+prev.w, cur.x+cur.w)))), min(u.H, int(math.Ceil(max(prev.y+prev.h, cur.y+cur.h))))
		if x1 > x0 && y1 > y0 {
			region = rect{float64(x0), float64(y0), float64(x1 - x0), float64(y1 - y0)}
			for y := y0; y < y1; y++ {
				o := (y*u.W + x0) * 4
				end := o + (x1-x0)*4
				copy(win.Pix[o:end], w.dimU[o:end])
			}
		} else {
			copy(win.Pix, w.dimU)
		}
	} else {
		copy(win.Pix, w.dimU)
	}
	w.dimLR, w.lastComposeOK = cur, true
	win.resetClip()
	sb := rect{box.x + box.w/2 - box.w*w.sc/2, box.y + box.h/2 - box.h*w.sc/2 + w.dy, box.w * w.sc, box.h * w.sc}
	a.cfgFrost(win, box, sb, w.op)
	q := glassPiece{int(lr.x), int(lr.y), int(lr.w), int(lr.h), w.full1}
	if math.Abs(w.sc-1) < .002 {
		q.y0 += int(math.Round(w.dy))
		old := win.Alpha
		win.Alpha = w.op
		u.blitPiece(win, &q)
		win.Alpha = old
		if w.op > .98 {
			a.cfgSeekDraw(win)
		}
	} else {
		cx, cy := lr.x+lr.w/2, lr.y+lr.h/2+w.dy
		blitScaledFast(win, &q, cx-lr.w*w.sc/2, cy-lr.h*w.sc/2, lr.w*w.sc, lr.h*w.sc, w.op)
	}
	if w.vrShow && w.op > .98 && math.Abs(w.sc-1) < .002 && !w.moving && w.grabbing == "cfg:hdr" { // the preview keeps playing while it's dragged
		if f := u.eng.FrameOf(1, u.eng.st.Ed().ID, int(w.vr.w), int(w.vr.h)); f != nil && f.W > 0 && f.H > 0 {
			r := w.vr
			win.resetClip()
			blitBGRA(win, f.Pix, f.W, f.H, int(r.x+(r.w-float64(f.W))/2), int(r.y+(r.h-float64(f.H))/2), roundedMask(r, 14*s))
		}
	}
	return
}

// cfgDimmed: the page behind, darkened by dim - made once per change and kept (copying it is far cheaper than darkening)
func (a *appUI) cfgDimmed(dim float64) []byte {
	u, w := a.u, a.cfg
	w.presentDirty = rect{}
	dk := newH().f(dim, float64(u.W), float64(u.H)).h
	if dk != w.dimKey || len(w.dimU) != len(w.under) {
		if cap(w.dimU) < len(w.under) {
			w.dimU = make([]byte, len(w.under))
		}
		w.dimU = w.dimU[:len(w.under)]
		dimCopy(w.dimU, w.under, u.W, u.H, dim)
		w.dimKey = dk
		w.dimLR = rect{}
	} else if r := w.dimDirty; r.w > 0 {
		w.presentDirty = r
		for y := int(r.y); y < int(r.y+r.h); y++ {
			start := (y*u.W + int(r.x)) * 4
			end := start + int(r.w)*4
			dimSpan(w.dimU[start:end], w.under[start:end], dim)
		}
	}
	w.dimDirty = rect{}
	return w.dimU
}

// dimCopy: dst = src darkened by a
func dimCopy(dst, src []byte, W, H int, a float64) {
	parallelRows(0, H, func(y0, y1 int) { dimSpan(dst[y0*W*4:y1*W*4], src[y0*W*4:y1*W*4], a) })
}
func dimSpan(d, sp []byte, a float64) {
	k := uint32(clampF(1-a, 0, 1)*256 + .5)
	if k >= 256 {
		copy(d, sp)
		return
	}
	dimRow(px488(d, 0, len(d)/4), px488(sp, 0, len(d)/4), k)
}

// blitScaledFast: a premultiplied piece drawn into (x, y, w, h), bilinear in fixed point, faded by ga, over the cores
func blitScaledFast(c *mCanvas, p *glassPiece, x, y, w, h, ga float64) {
	X0, Y0 := max(int(math.Floor(x)), c.clip[0]), max(int(math.Floor(y)), c.clip[1])
	X1, Y1 := min(int(math.Ceil(x+w)), c.clip[2]), min(int(math.Ceil(y+h)), c.clip[3])
	if X1 <= X0 || Y1 <= Y0 || p.w < 2 || p.h < 2 {
		return
	}
	sx, sy := float64(p.w)/w, float64(p.h)/h
	n := X1 - X0
	xs, wt := make([]int32, n), make([][8]uint16, n) // per column: its source column and the weights (8 bits) of that and the next
	for i := range xs {
		fx := clampF((float64(X0+i)+.5-x)*sx-.5, 0, float64(p.w-1)-1e-6)
		t := uint16((fx - math.Floor(fx)) * 256)
		xs[i], wt[i] = int32(fx), [8]uint16{256 - t, 256 - t, 256 - t, 256 - t, t, t, t, t}
	}
	g := uint32(clampF(ga, 0, 1)*256 + .5)
	rows := func(ya, yb int) {
		row := make([]uint32, n)
		for Y := ya; Y < yb; Y++ {
			fy := clampF((float64(Y)+.5-y)*sy-.5, 0, float64(p.h-1)-1e-6)
			y0 := int(fy)
			scaleRow(row, px488(p.px, y0*p.w*4, p.w), px488(p.px, min(y0+1, p.h-1)*p.w*4, p.w), xs, wt, int((fy-math.Floor(fy))*256))
			overRow(px488(c.Pix, ((Y-c.OY)*c.W+X0-c.OX)*4, n), row, g)
		}
	}
	if n*(Y1-Y0) > 100000 {
		parallelRows(Y0, Y1, rows)
	} else {
		rows(Y0, Y1)
	}
}

// cfgInput: moving and resizing (layout pass)
func (a *appUI) cfgInput() {
	u := a.u
	w := a.cfg
	s := u.s
	u.overlayGrab = w.grabbing != "" && u.down
	if u.ev == nil || w.closing {
		return
	}
	if u.ev.k == evDown && (u.act == "cfg:hdr" || strings.HasPrefix(u.act, "cfg:rs:")) && !w.full {
		w.grabbing, w.grab, w.gx, w.gy = u.act, w.cur, u.mx, u.my
	}
	if w.grabbing != "" && u.ev.k == evMove && u.down {
		dx, dy := u.mx-w.gx, u.my-w.gy
		b := w.grab
		W, H := float64(u.W), float64(u.H)
		if w.grabbing == "cfg:hdr" {
			b.x = clampF(b.x+dx, 12*s-b.w*.5, W-b.w*.5-12*s)
			b.y = clampF(b.y+dy, 8*s, H-60*s)
		} else {
			fl, _ := strconv.Atoi(strings.TrimPrefix(w.grabbing, "cfg:rs:"))
			mw, mh := 360*s, 380*s
			if w.preview {
				mw, mh = 760*s, 460*s
			}
			if fl&1 != 0 {
				nx := clampF(b.x+dx, 12*s, b.x+b.w-mw)
				b.w += b.x - nx
				b.x = nx
			}
			if fl&2 != 0 {
				b.w = clampF(b.w+dx, mw, W-12*s-b.x)
			}
			if fl&4 != 0 {
				ny := clampF(b.y+dy, 12*s, b.y+b.h-mh)
				b.h += b.y - ny
				b.y = ny
			}
			if fl&8 != 0 {
				b.h = clampF(b.h+dy, mh, H-12*s-b.y)
			}
			if w.preview {
				u.set.CfgPW, u.set.CfgPH = b.w/s, b.h/s
			} else {
				u.set.CfgW, u.set.CfgH = b.w/s, b.h/s
			}
		}
		u.set.CfgX, u.set.CfgY = (b.x+b.w/2-W/2)/s, (b.y+b.h/2-H/2)/s
		w.cur = w.target(u)
	}
	if w.grabbing != "" && !u.down {
		w.grabbing = ""
		u.save()
	}
	if u.dbl == "cfg:hdr" {
		w.full = !w.full
		w.grabbing = ""
	}
}

// cfgTick: writing the file, noticing edits made elsewhere, rendering the preview again (layout pass)
func (a *appUI) cfgTick() {
	u := a.u
	w := a.cfg
	if w.file == nil {
		return
	}
	if w.file.dirty && (u.t-w.changeT > .3 || u.t-w.lastWrite > 3) { // (once it stands still: a file's written between two frames of a turning wheel otherwise)
		w.file.save()
		w.lastWrite, w.savedT = u.t, u.t
	}
	if w.file.dirty {
		u.busy = true
	}
	if u.t-w.savedT < 2 {
		u.busy = true
	}
	// another app (or Notepad) changed the file: read it again
	if u.t-w.checkT > 1 && !w.file.dirty {
		w.checkT = u.t
		if st, err := os.Stat(w.file.path); err == nil && !st.ModTime().Equal(w.file.mod) {
			w.file = loadCfgFile(w.idx + 1)
			for _, wh := range w.wheels {
				if !wh.drag {
					wh.ready = false
				}
			}
		}
	}
	// the engine switched configs (the Clips page's list): follow it
	if k := a.ctl(IDC_CFGSEL); k.S >= 0 && k.S <= 2 && k.S != w.idx && u.t-w.switchT > 1.5 {
		w.file.save()
		w.idx = k.S
		w.file = loadCfgFile(w.idx + 1)
		w.wheels = map[string]*cfgWheel{}
	}
	ed := u.eng.st.Ed()
	if w.preview && ed.A != 1 {
		w.preview = false
	}
	if w.pending && w.preview && !w.file.dirty && u.t-w.changeT > .6 && ed.Rend == 0 && u.t-w.sentPreview > .3 {
		a.cfgRender()
	}
	if w.pending {
		u.busy = true
	}
}

func (a *appUI) cfgRender() {
	u := a.u
	w := a.cfg
	w.file.save()
	l := u.set.CfgPvLen
	if l <= 0 {
		l = 3
	}
	u.eng.Send("preview", fmtF(l, 1), "solo")
	w.pending = false
	w.sentPreview = u.t
}

func (a *appUI) cfgKey(e event) bool {
	w := a.cfg
	if w == nil || !w.open || w.closing {
		return false
	}
	switch e.vk {
	case 0x1B: // Escape: out of full size, then shut
		if w.full {
			w.full = false
		} else {
			a.closeConfig()
		}
	case 0x26, 0x28: // up / down: the open wheel moves one value
		if wh := w.wheels[w.sel]; wh != nil && w.sel != "" {
			d := 1.0
			if e.vk == 0x26 {
				d = -1
			}
			wh.target = math.Round(wh.target) + d
			wh.rate = 22
		}
	case 0x0D: // Enter: closes the open wheel
		w.sel = ""
	case 0x7A: // F11: full size
		w.full = !w.full
	case 0x20: // Space: the page plays / pauses the preview
		return false
	default:
		return true // the page underneath doesn't get keys while it's open
	}
	a.u.changed = true
	a.u.busy = true
	return true
}

// cfgWheelInput: the mouse wheel over a wheel (true: it was one)
func (a *appUI) cfgWheelInput(id string, d float64) bool {
	if id == homeRateID { // (Home's recording rate)
		a.rate.wh.turn(a.u, d)
		return true
	}
	w := a.cfg
	if w == nil || !w.open {
		return false
	}
	if id == "cfg:scrim" || id == "cfg:box" { // nothing under the window scrolls
		return true
	}
	if !strings.HasPrefix(id, "cfgw:") {
		return false
	}
	wh := w.wheels[id[5:]]
	if wh == nil {
		return false
	}
	wh.turn(a.u, d)
	return true
}

// cfgDown: a press while it's open; outside it (the title bar, the page's header) it shuts
func (a *appUI) cfgDown(id string) {
	w := a.cfg
	if w == nil || !w.open || w.closing {
		return
	}
	if !strings.HasPrefix(id, "cfg") && !strings.HasPrefix(id, "scroll:cfg") {
		a.closeConfig()
	}
}

// ---- the contents (box: the window). Laid out in the layout pass (c.NoDraw: hits, wheels, the hash) and drawn
// into the layer.
func (a *appUI) cfgBody(c *mCanvas, box rect, live bool) {
	u := a.u
	w := a.cfg
	s := u.s
	hh := 60 * s
	ed := u.eng.st.Ed()
	w.liveNow = live
	pk := u.ease("cfg#pv", b2f(w.preview), 9) // the preview pane's share (it eases with the box)
	if u.rec {
		w.h.f(pk)
	}
	// the left column (all of it when there's no preview)
	lwP := clampF(box.w*.36, 340*s, 460*s)
	lw := box.w - (box.w-lwP)*pk
	// title bar: the name, the config's number, full size and close
	u.addHitIf(live, "cfg:hdr", rect{box.x, box.y, box.w, hh}, false, "Drag to move · double-click for full size")
	if !c.NoDraw {
		u.textAt(c, box.x+22*s, box.y+hh/2, "Blur config", 16, textC(), true)
	}
	tx := box.x + 22*s + u.tw("Blur config", 16, true) + 16*s
	if i := a.slideSeg(c, "cfg:cs", rect{tx, box.y + hh/2 - 15*s, 3 * 38 * s, 30 * s}, []string{"1", "2", "3"}, w.idx, a.cfg.liveNow, false, func(v ...float64) {
		if u.rec {
			a.cfg.h.f(v...)
		}
	}); i >= 0 {
		a.cfgSwitch(i)
	}
	for i := 0; i < 3; i++ { // right-click a config: copy it to another one, or reset it
		if a.cfg.liveNow && u.rclicked == "cfg:cs:"+itoa(i) {
			a.cfgMenu(i)
		}
	}

	bx := box.x + box.w - 16*s - 32*s
	if a.cfgIcon(c, "cfg:x", rect{bx, box.y + hh/2 - 16*s, 32 * s, 32 * s}, "close", true, "Close (Esc)") {
		a.closeConfig()
	}
	bx -= 38 * s
	ic := "full"
	if w.full {
		ic = "unfull"
	}
	if a.cfgIcon(c, "cfg:fs", rect{bx, box.y + hh/2 - 16*s, 32 * s, 32 * s}, ic, true, "Full size (F11)") {
		w.full = !w.full
		u.changed = true
	}
	// the settings
	foot := 64 * s
	lr := rect{box.x + 10*s, box.y + hh, lw - 30*s, box.h - hh - foot}
	if !c.NoDraw {
		c.fill([][]mPt{{{box.x + 16*s, box.y + hh - .5*s}, {box.x + lw - 16*s, box.y + hh - .5*s}, {box.x + lw - 16*s, box.y + hh + .5*s}, {box.x + 16*s, box.y + hh + .5*s}}}, solid(ink(14)))
	}
	w.listR, w.listLive = lr, live
	if u.rec {
		if sc := u.scroll["cfglist"]; sc != nil {
			w.hl.f(math.Round(sc.pos), sc.max, u.anim["cfglist#bar#h"])
		}
	}
	if c.NoDraw || w.part != 1 {
		a.cfgListArea(c)
	}
	// the foot: saved, open the file, preview
	fy := box.y + box.h - foot
	if !c.NoDraw {
		c.fill([][]mPt{{{box.x + 16*s, fy - .5*s}, {box.x + lw - 16*s, fy - .5*s}, {box.x + lw - 16*s, fy + .5*s}, {box.x + 16*s, fy + .5*s}}}, solid(ink(14)))
	}
	sv := clampF(1-(u.t-w.savedT-1.2)/.5, 0, 1) * clampF((u.t-w.savedT)/.12, 0, 1)
	if u.rec {
		w.h.f(sv)
	}
	bwid := 132 * s
	pvR := rect{box.x + lw - 16*s - bwid, fy + foot/2 - 18*s, bwid, 36 * s}
	opR := rect{box.x + 16*s, fy + foot/2 - 18*s, 92 * s, 36 * s}
	if a.cfgButton(c, "cfg:file", opR, "Open file", 0, true, "Open this config in Notepad (it's Blur's own format)") {
		w.file.save()
		u.eng.Click(IDC_BLURCFG)
	}
	if !c.NoDraw && sv > .01 {
		u.textAt(c, opR.x+opR.w+14*s, fy+foot/2, "Saved", 12, withA(T.green, T.green.A*sv), true)
	}
	can := ed.A == 1
	lbl, tip := "Preview blur", "Blurs a few seconds round the playhead with these settings, next to the settings"
	if !can {
		tip = "Open a clip on the Clips page to preview the blur"
	}
	if w.preview {
		lbl, tip = "Hide preview", "Back to the settings alone"
	}
	if a.cfgButton(c, "cfg:pv", pvR, lbl, 1, can || w.preview, tip) {
		if w.preview {
			w.preview = false
			u.eng.Send("pvcancel")
		} else {
			a.blurAsk(func() {
				if w.preview = true; ed.Rend == 0 {
					a.cfgRender()
				}
			})
		}
		u.changed = true
	}
	// the preview pane
	w.vrShow, w.seekShow = false, false // (the preview pane says again if it's there: a stale one was drawn where nothing marked it)
	if pk > .01 {
		a.cfgPreviewPane(c, rect{box.x + lw, box.y + hh, box.w - lw, box.h - hh}, pk, live, ed)
	}
}

func (a *appUI) cfgListArea(c *mCanvas) {
	w := a.cfg
	lr := w.listR
	a.u.scrollArea(c, "cfglist", lr, func(c *mCanvas, oy float64) float64 {
		return a.cfgList(c, lr, oy, w.listLive)
	})
}

func (u *UI) addHitIf(on bool, id string, r rect, hand bool, tip string) {
	if on {
		u.addHit(id, r, hand, tip)
	}
}

// the list: sections, rows, and the open row's wheel
func (a *appUI) cfgList(c *mCanvas, lr rect, oy float64, live bool) float64 {
	u := a.u
	w := a.cfg
	s := u.s
	x, wd := lr.x+6*s, lr.w-12*s
	y := lr.y + oy + 6*s
	sec := ""
	rowH := 46 * s
	whH := cfgItemH * cfgRows * s
	top := lr.y + oy
	fadeAt := func(cy float64) float64 { // rows fade out at the list's top and bottom edge
		return clampF((cy-lr.y)/(22*s), 0, 1) * clampF((lr.y+lr.h-cy)/(22*s), 0, 1)
	}
	if g := &w.glow; !c.NoDraw && g.alpha > .004 {
		gh := rowH - 4*s
		c.fill([][]mPt{roundRect(x, top+g.y, wd, gh, 14*s)}, solid(ink(14*g.alpha*(.15+.85*fadeAt(top+g.y+gh/2)))))
	}
	rows, lits, on := make([]rect, len(cfgDefs)), make([]float64, len(cfgDefs)), -1 // (each row's box with its open wheel, and how open)
	for i := range cfgDefs {
		d := &cfgDefs[i]
		if d.sec != sec {
			sec = d.sec
			y += 10 * s
			if !c.NoDraw {
				u.textAt(c, x+8*s, y+12*s, strings.ToUpper(cfgSecNames[sec]), 11, muted(), true)
			}
			y += 26 * s
		}
		cur, ok := w.file.get(d.key)
		if !ok {
			cur = d.def
		}
		open := w.sel == d.key
		ex := u.ease("cfgx:"+d.key, b2f(open), 14)
		if live && (u.hovered("cfgr:"+d.key) || u.hovered("cfgw:"+d.key)) {
			on = i
		}
		row := rect{x, y, wd, rowH}
		u.addHitIf(live, "cfgr:"+d.key, row, true, d.tip)
		if u.rec {
			w.hl.f(ex).s(cur)
			if u.clicked == "cfgr:"+d.key {
				if open {
					w.sel = ""
				} else {
					w.sel, w.selT, w.scrollTo = d.key, u.t, d.key
				}
				u.changed = true
			}
		}
		// the wheel (it keeps its place while the row is shut, so it opens where it was)
		wh := w.wheels[d.key]
		if wh == nil {
			wh = &cfgWheel{}
			w.wheels[d.key] = wh
		}
		if !wh.ready && !wh.drag {
			vals, at := d.valsWith(cur)
			base := 0.0
			if wh.n > 0 { // (it keeps how far round it has turned)
				base = math.Round(wh.pos) - float64(cfgMod(int(math.Round(wh.pos)), wh.n))
			}
			wh.vals = vals
			wh.pos = base + float64(at)
			wh.target, wh.vel, wh.idx, wh.n, wh.ready = wh.pos, 0, at, len(vals), true
		}
		vals := wh.vals
		lits[i], rows[i] = ex, rect{row.x, row.y + 2*s, row.w, row.h - 4*s + ex*(whH+4*s)}
		oldA := c.Alpha
		c.Alpha = oldA * (.15 + .85*fadeAt(row.cy()))
		if !c.NoDraw {
			if b := rows[i]; ex > .01 {
				c.fill([][]mPt{roundRect(b.x, b.y, b.w, b.h, 14*s)}, solid(ink(14*ex)))
			}
			u.textAt(c, row.x+12*s, row.cy(), d.label, 14, textC(), false)
			vcol := muted()
			if open {
				vcol = mixC(muted(), u.accent, .9)
			}
			name := d.name(vals[cfgMod(wh.idx, len(vals))])
			maxw := row.w*.58 - 30*s
			vt := u.fit(name, 13, maxw, false)
			vw := u.tw(vt, 13, false)
			u.textAt(c, row.x+row.w-34*s-vw, row.cy(), vt, 13, vcol, false)
			// the chevron turns as the row opens
			ax, ay := row.x+row.w-18*s, row.cy()
			ang := ex * math.Pi / 2
			pt := func(px, py float64) mPt {
				return mPt{ax + px*math.Cos(ang) - py*math.Sin(ang), ay + px*math.Sin(ang) + py*math.Cos(ang)}
			}
			k := 4 * s
			c.stroke([]mPt{pt(-k/2, -k), pt(k/2, 0), pt(-k/2, k)}, false, 1.6*s, solid(muted()))
		}
		c.Alpha = oldA
		y += rowH
		if ex > .005 {
			wr := rect{x + 10*s, y, wd - 20*s, whH}
			vis := whH * ex
			a.cfgWheelDraw(c, d, wh, vals, wr, vis, live && open && ex > .9)
			if u.rec && w.scrollTo == d.key && ex > .3 { // keep the open wheel in view
				if sc := u.scroll["cfglist"]; sc != nil {
					at := y - rowH - top
					bot := at + rowH + whH + 8*s
					if bot > sc.target+lr.h {
						u.scrollTo("cfglist", bot-lr.h)
					} else if at < sc.target {
						u.scrollTo("cfglist", at)
					}
				}
				if ex > .98 {
					w.scrollTo = ""
				}
			}
			y += vis
		}
		if !c.NoDraw && ex < .5 {
			c.fill([][]mPt{{{x + 12*s, y - .5*s}, {x + wd - 12*s, y - .5*s}, {x + wd - 12*s, y}, {x + 12*s, y}}}, solid(ink(7*(1-2*ex))))
		}
	}
	if u.rec {
		if on < 0 && live {
			on = u.rowAt("cfglist", len(rows), func(i int) rect { return rows[i] })
		}
		u.glide(&w.glow, "cfglist", len(rows), func(i int) rect { return rect{x, rows[i].y - top, wd, rowH - 4*s} }, on,
			func(i int) (float64, rect) { b := rows[i]; return lits[i], rect{b.x, b.y - top, b.w, b.h} })
		w.glowR = rect{x, top + w.glow.y, wd, rowH - 4*s}
	}
	y += 14 * s
	return y - top
}

// a wheel in the config window: the value under the band is the setting (written as it changes)
func (a *appUI) cfgWheelDraw(c *mCanvas, d *cfgDef, wh *cfgWheel, vals []string, r rect, vis float64, live bool) {
	w := a.cfg
	a.u.wheelDraw(c, wh, "cfgw:"+d.key, "", d.name, vals, r, vis, live, 1, func(i int) {
		w.file.set(d.key, d.sec, vals[i])
		a.cfgChanged()
	})
	if a.u.rec {
		w.hl.f(wh.pos, vis)
	}
}

// turn: the mouse wheel over a wheel
func (wh *cfgWheel) turn(u *UI, d float64) {
	if math.Abs(d) >= .99 {
		wh.target = math.Round(wh.target) - math.Round(d)
	} else {
		wh.target -= d
	}
	wh.rate = 22
	wh.lastWheel = u.t
	u.busy = true
}

// a wheel: the drum of values, the band in the middle; picked: another value came under the band. band 0: none drawn
func (u *UI) wheelDraw(c *mCanvas, wh *cfgWheel, id, tip string, name func(string) string, vals []string, r rect, vis float64, live bool, band float64, picked func(i int)) {
	s := u.s
	n := len(vals)
	ih := cfgItemH * s
	if wh.rowH > 0 {
		ih = wh.rowH * s
	}
	rad := ih / cfgStep
	cy := r.cy()
	if u.rec {
		if live {
			u.addHit(id, rect{r.x, r.y, r.w, vis}, true, tip)
		}
		// a press: hold it; a drag turns it; letting go flings it and it settles on a value; a tap picks a row
		if live && u.ev != nil && u.ev.k == evDown && u.act == id {
			wh.drag, wh.grabY, wh.grabPos, wh.downY, wh.moved = true, u.my, wh.pos, u.my, 0
			wh.vel, wh.smp = 0, wh.smp[:0]
			wh.smp = append(wh.smp, [2]float64{u.t, wh.pos})
		}
		if wh.drag && u.down && u.ev != nil && u.ev.k == evMove {
			wh.pos = wh.grabPos + (wh.grabY-u.my)/ih
			wh.target = wh.pos
			wh.moved = math.Max(wh.moved, math.Abs(u.my-wh.downY))
			wh.smp = append(wh.smp, [2]float64{u.t, wh.pos})
			if len(wh.smp) > 8 {
				wh.smp = wh.smp[len(wh.smp)-8:]
			}
		}
		if wh.drag && !u.down {
			wh.drag = false
			if wh.moved < 4*s { // a tap: the row tapped comes to the middle
				dy := clampF((wh.downY-cy)/rad, -.99, .99)
				wh.target = math.Round(wh.pos + math.Asin(dy)/cfgStep)
				wh.rate = 16
			} else {
				v := 0.0
				for i := len(wh.smp) - 1; i > 0; i-- { // the speed over the last 90 ms
					if u.t-wh.smp[i-1][0] > .09 {
						break
					}
					if dt := wh.smp[len(wh.smp)-1][0] - wh.smp[i-1][0]; dt > .004 {
						v = (wh.smp[len(wh.smp)-1][1] - wh.smp[i-1][1]) / dt
					}
				}
				if u.t-wh.smp[len(wh.smp)-1][0] > .08 { // held still before letting go
					v = 0
				}
				v = clampF(v, -80, 80)
				wh.vel = v
				wh.target = math.Round(wh.pos + v/4)
				wh.rate = 6
			}
		}
		// the motion: a critically damped spring to the target (a fling's target is far enough that it glides there)
		if !wh.drag {
			if u.t-wh.lastWheel > .14 && wh.target != math.Round(wh.target) {
				wh.target = math.Round(wh.target)
			}
			k := speedOf(u.set.Glass.Motion)
			if k <= .001 {
				wh.pos, wh.vel = wh.target, 0
			} else if wh.pos != wh.target || wh.vel != 0 {
				rate := wh.rate
				if rate <= 0 {
					rate = 22
				}
				// (exact at any refresh rate)
				om := rate / k
				d := wh.pos - wh.target
				step, decay := (wh.vel+om*d)*u.dt, math.Exp(-om*u.dt)
				wh.pos, wh.vel = wh.target+(d+step)*decay, (wh.vel-om*step)*decay
				if math.Abs(wh.target-wh.pos) < .002 && math.Abs(wh.vel) < .05 {
					wh.pos, wh.vel = wh.target, 0
				}
			}
		}
		if wh.drag || wh.pos != wh.target || wh.vel != 0 {
			u.busy = true
		}
		if i := cfgMod(int(math.Round(wh.pos)), n); i != cfgMod(wh.idx, n) {
			wh.idx = i
			picked(i)
		}
	}
	if c.NoDraw || vis < 1 {
		return
	}
	oc := c.clip
	c.setClip(math.Max(r.x-10*s, float64(oc[0])), math.Max(r.y, float64(oc[1])), math.Min(r.x+r.w+10*s, float64(oc[2])), math.Min(r.y+vis, float64(oc[3])))
	if c.clip[2] > c.clip[0] && c.clip[3] > c.clip[1] {
		// the band
		if band > 0 {
			c.fill([][]mPt{roundRect(r.x, cy-ih/2, r.w, ih, 10*s)}, solid(ink(16*band)))
		}
		base, mid := math.Floor(wh.pos), nameMid18(cy, s)
		for j := -6; j <= 7; j++ {
			i := base + float64(j)
			ang := (i - wh.pos) * cfgStep
			if math.Abs(ang) > 1.52 {
				continue
			}
			yy := mid + math.Sin(ang)*rad
			cs := math.Cos(ang)
			near := clampF(1-math.Abs(yy-mid)/ih, 0, 1)
			col := mixC(muted(), textC(), near)
			col.A *= math.Pow(cs, 1.6)
			edge := clampF((yy-r.y)/(ih*.9), 0, 1) * clampF((r.y+r.h-yy)/(ih*.9), 0, 1)
			col.A *= .25 + .75*edge
			u.nameAt(c, u.name18(name(vals[cfgMod(int(i), n)]), r.w-24*s, r.cx()), r.cx(), yy, 12.5+2.5*cs+near, smooth5(near), col)
		}
	}
	c.clip = oc
}

// the preview pane: the picture, its length, render / play / export, and what the engine says
func (a *appUI) cfgPreviewPane(c *mCanvas, r rect, pk float64, live bool, ed EdState) {
	u := a.u
	w := a.cfg
	s := u.s
	live = live && pk > .95
	outer := w.liveNow
	w.liveNow = live
	defer func() { w.liveNow = outer }()
	in := rect{r.x + 6*s, r.y + 16*s, r.w - 22*s, r.h - 32*s}
	ctlH := 240 * s
	vw := in.w
	vh := vw * 9 / 16
	if vh > in.h-ctlH {
		vh = math.Max(60*s, in.h-ctlH)
		vw = math.Min(in.w, vh*16/9)
	}
	vr := rect{in.x + (in.w-vw)/2, in.y, vw, vh}
	old := c.Alpha
	c.Alpha = old * pk
	defer func() { c.Alpha = old }()
	w.vr = rect{math.Round(vr.x), math.Round(vr.y), math.Round(vr.w), math.Round(vr.h)}
	w.vrShow = pk > .98
	if !c.NoDraw {
		c.fill([][]mPt{roundRect(vr.x, vr.y, vr.w, vr.h, 14*s)}, solid(withA(c8(0, 0, 0, 255), .55)))
		if !w.compose { // (asked for only at the size it's drawn at: one size, or the engine scales twice)
			w.vidHas = u.eng.FrameOf(1, u.eng.st.Ed().ID, int(w.vr.w), int(w.vr.h)) != nil
		}
		if !w.vidHas || ed.H1 != "" {
			msg := ed.H1
			if ed.Rend == 1 {
				msg = "Rendering the preview… " + itoa(ed.PP) + "%"
			} else if msg == "" {
				msg = "Press Render to see these settings on the clip"
			}
			lines := u.wrap(msg, 13, vr.w-60*s, false)
			yy := vr.cy() - float64(len(lines))*10*s
			for _, l := range lines {
				u.textC(c, rect{vr.x, yy, vr.w, 20 * s}, l, 13, c8(255, 255, 255, 200), false)
				yy += 20 * s
			}
		}
	}
	if u.rec {
		w.h.f(float64(ed.Rend), float64(ed.PP), float64(ed.Play)).s(ed.H1, ed.Msg)
	}
	// rendering: a thin bar along the picture's foot
	pp, pon := a.smoothProg("cfgrend", float64(ed.PP)/100, ed.Rend == 1)
	if u.rec {
		w.h.f(pp, b2f(pon)*u.t)
	}
	if !c.NoDraw && pon {
		u.progressTrack(c, rect{vr.x + 14*s, vr.y + vr.h - 12*s, vr.w - 28*s, 4 * s}, pp, true)
	}
	// the controls
	// its own playback bar, under the picture
	// the clip's timeline, with its audio tracks and the preview's range, under the picture (its own: the one on the
	// page is behind the window)
	a.cfgSeekLayout(c, rect{vr.x, vr.y + vr.h + 10*s, vr.w, 110 * s}, ed.A == 1, ed)
	y := vr.y + vr.h + 132*s
	x := in.x
	ln := 0
	if u.set.CfgPvLen >= 4 {
		ln = 1
	}
	a.cfgSeg(c, "cfg:len", rect{x, y, 2 * 52 * s, 36 * s}, []string{"3 s", "5 s"}, ln, true, func(i int) {
		u.set.CfgPvLen = []float64{3, 5}[i]
		u.save()
		a.cfgRender()
	})
	x += 2*52*s + 10*s
	rl := "Render"
	if ed.Rend == 1 {
		rl = itoa(ed.PP) + "%"
	}
	if a.cfgButton(c, "cfg:rend", rect{x, y, 96 * s, 36 * s}, rl, 1, ed.Rend == 0 && ed.A == 1, "Render the preview again") {
		a.blurAsk(a.cfgRender)
	}
	x += 96*s + 10*s
	pl := "Play"
	if ed.Play == 1 {
		pl = "Pause"
	}
	if a.cfgButton(c, "cfg:play", rect{x, y, 80 * s, 36 * s}, pl, 0, ed.A == 1 && ed.Rend == 0, "Play / pause (Space)") {
		u.eng.Send("play")
	}
	ex := rect{in.x + in.w - 140*s, y, 140 * s, 36 * s}
	if ex.x < x+90*s { // narrow: the export goes under
		ex = rect{in.x, y + 46*s, 140 * s, 36 * s}
	}
	if a.cfgButton(c, "cfg:exp", ex, "Export preview", 0, ed.A == 1 && ed.Rend == 0 && ed.PV1 > ed.PV0, "Blur and export just this part of the clip (it shows in the clip list)") {
		a.blurAsk(func() {
			u.eng.Send("pvexport")
			u.say("Exporting the preview — it's in the clip list")
		})
	}
	if !c.NoDraw {
		msg := ed.Msg
		if ed.PV1 > ed.PV0 && msg == "" {
			msg = "Previewing " + fmtTime(ed.PV0) + " – " + fmtTime(ed.PV1)
		}
		yy := y + 58*s
		if ex.y > y {
			yy += 46 * s
		}
		for _, l := range u.wrap(msg, 12, in.w, false) {
			if yy > r.y+r.h-8*s {
				break
			}
			u.textAt(c, in.x, yy, l, 12, muted(), false)
			yy += 18 * s
		}
	}
}

// ---- small parts, drawn flat inside the glass (they never make glass of their own, so moving costs nothing)

// cfgButton: style 0 plain, 1 the accent
func (a *appUI) cfgButton(c *mCanvas, id string, r rect, label string, style int, enabled bool, tip string) bool {
	u := a.u
	s := u.s
	hv := u.ease(id+"#h", b2f(enabled && u.hovered(id)), 18)
	pr := u.ease(id+"#p", b2f(enabled && u.pressed(id)), 30)
	en := u.ease(id+"#e", b2f(enabled), 12)
	u.addHitIf(enabled && a.cfg.liveNow, id, r, true, tip)
	if u.rec {
		a.cfg.h.f(hv, pr, en).s(label)
	}
	if !c.NoDraw {
		old := c.Alpha
		c.Alpha = old * (.4 + .6*en)
		rad := r.h / 2
		sq := pr * 1.5 * s
		b := rect{r.x + sq, r.y + sq*.6, r.w - 2*sq, r.h - 1.2*sq}
		tcol := textC()
		if style == 1 && en > .01 {
			ta := .6
			if !T.dark {
				ta = .86
			}
			c.fill([][]mPt{roundRect(b.x, b.y, b.w, b.h, rad)}, linear(mPt{b.x, b.y}, mPt{b.x + b.w, b.y}, accA(0, ta), accA(1, ta)))
			c.fill([][]mPt{roundRect(b.x, b.y, b.w, b.h, rad)}, linear(mPt{b.x, b.y}, mPt{b.x, b.y + b.h}, withA(c8(255, 255, 255, 255), .16+.08*hv), withA(c8(255, 255, 255, 255), .02)))
			tcol = mixC(textC(), onAcc(ta), en)
		} else {
			c.fill([][]mPt{roundRect(b.x, b.y, b.w, b.h, rad)}, solid(ink(16+14*hv)))
		}
		c.outline(roundRect(b.x+.5, b.y+.5, b.w-1, b.h-1, rad), true, 1, false, solid(withA(c8(255, 255, 255, 255), .10+.08*hv)))
		u.textC(c, b, u.fit(label, 13, b.w-16*s, true), 13, tcol, true)
		c.Alpha = old
	}
	return enabled && a.cfg.liveNow && u.clicked == id
}

// cfgIcon: a round button with a drawn mark
func (a *appUI) cfgIcon(c *mCanvas, id string, r rect, icon string, enabled bool, tip string) bool {
	u := a.u
	s := u.s
	hv := u.ease(id+"#h", b2f(enabled && u.hovered(id)), 18)
	u.addHitIf(enabled && a.cfg.liveNow, id, r, true, tip)
	if u.rec {
		a.cfg.h.f(hv).s(icon)
	}
	if !c.NoDraw {
		c.fill([][]mPt{circlePoly(r.cx(), r.cy(), r.w/2)}, solid(ink(8+18*hv)))
		col := mixC(muted(), textC(), .4+.6*hv)
		cx, cy := r.cx(), r.cy()
		lw := 1.6 * s
		switch icon {
		case "close":
			k := 5 * s
			c.stroke([]mPt{{cx - k, cy - k}, {cx + k, cy + k}}, false, lw, solid(col))
			c.stroke([]mPt{{cx - k, cy + k}, {cx + k, cy - k}}, false, lw, solid(col))
		case "full", "unfull": // four corners, out (full size) or in (back)
			k, l := 6*s, 3.2*s
			for _, q := range [][2]float64{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}} {
				px, py := cx+q[0]*k, cy+q[1]*k
				if icon == "full" {
					c.stroke([]mPt{{px, py - q[1]*l}, {px, py}, {px - q[0]*l, py}}, false, lw, solid(col))
				} else {
					px, py = cx+q[0]*(k-l), cy+q[1]*(k-l)
					c.stroke([]mPt{{px, py + q[1]*l}, {px, py}, {px + q[0]*l, py}}, false, lw, solid(col))
				}
			}
		}
	}
	return enabled && a.cfg.liveNow && u.clicked == id
}

// cfgSeg: a row of choices with a highlight that slides to the picked one
func (a *appUI) cfgSeg(c *mCanvas, id string, r rect, opts []string, sel int, enabled bool, pick func(int)) {
	u := a.u
	s := u.s
	n := float64(len(opts))
	cw := r.w / n
	pos := u.ease(id+"#x", float64(sel), 16)
	if u.rec {
		a.cfg.h.f(pos)
	}
	for i := range opts {
		cid := id + ":" + itoa(i)
		u.addHitIf(enabled && a.cfg.liveNow, cid, rect{r.x + float64(i)*cw, r.y, cw, r.h}, true, "")
		if u.rec {
			a.cfg.h.f(u.ease(cid+"#h", b2f(enabled && u.hovered(cid)), 18))
		}
		if enabled && a.cfg.liveNow && u.clicked == cid && i != sel {
			pick(i)
			u.changed = true
		}
	}
	if c.NoDraw {
		return
	}
	c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, r.h/2)}, solid(ink(12)))
	p := 3 * s
	hx0 := r.x + pos*cw + p
	ta := .6
	if !T.dark {
		ta = .86
	}
	c.fill([][]mPt{roundRect(hx0, r.y+p, cw-2*p, r.h-2*p, (r.h-2*p)/2)}, linear(mPt{r.x, r.y}, mPt{r.x + r.w, r.y}, accA(0, ta), accA(1, ta)))
	for i, o := range opts {
		cr := rect{r.x + float64(i)*cw, r.y, cw, r.h}
		on := clampF(1-math.Abs(pos-float64(i)), 0, 1)
		hv := u.anim[id+":"+itoa(i)+"#h"]
		col := mixC(mixC(muted(), textC(), hv), onAcc(ta), on)
		u.textC(c, cr, o, 13, col, true)
	}
}

// ---- fast rounded boxes: the window is big and redrawn while it moves, so its body, shadow, rim and the dim behind
// it are worked out per row (the box's exact span) instead of by the general polygon fill

// rrSpan: where a row at height yc crosses the rounded box
func rrSpan(x, y, w, h, r, yc float64) (float64, float64, bool) {
	if yc < y || yc > y+h {
		return 0, 0, false
	}
	dy := 0.0
	if yc < y+r {
		dy = y + r - yc
	} else if yc > y+h-r {
		dy = yc - (y + h - r)
	}
	dx := r - math.Sqrt(math.Max(0, r*r-dy*dy))
	return x + dx, x + w - dx, true
}

// rrFill: a rounded box (ring > 0: only its rim, that wide); col(yc) gives the colour per row (nil: col0)
func rrFill(c *mCanvas, x, y, w, h, r float64, col0 mCol, col func(yc float64) mCol, ring float64) {
	if c.NoDraw || c.Alpha <= .003 || w <= 0 || h <= 0 {
		return
	}
	r = math.Min(r, math.Min(w, h)/2)
	X0, X1 := max(int(math.Floor(x)), c.clip[0]), min(int(math.Ceil(x+w)), c.clip[2])
	Y0, Y1 := max(int(math.Floor(y)), c.clip[1]), min(int(math.Ceil(y+h)), c.clip[3])
	if X0 >= X1 || Y0 >= Y1 {
		return
	}
	ix, iy, iw, ih, ir := x+ring, y+ring, w-2*ring, h-2*ring, math.Max(0, r-ring)
	hasIn := ring > 0 && iw > 0 && ih > 0
	ga := float32(c.Alpha)
	if n := X1 - X0; cap(rrScratch) < n {
		rrScratch = make([]float32, n)
	}
	cov := rrScratch[:X1-X0]
	// add: coverage of the span [a, b) times k into cov
	add := func(a, b float64, k float32) {
		if b <= a {
			return
		}
		fa, fb := int(math.Floor(a)), int(math.Floor(b))
		if fa == fb {
			if fa >= X0 && fa < X1 {
				cov[fa-X0] += float32(b-a) * k
			}
			return
		}
		if fa >= X0 && fa < X1 {
			cov[fa-X0] += float32(float64(fa+1)-a) * k
		}
		if fb >= X0 && fb < X1 {
			cov[fb-X0] += float32(b-float64(fb)) * k
		}
		lo, hi := max(fa+1, X0), min(fb, X1)
		for X := lo; X < hi; X++ {
			cov[X-X0] += k
		}
	}
	for Y := Y0; Y < Y1; Y++ {
		cc := col0
		if col != nil {
			cc = col(float64(Y) + .5)
		}
		cb, cg, cr, ca := int32(cc.B), int32(cc.G), int32(cc.R), float32(cc.A)*ga*256
		if ca < .5 {
			continue
		}
		off := ((Y-c.OY)*c.W - c.OX) * 4
		blend := func(X int, cv float32) {
			ai := int32(cv * ca)
			if cv >= 1 {
				ai = int32(ca)
			}
			i := off + X*4
			p := c.Pix[i : i+4 : i+4]
			if ai >= 255 {
				p[0], p[1], p[2], p[3] = byte(cb), byte(cg), byte(cr), 255
			} else if ai > 0 {
				b, g, rr, al := int32(p[0]), int32(p[1]), int32(p[2]), int32(p[3])
				p[0] = byte(b + (cb-b)*ai>>8)
				p[1] = byte(g + (cg-g)*ai>>8)
				p[2] = byte(rr + (cr-rr)*ai>>8)
				p[3] = byte(al + (255-al)*ai>>8)
			}
		}
		yf := float64(Y)
		straight := yf >= y+r+1 && yf+1 <= y+h-r-1 && (!hasIn || yf >= iy+ir+1 && yf+1 <= iy+ih-ir-1 || yf+1 <= iy || yf >= iy+ih)
		if straight { // one span (or two, for a rim): edges by coverage, the inside in one run
			a, b, _ := rrSpan(x, y, w, h, r, yf+.5)
			segs := [][2]float64{{a, b}}
			if hasIn {
				if ia, ib, ok := rrSpan(ix, iy, iw, ih, ir, yf+.5); ok {
					segs = [][2]float64{{a, ia}, {ib, b}}
				}
			}
			for _, sg := range segs {
				a, b := sg[0], sg[1]
				if b <= a {
					continue
				}
				fa, fb := int(math.Floor(a)), int(math.Floor(b))
				if fa == fb {
					if fa >= X0 && fa < X1 {
						blend(fa, float32(b-a))
					}
					continue
				}
				if fa >= X0 && fa < X1 {
					blend(fa, float32(float64(fa+1)-a))
				}
				if fb >= X0 && fb < X1 {
					blend(fb, float32(b-float64(fb)))
				}
				for X := max(fa+1, X0); X < min(fb, X1); X++ {
					blend(X, 1)
				}
			}
			continue
		}
		// rows by the corners and the top / bottom edges: 4 samples down the row
		for i := range cov {
			cov[i] = 0
		}
		for k := 0; k < 4; k++ {
			yc := yf + (float64(k)+.5)/4
			if a, b, ok := rrSpan(x, y, w, h, r, yc); ok {
				add(a, b, .25)
				if hasIn {
					if ia, ib, ok := rrSpan(ix, iy, iw, ih, ir, yc); ok {
						add(ia, ib, -.25)
					}
				}
			}
		}
		for X := X0; X < X1; X++ {
			if cv := cov[X-X0]; cv > .003 {
				blend(X, min(cv, 1))
			}
		}
	}
}

var rrScratch []float32

// dimRect: the window darkened by a (0..1) inside the clip (the dim behind the window)
func dimRect(c *mCanvas, a float64) {
	k := uint32(clampF(1-a, 0, 1)*256 + .5)
	parallelRows(c.clip[1], c.clip[3], func(y0, y1 int) {
		for y := y0; y < y1; y++ {
			o := ((y-c.OY)*c.W + c.clip[0] - c.OX) * 4
			e := o + (c.clip[2]-c.clip[0])*4
			px := c.Pix[o:e]
			for i := 0; i+3 < len(px); i += 4 {
				px[i] = byte(uint32(px[i]) * k >> 8)
				px[i+1] = byte(uint32(px[i+1]) * k >> 8)
				px[i+2] = byte(uint32(px[i+2]) * k >> 8)
			}
		}
	})
}

// overC: colour b laid over colour a (both with their alpha), as one colour
func overC(a, b mCol) mCol {
	ao := b.A + a.A*(1-b.A)
	if ao <= 0 {
		return mCol{}
	}
	mix := func(x, y float64) float64 { return (y*b.A + x*a.A*(1-b.A)) / ao }
	return mCol{mix(a.R, b.R), mix(a.G, b.G), mix(a.B, b.B), ao}
}

// rrCut: a rounded box made clear in a layer (what's drawn under it shows)
func rrCut(c *mCanvas, x, y, w, h, r, band float64) {
	Y0, Y1 := max(int(math.Floor(y)), c.clip[1]), min(int(math.Ceil(y+h)), c.clip[3])
	for Y := Y0; Y < Y1; Y++ {
		a, b, ok := rrSpan(x, y, w, h, r, float64(Y)+.5)
		if !ok {
			continue
		}
		xa, xb := max(int(math.Floor(a)), c.clip[0]), min(int(math.Ceil(b)), c.clip[2])
		o := ((Y-c.OY)*c.W - c.OX) * 4
		mid := float64(Y) > y+band && float64(Y) < y+h-band // (inside the band from the edges there's no shadow to clear)
		for X := xa; X < xb; X++ {
			if mid && float64(X) > x+band && float64(X) < x+w-band {
				X = int(x+w-band) - 1
				continue
			}
			k := float32(1)
			if px := float64(X); px < a || px+1 > b {
				k = 1 - float32(clampF(math.Min(px+1, b)-math.Max(px, a), 0, 1))
			} else {
				k = 0
			}
			p := c.Pix[o+X*4 : o+X*4+4 : o+X*4+4]
			p[0], p[1], p[2], p[3] = byte(float32(p[0])*k), byte(float32(p[1])*k), byte(float32(p[2])*k), byte(float32(p[3])*k)
		}
	}
}

// the preview's playback bar: the preview's own range, the playhead running smoothly while it plays, click or drag
// to move it; the times either side
func (a *appUI) cfgSeekLayout(c *mCanvas, r rect, on bool, ed EdState) {
	u := a.u
	w := a.cfg
	w.seekR, w.seekShow = r, on
	if u.rec && on && c.NoDraw { // laid out (its hits, a drag on it) in the layout pass; drawn straight onto the window
		a.timelineAt(c, r, ed, "cfg:tl")
	}
}

func (a *appUI) cfgSeekPos(ed EdState) float64 {
	u := a.u
	w := a.cfg
	pos := 0.0
	if ed.R > 0 {
		pos = float64(ed.Pos) / ed.R
	}
	if ed.Play == 1 { // between the engine's reports it runs on at the clip's speed
		if pos != w.phPos {
			w.phPos, w.phT = pos, u.t
		}
		sp := a.clipSpeed()
		pos = math.Min(w.phPos+(u.t-w.phT)*sp, math.Min(w.phPos+.1, ed.Dur))
		u.busy = true
	} else {
		w.phPos = -1
	}
	if w.seekHeld {
		pos = w.seekT
	}
	return pos
}

// cfgSeekDraw: the timeline, drawn straight onto the window (its playhead moves every frame while playing)
func (a *appUI) cfgSeekDraw(c *mCanvas) {
	w := a.cfg
	if !w.seekShow || c.NoDraw {
		return
	}
	oc := c.clip
	a.timelineAt(c, w.seekR, a.u.eng.st.Ed(), "cfg:tl")
	c.clip = oc
}

// A single mirrored corner stores the displacement for all four corners
// and straight edges. Its size depends on scale, never on the window area.
func (w *cfgWin) resizeLens(s, lens float64) ([]mPt, int) {
	n := int(math.Ceil(52*s)) + 1
	if w.rimScale == s && w.rimLens == lens && len(w.rim) == n*n {
		return w.rim, n
	}
	w.rimScale, w.rimLens = s, lens
	w.rim = make([]mPt, n*n)
	bd := 14 * s
	sw := clampF(bd*.25, 1, 32)
	for y := 0; y < n; y++ {
		for x := 0; x < n; x++ {
			nx, ny, k := glassNormal(float64(x)+.5-512, float64(y)+.5-512, 512, 512, 22*s, sw, bd)
			pull := -bd * 1.15 * lens * math.Pow(k, 2.2)
			w.rim[y*n+x] = mPt{nx * pull, ny * pull}
		}
	}
	return w.rim, n
}

// Keep the center as a row copy. Only the moving rim needs filtered samples.
func (a *appUI) cfgStandIn(dst *mCanvas, box rect) {
	u := a.u
	w := a.cfg
	s := u.s
	sigma := u.gv.blur * s * 1.36
	f := 3
	if sigma >= 1 {
		f = max(3, int(math.Ceil(sigma/3)))
	}
	fw, fh := (u.W+f-1)/f, (u.H+f-1)/f
	key := newH().f(float64(f), sigma, float64(w.pageGen), float64(u.W), float64(u.H)).h
	every := .05 // (a page changing behind: 20 a second is plenty for a stand-in; while the window animates, a few - each costs a frame)
	if w.moving {
		every = .4
	}
	if key != w.sbKey && (u.t-w.sbT > every || len(w.sb) != fw*fh*3) || len(w.sb) != fw*fh*3 {
		w.sbKey, w.sbT = key, u.t
		if cap(w.sb) < fw*fh*3 {
			w.sb = make([]float32, fw*fh*3)
		}
		w.sb = w.sb[:fw*fh*3]
		W, H := u.W, u.H
		parallelRows(0, fh, func(ya, yb int) {
			for yy := ya; yy < yb; yy++ {
				for xx := 0; xx < fw; xx++ {
					var b, g, r, n float32
					for dy := 0; dy < f && yy*f+dy < H; dy++ {
						o := ((yy*f+dy)*W + xx*f) * 4
						for dx := 0; dx < f && xx*f+dx < W; dx++ {
							b += float32(w.under[o])
							g += float32(w.under[o+1])
							r += float32(w.under[o+2])
							n++
							o += 4
						}
					}
					j := (yy*fw + xx) * 3
					w.sb[j], w.sb[j+1], w.sb[j+2] = b/n, g/n, r/n
				}
			}
		})
		if sigma >= .3 {
			gauss13(w.sb, fw, fh, sigma/float64(f))
		}
		w.sbW, w.sbH, w.sbF = fw, fh, f
	}
	tint := u.floatTint()
	ta := float32(tint.A)
	rad := 22 * s
	// the blurred, tinted picture at full size, made once per change (it was sampled afresh for every pixel of the window,
	// every frame of a resize). The center can be copied as contiguous rows.
	fk := newH().f(float64(w.sbKey), tint.R, tint.G, tint.B, tint.A).h
	if fk != w.sfKey || len(w.sf) != u.W*u.H*4 {
		w.sfKey = fk
		if cap(w.sf) < u.W*u.H*4 {
			w.sf = make([]byte, u.W*u.H*4)
		}
		w.sf = w.sf[:u.W*u.H*4]
		fb, FW, FH, FF := w.sb, w.sbW, w.sbH, float64(w.sbF)
		W := u.W
		tc := [3]float32{float32(tint.B), float32(tint.G), float32(tint.R)}
		parallelRows(0, u.H, func(ya, yb int) {
			for Y := ya; Y < yb; Y++ {
				fy := clampF((float64(Y)+.5)/FF-.5, 0, float64(FH-1))
				y0 := int(fy)
				y1 := min(y0+1, FH-1)
				ty := float32(fy - float64(y0))
				r0, r1 := fb[y0*FW*3:(y0+1)*FW*3], fb[y1*FW*3:(y1+1)*FW*3]
				o := Y * W * 4
				for X := 0; X < W; X++ {
					fx := clampF((float64(X)+.5)/FF-.5, 0, float64(FW-1))
					x0 := int(fx)
					x1 := min(x0+1, FW-1)
					tx := float32(fx - float64(x0))
					for ch := 0; ch < 3; ch++ {
						v := (r0[x0*3+ch]*(1-tx)+r0[x1*3+ch]*tx)*(1-ty) + (r1[x0*3+ch]*(1-tx)+r1[x1*3+ch]*tx)*ty
						w.sf[o+X*4+ch] = byte(clampF(float64(v*(1-ta)+tc[ch]*ta), 0, 255))
					}
					w.sf[o+X*4+3] = 255
				}
			}
		})
	}
	ga := float32(clampF(dst.Alpha, 0, 1))
	Y0, Y1 := max(int(box.y), dst.clip[1]), min(int(math.Ceil(box.y+box.h)), dst.clip[3])
	sf, W := w.sf, u.W
	rim, n := w.resizeLens(s, u.gv.lensK)
	x0, y0 := int(math.Round(box.x)), int(math.Round(box.y))
	x1, y1 := x0+int(math.Round(box.w))-1, y0+int(math.Round(box.h))-1
	band := int(math.Ceil(22 * s))
	ca := u.gv.ca
	parallelRows(Y0, Y1, func(ya, yb int) {
		for Y := ya; Y < yb; Y++ {
			sa, sb, ok := rrSpan(box.x, box.y, box.w, box.h, rad, float64(Y)+.5)
			if !ok || Y < 0 || Y >= u.H {
				continue
			}
			xa, xb := max(int(math.Floor(sa)), dst.clip[0], 0), min(int(math.Ceil(sb)), dst.clip[2], W)
			do := ((Y-dst.OY)*dst.W - dst.OX) * 4
			so := Y * W * 4
			iy := min(Y-y0, y1-Y)
			sy := 1.0
			if Y-y0 > y1-Y {
				sy = -1
			}
			row := rim[clampI(iy, 0, n-1)*n:]
			ia, ib := xa, xa
			if ga >= .999 && iy >= band {
				ia, ib = max(xa, x0+band), min(xb, x1+1-band)
				if ia < ib {
					copy(dst.Pix[do+ia*4:do+ib*4], sf[so+ia*4:so+ib*4])
				}
			}
			for X := xa; X < xb; X++ {
				if X >= ia && X < ib {
					X = ib - 1
					continue
				}
				cov := ga * float32(clampF(math.Min(float64(X+1), sb)-math.Max(float64(X), sa), 0, 1))
				offset := row[clampI(min(X-x0, x1-X), 0, n-1)]
				if X-x0 > x1-X {
					offset.X = -offset.X
				}
				d := dst.Pix[do+X*4 : do+X*4+4 : do+X*4+4]
				for ch := 0; ch < 3; ch++ {
					k := 1 + float64(1-ch)*ca
					fx := clampF(float64(X)+offset.X*k, 0, float64(W-1))
					fy := clampF(float64(Y)+sy*offset.Y*k, 0, float64(u.H-1))
					xx, yy := int(fx), int(fy)
					a, b := float32(fx-float64(xx)), float32(fy-float64(yy))
					l, r := xx*4+ch, min(xx+1, W-1)*4+ch
					top, bot := yy*W*4, min(yy+1, u.H-1)*W*4
					v := (float32(sf[top+l])*(1-a)+float32(sf[top+r])*a)*(1-b) + (float32(sf[bot+l])*(1-a)+float32(sf[bot+r])*a)*b
					d[ch] = byte(float32(d[ch])*(1-cov) + v*cov)
				}
				d[3] = byte(float32(d[3])*(1-cov) + 255*cov)
			}
		}
	})
}

// halfDown: a BGRA picture at half size (each pixel the mean of four)
func halfDown(src []byte, w, h int, dst []byte) []byte {
	hw, hh := w/2, h/2
	if cap(dst) < hw*hh*4 {
		dst = make([]byte, hw*hh*4)
	}
	dst = dst[:hw*hh*4]
	parallelRows(0, hh, func(ya, yb int) {
		for y := ya; y < yb; y++ {
			r0, r1 := 2*y*w*4, (2*y+1)*w*4
			o := y * hw * 4
			for x := 0; x < hw; x++ {
				a, b := r0+8*x, r1+8*x
				for ch := 0; ch < 4; ch++ {
					dst[o+ch] = byte((int(src[a+ch]) + int(src[a+4+ch]) + int(src[b+ch]) + int(src[b+4+ch]) + 2) >> 2)
				}
				o += 4
			}
		}
	})
	return dst
}

// cfgMenu: a config's right-click menu - Copy to (the other two), Reset to default (asked again before it's done)
func (a *appUI) cfgMenu(i int) {
	u := a.u
	var opts []string
	var acts []func()
	for j := 0; j < 3; j++ {
		if j == i {
			continue
		}
		j := j
		opts = append(opts, "Copy to Config "+itoa(j+1))
		acts = append(acts, func() { a.cfgCopy(i, j) })
	}
	opts = append(opts, "Reset to default...")
	acts = append(acts, func() {
		at := mPt{u.mx, u.my}
		u.openPopup(&popup{id: "cfgreset", at: at, opts: []string{"Reset Config " + itoa(i+1) + " to default", "Cancel"}, sel: -1, speed: 1, pick: func(k int) {
			if k == 0 {
				a.cfgReset(i)
			}
		}})
	})
	u.openPopup(&popup{id: "cfgmenu", at: mPt{u.mx, u.my}, opts: opts, sel: -1, speed: 1, pick: func(k int) {
		if k >= 0 && k < len(acts) {
			acts[k]()
		}
	}})
}

// cfgCopy: config from (0..2) written over config to - what's on screen is saved first, so the copy has the latest changes
func (a *appUI) cfgCopy(from, to int) {
	w := a.cfg
	if from == w.idx {
		w.file.save()
	}
	b, err := os.ReadFile(blurCfgPath(from + 1))
	if err != nil {
		return
	}
	os.MkdirAll(filepath.Dir(blurCfgPath(to+1)), 0o755)
	if os.WriteFile(blurCfgPath(to+1), b, 0o644) == nil && to == w.idx {
		w.file = loadCfgFile(to + 1)
		w.wheels = map[string]*cfgWheel{}
		a.cfgChanged()
	}
	a.u.changed = true
}

// cfgReset: the engine writes the default config for this PC's GPU over it; read again as soon as it's there
func (a *appUI) cfgReset(i int) {
	w := a.cfg
	if i == w.idx {
		w.file.dirty = false
	}
	a.u.eng.Send("cfgreset", itoa(i+1))
	w.checkT = -10 // (look for the new file at once)
	a.u.changed = true
}

// halfGlassDrag: the floating config's glass at half size while it's dragged (cheaper, but visibly softer)
const halfGlassDrag = false

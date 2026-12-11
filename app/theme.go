package main

// The themes of Ultimate Windows Utility (U-W-U), same names, colours and glass, drawn by Clipper's own renderer.
// A theme is pure data; switching one redraws the cached backdrop once and nothing else.

import (
	"math"
	"strconv"
	"unsafe"
)

type stop struct {
	pos float64
	col mCol
}
type blob struct {
	fx, fy, fr float64
	col        mCol
} // centre and radius as parts of the window, colour (alpha 0..1)

type Theme struct {
	key, name, blurb                string
	glass, dark                     bool
	base, text                      mCol
	mutedA                          float64
	brand, brandSoft, danger, green mCol
	amber, lavender, rule           mCol
	ink                             mCol
	inkK, sheenK, shadowK           float64
	shadow                          mCol
	surface                         mCol
	surfBase                        float64 // <0: glass frost (white at a*surfK)
	surfGain, surfK                 float64
	line                            mCol // hairline (A 0: none)
	bg                              []stop
	blobs                           []blob
	primary                         []stop // accent gradient for primary buttons (nil: brand)
	onAccent                        mCol
	dwmDark                         bool
	dwmCaption, dwmBorder, dwmText  uint32
	glassRim                        [2]float64 // (0, 0): the standard rim
	prism                           bool
	swatch                          [3]mCol
	dialog, switchOn, ripple, glowC mCol // menus' body; the switch's on colour, click ripple and glow (U-W-U's remaps)
}

func hx(s string, a ...float64) mCol {
	if len(s) > 0 && s[0] == '#' {
		s = s[1:]
	}
	v, _ := strconv.ParseUint(s, 16, 32)
	al := 1.0
	if len(a) > 0 {
		al = a[0]
	}
	return mCol{float64(v >> 16 & 255), float64(v >> 8 & 255), float64(v & 255), al}
}
func c8(r, g, b, a int) mCol { return mCol{float64(r), float64(g), float64(b), float64(a) / 255} }
func stops(kv ...any) []stop {
	var o []stop
	for i := 0; i+1 < len(kv); i += 2 {
		o = append(o, stop{kv[i].(float64), hx(kv[i+1].(string))})
	}
	return o
}

var themeOrder = []string{"liquid_blue", "minimal_light", "minimal_dark", "blush_glass", "minimalist_red", "charcoal_orange", "prism_glow", "amoled_dark", "pure_white"}

var themes = map[string]*Theme{
	"liquid_blue": {name: "Liquid Blue", blurb: "Frosted glass over a deep blue glow.", glass: true, dark: true,
		base: hx("#161a2e"), text: hx("#eef0f8"), mutedA: 140, brand: hx("#6f9cff"), brandSoft: hx("#b9ccff"), danger: hx("#ff9aa5"),
		green: hx("#86e3bd"), amber: hx("#f4cd92"), lavender: hx("#cdbcff"), rule: hx("#a4d9f2"),
		ink: c8(255, 255, 255, 255), inkK: 1, sheenK: 1, shadow: c8(3, 5, 18, 255), shadowK: 1, surface: c8(255, 255, 255, 255), surfBase: -1, surfGain: 1, surfK: 1,
		bg:       stops(0.0, "#1b2140", 0.55, "#161a2e", 1.0, "#10132a"),
		blobs:    []blob{{0.08, -0.05, 0.70, c8(116, 150, 255, 88)}, {0.96, 0.04, 0.55, c8(196, 150, 255, 52)}, {0.86, 1.06, 0.72, c8(96, 214, 196, 46)}, {0.04, 0.98, 0.52, c8(255, 176, 150, 28)}},
		onAccent: hx("#ffffff"), dwmDark: true, dwmCaption: 0x0040211B, dwmBorder: 0x004A2B25, dwmText: 0x00F8F0EE,
		swatch: [3]mCol{hx("#1b2140"), hx("#6f9cff"), hx("#cdbcff")}},
	"minimal_light": {name: "Minimal Light", blurb: "Soft pastel gradients, clean white cards.", glass: false, dark: false,
		base: hx("#f4eefa"), text: hx("#262a5e"), mutedA: 150, brand: hx("#7c6cf2"), brandSoft: hx("#8b7be8"), danger: hx("#dc4f6d"),
		green: hx("#1f9d76"), amber: hx("#cf7a24"), lavender: hx("#9a6ee0"), rule: hx("#5b62d6"),
		ink: c8(38, 34, 96, 255), inkK: 0.8, sheenK: 0, shadow: c8(92, 70, 160, 255), shadowK: 1.4, surface: c8(255, 255, 255, 255), surfBase: 200, surfGain: 3.2, surfK: 1,
		line: c8(64, 50, 140, 26), bg: stops(0.0, "#fcf8fe", 0.55, "#f5eefb", 1.0, "#ece3f7"),
		blobs:   []blob{{0.06, -0.06, 0.70, c8(252, 212, 242, 160)}, {0.98, 0.02, 0.50, c8(255, 255, 255, 230)}, {0.86, 1.08, 0.75, c8(212, 194, 242, 170)}, {0.02, 1.00, 0.55, c8(255, 208, 198, 110)}},
		primary: stops(0.0, "#f6a08f", 0.5, "#ee8bbd", 1.0, "#9583f2"), onAccent: hx("#ffffff"),
		dwmDark: false, dwmCaption: 0x00FEF7FB, dwmBorder: 0x00F3DCE6, dwmText: 0x005E2A26, swatch: [3]mCol{hx("#f5eefb"), hx("#ee8bbd"), hx("#7c6cf2")}},
	"minimal_dark": {name: "Minimal Dark", blurb: "Deep indigo with pastel accents.", glass: false, dark: true,
		base: hx("#181a40"), text: hx("#f1effb"), mutedA: 150, brand: hx("#9d8cf8"), brandSoft: hx("#c6baff"), danger: hx("#ff8fa8"),
		green: hx("#7fe0c0"), amber: hx("#ffc49a"), lavender: hx("#d6bcff"), rule: hx("#a9b4ff"),
		ink: c8(255, 255, 255, 255), inkK: 0.85, sheenK: 0.25, shadow: c8(6, 6, 24, 255), shadowK: 1.8, surface: c8(42, 46, 100, 255), surfBase: 205, surfGain: 3.0, surfK: 1,
		line: c8(255, 255, 255, 20), bg: stops(0.0, "#1f2150", 0.55, "#181a40", 1.0, "#121331"),
		blobs:   []blob{{0.08, -0.05, 0.70, c8(124, 108, 242, 72)}, {0.96, 0.04, 0.55, c8(241, 138, 191, 40)}, {0.86, 1.06, 0.72, c8(150, 120, 240, 50)}, {0.04, 0.98, 0.52, c8(253, 160, 145, 30)}},
		primary: stops(0.0, "#ec8fbf", 1.0, "#8f7cf3"), onAccent: hx("#ffffff"),
		dwmDark: true, dwmCaption: 0x0050211F, dwmBorder: 0x0070302C, dwmText: 0x00FBEFF1, swatch: [3]mCol{hx("#181a40"), hx("#ec8fbf"), hx("#9d8cf8")}},
	"blush_glass": {name: "Blush Glass", blurb: "Frosted glass over a soft blush gradient.", glass: true, dark: false,
		base: hx("#f29898"), text: hx("#3d0a1b"), mutedA: 200, brand: hx("#dc6678"), brandSoft: hx("#77233b"), danger: hx("#861a2d"),
		green: hx("#7a1f3f"), amber: hx("#6e3608"), lavender: hx("#6a2f5e"), rule: hx("#6a2f3d"),
		ink: c8(255, 255, 255, 255), inkK: 1.6, sheenK: 0, shadow: c8(176, 72, 92, 255), shadowK: 0.35, surface: c8(255, 255, 255, 255), surfBase: -1, surfGain: 1, surfK: 2.8,
		bg: stops(0.0, "#fba6a8", 0.5, "#f29898", 1.0, "#e58183"), glassRim: [2]float64{0.55, 0.35},
		primary: stops(0.0, "#d95d72", 1.0, "#e8908a"), onAccent: hx("#ffffff"),
		dwmDark: false, dwmCaption: 0x00A8A6FB, dwmBorder: 0x007866DC, dwmText: 0x001B0A3D, swatch: [3]mCol{hx("#f29898"), hx("#dc6678"), hx("#fbcca3")}},
	"minimalist_red": {name: "Minimalist Red", blurb: "Warm black with deep crimson.", glass: false, dark: true,
		base: hx("#100605"), text: hx("#fffffd"), mutedA: 150, brand: hx("#950602"), brandSoft: hx("#e8473b"), danger: hx("#ff8a7a"),
		green: hx("#ffc4bc"), amber: hx("#ff7466"), lavender: hx("#d6a39d"), rule: hx("#b8a09d"),
		ink: c8(255, 244, 242, 255), inkK: 0.85, sheenK: 0.15, shadow: c8(0, 0, 0, 255), shadowK: 1.8, surface: c8(26, 9, 8, 255), surfBase: 236, surfGain: 1.6, surfK: 1,
		line: c8(255, 255, 255, 16), bg: stops(0.0, "#100605", 1.0, "#0f0504"),
		blobs:   []blob{{0.20, 0.78, 0.42, c8(149, 6, 2, 42)}, {0.84, 0.28, 0.38, c8(149, 6, 2, 34)}},
		primary: stops(0.0, "#950602", 1.0, "#5b0a09"), onAccent: hx("#fffffd"),
		dwmDark: true, dwmCaption: 0x00050610, dwmBorder: 0x00020695, dwmText: 0x00FDFFFF, swatch: [3]mCol{hx("#100605"), hx("#950602"), hx("#5b0a09")}},
	"charcoal_orange": {name: "Charcoal Orange", blurb: "Charcoal cards on cool grey, with bright orange.", glass: false, dark: true,
		base: hx("#40464f"), text: hx("#e6ecf6"), mutedA: 150, brand: hx("#fc9a04"), brandSoft: hx("#ffb547"), danger: hx("#ff8f73"),
		green: hx("#ffc266"), amber: hx("#ffa726"), lavender: hx("#c2c8d0"), rule: hx("#9aa3ad"),
		ink: c8(255, 255, 255, 255), inkK: 0.85, sheenK: 0.1, shadow: c8(0, 0, 0, 255), shadowK: 2.2, surface: c8(34, 34, 36, 255), surfBase: 246, surfGain: 1.0, surfK: 1,
		line: c8(255, 255, 255, 14), bg: stops(0.0, "#6f7a86", 0.5, "#555d66", 1.0, "#40464f"),
		blobs:   []blob{{0.98, 1.05, 0.42, c8(252, 154, 4, 46)}},
		primary: stops(0.0, "#fea204", 1.0, "#ff9003"), onAccent: hx("#222224"),
		dwmDark: true, dwmCaption: 0x00867A6F, dwmBorder: 0x00049AFC, dwmText: 0x00F6ECE6, swatch: [3]mCol{hx("#40464f"), hx("#fc9a04"), hx("#222224")}},
	"prism_glow": {name: "Prism Glow", blurb: "Soft pastel rainbow with white neon glow.", glass: false, dark: true,
		base: hx("#2a2238"), text: hx("#f7f4ff"), mutedA: 160, brand: hx("#f2b8e6"), brandSoft: hx("#ffd3ef"), danger: hx("#ff8aa0"),
		green: hx("#a8f0c6"), amber: hx("#ffd59e"), lavender: hx("#c9a8ff"), rule: hx("#9fd8ff"),
		ink: c8(255, 255, 255, 255), inkK: 0.9, sheenK: 0.25, shadow: c8(40, 20, 60, 255), shadowK: 0.55, surface: c8(255, 255, 255, 255), surfBase: -1, surfGain: 1, surfK: 2.1,
		line:    c8(255, 255, 255, 40),
		bg:      stops(0.0, "#5b3e63", 0.18, "#4e4878", 0.36, "#395b79", 0.54, "#345f58", 0.72, "#575a3b", 0.88, "#60473f", 1.0, "#5b3b57"),
		blobs:   []blob{{0.50, 0.46, 0.55, c8(255, 160, 210, 46)}, {0.12, 0.10, 0.45, c8(200, 170, 255, 40)}, {0.90, 0.85, 0.50, c8(150, 230, 210, 34)}},
		primary: stops(0.0, "#ff9ec7", 0.25, "#ffd59e", 0.5, "#a8f0c6", 0.75, "#9fd8ff", 1.0, "#c9a8ff"), onAccent: hx("#241c33"), prism: true,
		dwmDark: true, dwmCaption: 0x0038222A, dwmBorder: 0x00E6B8F2, dwmText: 0x00FFF4F7, swatch: [3]mCol{hx("#4e4878"), hx("#ff9ec7"), hx("#9fd8ff")}},
	"amoled_dark": {name: "AMOLED Dark", blurb: "True black and pure white, for OLED screens.", glass: false, dark: true,
		base: hx("#000000"), text: hx("#ffffff"), mutedA: 140, brand: hx("#8ea2ff"), brandSoft: hx("#ffffff"), danger: hx("#ff7a85"),
		green: hx("#7fe0b0"), amber: hx("#ffc36b"), lavender: hx("#c9b8ff"), rule: hx("#8a8f99"),
		ink: c8(255, 255, 255, 255), inkK: 0.8, sheenK: 0.08, shadow: c8(0, 0, 0, 255), shadowK: 2.0, surface: c8(10, 10, 12, 255), surfBase: 252, surfGain: 0.4, surfK: 1,
		line: c8(255, 255, 255, 20), bg: stops(0.0, "#000000", 1.0, "#000000"),
		onAccent: hx("#0b0b10"), dwmDark: true, dwmCaption: 0x00000000, dwmBorder: 0x00262626, dwmText: 0x00F5F2F2,
		swatch: [3]mCol{hx("#000000"), hx("#8ea2ff"), hx("#1a1a1e")}},
	"pure_white": {name: "White", blurb: "Clean white, crisp grey edges, a clear blue accent.", glass: false, dark: false,
		base: hx("#ffffff"), text: hx("#17181c"), mutedA: 150, brand: hx("#2f6bff"), brandSoft: hx("#5b8cff"), danger: hx("#d63a4a"),
		green: hx("#16a06a"), amber: hx("#c77712"), lavender: hx("#7a5cff"), rule: hx("#5b6475"),
		ink: c8(20, 22, 30, 255), inkK: 0.75, sheenK: 0, shadow: c8(30, 40, 60, 255), shadowK: 1.0, surface: c8(255, 255, 255, 255), surfBase: 255, surfGain: 0, surfK: 1,
		line: c8(15, 20, 40, 26), bg: stops(0.0, "#ffffff", 1.0, "#f4f5f8"),
		onAccent: hx("#ffffff"), dwmDark: false, dwmCaption: 0x00FFFFFF, dwmBorder: 0x00E6E3E1, dwmText: 0x001C1817,
		swatch: [3]mCol{hx("#ffffff"), hx("#2f6bff"), hx("#e9ebf0")}},
}

func init() {
	for k, t := range themes {
		t.key = k
	}
	// U-W-U: dialog_bg, and its remaps of (120,218,176) the switch, (150,230,195) the ripple, (170,240,210) the glow
	set := func(k, dlg string, on, rip, glow mCol) {
		t := themes[k]
		t.dialog, t.switchOn, t.ripple, t.glowC = hx(dlg), on, rip, glow
	}
	set("liquid_blue", "#1b2038", c8(120, 218, 176, 230), c8(150, 230, 195, 255), c8(170, 240, 210, 255))
	set("minimal_light", "#f7f2fc", c8(124, 108, 242, 230), c8(139, 124, 246, 255), c8(139, 124, 246, 204))
	set("minimal_dark", "#1f2250", c8(157, 140, 248, 230), c8(182, 166, 255, 255), c8(176, 160, 255, 255))
	set("blush_glass", "#fbd3d3", c8(220, 102, 120, 230), c8(220, 102, 120, 255), c8(255, 255, 255, 255))
	set("minimalist_red", "#160807", c8(149, 6, 2, 230), c8(232, 71, 59, 255), c8(232, 71, 59, 255))
	set("charcoal_orange", "#262628", c8(252, 154, 4, 230), c8(252, 154, 4, 255), c8(255, 176, 64, 255))
	set("amoled_dark", "#0c0c0e", c8(142, 162, 255, 230), c8(142, 162, 255, 255), c8(170, 185, 255, 255))
	set("pure_white", "#ffffff", c8(47, 107, 255, 230), c8(47, 107, 255, 255), c8(47, 107, 255, 204))
	set("prism_glow", "#54476a", c8(168, 240, 198, 230), c8(168, 240, 198, 255), c8(255, 255, 255, 255))
}

// T is the active theme (UI thread only).
var T = themes["liquid_blue"]

func themed(c mCol) mCol          { return c }
func themedPaint(p mPaint) mPaint { return p }

func withA(c mCol, a float64) mCol { c.A = a; return c }
func mixC(a, b mCol, t float64) mCol {
	return mCol{a.R + (b.R-a.R)*t, a.G + (b.G-a.G)*t, a.B + (b.B-a.B)*t, a.A + (b.A-a.A)*t}
}

// the U-W-U helpers (alpha in 0..255 as there)
func surface(a float64) mCol {
	if T.surfBase < 0 {
		return withA(c8(255, 255, 255, 255), clampF(a*T.surfK, 0, 255)/255)
	}
	return withA(T.surface, clampF(T.surfBase+(a-11)*T.surfGain, 0, 255)/255)
}
func ink(a float64) mCol   { return withA(T.ink, clampF(a*T.inkK, 0, 255)/255) }
func shade(a float64) mCol { return withA(T.shadow, clampF(a*T.shadowK, 0, 255)/255) }
func sheen(a float64) mCol { return withA(c8(255, 255, 255, 255), clampF(a*T.sheenK, 0, 255)/255) }
func textC() mCol          { return T.text }
func muted() mCol          { return withA(T.text, T.mutedA/255) }
func faint() mCol          { return withA(T.text, T.mutedA/255*0.62) }

// the accent: the theme's own (its primary gradient), or the custom one from the glass settings. A custom accent
// works like the script's coloured glass: its pure colour (accCol) at the share of light it holds back (accK,
// 1 - its darkest channel), so white is perfectly clear glass with no tint at all.
var (
	accCustom bool
	accCol    mCol // the accent as coloured glass: its pure colour, holding back accK of the light
	accK      = 1.0
	accRaw    mCol // the accent itself (the script's --zg-accent): filled buttons, switches, highlights
)

// themeAccent: each theme's own accent, one colour that sits in its palette (used for every accent: filled
// buttons, switches, highlights and the glass's tint, so they always agree); "" keeps the theme's gradient
var themeAccent = map[string]string{
	"liquid_blue": "#6f9cff", "minimal_light": "#7c6cf2", "minimal_dark": "#9d8cf8", "blush_glass": "#d95d72",
	"minimalist_red": "#d33a2c", "charcoal_orange": "#fc9a04", "prism_glow": "", "amoled_dark": "#ffffff",
	"pure_white": "#2f6bff",
}

func setAccent(custom bool, c mCol) {
	accCustom = custom
	accK = 1
	accRaw = mCol{c.R, c.G, c.B, 1}
	if !custom {
		return
	}
	m := math.Min(c.R, math.Min(c.G, c.B)) / 255
	accK = 1 - m
	if accK < .004 {
		accK, accCol = 0, c8(255, 255, 255, 255)
		return
	}
	accCol = mCol{clampF((c.R-m*255)/accK, 0, 255), clampF((c.G-m*255)/accK, 0, 255), clampF((c.B-m*255)/accK, 0, 255), 1}
}

// accA: the accent at position t of its gradient, as a fill of strength a (already scaled for coloured glass)
func accA(t, a float64) mCol { return withA(accentAt(t), a) }

// onAcc: text on an accent fill of strength a: on (nearly) clear glass the normal text, else white or near-black,
// whichever reads better (the script's contrast pick)
func onAcc(a float64) mCol {
	if !accCustom {
		return T.onAccent
	}
	f := mixC(T.base, accRaw, a) // what the label sits on: the accent at the fill's strength (the script's base mix)
	if contrast(f, c8(255, 255, 255, 255)) >= contrast(f, c8(17, 17, 17, 255)) {
		return c8(255, 255, 255, 255)
	}
	return c8(17, 17, 17, 255)
}

func lum(c mCol) float64 {
	f := func(v float64) float64 {
		v /= 255
		if v <= .03928 {
			return v / 12.92
		}
		return math.Pow((v+.055)/1.055, 2.4)
	}
	return .2126*f(c.R) + .7152*f(c.G) + .0722*f(c.B)
}
func contrast(a, b mCol) float64 {
	x, y := lum(a), lum(b)
	return (math.Max(x, y) + .05) / (math.Min(x, y) + .05)
}

func accentAt(t float64) mCol { // the primary gradient (or the brand colour), or the custom accent
	if accCustom {
		return accRaw
	}
	if len(T.primary) == 0 {
		return T.brand
	}
	g := T.primary
	if t <= g[0].pos {
		return g[0].col
	}
	for i := 1; i < len(g); i++ {
		if t <= g[i].pos {
			return mixC(g[i-1].col, g[i].col, (t-g[i-1].pos)/(g[i].pos-g[i-1].pos))
		}
	}
	return g[len(g)-1].col
}

// paintBackdrop renders the theme's backdrop (vertical stops, then the radial blobs, then fine grain) into BGRA at w x h.
// It's rendered at a quarter of the size and scaled up: the gradients are soft, so it looks the same and a 4K window
// redraws its backdrop in a few milliseconds when it's resized.
func paintBackdrop(w, h int, grain float64, dim float64, tint mCol, tintAmt float64, reuse []byte, wi *wallImg, wblur float64) []byte {
	// the theme's gradient is soft, so a quarter-size picture scaled up is the same; a wallpaper has detail: full
	// size, or half when it's blurred a lot
	f := 4
	if wi != nil { // (shrunk so the blur stays within ~4 texels there: wider, the blur's taps make a grid of dots)
		f = clampI(int(math.Ceil(wblur/4)), 1, 4)
	}
	sw, sh := max(2, (w+f-1)/f), max(2, (h+f-1)/f)
	small := make([]float32, sw*sh*3)
	span := math.Max(float64(w), float64(h))
	if wi != nil { // the wallpaper: covering the window, blurred, the tint laid over at its strength, then dimmed
		ws := wallSample(wi, w, h, sw, sh, float64(f), wblur)
		for i := 0; i < len(small); i += 3 {
			r, g, b := float64(ws[i]), float64(ws[i+1]), float64(ws[i+2])
			r, g, b = r+(tint.R-r)*tintAmt, g+(tint.G-g)*tintAmt, b+(tint.B-b)*tintAmt
			k := 1 - dim
			small[i], small[i+1], small[i+2] = float32(r*k), float32(g*k), float32(b*k)
		}
	}
	parallelRows(0, sh, func(ya, yb int) {
		if wi != nil {
			return
		}
		for y := ya; y < yb; y++ {
			py := (float64(y) + .5) * float64(f)
			t := py / float64(h)
			c := T.bg[0].col
			for i := 1; i < len(T.bg); i++ {
				if t <= T.bg[i].pos || i == len(T.bg)-1 {
					a, b := T.bg[i-1], T.bg[i]
					k := clampF((t-a.pos)/math.Max(1e-6, b.pos-a.pos), 0, 1)
					c = mixC(a.col, b.col, k)
					break
				}
			}
			for x := 0; x < sw; x++ {
				px := (float64(x) + .5) * float64(f)
				r, g, b := c.R, c.G, c.B
				for _, bl := range T.blobs {
					d := math.Hypot(px-bl.fx*float64(w), py-bl.fy*float64(h)) / (bl.fr * span)
					if d >= 1 {
						continue
					}
					var a float64 // 0 -> A, .45 -> .38A, 1 -> 0
					if d < .45 {
						a = bl.col.A * (1 - (1-.38)*d/.45)
					} else {
						a = bl.col.A * .38 * (1 - (d-.45)/.55)
					}
					r, g, b = r+(bl.col.R-r)*a, g+(bl.col.G-g)*a, b+(bl.col.B-b)*a
				}
				if tintAmt > 0 { // the glass settings' tint over the backdrop
					r, g, b = r+(tint.R-r)*tintAmt*.35, g+(tint.G-g)*tintAmt*.35, b+(tint.B-b)*tintAmt*.35
				}
				k := 1 - dim*.5
				i := (y*sw + x) * 3
				small[i], small[i+1], small[i+2] = float32(r*k), float32(g*k), float32(b*k)
			}
		}
	})
	out := reuse
	if cap(out) >= w*h*4 {
		out = out[:w*h*4]
	} else {
		out = make([]byte, w*h*4)
	}
	wide := widenRows(small, sw, sh, w, f)
	parallelRows(0, h, func(y0, y1 int) { upscaleRows(wide, sh, out, w, f, y0, y1) })
	if grain > 0 { // film grain hides banding: a fixed 128 x 128 tile (so redraws don't shimmer), added as integers
		amp := int32(grain * 255)
		var tile [128 * 128]int8
		var sd uint32 = 0x9E3779B9
		for i := range tile {
			sd ^= sd << 13
			sd ^= sd >> 17
			sd ^= sd << 5
			tile[i] = int8(int32(sd&1023)*amp/1023 - amp/2)
		}
		parallelRows(0, h, func(y0, y1 int) {
			for y := y0; y < y1; y++ {
				tr := tile[(y&127)*128:]
				o := y * w * 4
				for x := 0; x < w; x++ {
					n := int32(tr[x&127])
					for c := 0; c < 3; c++ {
						v := int32(out[o+c]) + n
						if v < 0 {
							v = 0
						} else if v > 255 {
							v = 255
						}
						out[o+c] = byte(v)
					}
					o += 4
				}
			}
		})
	}
	return out
}

// widenRows: every small row widened to w (horizontal pass), BGRA uint32, B in the low byte
func widenRows(small []float32, sw, sh, w, f int) [][]uint32 {
	x0s, x1s := make([]int32, w), make([]int32, w)
	ts := make([]float32, w)
	for x := 0; x < w; x++ {
		fx := (float64(x)+.5)/float64(f) - .5
		x0 := clampI(int(math.Floor(fx)), 0, sw-1)
		x0s[x], x1s[x] = int32(x0*3), int32(min(x0+1, sw-1)*3)
		ts[x] = float32(clampF(fx-float64(x0), 0, 1))
	}
	rows := make([][]uint32, sh)
	parallelRows(0, sh, func(a, b int) {
		for sy := a; sy < b; sy++ {
			r := make([]uint32, w)
			src := small[sy*sw*3:]
			for x := range r {
				i0, i1, t := x0s[x], x1s[x], ts[x]
				bb := src[i0+2]*(1-t) + src[i1+2]*t
				gg := src[i0+1]*(1-t) + src[i1+1]*t
				rr := src[i0]*(1-t) + src[i1]*t
				r[x] = 0xFF000000 | uint32(clamp8(rr))<<16 | uint32(clamp8(gg))<<8 | uint32(clamp8(bb))
			}
			rows[sy] = r
		}
	})
	return rows
}

// upscaleRows: output rows [ya, yb) mix two widened rows, two channels at a time
func upscaleRows(wide [][]uint32, sh int, out []byte, w, f, ya, yb int) {
	for y := ya; y < yb; y++ {
		fy := (float64(y)+.5)/float64(f) - .5
		y0 := clampI(int(math.Floor(fy)), 0, sh-1)
		y1 := min(y0+1, sh-1)
		k := uint32(clampF(fy-float64(y0), 0, 1) * 256)
		ki := 256 - k
		a, b := wide[y0], wide[y1]
		d := unsafe.Slice((*uint32)(unsafe.Pointer(&out[y*w*4])), w)
		for i := range d {
			x, z := a[i], b[i]
			rb := ((x&0x00FF00FF)*ki + (z&0x00FF00FF)*k) >> 8 & 0x00FF00FF
			ga := ((x>>8&0x00FF00FF)*ki + (z>>8&0x00FF00FF)*k) & 0xFF00FF00
			d[i] = rb | ga
		}
	}
}

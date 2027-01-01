package main

// Custom themes: the + after the last theme makes a new one from what's showing now. Each keeps its own name, the
// theme it's built on and every liquid glass setting (its own wallpaper too), so switching between them brings each
// back exactly. Its card shows a small picture of its backdrop, made once and kept as a PNG next to the settings;
// it's only made again when something it shows changes.

import (
	"bytes"
	"fmt"
	"image"
	"image/png"
	"math"
	"os"
	"path/filepath"
	"strings"
	"time"
)

type CustomTheme struct {
	ID       string        `json:"id"`
	Name     string        `json:"name"`
	Base     string        `json:"base"` // the built-in theme it's built on
	Glass    GlassSettings `json:"glass"`
	ThumbKey string        `json:"thumbKey"`
}

func isCustom(key string) bool { return strings.HasPrefix(key, "c:") }

func (u *UI) custom(key string) *CustomTheme {
	if !isCustom(key) {
		return nil
	}
	for i := range u.set.Custom {
		if u.set.Custom[i].ID == key[2:] {
			return &u.set.Custom[i]
		}
	}
	return nil
}

// baseKey: the built-in theme a key draws its colours from
func (u *UI) baseKey(key string) string {
	if ct := u.custom(key); ct != nil {
		if themes[ct.Base] != nil {
			return ct.Base
		}
		return "liquid_blue"
	}
	if themes[key] == nil {
		return "liquid_blue"
	}
	return key
}

func themesDir() string { return filepath.Join(filepath.Dir(settingsPath()), "themes") }

// The liquid glass settings are shared by every theme, unless a theme has its own: every custom theme does, and a
// built-in one once Save to theme is pressed on it. Whatever's showing is u.set.Glass; it goes back where it belongs
// as the theme changes.
func (u *UI) ownGlass(key string) bool {
	if isCustom(key) {
		return u.custom(key) != nil
	}
	_, ok := u.set.ThemeGlass[key]
	return ok
}

// stashGlass: the showing glass back into its place (the theme's own, or the shared set)
func (u *UI) stashGlass() {
	key := u.set.Theme
	switch {
	case u.custom(key) != nil:
		u.custom(key).Glass = u.set.Glass
	case u.ownGlass(key):
		u.set.ThemeGlass[key] = u.set.Glass
	default:
		g := u.set.Glass
		u.set.SharedGlass = &g
	}
}

func (u *UI) glassFor(key string) GlassSettings {
	if ct := u.custom(key); ct != nil {
		return ct.Glass
	}
	if g, ok := u.set.ThemeGlass[key]; ok {
		return g
	}
	if u.set.SharedGlass != nil {
		return *u.set.SharedGlass
	}
	return u.set.Glass
}

func (u *UI) switchTheme(key string) {
	if key == u.set.Theme {
		return
	}
	u.stashGlass()
	u.stashSwitch()
	u.set.Glass = u.glassFor(key)
	u.takeSwitch(key)
	u.startWipe(key)
}

// saveGlassToTheme: this theme keeps the glass settings as they are now (and its own from here on)
func (u *UI) saveGlassToTheme() {
	key := u.set.Theme
	if ct := u.custom(key); ct != nil {
		ct.Glass = u.set.Glass
	} else {
		if u.set.ThemeGlass == nil {
			u.set.ThemeGlass = map[string]GlassSettings{}
		}
		u.set.ThemeGlass[key] = u.set.Glass
	}
	u.save()
	u.say("Saved these glass settings to " + u.themeName(key) + ".")
}

// useSharedGlass: a built-in theme goes back to the glass every theme shares
func (u *UI) useSharedGlass() {
	key := u.set.Theme
	if _, ok := u.set.ThemeGlass[key]; !ok {
		return
	}
	delete(u.set.ThemeGlass, key)
	if u.set.SharedGlass != nil {
		u.set.Glass = *u.set.SharedGlass
	}
	u.applyTheme()
	u.save()
	u.say(u.themeName(key) + " uses the shared glass settings again.")
}

func (u *UI) themeName(key string) string {
	if ct := u.custom(key); ct != nil {
		return ct.Name
	}
	if t := themes[key]; t != nil {
		return t.name
	}
	return key
}

// newCustomTheme: a copy of what's showing now (its wallpaper copied too), opened at once
func (u *UI) newCustomTheme() {
	id := fmt.Sprintf("%x", time.Now().UnixNano())
	n := len(u.set.Custom) + 1
	name := fmt.Sprintf("Custom %d", n)
	for taken := true; taken; {
		taken = false
		for _, c := range u.set.Custom {
			if c.Name == name {
				n++
				name, taken = fmt.Sprintf("Custom %d", n), true
			}
		}
	}
	g := u.set.Glass
	if g.Wallpaper != "" {
		if p, err := copyWallpaper(g.Wallpaper, id); err == nil {
			g.Wallpaper = p
		} else {
			g.Wallpaper = ""
		}
	}
	// the theme it's built on: the one showing (a custom one's own base)
	ct := CustomTheme{ID: id, Name: name, Base: u.baseKey(u.set.Theme), Glass: g}
	u.stashGlass()
	if u.ownSwitch(u.set.Theme) { // (made from what's showing: its page switch too)
		u.stashSwitch()
		u.set.ThemeSwitch["c:"+id] = *u.sw()
	}
	u.set.Custom = append(u.set.Custom, ct)
	u.set.Glass = g
	u.startWipe("c:" + id)
}

func (u *UI) deleteCustomTheme(key string) {
	ct := u.custom(key)
	if ct == nil {
		return
	}
	delete(u.set.ThemeSwitch, key)
	if strings.HasPrefix(ct.Glass.Wallpaper, themesDir()) {
		os.Remove(ct.Glass.Wallpaper)
	}
	os.Remove(filepath.Join(themesDir(), ct.ID+".png"))
	delete(thumbs, ct.ID)
	base := ct.Base
	for i := range u.set.Custom {
		if u.set.Custom[i].ID == ct.ID {
			u.set.Custom = append(u.set.Custom[:i], u.set.Custom[i+1:]...)
			break
		}
	}
	if u.set.Theme == key { // back to the theme it was built on
		u.set.Glass = u.glassFor(base)
		u.takeSwitch(base)
		u.set.Theme = ""
		u.startWipe(base)
	}
	u.save()
}

// copyWallpaper: a theme's own copy of an image (themes\<id>.<ext>)
func copyWallpaper(src, id string) (string, error) {
	os.MkdirAll(themesDir(), 0o755)
	b, err := os.ReadFile(src)
	if err != nil {
		return "", err
	}
	for _, e := range []string{".png", ".jpg", ".jpeg", ".gif"} {
		os.Remove(filepath.Join(themesDir(), id+e))
	}
	dst := filepath.Join(themesDir(), id+strings.ToLower(filepath.Ext(src)))
	return dst, os.WriteFile(dst, b, 0o644)
}

// ---- the card's picture
type thumb struct {
	key   string
	w, h  int
	pix   []byte // BGRA
	acc   mCol
	accOK bool
}

var thumbs = map[string]*thumb{}

func thumbKeyOf(ct *CustomTheme, w, h int) string {
	g := ct.Glass
	mt := ""
	if g.Wallpaper != "" {
		if st, ok := statCache[g.Wallpaper]; ok && time.Since(st.at) < 3*time.Second {
			mt = st.v
		} else {
			if fi, err := os.Stat(g.Wallpaper); err == nil {
				mt = fmt.Sprint(fi.ModTime().UnixNano(), fi.Size())
			}
			statCache[g.Wallpaper] = statC{time.Now(), mt}
		}
	}
	return fmt.Sprintf("%s|%s|%s|%.3f|%.3f|%s|%.3f|%.3f|%dx%d", ct.Base, g.Wallpaper, mt, g.Blur, g.Dim, g.Tint, g.TintAmt, g.Grain, w, h)
}

// customThumb: the backdrop of a custom theme at card size - from memory, else from its PNG, else made (and saved)
func (u *UI) customThumb(ct *CustomTheme, w, h int) *thumb {
	key := thumbKeyOf(ct, w, h)
	if t := thumbs[ct.ID]; t != nil && t.key == key {
		return t
	}
	pngPath := filepath.Join(themesDir(), ct.ID+".png")
	if ct.ThumbKey == key {
		if b, err := os.ReadFile(pngPath); err == nil {
			if img, err := png.Decode(bytes.NewReader(b)); err == nil {
				if t := thumbFromImage(img, key); t != nil && t.w == w && t.h == h {
					thumbs[ct.ID] = t
					return t
				}
			}
		}
	}
	// make it: the backdrop as that theme would paint it (its own colours, wallpaper, blur, tint and dim)
	saved, savedWall := T, wall
	T = themes[u.baseKey("c:"+ct.ID)]
	g := ct.Glass
	var wi *wallImg
	if g.Wallpaper != "" {
		wall = nil
		wi = loadWall(g.Wallpaper)
	}
	k := float64(w) / 1600 // the blur as it looks on a whole window, at this size
	pix := paintBackdrop(w, h, g.Grain, g.Dim, hx(g.Tint), g.TintAmt, nil, wi, g.Blur*u.s*k)
	T, wall = saved, savedWall
	t := &thumb{key: key, w: w, h: h, pix: pix}
	thumbs[ct.ID] = t
	kept := append([]byte(nil), pix...)
	job48("theme picture", func() { // kept on disk for the next start
		pix, p := kept, pngPath
		img := image.NewRGBA(image.Rect(0, 0, w, h))
		for i := 0; i < w*h; i++ {
			img.Pix[i*4], img.Pix[i*4+1], img.Pix[i*4+2], img.Pix[i*4+3] = pix[i*4+2], pix[i*4+1], pix[i*4], 255
		}
		var b bytes.Buffer
		if png.Encode(&b, img) == nil {
			os.MkdirAll(filepath.Dir(p), 0o755)
			os.WriteFile(p, b.Bytes(), 0o644)
		}
	})
	ct.ThumbKey = key
	u.save()
	return t
}

func thumbFromImage(img image.Image, key string) *thumb {
	b := img.Bounds()
	w, h := b.Dx(), b.Dy()
	if w < 1 || h < 1 {
		return nil
	}
	t := &thumb{key: key, w: w, h: h, pix: make([]byte, w*h*4)}
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			r, g, bl, _ := img.At(b.Min.X+x, b.Min.Y+y).RGBA()
			o := (y*w + x) * 4
			t.pix[o], t.pix[o+1], t.pix[o+2], t.pix[o+3] = byte(bl>>8), byte(g>>8), byte(r>>8), 255
		}
	}
	return t
}

// accentOf: the accent a custom theme shows (its wallpaper's, its custom one, or its base theme's)
func accentOf(ct *CustomTheme) mCol {
	base := themes[ct.Base]
	if base == nil {
		base = themes["liquid_blue"]
	}
	g := ct.Glass
	if g.AccentAuto {
		if g.Wallpaper != "" {
			if w := wall; w != nil && w.path == g.Wallpaper {
				return w.accent
			}
			if t := thumbs[ct.ID]; t != nil { // (no need to load the image for this: the picture's own colours)
				if !t.accOK {
					t.acc, t.accOK = wallAccent(&wallImg{w: t.w, h: t.h, rgb: thumbRGB(t)}), true
				}
				return t.acc
			}
		}
		return base.brand
	}
	return hx(g.AccentCustom)
}

func thumbRGB(t *thumb) []uint8 {
	o := make([]uint8, t.w*t.h*3)
	for i := 0; i < t.w*t.h; i++ {
		o[i*3], o[i*3+1], o[i*3+2] = t.pix[i*4+2], t.pix[i*4+1], t.pix[i*4]
	}
	return o
}

// customCard: like a built-in theme's card, over the theme's own backdrop
func (a *appUI) customCard(c *mCanvas, r rect, ct *CustomTheme) {
	u := a.u
	s := u.s
	key := "c:" + ct.ID
	id := "theme:" + key
	u.piece(c, r)
	hv := u.ease(id+"#h", b2f(u.hovered(id)), 18)
	on := u.set.Theme == key
	base := themes[u.baseKey(key)]
	u.mark(id, r, newH().f(hv, r.w, r.h).b(on).s(key, ct.Name, ct.Base, thumbKeyOf(ct, int(r.w), int(r.h))).h)
	u.addHit(id, r, true, ct.Name+" (your theme, built on "+base.name+")")
	if u.clicked == id && !on {
		u.switchTheme(key)
	}
	if c.NoDraw || u.warming {
		return
	}
	tw, th := int(math.Ceil(r.w)), int(math.Ceil(r.h))
	t := u.customThumb(ct, tw, th)
	x0, y0 := int(math.Floor(r.x)), int(math.Floor(r.y))
	c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, 16*s)}, fnPaint(func(px, py float64) mCol {
		ix, iy := clampI(int(px)-x0, 0, t.w-1), clampI(int(py)-y0, 0, t.h-1)
		o := (iy*t.w + ix) * 4
		return mCol{float64(t.pix[o+2]), float64(t.pix[o+1]), float64(t.pix[o]), 1}
	}))
	cardC := mCol{255, 255, 255, .16}
	if base.surfBase >= 0 {
		cardC = withA(base.surface, clampF(base.surfBase, 0, 255)/255*.9)
	}
	c.fill([][]mPt{roundRect(r.x+14*s, r.y+14*s, r.w-28*s, 44*s, 10*s)}, solid(cardC))
	acc := accentOf(ct)
	c.fill([][]mPt{roundRect(r.x+24*s, r.y+26*s, 70*s, 20*s, 10*s)}, solid(acc))
	c.fill([][]mPt{roundRect(r.x+104*s, r.y+31*s, r.w-142*s, 10*s, 5*s)}, solid(withA(base.text, .35)))
	// the name on a soft band, so it reads over any picture
	c.fill([][]mPt{roundRect(r.x, r.y+r.h-54*s, r.w, 54*s, 16*s)}, linear(mPt{0, r.y + r.h - 54*s}, mPt{0, r.y + r.h}, withA(base.base, 0), withA(base.base, .55)))
	c.text(u.font(true), 14*s, r.x+16*s, r.y+r.h-36*s, fitText(u.font(true), 14*s, ct.Name, r.w-32*s), base.text)
	c.text(u.fontR, 11.5*s, r.x+16*s, r.y+r.h-16*s, fitText(u.fontR, 11.5*s, "Your theme · "+base.name, r.w-32*s), withA(base.text, base.mutedA/255))
	if on || hv > .01 {
		c.outline(roundRect(r.x+1, r.y+1, r.w-2, r.h-2, 16*s), true, (1.5+1.5*b2f(on))*s, false, solid(withA(u.accent, math.Max(b2f(on), hv*.6))))
	}
}

// newThemeCard: the + that makes a custom theme from what's showing
func (a *appUI) newThemeCard(c *mCanvas, r rect) {
	u := a.u
	s := u.s
	id := "theme:new"
	u.piece(c, r)
	hv := u.ease(id+"#h", b2f(u.hovered(id)), 18)
	u.mark(id, r, newH().f(hv).h)
	u.addHit(id, r, true, "A theme of your own: this one's look and glass settings, with its own wallpaper, kept separately")
	if u.clicked == id {
		u.newCustomTheme()
	}
	if c.NoDraw {
		return
	}
	c.fill([][]mPt{roundRect(r.x, r.y, r.w, r.h, 16*s)}, solid(ink(6+8*hv)))
	// a dashed rim
	per := 2 * (r.w + r.h)
	n := int(per / (10 * s))
	for i := 0; i < n; i += 2 {
		p0, p1 := float64(i)/float64(n)*per, float64(i+1)/float64(n)*per
		pt := func(d float64) mPt {
			switch {
			case d < r.w:
				return mPt{r.x + d, r.y + 1}
			case d < r.w+r.h:
				return mPt{r.x + r.w - 1, r.y + d - r.w}
			case d < 2*r.w+r.h:
				return mPt{r.x + r.w - (d - r.w - r.h), r.y + r.h - 1}
			}
			return mPt{r.x + 1, r.y + r.h - (d - 2*r.w - r.h)}
		}
		c.stroke([]mPt{pt(p0), pt(p1)}, false, 1.2*s, solid(ink(40+40*hv)))
	}
	cx, cy := r.cx(), r.cy()-10*s
	k := 11 * s
	col := mixC(muted(), textC(), hv)
	c.stroke([]mPt{{cx - k, cy}, {cx + k, cy}}, false, 2.2*s, solid(col))
	c.stroke([]mPt{{cx, cy - k}, {cx, cy + k}}, false, 2.2*s, solid(col))
	u.textC(c, rect{r.x, cy + 18*s, r.w, 20 * s}, "New theme", 13, col, true)
}

// customEditor: the showing custom theme's name, the theme it's built on, and Delete
func (a *appUI) customEditor(c *mCanvas, r rect, ct *CustomTheme) float64 {
	u := a.u
	s := u.s
	y := r.y
	h := 34 * s
	lw := 90 * s
	u.mark("ce:lbl", rect{r.x, y, r.w, h}, newH().s(ct.Name, ct.Base).h)
	u.piece(c, rect{r.x, y, r.w, h}) // the whole row rises as one piece of the page intro (its labels showed before it came in)
	u.noPiece++
	defer func() { u.noPiece-- }()
	if !c.NoDraw {
		u.textAt(c, r.x+4*s, y+h/2, "Name", 13, muted(), false)
	}
	nw := math.Min(280*s, r.w*.3)
	key := "c:" + ct.ID
	u.textBox(c, "ce:name", rect{r.x + lw, y, nw, h}, ct.Name, false, true, "Name this theme", func(v string) {
		if v = strings.TrimSpace(v); v != "" {
			if c := u.custom(key); c != nil {
				c.Name = v
				u.save()
				u.changed = true
			}
		}
	})
	bx := r.x + lw + nw + 24*s
	if !c.NoDraw {
		u.textAt(c, bx, y+h/2, "Built on", 13, muted(), false)
	}
	var names []string
	sel := 0
	for i, k := range themeOrder {
		names = append(names, themes[k].name)
		if k == ct.Base {
			sel = i
		}
	}
	dw := math.Min(220*s, r.w*.25)
	u.dropdown(c, "ce:base", rect{bx + 70*s, y, dw, h}, names, sel, true, "The theme whose colours, cards and text this one uses", func(i int) {
		if c := u.custom(key); c != nil {
			c.Base = themeOrder[i]
			u.startWipe(key) // (as a pick of another theme)
			u.save()
			u.changed = true
		}
	})
	if u.btn(c, "ce:del", rect{r.x + r.w - 150*s, y, 150 * s, h}, "Delete theme", stDanger, true, "Removes this theme (and its copy of the wallpaper)") {
		u.deleteCustomTheme(key)
	}
	return h + 18*s
}

type statC struct {
	at time.Time
	v  string
}

var statCache = map[string]statC{}

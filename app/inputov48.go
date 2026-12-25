package main

import (
	"bytes"
	"compress/gzip"
	"compress/zlib"
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/gob"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"net"
	"net/http"
	"net/url"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
)

// The input overlay (keys, mouse buttons, wheel, mouse pad) drawn by Clipper itself. A browser had to run for it all the time, and with
// the mouse pad on it redrew with every movement of the mouse. Here its page is opened once, to take a picture of every part as it looks
// idle and pressed (bakeInput48); from then on Clipper listens to input-overlay-ws and puts those pictures together: only the part that
// changed, at most 60 times a second, and nothing at all while nothing is pressed or moved. A link that uses something this doesn't draw
// (gamepads, analog keys, an input history, an animated pad) keeps its browser.

const widgetOrigin48 = "https://overlay.girlglock.com"

var errInput48 = errors.New("needs the browser")

type inputEl48 struct { // one part, as the link lists it
	kind string   // key, scroll or pad
	keys []string // what presses it
	dir  int      // scroll: only up (-1), only down (1), both (0)
	top  bool     // comes in front of the rest while it's pressed
}
type inputCfg48 struct {
	host, token      string
	els              []inputEl48
	padW, padH       float64
	sens, fade, long float64
	pan, m1          bool
	tex              string
	zoom, opacity    float64
	glow, font       [3]uint8
	speed            float64
	analogOff        bool
}

// unzip48: base64 (the web's) of a zlib stream
func unzip48(s string) ([]byte, error) {
	b, err := base64.RawURLEncoding.DecodeString(strings.TrimRight(strings.NewReplacer("+", "-", "/", "_").Replace(s), "="))
	if err != nil {
		return nil, err
	}
	z, err := zlib.NewReader(bytes.NewReader(b))
	if err != nil {
		return nil, err
	}
	return io.ReadAll(io.LimitReader(z, 1<<20))
}

func rgb48(s string, def [3]uint8) [3]uint8 {
	s = strings.TrimPrefix(s, "#")
	if len(s) < 6 {
		return def
	}
	n, err := strconv.ParseUint(s[:6], 16, 32)
	if err != nil {
		return def
	}
	return [3]uint8{uint8(n >> 16), uint8(n >> 8), uint8(n)}
}

// inputLink48 reads a link of the overlay's page; errInput48 (wrapped) for one that needs the browser
func inputLink48(raw string) (*inputCfg48, error) {
	no := func(why string) (*inputCfg48, error) { return nil, fmt.Errorf("%s: %w", why, errInput48) }
	u, err := url.Parse(raw)
	if err != nil {
		return no("link")
	}
	outer := u.Query()
	vals := map[string]string{}
	if c := outer.Get("cfg"); c != "" {
		b, err := unzip48(c)
		if err != nil {
			return no("settings")
		}
		for _, kv := range strings.Split(string(b), "&") {
			k, v, _ := strings.Cut(kv, "=")
			if v, err = url.QueryUnescape(v); err == nil && vals[k] == "" {
				vals[k] = v
			}
		}
	} else {
		for k := range outer {
			vals[k] = outer.Get(k)
		}
	}
	if vals["keyLayout"] == "" {
		vals["keyLayout"] = outer.Get("keyLayout")
	}
	get := func(def string, names ...string) string { // (each setting has its name of today and older ones)
		for _, n := range names {
			if vals[n] != "" {
				return vals[n]
			}
		}
		return def
	}
	num := func(def float64, names ...string) float64 {
		if v, err := strconv.ParseFloat(get("", names...), 64); err == nil && !math.IsNaN(v) && !math.IsInf(v, 0) {
			return v
		}
		return def
	}
	c := &inputCfg48{host: outer.Get("ws"), token: vals["wsauth"],
		sens: num(100, "mouse_trail_sensitivity", "mousetrailsensitivity") / 100, fade: num(600, "mouse_trail_fade_duration", "mousetrailfadeout"),
		long: num(150, "mouse_trail_length", "mousetraillength"), pan: get("wrap", "mouse_trail_mode", "mousetrailmode") == "pan",
		m1: get("", "mouse_trail_highlight_m1", "mousetrailm1highlight") == "1", tex: get("", "mouse_pad_texture_url", "mousepadtexture"),
		zoom: num(1, "mouse_pad_texture_zoom", "mousepadtexturezoom"), opacity: clampF(num(1, "mouse_pad_texture_opacity", "mousepadtextureopacity"), 0, 1),
		glow: rgb48(get("", "key_glow_color", "activecolor"), [3]uint8{0x8b, 0x5c, 0xf6}), font: rgb48(get("", "key_active_font_color", "fontcolor"), [3]uint8{255, 255, 255}),
		speed:     num(100, "key_animation_speed", "animationspeed", "speed"),
		analogOff: get("", "analog_force_disable", "forcedisableanalog") == "1"}
	if v, err := url.PathUnescape(c.tex); err == nil {
		c.tex = v
	}
	if c.speed <= 0 || c.zoom <= 0 || c.long <= 0 || c.sens == 0 || c.host == "" {
		return no("settings")
	}
	if get("", "mouse_show_distance", "showmousedistance") == "1" {
		return no("mouse distance")
	}
	file, _, _ := strings.Cut(strings.ToLower(c.tex), "?")
	for _, e := range []string{".gif", ".mp4", ".webm", ".ogg"} {
		if strings.HasSuffix(file, e) {
			return no("animated mouse pad")
		}
	}
	lay := []byte(vals["keyLayout"])
	if len(lay) == 0 {
		return no("older layout")
	}
	if lay[0] != '[' {
		if lay, err = unzip48(string(lay)); err != nil {
			return no("layout")
		}
	}
	var items []json.RawMessage
	if json.Unmarshal(lay, &items) != nil || len(items) == 0 || len(items) > 200 {
		return no("layout")
	}
	for _, it := range items {
		var typ string
		var top bool
		var w, h float64 = 1, 1
		if tup := []any(nil); json.Unmarshal(it, &tup) == nil && len(tup) > 0 {
			typ, _ = tup[0].(string)
			if s, ok := tup[len(tup)-1].(string); ok && s == "top" && len(tup) > 1 {
				top, tup = true, tup[:len(tup)-1]
			}
			if typ == "mouse_pad" && len(tup) > 2 {
				w, _ = tup[1].(float64)
				h, _ = tup[2].(float64)
			}
		} else {
			var o struct {
				Type      string
				W, H      *float64
				MoveToTop bool
			}
			if json.Unmarshal(it, &o) != nil {
				return no("layout")
			}
			typ, top = o.Type, o.MoveToTop
			if o.W != nil {
				w = *o.W
			}
			if o.H != nil {
				h = *o.H
			}
		}
		if typ == "$" {
			continue
		}
		el := inputEl48{kind: "key", top: top}
		for _, k := range strings.Split(typ, "|") {
			switch {
			case k == "scroller" || k == "scroll_updown" || k == "scroll_up" || k == "scroll_down":
				el.kind = "scroll"
				el.dir = map[string]int{"scroll_up": -1, "scroll_down": 1}[k]
				if k == "scroller" {
					el.keys = append(el.keys, "mouse_middle")
				}
			case k == "mouse_pad" && typ == k:
				el.kind = "pad"
				if c.padW > 0 {
					return no("two mouse pads")
				}
				c.padW, c.padH = w*50, h*50
			case k != "mouse_side" && k != "mouse_pad" && (strings.HasPrefix(k, "key_") || strings.HasPrefix(k, "mouse_")):
				el.keys = append(el.keys, k)
			default:
				return no(typ)
			}
		}
		c.els = append(c.els, el)
	}
	if len(c.els) == 0 {
		return no("layout")
	}
	return c, nil
}

// ---- the pictures of its parts

type sprite48 struct { // B, G, R, A, colours multiplied by opacity
	X, Y, W, H int
	Pix        []byte
}
type inputPart48 struct {
	Box    [4]float64  // idle: x, y, width, height in the 800 x 450 picture
	SX, SY float64     // how much larger it is pressed
	Pic    [4]sprite48 // idle, pressed (or scrolled up), scrolled down, a wheel pressed with a key
}
type inputBake48 struct {
	V         int
	Keys      map[int]string // the server's key numbers: the layout's names
	Buttons   map[int]string
	Parts     []inputPart48
	Pad       [3]float64 // where the pad's drawing starts, and how many of the picture's pixels one of its own is
	Clip      [5]float64 // its inside: x, y, width, height, corner
	Tex       []byte     // the pad's picture, W x H: B, G, R, A, multiplied
	TexW      int
	TexH      int
	TexNW     int          // how wide it is itself (kept smaller when it's shown smaller)
	TexFailed bool         // (it couldn't be loaded this time)
	Digits    [11]sprite48 // the wheel's count: 0-9 and x, from (0, 0)
	Wide      [11]float64
	Tall      float64
	Up, Down  [2]float64 // where a count starts (up: its top left; down: its bottom right)
}

const inputBakeV48 = 1

func inputKey48(raw string) string {
	u, err := url.Parse(raw)
	if err != nil {
		return ""
	}
	q := u.Query()
	q.Del("ws")
	return fmt.Sprintf("%x", sha256.Sum256([]byte(itoa(inputBakeV48)+u.Scheme+u.Host+u.Path+q.Encode())))[:40]
}
func loadBake48(path string, c *inputCfg48) *inputBake48 {
	f, err := os.Open(path)
	if err != nil {
		return nil
	}
	defer f.Close()
	z, err := gzip.NewReader(f)
	if err != nil {
		return nil
	}
	b := new(inputBake48)
	if gob.NewDecoder(io.LimitReader(z, 256<<20)).Decode(b) != nil || !b.ok(c) {
		return nil
	}
	return b
}
func (b *inputBake48) ok(c *inputCfg48) bool {
	if b.V != inputBakeV48 || len(b.Parts) != len(c.els) || len(b.Keys) == 0 || len(b.Tex) != b.TexW*b.TexH*4 {
		return false
	}
	good := func(s sprite48) bool {
		return s.X >= 0 && s.Y >= 0 && s.W >= 0 && s.H >= 0 && s.X+s.W <= 800 && s.Y+s.H <= 450 && len(s.Pix) == s.W*s.H*4
	}
	for i, p := range b.Parts {
		for _, s := range p.Pic {
			if !good(s) {
				return false
			}
		}
		if p.Box[2] <= 0 || p.Box[3] <= 0 || c.els[i].kind != "pad" && (p.SX <= .05 || p.SY <= .05 || p.SX > 20 || p.SY > 20) {
			return false
		}
	}
	for _, s := range b.Digits {
		if !good(s) {
			return false
		}
	}
	return c.padW == 0 || b.Pad[2] > 0
}
func (b *inputBake48) save(path string) error {
	var o bytes.Buffer
	z, _ := gzip.NewWriterLevel(&o, gzip.BestSpeed)
	if err := gob.NewEncoder(z).Encode(b); err != nil {
		return err
	}
	if err := z.Close(); err != nil {
		return err
	}
	tmp := path + ".tmp"
	if err := os.WriteFile(tmp, o.Bytes(), 0600); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// ---- putting them together

type box48 struct{ x0, y0, x1, y1 int }

func (b box48) empty() bool { return b.x1 <= b.x0 || b.y1 <= b.y0 }
func (b box48) join(o box48) box48 {
	if b.empty() {
		return o
	} else if o.empty() {
		return b
	}
	return box48{min(b.x0, o.x0), min(b.y0, o.y0), max(b.x1, o.x1), max(b.y1, o.y1)}
}
func (b box48) cut(o box48) box48 {
	return box48{max(b.x0, o.x0), max(b.y0, o.y0), min(b.x1, o.x1), min(b.y1, o.y1)}
}
func (s *sprite48) box() box48 { return box48{s.X, s.Y, s.X + s.W, s.Y + s.H} }

const inW48, inH48 = 800, 450

type partState48 struct {
	k, from, to float64 // how far it's pressed
	t0, dur     float64
	face        int // which pressed picture
	front       int // in front of the rest since (0: in its place)
}
type trailPt48 struct {
	dx, dy  float64 // how far the mouse came to here (wrap: where it is)
	t, d    float64
	m1, cut bool // cut: it came round the edge
}

type inputView48 struct {
	c              *inputCfg48
	b              *inputBake48
	parts          []partState48
	byKey          map[string][]int
	down           map[int]bool // keys and (from 1000 up) mouse buttons
	left           bool
	fronts         int
	pad            int
	panX, panY     float64
	curX, curY     float64
	atRest         bool // wrap: the pointer starts again from the middle
	trail          []trailPt48
	padDirty, live bool
	lastDir, count int
	offAt, popAt   float64 // the wheel: let go at, its number shown since
	popBox         box48
	cv, tmp        []byte // the picture as it's put together (colours multiplied)
	plain          []byte // the same, colours not multiplied
	below, above   []byte // what's under and over the pad's drawing, while no part moves
	layers         bool
	clip           []uint8 // the pad's inside
	clipBox        box48
	mask, mask1    []uint8
	outs           [8][]byte
	dirty          []box48
	stale          [8]box48 // what changed since each was filled
	n              int
	seq            uint32
	first          bool
}

func newInputView48(c *inputCfg48, b *inputBake48) *inputView48 {
	v := &inputView48{c: c, b: b, parts: make([]partState48, len(c.els)), byKey: map[string][]int{}, down: map[int]bool{}, pad: -1, atRest: true, first: true,
		cv: make([]byte, inW48*inH48*4), plain: make([]byte, inW48*inH48*4)}
	for i, e := range c.els {
		v.parts[i].face = 1
		for _, k := range e.keys {
			v.byKey[k] = append(v.byKey[k], i)
		}
		if e.kind == "pad" {
			v.pad = i
			x, y, w, h := b.Clip[0], b.Clip[1], b.Clip[2], b.Clip[3]
			v.clipBox = box48{int(math.Floor(x)), int(math.Floor(y)), int(math.Ceil(x + w)), int(math.Ceil(y + h))}.cut(box48{0, 0, inW48, inH48})
			cb := v.clipBox
			if cb.empty() {
				v.clipBox, v.pad = box48{}, -1
				continue
			}
			v.clip = make([]uint8, (cb.x1-cb.x0)*(cb.y1-cb.y0))
			r := clampF(b.Clip[4], 0, math.Min(w, h)/2)
			for py := cb.y0; py < cb.y1; py++ {
				for px := cb.x0; px < cb.x1; px++ { // (how far inside the rounded box: its edge is one pixel soft)
					qx, qy := math.Abs(float64(px)+.5-x-w/2)-w/2+r, math.Abs(float64(py)+.5-y-h/2)-h/2+r
					d := math.Hypot(math.Max(qx, 0), math.Max(qy, 0)) + math.Min(math.Max(qx, qy), 0) - r
					v.clip[(py-cb.y0)*(cb.x1-cb.x0)+px-cb.x0] = uint8(255*clampF(.5-d, 0, 1) + .5)
				}
			}
			v.mask, v.mask1 = make([]uint8, len(v.clip)), make([]uint8, len(v.clip))
		}
	}
	return v
}

func (v *inputView48) length() float64 { return 150 * 100 / v.c.speed } // of a press' animation, in ms

func (v *inputView48) press(i int, on bool, face int, now float64) {
	p := &v.parts[i]
	to := b2f(on)
	if on {
		if p.face != face {
			p.face, v.layers = face, false
			p.dur = math.Max(p.dur, 1) // (drawn again)
		}
		if v.c.els[i].top {
			v.fronts++
			p.front = v.fronts
		}
	} else {
		p.front = 0
	}
	if p.to != to {
		p.k = p.at(now)
		p.from, p.to, p.t0 = p.k, to, now
		p.dur = math.Max(1, v.length()*math.Abs(to-p.k)) // (turned round on the way: the way back takes as long as it is)
	}
}

func (p *partState48) at(now float64) float64 {
	if p.dur <= 0 || now >= p.t0+p.dur {
		return p.to
	}
	return p.from + (p.to-p.from)*bez48((now-p.t0)/p.dur, .4, 0, .2, 1)
}

// bez48: the web's cubic-bezier timing
func bez48(x, x1, y1, x2, y2 float64) float64 {
	at := func(a, b, t float64) float64 { return ((1-3*b+3*a)*t+3*b-6*a)*t*t + 3*a*t }
	lo, hi := 0., 1.
	for i := 0; i < 24; i++ {
		if m := (lo + hi) / 2; at(x1, x2, m) < x {
			lo = m
		} else {
			hi = m
		}
	}
	return at(y1, y2, (lo+hi)/2)
}

func (v *inputView48) key(code int, on, mouse bool, now float64) {
	names, id := v.b.Keys, code
	if mouse {
		names, id = v.b.Buttons, code+1000
	}
	name := names[code]
	if name == "" || v.down[id] == on || len(v.byKey[name]) == 0 {
		return
	}
	if on {
		v.down[id] = true
	} else {
		delete(v.down, id)
	}
	if name == "mouse_left" {
		v.left = on
	}
	for _, i := range v.byKey[name] {
		face := 1
		if v.c.els[i].kind == "scroll" {
			face = 3
		}
		v.press(i, on, face, now)
	}
}

func (v *inputView48) wheel(dir int, now float64) {
	any := false
	if v.lastDir != dir {
		v.count = 0
	}
	for i, e := range v.c.els {
		if e.kind != "scroll" || e.dir != 0 && e.dir != dir {
			continue
		}
		any = true
		face := 1
		if dir > 0 {
			face = 2
		}
		v.press(i, true, face, now)
	}
	if any {
		v.lastDir = dir
		v.count++
		v.popAt, v.offAt = now, now+math.Round(250*100/v.c.speed)
	}
}

// letGo: everything up (a new connection: what was let go meanwhile isn't known)
func (v *inputView48) letGo(now float64) {
	clear(v.down)
	v.left, v.lastDir, v.count, v.offAt = false, 0, 0, 0
	for i := range v.parts {
		if v.parts[i].to != 0 {
			v.press(i, false, 0, now)
		}
	}
}

func (v *inputView48) move(dx, dy, now float64) {
	if v.pad < 0 || dx == 0 && dy == 0 {
		return
	}
	W, H := v.c.padW, v.c.padH
	k := .05 * v.c.sens * math.Sqrt(W*H/60000)
	mx, my := dx*k, dy*k
	n := len(v.trail)
	d := 0.
	if n > 0 {
		d = v.trail[n-1].d
	}
	p := trailPt48{t: now, m1: v.c.m1 && v.left}
	if v.c.pan {
		v.panX, v.panY = v.panX-mx, v.panY-my
		p.dx, p.dy, p.d = mx, my, d+math.Hypot(mx, my)
		// (a mouse says where it is up to 8000 times a second: what's under a third of a pixel goes with the point before)
		if n > 1 && v.trail[n-1].m1 == p.m1 && v.trail[n-1].d-v.trail[n-2].d+math.Hypot(mx, my) < .3 {
			q := &v.trail[n-1]
			q.dx, q.dy, q.t, q.d = q.dx+mx, q.dy+my, now, q.d+math.Hypot(mx, my)
			v.padDirty = true
			return
		}
	} else {
		if v.atRest {
			v.curX, v.curY, v.atRest = W/2, H/2, false
		}
		x, y := math.Mod(math.Mod(v.curX+mx, W)+W, W), math.Mod(math.Mod(v.curY+my, H)+H, H)
		p.cut = math.Abs(x-v.curX) > W/2 || math.Abs(y-v.curY) > H/2
		if !p.cut {
			d += math.Hypot(x-v.curX, y-v.curY)
		}
		v.curX, v.curY = x, y
		p.dx, p.dy, p.d = x, y, d
	}
	v.trail = append(v.trail, p)
	i := 0
	for i < len(v.trail)-1 && (p.d-v.trail[i].d > v.c.long || len(v.trail)-i > 5000) {
		i++
	}
	v.trail = v.trail[i:]
	v.padDirty = true
}

// next draws what changed up to now; nil: nothing did. more: something is still moving
func (v *inputView48) next(now float64) (f *Frame, more bool) {
	v.dirty = v.dirty[:0]
	if v.offAt > 0 && now >= v.offAt { // the wheel stood still
		v.offAt, v.lastDir, v.count = 0, 0, 0
		for i, e := range v.c.els {
			if e.kind == "scroll" {
				v.press(i, false, 0, now)
			}
		}
	}
	more = v.offAt > 0
	for i := range v.parts {
		p := &v.parts[i]
		if p.dur <= 0 {
			continue
		}
		p.k = p.at(now)
		if now >= p.t0+p.dur {
			p.dur = 0
		} else {
			more = true
		}
		r := v.reach(i)
		if !r.cut(v.clipBox).empty() {
			v.layers = false
		}
		v.changed(r)
	}
	pop := v.popAt > 0 && now < v.popAt+100
	if v.popAt > 0 {
		v.changed(v.popBox)
		if !pop {
			v.popAt, v.popBox = 0, box48{}
		} else {
			more = true
			v.popBox = v.popReach()
			v.changed(v.popBox)
		}
	}
	if v.trailStep(now) {
		more = true
		v.padDirty = true
	} else if v.live {
		v.padDirty = true // (its last bit goes)
		v.live = false
	}
	if v.first {
		v.first = false
		v.changed(box48{0, 0, inW48, inH48})
	}
	pad := v.padDirty && v.pad >= 0
	v.padDirty = false
	for _, r := range v.dirty {
		pad = pad || !r.cut(v.clipBox).empty()
	}
	if pad { // (it's drawn whole)
		n := len(v.dirty)
		v.changed(v.clipBox)
		pad = len(v.dirty) == n+1 && v.dirty[n] == v.clipBox && !pop // (and by itself)
	}
	if len(v.dirty) == 0 {
		return nil, more
	}
	v.n = (v.n + 1) % len(v.outs)
	if v.outs[v.n] == nil {
		v.outs[v.n], v.stale[v.n] = make([]byte, inW48*inH48*4), box48{0, 0, inW48, inH48}
	}
	for i, r := range v.dirty {
		if pad && i == len(v.dirty)-1 {
			v.padOnly(now)
		} else {
			v.compose(r, now, pop)
		}
		straighten48(v.plain, v.cv, r)
		for k := range v.stale {
			v.stale[k] = v.stale[k].join(r)
		}
	}
	out, s := v.outs[v.n], v.stale[v.n]
	for y := s.y0; y < s.y1; y++ {
		copy(out[(y*inW48+s.x0)*4:(y*inW48+s.x1)*4], v.plain[(y*inW48+s.x0)*4:(y*inW48+s.x1)*4])
	}
	v.stale[v.n] = box48{}
	v.seq++
	return &Frame{Seq: v.seq, W: inW48, H: inH48, Pix: out}, more
}

// changed: a part of the picture to draw again; those that touch become one
func (v *inputView48) changed(r box48) {
	if r.empty() {
		return
	}
	for i := 0; i < len(v.dirty); i++ {
		if !r.cut(v.dirty[i]).empty() {
			r = r.join(v.dirty[i])
			v.dirty = append(v.dirty[:i], v.dirty[i+1:]...)
			i = -1
		}
	}
	v.dirty = append(v.dirty, r)
}

// reach: everywhere a part can draw on its way between idle and pressed
func (v *inputView48) reach(i int) box48 {
	p := &v.b.Parts[i]
	b := p.Pic[0].box()
	cx, cy := p.Box[0]+p.Box[2]/2, p.Box[1]+p.Box[3]/2
	grow := func(o box48, kx, ky float64) box48 {
		if o.empty() {
			return o
		}
		return box48{int(math.Floor(cx+(float64(o.x0)-cx)*kx)) - 1, int(math.Floor(cy+(float64(o.y0)-cy)*ky)) - 1, int(math.Ceil(cx+(float64(o.x1)-cx)*kx)) + 1, int(math.Ceil(cy+(float64(o.y1)-cy)*ky)) + 1}
	}
	b = b.join(grow(b, math.Max(1, p.SX), math.Max(1, p.SY)))
	for f := 1; f < 4; f++ {
		b = b.join(grow(p.Pic[f].box(), math.Max(1, 1/p.SX), math.Max(1, 1/p.SY)))
	}
	return b.cut(box48{0, 0, inW48, inH48})
}

func (v *inputView48) order() []int {
	idx := make([]int, 0, len(v.parts))
	for i := range v.parts {
		if v.parts[i].front == 0 {
			idx = append(idx, i)
		}
	}
	for n := len(idx); n < len(v.parts); n++ {
		best := -1
		for i := range v.parts {
			if f := v.parts[i].front; f > 0 && (len(idx) == 0 || f > v.parts[idx[len(idx)-1]].front) && (best < 0 || f < v.parts[best].front) {
				best = i
			}
		}
		if best < 0 {
			break
		}
		idx = append(idx, best)
	}
	return idx
}

func wipe48(dst []byte, r box48) {
	for y := r.y0; y < r.y1; y++ {
		clear(dst[(y*inW48+r.x0)*4 : (y*inW48+r.x1)*4])
	}
}

func (v *inputView48) compose(r box48, now float64, pop bool) {
	wipe48(v.cv, r)
	for _, i := range v.order() {
		v.part(v.cv, i, r)
		if i == v.pad && !r.cut(v.clipBox).empty() {
			v.drawPad(v.cv, now)
		}
	}
	if pop {
		v.drawPop(r, now)
	}
}

// padOnly: the pad moved and nothing else: what's under and over it is kept
func (v *inputView48) padOnly(now float64) {
	c := v.clipBox
	if !v.layers {
		v.layers = true
		if v.below == nil {
			v.below, v.above = make([]byte, len(v.cv)), make([]byte, len(v.cv))
		}
		wipe48(v.below, c)
		wipe48(v.above, c)
		dst := v.below
		for _, i := range v.order() {
			v.part(dst, i, c)
			if i == v.pad {
				dst = v.above
			}
		}
	}
	for y := c.y0; y < c.y1; y++ {
		copy(v.cv[(y*inW48+c.x0)*4:(y*inW48+c.x1)*4], v.below[(y*inW48+c.x0)*4:(y*inW48+c.x1)*4])
	}
	v.drawPad(v.cv, now)
	for y := c.y0; y < c.y1; y++ {
		over48(v.cv[(y*inW48+c.x0)*4:(y*inW48+c.x1)*4], v.above[(y*inW48+c.x0)*4:(y*inW48+c.x1)*4])
	}
}

// over48: src on dst, colours multiplied by opacity
func over48(dst, src []byte) {
	for len(src) >= 4 && len(dst) >= 4 {
		if s := binary.LittleEndian.Uint32(src); s>>24 == 255 {
			binary.LittleEndian.PutUint32(dst, s)
		} else if s != 0 {
			binary.LittleEndian.PutUint32(dst, under48(s, binary.LittleEndian.Uint32(dst)))
		}
		src, dst = src[4:], dst[4:]
	}
}

// four 8-bit channels in one number with 8 free bits over each: all four are weighted with one multiplication
const lanes48, half48 = 0x00ff00ff00ff00ff, 0x0080008000800080

func wide48(p uint32) uint64 {
	x := uint64(p)
	x = (x | x<<16) & 0x0000ffff0000ffff
	return (x | x<<8) & lanes48
}
func thin48(x uint64) uint32 {
	x = (x | x>>8) & 0x0000ffff0000ffff
	return uint32(x | x>>16)
}
func under48(s, d uint32) uint32 { // d with s over it (colours multiplied by opacity)
	x := wide48(d)*uint64(255-s>>24) + half48
	return s + thin48((x+x>>8&lanes48)>>8&lanes48)
}

func (v *inputView48) part(dst []byte, i int, r box48) {
	p, st := &v.b.Parts[i], &v.parts[i]
	idle, on := &p.Pic[0], &p.Pic[st.face]
	if len(on.Pix) == 0 {
		on = &p.Pic[1]
	}
	flat := func(s *sprite48) {
		c := s.box().cut(r)
		if c.empty() {
			return
		}
		for y := c.y0; y < c.y1; y++ {
			o := ((y-s.Y)*s.W + c.x0 - s.X) * 4
			over48(dst[(y*inW48+c.x0)*4:(y*inW48+c.x1)*4], s.Pix[o:o+(c.x1-c.x0)*4])
		}
	}
	if st.k <= 0 || v.c.els[i].kind == "pad" {
		flat(idle)
		return
	} else if st.k >= 1 {
		flat(on)
		return
	}
	// on its way: both pictures at the size of the moment, the one fading into the other
	c := v.reach(i).cut(r)
	if c.empty() {
		return
	}
	if len(v.tmp) < inW48*4 {
		v.tmp = make([]byte, inW48*4)
	}
	cx, cy := p.Box[0]+p.Box[2]/2, p.Box[1]+p.Box[3]/2
	sx, sy := 1+(p.SX-1)*st.k, 1+(p.SY-1)*st.k
	kk := uint64(st.k*256 + .5)
	for y := c.y0; y < c.y1; y++ {
		row := v.tmp[:(c.x1-c.x0)*4]
		clear(row)
		mix48(row, idle, c.x0, y, cx, cy, 1/sx, 1/sy, 256-kk)
		mix48(row, on, c.x0, y, cx, cy, p.SX/sx, p.SY/sy, kk)
		over48(dst[(y*inW48+c.x0)*4:(y*inW48+c.x1)*4], row)
	}
}

// mix48 adds one row of a picture enlarged (by 1/kx, 1/ky) round (cx, cy), weighted by w/256
func mix48(row []byte, s *sprite48, x0, y int, cx, cy, kx, ky float64, w uint64) {
	if w == 0 || s.W == 0 || s.H == 0 {
		return
	}
	fy := cy + (float64(y)+.5-cy)*ky - .5 - float64(s.Y)
	iy := int(math.Floor(fy))
	if iy < -1 || iy >= s.H {
		return
	}
	wy := uint64((fy - float64(iy)) * 256)
	fx := int64(math.Floor((cx + (float64(x0)+.5-cx)*kx - .5 - float64(s.X)) * 65536))
	step := int64(kx * 65536)
	n := len(row) / 4
	i := 0
	if step > 0 { // (only where it is)
		if fx < -65536 {
			i = int((-65536 - fx + step - 1) / step)
			fx += int64(i) * step
		}
		n = min(n, i+int((int64(s.W)<<16-fx+step-1)/step))
	}
	line := func(y int) []byte {
		if y < 0 || y >= s.H {
			return nil
		}
		return s.Pix[y*s.W*4 : (y+1)*s.W*4]
	}
	l0, l1 := line(iy), line(iy+1)
	at := func(l []byte, o int) uint64 {
		if uint(o) < uint(len(l)) && o+4 <= len(l) {
			return wide48(binary.LittleEndian.Uint32(l[o:]))
		}
		return 0
	}
	for ; i < n; i, fx = i+1, fx+step {
		o := int(fx>>16) * 4
		wx := uint64(fx>>8) & 255
		a := ((at(l0, o)*(256-wx) + at(l0, o+4)*wx) >> 8) & lanes48
		b := ((at(l1, o)*(256-wx) + at(l1, o+4)*wx) >> 8) & lanes48
		c := ((a*(256-wy) + b*wy) >> 8) & lanes48
		if c != 0 {
			d := row[i*4 : i*4+4 : i*4+4]
			binary.LittleEndian.PutUint32(d, binary.LittleEndian.Uint32(d)+thin48(((c*w+half48)>>8)&lanes48))
		}
	}
}

// ---- the mouse pad

// trailStep: old points go; true while there's a trail to see
func (v *inputView48) trailStep(now float64) bool {
	n := len(v.trail)
	if n == 0 {
		return false
	}
	if v.c.fade > 0 {
		if now-v.trail[n-1].t >= v.c.fade {
			v.trail, v.atRest = nil, true
			return false
		}
		i := 0
		for i < n-1 && v.trail[i].t < now-v.c.fade {
			i++
		}
		v.trail = v.trail[i:]
		v.live = true
		return true
	}
	return false // (never fades: it's drawn as it moves)
}

func (v *inputView48) drawPad(dst []byte, now float64) {
	c, w := v.clipBox, v.clipBox.x1-v.clipBox.x0
	ox, oy, k := v.b.Pad[0], v.b.Pad[1], v.b.Pad[2]
	W, H := v.c.padW, v.c.padH
	panX, panY := 0., 0.
	if v.c.pan {
		panX, panY = v.panX, v.panY
	}
	if v.b.TexW > 0 && v.b.TexH > 0 {
		tw, th := v.b.TexW, v.b.TexH
		z := v.c.zoom * float64(max(1, v.b.TexNW)) / float64(tw) // (its own pixels: how large one is)
		tileW, tileH := float64(tw)*z, float64(th)*z
		x0, y0 := W/2-tileW/2+panX, H/2-tileH/2+panY
		op := uint32(v.c.opacity*256 + .5)
		step := int64(65536 / (k * z))
		period := int64(tw) << 16
		wrap := func(f, n float64) float64 { return math.Mod(math.Mod(f, n)+n, n) }
		sx := int64(wrap(((float64(c.x0)+.5-ox)/k-x0)/z-.5, float64(tw)) * 65536)
		for y := c.y0; y < c.y1; y++ {
			fy := wrap(((float64(y)+.5-oy)/k-y0)/z-.5, float64(th))
			iy := min(int(fy), th-1)
			wy := uint64((fy - float64(iy)) * 256)
			r0 := v.b.Tex[iy*tw*4 : (iy+1)*tw*4]
			iy = (iy + 1) % th
			r1 := v.b.Tex[iy*tw*4 : (iy+1)*tw*4]
			row := dst[(y*inW48+c.x0)*4 : (y*inW48+c.x1)*4]
			clip := v.clip[(y-c.y0)*w : (y-c.y0+1)*w]
			fx := sx
			for x := range clip {
				for fx >= period {
					fx -= period
				}
				m := uint32(clip[x])
				if m == 0 {
					fx += step
					continue
				}
				i0 := int(fx>>16) * 4
				i1 := i0 + 4
				if i1 >= len(r0) {
					i1 = 0
				}
				wx := uint64(fx>>8) & 255
				fx += step
				at := func(l []byte, o int) uint64 { return wide48(binary.LittleEndian.Uint32(l[o:])) }
				a := ((at(r0, i0)*(256-wx) + at(r0, i1)*wx) >> 8) & lanes48
				b := ((at(r1, i0)*(256-wx) + at(r1, i1)*wx) >> 8) & lanes48
				q := (((a*(256-wy) + b*wy + half48) >> 8) & lanes48) * uint64(m*op>>8+1)
				d := row[x*4 : x*4+4 : x*4+4]
				binary.LittleEndian.PutUint32(d, under48(thin48(q>>8&lanes48), binary.LittleEndian.Uint32(d)))
			}
		}
	} else if v.c.pan { // no picture: squares that show the movement
		const sz = 12.
		for y := c.y0; y < c.y1; y++ {
			cy := int(math.Floor(((float64(y)+.5-oy)/k - panY) / sz))
			for x := c.x0; x < c.x1; x++ {
				if cx := int(math.Floor(((float64(x)+.5-ox)/k - panX) / sz)); (cx+cy)&1 != 0 {
					ink48(dst[(y*inW48+x)*4:], v.c.glow, uint32(33.15*float64(v.clip[(y-c.y0)*w+x-c.x0])/255+.5))
				}
			}
		}
	}
	v.drawTrail(dst, now)
}

// ink48: a colour with an opacity (0..255) on one pixel
func ink48(d []byte, c [3]uint8, a uint32) {
	if a == 0 {
		return
	}
	q := 255 - a
	mul := func(s uint8, dst uint8) uint8 { return uint8((uint32(s)*a + uint32(dst)*q + 127) / 255) }
	d[0], d[1], d[2], d[3] = mul(c[2], d[0]), mul(c[1], d[1]), mul(c[0], d[2]), mul(255, d[3])
}

func (v *inputView48) drawTrail(dst []byte, now float64) {
	n := len(v.trail)
	if n == 0 {
		return
	}
	fade := 1.
	if v.c.fade > 0 {
		fade = clampF(1-(now-v.trail[n-1].t)/v.c.fade, 0, 1)
	}
	if fade <= 0 {
		return
	}
	ox, oy, k := v.b.Pad[0], v.b.Pad[1], v.b.Pad[2]
	type pt struct {
		x, y float64
		m1   bool
	}
	pts := make([]pt, n)
	if v.c.pan { // the newest is in the middle, the rest where the mouse came from
		x, y := v.c.padW/2, v.c.padH/2
		for i := n - 1; i >= 0; i-- {
			pts[i] = pt{ox + x*k, oy + y*k, v.trail[i].m1}
			x, y = x-v.trail[i].dx, y-v.trail[i].dy
		}
	} else {
		for i, p := range v.trail {
			pts[i] = pt{ox + p.dx*k, oy + p.dy*k, p.m1}
		}
	}
	var drawn box48
	const thick, thin = 2.5, 12
	width := func(m1 bool) float64 { return thick * k * (1 + .5*b2f(m1)) }
	line := func(run []pt, tip bool) {
		m := len(run)
		if m == 0 {
			return
		}
		taper := min(m-1, thin)
		at := func(i int) pt { return run[min(max(i, 0), m-1)] }
		for i := 0; i+1 < m; i++ {
			a, b := run[i], run[i+1]
			m1 := a.m1 || i < taper && b.m1
			w := width(m1)
			if i < taper {
				w *= float64(i+1) / float64(taper)
			}
			// a smooth curve through the points, in as many straight bits as it has two-pixel steps
			steps := min(6, int(math.Hypot(b.x-a.x, b.y-a.y)/2)+1)
			p0, p3 := at(i-1), at(i+2)
			lx, ly := a.x, a.y
			for s := 1; s <= steps; s++ {
				t := float64(s) / float64(steps)
				t2, t3 := t*t, t*t*t
				c := func(p0, p1, p2, p3 float64) float64 {
					return .5 * (2*p1 + (p2-p0)*t + (2*p0-5*p1+4*p2-p3)*t2 + (3*p1-p0-3*p2+p3)*t3)
				}
				x, y := c(p0.x, a.x, b.x, p3.x), c(p0.y, a.y, b.y, p3.y)
				drawn = drawn.join(v.stroke(lx, ly, x, y, w/2, m1))
				lx, ly = x, y
			}
		}
		if tip {
			e := run[m-1]
			drawn = drawn.join(v.stroke(e.x, e.y, e.x, e.y, width(e.m1)*1.2, e.m1))
		}
	}
	from := 0
	for i := 1; i < n && !v.c.pan; i++ {
		if v.trail[i].cut {
			if i-from > 1 {
				line(pts[from:i], false)
			}
			from = i
		}
	}
	line(pts[from:], true)
	c, w := v.clipBox, v.clipBox.x1-v.clipBox.x0
	plain, bright := fade, math.Min(1, fade*1.2)
	for y := drawn.y0; y < drawn.y1; y++ {
		for x := drawn.x0; x < drawn.x1; x++ {
			o := (y-c.y0)*w + x - c.x0
			a, b := v.mask[o], v.mask1[o]
			if a|b == 0 {
				continue
			}
			v.mask[o], v.mask1[o] = 0, 0
			cl := float64(v.clip[o]) / 255
			d := dst[(y*inW48+x)*4:]
			ink48(d, v.c.glow, uint32(float64(a)*plain*cl+.5))
			ink48(d, v.c.font, uint32(float64(b)*bright*cl+.5))
		}
	}
}

// stroke: a line with round ends, kept as how much of each pixel it covers (over itself it doesn't get stronger)
func (v *inputView48) stroke(x0, y0, x1, y1, r float64, m1 bool) box48 {
	c := v.clipBox
	b := box48{int(math.Floor(math.Min(x0, x1) - r - 1)), int(math.Floor(math.Min(y0, y1) - r - 1)), int(math.Ceil(math.Max(x0, x1) + r + 1)), int(math.Ceil(math.Max(y0, y1) + r + 1))}.cut(c)
	if b.empty() {
		return b
	}
	m := v.mask
	if m1 {
		m = v.mask1
	}
	most := math.Min(1, 2*r) // (thinner than a pixel: as faint as it is thin)
	dx, dy := x1-x0, y1-y0
	l := dx*dx + dy*dy
	in, out := math.Max(0, r-.5), r+.5
	w := c.x1 - c.x0
	for y := b.y0; y < b.y1; y++ {
		py := float64(y) + .5 - y0
		row := m[(y-c.y0)*w : (y-c.y0+1)*w]
		for x := b.x0; x < b.x1; x++ {
			px := float64(x) + .5 - x0
			t := 0.
			if l > 0 {
				t = clampF((px*dx+py*dy)/l, 0, 1)
			}
			ex, ey := px-t*dx, py-t*dy
			d2 := ex*ex + ey*ey
			if d2 >= out*out {
				continue
			}
			a := most
			if d2 > in*in {
				a = math.Min(most, out-math.Sqrt(d2))
			}
			if q := uint8(a*255 + .5); q > row[x-c.x0] {
				row[x-c.x0] = q
			}
		}
	}
	return b
}

// ---- the wheel's count, for a tenth of a second

func (v *inputView48) popText() (glyphs []int, wide float64) {
	for _, r := range itoa(v.count) {
		glyphs = append(glyphs, int(r-'0'))
	}
	glyphs = append(glyphs, 10)
	for _, g := range glyphs {
		wide += v.b.Wide[g]
	}
	return
}
func (v *inputView48) popPlace(wide float64) (x, y float64) {
	if v.lastDir < 0 {
		return v.b.Up[0], v.b.Up[1]
	}
	return v.b.Down[0] - wide, v.b.Down[1] - v.b.Tall
}
func (v *inputView48) popReach() box48 {
	_, wide := v.popText()
	if v.b.Tall <= 0 || v.count == 0 {
		return box48{}
	}
	x, y := v.popPlace(wide)
	r := math.Hypot(wide, v.b.Tall)*.6 + 8
	return box48{int(x + wide/2 - r), int(y + v.b.Tall/2 - r), int(x+wide/2+r) + 1, int(y+v.b.Tall/2+r) + 1}.cut(box48{0, 0, inW48, inH48})
}
func (v *inputView48) drawPop(r box48, now float64) {
	c := v.popBox.cut(r)
	if c.empty() {
		return
	}
	gl, wide := v.popText()
	x, y := v.popPlace(wide)
	e := bez48((now-v.popAt)/100, .68, -.55, .265, 1.55)
	ang, k := -15*(1-e)*math.Pi/180, math.Max(.05, .7+.3*e)
	sin, cos := math.Sin(-ang), math.Cos(-ang)
	cx, cy := x+wide/2, y+v.b.Tall/2
	for py := c.y0; py < c.y1; py++ {
		for px := c.x0; px < c.x1; px++ {
			dx, dy := (float64(px)+.5-cx)/k, (float64(py)+.5-cy)/k
			gx, gy := dx*cos-dy*sin+wide/2, dx*sin+dy*cos+v.b.Tall/2
			at := 0.
			for _, g := range gl { // (its shadow reaches a little into the next one)
				if s := &v.b.Digits[g]; gx-at > float64(s.X)-1 && gx-at < float64(s.X+s.W)+1 && gy > float64(s.Y)-1 && gy < float64(s.Y+s.H)+1 {
					var one [4]byte
					mix48(one[:], s, 0, 0, gx-at, gy, 0, 0, 256)
					over48(v.cv[(py*inW48+px)*4:(py*inW48+px)*4+4], one[:])
				}
				at += v.b.Wide[g]
			}
		}
	}
}

// straighten48: colours as they are, not multiplied by their opacity (what overlays are kept as)
var straight48tab struct {
	sync.Once
	t *[256 * 256]uint8
}

func straighten48(dst, src []byte, r box48) {
	straight48tab.Do(func() {
		t := new([256 * 256]uint8)
		for a := 1; a < 256; a++ {
			for c := 0; c < 256; c++ {
				t[a<<8|c] = uint8(min(255, (c*255+a/2)/a))
			}
		}
		straight48tab.t = t
	})
	t := straight48tab.t
	for y := r.y0; y < r.y1; y++ {
		s, d := src[(y*inW48+r.x0)*4:(y*inW48+r.x1)*4], dst[(y*inW48+r.x0)*4:(y*inW48+r.x1)*4]
		for i := 0; i+3 < len(s) && i+3 < len(d); i += 4 {
			p := binary.LittleEndian.Uint32(s[i:])
			if a := p >> 24; a != 0 && a != 255 {
				a <<= 8
				p = p&0xff000000 | uint32(t[a|p>>16&255])<<16 | uint32(t[a|p>>8&255])<<8 | uint32(t[a|p&255])
			}
			binary.LittleEndian.PutUint32(d[i:], p)
		}
	}
}

// ---- listening to input-overlay-ws

// evNum: a number in one of the server's messages (they're small and flat: reading them as JSON made garbage a thousand times a second)
func evNum(b []byte, name string) (float64, bool) {
	i := bytes.Index(b, []byte(name))
	if i < 0 {
		return 0, false
	}
	b = b[i+len(name):]
	for len(b) > 0 && (b[0] == '"' || b[0] == ':' || b[0] == ' ') {
		b = b[1:]
	}
	neg := len(b) > 0 && b[0] == '-'
	if neg {
		b = b[1:]
	}
	v, any, div := 0., false, 0.
	for _, c := range b {
		if c == '.' && div == 0 {
			div = 1
			continue
		}
		if c < '0' || c > '9' {
			break
		}
		any = true
		v = v*10 + float64(c-'0')
		div *= 10
	}
	if div > 1 {
		v /= div
	}
	if neg {
		v = -v
	}
	return v, any
}

// runInput48 shows the overlay until ctx ends: every new picture goes to show, what's wrong with the connection to say ("": nothing)
func runInput48(ctx context.Context, c *inputCfg48, b *inputBake48, show func(*Frame) error, say func(string)) error {
	v := newInputView48(c, b)
	var mu sync.Mutex
	start := time.Now()
	ms := func() float64 { return float64(time.Since(start).Nanoseconds())/1e6 + 1 }
	kick := make(chan struct{}, 1)
	wake := func() {
		select {
		case kick <- struct{}{}:
		default:
		}
	}
	analog := make(chan struct{})
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	listening := make(chan struct{})
	defer func() { cancel(); <-listening }()
	go func() {
		defer close(listening)
		defer caught48("input overlay")
		d := websocket.Dialer{HandshakeTimeout: 3 * time.Second, NetDialContext: (&net.Dialer{Timeout: 3 * time.Second}).DialContext, ReadBufferSize: 4096}
		buf := make([]byte, 0, 4096)
		failed := 0
		for ctx.Err() == nil {
			ws, _, err := d.DialContext(ctx, "ws://"+c.host+"/", http.Header{"Origin": {widgetOrigin48}})
			if err == nil {
				ws.SetReadLimit(1 << 20)
				stop := context.AfterFunc(ctx, func() { ws.Close() })
				ws.SetWriteDeadline(time.Now().Add(3 * time.Second))
				err = ws.WriteJSON(map[string]string{"type": "auth", "token": c.token})
				mu.Lock()
				v.letGo(ms())
				mu.Unlock()
				say("")
				wake()
				for err == nil {
					var r io.Reader
					if _, r, err = ws.NextReader(); err != nil {
						break
					}
					buf = buf[:0]
					for {
						if len(buf) == cap(buf) {
							buf = append(buf, 0)[:len(buf)]
						}
						n, e := r.Read(buf[len(buf):cap(buf)])
						buf = buf[:len(buf)+n]
						if e != nil {
							if e != io.EOF {
								err = e
							}
							break
						}
					}
					if err != nil {
						break
					}
					failed = 0
					has := func(s string) bool { return bytes.Contains(buf, []byte(s)) }
					mu.Lock()
					now := ms()
					switch {
					case has(`"mouse_moved"`) || has(`"mouse_dragged"`):
						dx, _ := evNum(buf, `"dx"`)
						dy, _ := evNum(buf, `"dy"`)
						v.move(dx, dy, now)
					case has(`"key_pressed"`) || has(`"key_released"`):
						n, _ := evNum(buf, `"rawcode"`)
						v.key(int(n), has(`"key_pressed"`), false, now)
					case has(`"mouse_pressed"`) || has(`"mouse_released"`):
						n, _ := evNum(buf, `"button"`)
						v.key(int(n), has(`"mouse_pressed"`), true, now)
					case has(`"mouse_wheel"`):
						n, ok := evNum(buf, `"rotation"`)
						if !ok || n > 0 {
							v.wheel(1, now)
						} else if n < 0 {
							v.wheel(-1, now)
						}
					case has(`"analog_depth"`) && !c.analogOff:
						select {
						case <-analog:
						default:
							close(analog)
						}
					case has(`"auth_response"`) && (has(`"error"`) || has(`"failed"`)):
						say("input-overlay-ws refused the link's token · Copy the link again")
						failed = 10
					}
					mu.Unlock()
					wake()
				}
				stop()
				ws.Close()
				mu.Lock()
				v.letGo(ms())
				mu.Unlock()
				wake()
			}
			if ctx.Err() != nil {
				return
			}
			if failed++; failed == 2 {
				say("Start input-overlay-ws to show your inputs")
			}
			select {
			case <-ctx.Done():
				return
			case <-time.After(time.Duration(min(failed, 3)) * time.Second):
			}
		}
	}()
	last := time.Time{}
	for {
		mu.Lock()
		f, more := v.next(ms())
		mu.Unlock()
		if f != nil {
			last = time.Now()
			if err := show(f); err != nil {
				return err
			}
		}
		if !more {
			select {
			case <-ctx.Done():
				return ctx.Err()
			case <-analog:
				return fmt.Errorf("analog keys: %w", errInput48)
			case <-kick:
			}
		}
		if w := time.Second/60 - time.Since(last); w > 0 {
			select {
			case <-ctx.Done():
				return ctx.Err()
			case <-time.After(w):
			}
		}
	}
}

package main

// What the engine tells the app (one JSON object per line, only the parts that changed) and what the app asks of it
// (one tab-separated command per line). The engine is the source of truth; the app keeps the latest copy and draws it.

import (
	"encoding/base64"
	"encoding/json"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

type Ctl struct {
	I  int      `json:"i"`
	C  string   `json:"c"` // b button, k check box, e edit, c combo, l list, s static, r slider, h hotkey
	T  string   `json:"t"`
	K  int      `json:"k"`
	S  int      `json:"s"`
	O  []string `json:"o"`
	E  int      `json:"e"`
	V  int      `json:"v"`
	N  int      `json:"n"`
	P  int      `json:"p"`
	MX int      `json:"mx"`
	Ed int      `json:"ed"`
}

type QItem struct {
	ID   int     `json:"id"`
	Path string  `json:"p"`
	Out  string  `json:"o"`
	St   int     `json:"s"` // 0 waiting, 1 running, 2 done, 3 failed, 4 cancelled, 5 in the list
	Prog float64 `json:"g"`
	Note string  `json:"n"`
	In   float64 `json:"a"`
	OutT float64 `json:"b"`
	Blur int     `json:"bl"`
	FPS  int     `json:"f"`
	Made string  `json:"mk"` // while it's blurred: what's made of the clip, for the live view's bar (livebar.go)
}

type QState struct {
	Sel   []int   `json:"sel"`
	Items []QItem `json:"items"`
}

type Track struct {
	Gain int    `json:"gain"`
	N    uint64 `json:"n"`
	Name string `json:"nm"`
	M    int    `json:"m"`
	Mo   int    `json:"mo"`
	La   int    `json:"la"` // Sync: taken this much earlier (microseconds)
	Dc   int    `json:"dc"`
}

type EdState struct {
	CustomName, Suggested string
	A                     int     `json:"a"`
	ID                    int     `json:"id"`
	Path                  string  `json:"p"`
	Dur                   float64 `json:"d"`
	R                     float64 `json:"r"`
	FPS                   int     `json:"fps"`
	Pos                   int     `json:"pos"`
	N                     int     `json:"n"`
	In                    float64 `json:"in"`
	Out                   float64 `json:"out"`
	Play                  int     `json:"pl"`
	Q                     int     `json:"q"`
	Rend                  int     `json:"rn"`
	PP                    int     `json:"pp"`
	Load                  int     `json:"ld"`
	GD                    int     `json:"gd"`
	GT                    int     `json:"gt"`
	WL                    int     `json:"wl"`
	TS                    int     `json:"ts"`
	PV0                   float64 `json:"pv0"`
	PV1                   float64 `json:"pv1"`
	Tr                    []Track `json:"tr"`
	Msg                   string  `json:"msg"`
	H0                    string  `json:"h0"`
	H1                    string  `json:"h1"`
}

type LibItem struct {
	X   int     `json:"x"`
	P   string  `json:"p"`
	Z   int64   `json:"z"`
	M   int64   `json:"m"`
	D   float64 `json:"d"`
	F   float64 `json:"f"`
	Sel int     `json:"s"`
}
type LibState struct {
	A     int       `json:"a"`
	Gen   int       `json:"gen"`
	Items []LibItem `json:"items"`
}
type Misc struct {
	Pending  int    `json:"pending"`
	Starting int    `json:"starting"`
	Rec      int    `json:"rec"`
	Clip     int    `json:"clip"`
	Page     int    `json:"page"`
	Status   string `json:"status"`
	Live     int    `json:"live"`
	NoBlur   int    `json:"noblur"` // the GPU is AMD or Intel only: blurring there gets a warning (gpuwarn.go)
	GCap     int    `json:"gcap"`   // 1.48 Game Capture now: 0 the screen, 1 the game's window, 2 its hook, 3 the hook loading
}
type Wave struct {
	ID  int         `json:"id"`
	Per int         `json:"per"`
	Tr  [][]float32 `json:"tr"`
}
type Thumb struct {
	W, H int
	Pix  []byte  // BGRA
	seen int     // when it was last in view (requestThumbs)
	D    float64 // how long the clip is: it comes with its picture
}

type EngineState struct {
	ramBytes int64
	baseDir  string
	levels   []int
	mics     map[string][]int // Sync: how late the audio tracks of the clips looked at are (micsync18.go)

	thumbBytes int
	thumbTurn  int
	viewport   string
	viewIDs    map[int]bool
	mu         sync.Mutex
	ctl        map[int]Ctl
	tips       map[int]string
	q          QState
	ed         EdState
	lib        LibState
	misc       Misc
	wave       Wave
	thumbs     map[int]*Thumb       // library thumbnails by item index
	kept18     map[fileKey18]*Thumb // those of every clip seen lately, by its file: back on the page they're there at once (thumbs18.go)
	looked18   map[fileKey18]bool   // looked for among the ones kept on the disk
	shots      map[int]*Thumb       // pictures of the clips in the list, by their numbers (strip18.go)
	up         bool                 // the engine is running
	err        string               // why it isn't
	gen        atomic.Uint64        // bumped on every change
	libGen     int
	pend       map[int]pending // what the app just set, shown until the engine confirms
	last       bool            // shown from last time until the engine answers (laststate.go)
	lastQ      bool            // the clips list, and the library's, are still last time's
	lastLib    bool
	onFront    func()
	hellos     int // engine starts seen (a restarted engine is told the app's choices again)
}

type pending struct {
	v     string
	until time.Time
}

func newEngineState() *EngineState {
	return &EngineState{ctl: map[int]Ctl{}, tips: map[int]string{}, thumbs: map[int]*Thumb{}, pend: map[int]pending{}}
}

// apply one line from the engine
func (st *EngineState) apply(line []byte) {
	var m map[string]json.RawMessage
	if json.Unmarshal(line, &m) != nil {
		return
	}
	st.mu.Lock()
	defer st.mu.Unlock()
	for k, v := range m {
		switch k {
		case "baseDir":
			json.Unmarshal(v, &st.baseDir)
		case "ramBytes":
			json.Unmarshal(v, &st.ramBytes)
		case "levels":
			json.Unmarshal(v, &st.levels)
		case "mics":
			var m mics18
			if json.Unmarshal(v, &m) == nil && m.P != "" {
				if st.mics == nil || len(st.mics) >= maxMics18 {
					st.mics = map[string][]int{}
				}
				st.mics[m.P] = m.L
			}

		case "hello":
			st.viewport = ""
			st.up, st.err = true, ""
			for id, p := range st.pend { // (what was set before it answered reaches it now)
				p.until = time.Now().Add(1500 * time.Millisecond)
				st.pend[id] = p
			}
			st.hellos++
		case "front":
			if st.onFront != nil {
				job48("to the front", st.onFront)
			}
		case "ctl":
			var l []Ctl
			if json.Unmarshal(v, &l) == nil {
				n := make(map[int]Ctl, len(l))
				for _, c := range l {
					n[c.I] = c
				}
				st.ctl, st.last = n, false
			}
		case "tips":
			var t map[string]string
			if json.Unmarshal(v, &t) == nil {
				for ks, s := range t {
					if id, err := strconv.Atoi(ks); err == nil {
						st.tips[id] = strings.ReplaceAll(s, "\r", "")
					}
				}
			}
		case "q":
			json.Unmarshal(v, &st.q)
			st.lastQ = false
		case "ed":
			var e EdState
			if json.Unmarshal(v, &e) == nil {
				st.ed = e
			}
		case "lib":
			var l LibState
			if json.Unmarshal(v, &l) == nil {
				if l.Gen != st.libGen {
					st.viewport = ""
					st.viewIDs = nil
					st.keepThumbs(st.lib.Items, l.Items)
					st.libGen = l.Gen
				}
				st.lib = l
				st.lastLib = false
			}
		case "misc":
			json.Unmarshal(v, &st.misc)
		case "wave":
			var w Wave
			if json.Unmarshal(v, &w) == nil {
				st.wave = w
			}
		case "thumb":
			var t struct {
				X, W, H int
				Len     float64
				D       string
			}
			if json.Unmarshal(v, &t) == nil && t.W > 0 && t.H > 0 && t.W <= 2048 && t.H <= 2048 && t.W%2 == 0 && t.H%2 == 0 && (t.X < 0 || st.viewIDs == nil || st.viewIDs[t.X]) {
				if raw, err := base64.StdEncoding.DecodeString(t.D); err == nil && len(raw) >= t.W*t.H*3/2 {
					if t.X < 0 { // a clip in the list (strip18.go)
						if st.shots == nil {
							st.shots = map[int]*Thumb{}
						}
						blankTeal488(raw, t.W, t.H)
						th := &Thumb{W: t.W, H: t.H, Pix: nv12ToBGRA(raw[:t.W*t.H], raw[t.W*t.H:], t.W, t.W, t.H)}
						if th.W > shotW18 { // (as large as a card shows it on a 4K screen: a long list stays small)
							h := max(1, th.H*shotW18/th.W)
							px := make([]byte, shotW18*h*4)
							shrink48(px, shotW18, h, th.Pix, th.W, th.H)
							th = &Thumb{W: shotW18, H: h, Pix: px}
						}
						st.shots[-t.X] = th
						continue
					}
					n := t.W * t.H * 4
					if st.thumbs[t.X] != nil { // (there already: a picture never changes under your eyes)
						continue
					}
					if st.thinThumbs(mostThumbBytes - n); st.thumbBytes+n > mostThumbBytes {
						continue
					}
					st.thumbBytes += n
					blankTeal488(raw, t.W, t.H)
					th := &Thumb{W: t.W, H: t.H, Pix: nv12ToBGRA(raw[:t.W*t.H], raw[t.W*t.H:], t.W, t.W, t.H), seen: st.thumbTurn, D: t.Len}
					st.thumbs[t.X] = th
					st.keep18(t.X, th)
				}
			}
		}
	}
	st.gen.Add(1)
}

// nv12ToBGRA: BT.709 limited range, the same maths the engine's own panes use
func nv12ToBGRA(y, uv []byte, pitch, w, h int) []byte {
	out := make([]byte, w*h*4)
	for j := 0; j < h; j++ {
		yr := y[j*pitch:]
		cr := uv[(j/2)*pitch:]
		o := j * w * 4
		for i := 0; i < w; i++ {
			Y := 1.164 * (float32(yr[i]) - 16)
			U, V := float32(cr[i&^1])-128, float32(cr[i&^1+1])-128
			out[o+2] = clamp8(Y + 1.793*V)
			out[o+1] = clamp8(Y - .213*U - .533*V)
			out[o] = clamp8(Y + 2.112*U)
			out[o+3] = 255
			o += 4
		}
	}
	return out
}

func clamp8(v float32) byte {
	if v < 0 {
		return 0
	}
	if v > 255 {
		return 255
	}
	return byte(v)
}

// ---- reads for the UI (copies, so drawing never holds the lock long)
func (st *EngineState) Ctl(id int) (Ctl, bool) {
	st.mu.Lock()
	defer st.mu.Unlock()
	c, ok := st.ctl[id]
	if p, ok2 := st.pend[id]; ok2 {
		if time.Now().After(p.until) && st.up {
			delete(st.pend, id)
		} else {
			switch c.C {
			case "k":
				c.K, _ = strconv.Atoi(p.v)
			case "c", "l":
				if !strings.HasPrefix(p.v, "=") {
					c.S, _ = strconv.Atoi(p.v)
				} else {
					c.T = p.v[1:]
				}
			case "e":
				c.T = p.v
			case "r", "h":
				c.P, _ = strconv.Atoi(p.v)
			}
		}
	}
	return c, ok
}
func (st *EngineState) Tip(id int) string { st.mu.Lock(); defer st.mu.Unlock(); return st.tips[id] }
func (st *EngineState) Queue() QState     { st.mu.Lock(); defer st.mu.Unlock(); return st.q }
func (st *EngineState) Ed() EdState       { st.mu.Lock(); defer st.mu.Unlock(); return st.ed }
func (st *EngineState) Lib() LibState     { st.mu.Lock(); defer st.mu.Unlock(); return st.lib }
func (st *EngineState) Misc() Misc        { st.mu.Lock(); defer st.mu.Unlock(); return st.misc }
func (st *EngineState) Wave() Wave        { st.mu.Lock(); defer st.mu.Unlock(); return st.wave }
func (st *EngineState) Thumb(x int) *Thumb {
	st.mu.Lock()
	defer st.mu.Unlock()
	return st.thumbs[x]
}
func (st *EngineState) Up() (bool, string) { st.mu.Lock(); defer st.mu.Unlock(); return st.up, st.err }
func (st *EngineState) Hellos() int        { st.mu.Lock(); defer st.mu.Unlock(); return st.hellos }

// setPending: show v at once; the engine's own state takes over when it arrives (or after 1.5 s)
func (st *EngineState) setPending(id int, v string) {
	st.mu.Lock()
	st.pend[id] = pending{v, time.Now().Add(1500 * time.Millisecond)}
	st.mu.Unlock()
	st.gen.Add(1)
}

// a command line: fields joined by tabs, with \t \n \\ escaped
func cmdLine(f ...string) string {
	var b strings.Builder
	for i, s := range f {
		if i > 0 {
			b.WriteByte('\t')
		}
		for _, r := range s {
			switch r {
			case '\\':
				b.WriteString(`\\`)
			case '\t':
				b.WriteString(`\t`)
			case '\n':
				b.WriteString(`\n`)
			case '\r':
			default:
				b.WriteRune(r)
			}
		}
	}
	b.WriteByte('\n')
	return b.String()
}

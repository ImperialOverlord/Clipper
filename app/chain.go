package main

// Config chain: up to 3 configs run on a clip one after the other, each on the frames the one before made. It starts empty: +
// lists the configs that aren't in it yet (with none, clips are blurred with the config picked above). The switch is
// under More options on the Clips tab; the configs come out under it, dragged into order as the audio tracks are.

import (
	"math"
	"slices"
	"strconv"
	"strings"
	"time"
)

type chainCtl struct {
	drag   trackDrag
	fps    [3]string // each config's output fps, as its file says
	at     float64   // when they were read
	seen   uint64
	moving bool // on its way in or out
}

// chainOrder: the configs in a row ("132": 1, then 3, then 2)
func chainOrder(v string) []string {
	o := []string{}
	for _, r := range v {
		if r >= '1' && r <= '3' && !strings.Contains(strings.Join(o, ""), string(r)) {
			o = append(o, string(r))
		}
	}
	return o
}

// chainOn: with configs in it the config picked above is only the one that's edited
func (a *appUI) chainOn() bool { return a.ctl(IDC_CHAIN).K == 1 }

const (
	chainRow = 46.0
	chainGap = 6.0
)

// chainHeight: the rows and the + under them, at n configs
func chainHeight(n int, s float64) float64 {
	h := float64(n) * (chainRow + chainGap) * s
	if n < 3 {
		h += 40 * s
	}
	return h + 6*s
}

func (a *appUI) chainKeys() []string {
	k, d := a.ctl(IDC_CHAINLIST), &a.chain.drag
	if d.order != nil && (time.Now().After(d.until) || k.T == strings.Join(d.order, "")) {
		d.order = nil // the engine has it
	}
	if d.order != nil {
		return d.order
	}
	return chainOrder(k.T)
}

func (a *appUI) setChain(o []string) {
	d := &a.chain.drag
	d.order, d.until = o, time.Now().Add(2*time.Second) // (shown at once)
	a.u.eng.Set(IDC_CHAINLIST, strings.Join(o, ""))
	a.u.changed = true
}

// chainRows: the switch and, while it's on, the configs; h: how tall it will be once it has unfolded
func (a *appUI) chainRows(c *mCanvas, x, y, w float64) (now, h float64) {
	u, s, st := a.u, a.u.s, &a.chain
	a.cToggle(c, IDC_CHAIN, rect{x, y, w, 30 * s}, "Config chain")
	keys := a.chainKeys()
	n := len(keys)
	open := a.chainOn() && !u.blurOff()
	if want := u.anim["c"+itoa(IDC_CHAIN)+"#want"]; want != 0 { // (with the switch, which doesn't wait for the engine)
		open = want == 2 && !u.blurOff()
	}
	k := u.tween("chain:open", b2f(open), 240, curveCubic)
	full := u.tween("chain:h", chainHeight(n, s), 200, curveCubic)
	if u.rec {
		st.moving = k != b2f(open) || full != chainHeight(n, s)
	}
	h = 34 * s
	if open {
		h += chainHeight(n, s)
	}
	if k < .002 {
		return 34 * s, h
	}
	if u.rec && (u.t-st.at > 1 || st.seen+2 < u.frameNo) { // (their files can be changed outside too)
		st.at = u.t
		for i := range st.fps {
			f := loadCfgFile(i + 1)
			st.fps[i] = "60"
			if v, ok := f.get("blur output fps"); ok && v != "" {
				st.fps[i] = v
			}
		}
	}
	if u.rec {
		st.seen = u.frameNo
	}
	y += 34 * s
	bh := full * k
	oc, alpha := c.clip, c.Alpha
	c.setClip(math.Max(x-12*s, float64(oc[0])), math.Max(y-2*s, float64(oc[1])), math.Min(x+w+12*s, float64(oc[2])), math.Min(y+bh, float64(oc[3])))
	c.Alpha *= k
	top := y + 2*s - (1-k)*16*s
	at := func(j int) int { v, _ := strconv.Atoi(keys[j]); return clampI(v, 1, 3) - 1 }
	sub := func(j int) string {
		from := "Clip"
		if j > 0 {
			from = st.fps[at(j-1)] + " fps"
		}
		return from + "  →  " + st.fps[at(j)] + " fps"
	}
	on := k > .98 && a.ctl(IDC_CHAIN).E != 0
	a.dragList(c, &st.drag, "chain:", rect{x, top, w, chainRow * s}, chainGap*s, n, "Drag to change the order. Each config blurs what the one above it made; the last one's quality settings make the file.", dragRows{
		key:   func(j int) string { return keys[j] },
		hash:  func(j int) uint64 { return newH().s(keys[j], sub(j)).f(k, alpha).h },
		draw:  func(rr rect, j int, hv, lift float64) { a.chainRowDraw(c, rr, "Config "+keys[j], sub(j), j, hv, lift) },
		moved: func(from, to int, order []string) { a.setChain(order) },
		controls: func(rr rect, j int, id string, held bool) {
			if u.btn(c, "chainx:"+keys[j], rect{rr.x + rr.w - 36*s, rr.cy() - 13*s, 26 * s, 26 * s}, "×", stQuiet, on && !st.drag.on, "Take this config out of the chain") {
				o := append([]string{}, keys[:j]...)
				a.setChain(append(o, keys[j+1:]...))
			}
		},
	})
	if n < 3 {
		by := top + float64(n)*(chainRow+chainGap)*s + 2*s
		if u.btn(c, "chain:add", rect{x + w/2 - 17*s, by, 34 * s, 34 * s}, "+", stPrimary, on && !st.drag.on, "Add a config to the chain") {
			var names, left []string
			for i, name := range a.configNames() {
				if v := itoa(i + 1); !slices.Contains(keys, v) {
					names, left = append(names, name), append(left, v)
				}
			}
			u.openPopup(&popup{id: "chain:add", r: rect{x, by, w, 34 * s}, opts: names, sel: -1, speed: 2.2, pick: func(i int) {
				if o := a.chainKeys(); !slices.Contains(o, left[i]) {
					a.setChain(append(append([]string{}, o...), left[i]))
				}
			}})
		}
	}
	c.clip, c.Alpha = oc, alpha
	return 34*s + bh, h
}

func (a *appUI) chainRowDraw(c *mCanvas, rr rect, name, sub string, j int, hv, lift float64) {
	u, s := a.u, a.u.s
	a.rowGlass(c, rr, hv, lift)
	a.rowHandle(c, rr, j)
	tx := rr.x + 62*s
	tw := rr.w - 62*s - 40*s
	u.textFit(c, tx, rr.y+rr.h*.34, tw, name, 13, textC(), true)
	u.textFit(c, tx, rr.y+rr.h*.70, tw, sub, 11.5, muted(), false)
}

package main

// Discord Rich Presence: "Clipping Minecraft with Clipper" under the user's name, through the Discord app running on this PC (its local
// pipe; nothing goes over the network from here). Works with every client that has that pipe - Discord, its PTB and Canary, Discord
// Phoenix: whichever is there is found by its pipe's name (presence488_windows.go). One goroutine, asleep until the text changes or
// Discord goes away; while no Discord is running it looks again every 30 s, and only when there's something to show.

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"strings"
	"sync"
	"time"
)

// discordApp488: Clipper's application on discord.com/developers. Discord shows its name and its icon, as they are set there.
const discordApp488 = "1585700029799334130"

func presenceTip488() string {
	return "Friends see that you're clipping or recording, and the game's name. The desktop is never named. Needs the Discord app."
}

// presenceText488: game is the running game's name in Clipper; the desktop, or no game: ""
func presenceText488(recording, buffer bool, game string) string {
	if g := strings.TrimSpace(game); g == "" || strings.EqualFold(g, "Desktop") {
		game = ""
	} else {
		if r := []rune(g); len(r) > 90 { // (the line has to fit: clampText488)
			g = string(r[:89]) + "…"
		}
		game = g + " "
	}
	switch {
	case recording:
		return "Recording " + game + "with Clipper"
	case buffer:
		return "Clipping " + game + "with Clipper"
	}
	return "Clipping with Clipper"
}

type presenceState488 struct{ app, text string }

// discordPipe488: a connection to one Discord. A write that isn't done by its deadline fails; a read waits as long as it takes and ends
// when either side closes
type discordPipe488 interface {
	io.ReadWriteCloser
	SetWriteDeadline(time.Time) error
}

// findDiscord488: a way to connect to each Discord there is (presence488_windows.go)
var findDiscord488 = func() []func() (discordPipe488, error) { return nil }

type presenceTimes488 struct {
	look    time.Duration // between two looks for Discord
	refused time.Duration // Discord doesn't know the application: no use asking often
	between time.Duration // between two updates (Discord takes five in 20 s)
	hello   time.Duration // for its first answer: Discord Phoenix lets a client that was just connected wait half a minute
	answer  time.Duration // for an answer to an update
	linger  time.Duration // still connected after there's nothing to show: turned on again it's there at once
}

var presenceWait488 = presenceTimes488{30 * time.Second, 10 * time.Minute, 4 * time.Second, 36 * time.Second, 5 * time.Second, time.Minute}

// presence488: from studioTick, with the profile capture is locked to
func (u *UI) presence488(p gameProfile) {
	want := presenceState488{}
	if m := u.eng.st.Misc(); !u.set.NoPresence {
		game := ""
		if p.Match != "" && !p.Ignore {
			game = p.Folder
		}
		if want.app = u.set.DiscordApp; want.app == "" {
			want.app = discordApp488
		}
		want.text = presenceText488(m.Rec == 1, m.Clip == 1, game)
	}
	if want.app == "" {
		want = presenceState488{}
	}
	if want == u.tools.presence {
		return
	}
	u.tools.presence = want
	if u.tools.presenceCh == nil {
		u.tools.presenceCh = make(chan presenceState488, 1)
		ch := u.tools.presenceCh
		loop48("Discord", func() { runPresence488(ch, presenceWait488) })
	}
	select { // (the newest one counts)
	case <-u.tools.presenceCh:
	default:
	}
	u.tools.presenceCh <- want
}

// ---- the pipe's language: frames of {kind, length, JSON}
const (
	opHello488 = uint32(iota)
	opFrame488
	opClose488
	opPing488
	opPong488
)

func discordWrite488(w io.Writer, op uint32, v any) error {
	b, err := json.Marshal(v)
	if err != nil {
		return err
	}
	h := make([]byte, 8, 8+len(b))
	binary.LittleEndian.PutUint32(h, op)
	binary.LittleEndian.PutUint32(h[4:], uint32(len(b)))
	_, err = w.Write(append(h, b...)) // (in one piece: some clients read a frame at a time)
	return err
}
func discordRead488(r io.Reader) (uint32, map[string]any, error) {
	var h [8]byte
	if _, err := io.ReadFull(r, h[:]); err != nil {
		return 0, nil, err
	}
	n := binary.LittleEndian.Uint32(h[4:])
	if n > 1<<20 {
		return 0, nil, errors.New("bad frame")
	}
	b := make([]byte, n)
	if _, err := io.ReadFull(r, b); err != nil {
		return 0, nil, err
	}
	var m map[string]any
	json.Unmarshal(b, &m)
	return binary.LittleEndian.Uint32(h[:]), m, nil
}

type discordFrame488 struct {
	op uint32
	m  map[string]any
}

// discord488: a Discord that said hello. frames closes the moment it goes away
type discord488 struct {
	c      discordPipe488
	mu     sync.Mutex // (one frame at a time)
	frames chan discordFrame488
	times  presenceTimes488
	n      int
	plain  int // an older client: 1 without status_display_type, 2 without the button too
}

var errRefused488 = errors.New("Discord refused")

func (d *discord488) write(op uint32, v any) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.c.SetWriteDeadline(time.Now().Add(d.times.answer))
	return discordWrite488(d.c, op, v)
}

func (d *discord488) read() {
	defer close(d.frames)
	defer caught48("Discord")
	for {
		op, m, err := discordRead488(d.c)
		if err != nil {
			return
		}
		if op == opPing488 {
			if d.write(opPong488, m) != nil {
				return
			}
			continue
		}
		select {
		case d.frames <- discordFrame488{op, m}:
		default: // (nobody waits for that much: the oldest goes)
			select {
			case <-d.frames:
			default:
			}
			d.frames <- discordFrame488{op, m}
		}
		if op == opClose488 {
			return
		}
	}
}

// meet: hello, and Discord's answer to it
func meet488(c discordPipe488, app string, t presenceTimes488) (*discord488, error) {
	d := &discord488{c: c, times: t, frames: make(chan discordFrame488, 16)}
	go d.read()
	err := d.write(opHello488, map[string]any{"v": 1, "client_id": app})
	if err == nil {
		select {
		case f, ok := <-d.frames:
			switch {
			case !ok:
				err = io.ErrUnexpectedEOF
			case f.op == opClose488 || f.m["evt"] == "ERROR": // (4000: not a valid application)
				err = fmt.Errorf("%w: %v %v", errRefused488, f.m["code"], f.m["message"])
			}
		case <-time.After(t.hello):
			err = errors.New("no answer from Discord")
		}
	}
	if err != nil {
		c.Close()
		return nil, err
	}
	return d, nil
}

// tell: what to show ("": nothing any more)
func (d *discord488) tell(text string, since int64) error {
	for {
		d.n++
		nonce, args := "clipper-"+itoa(d.n), map[string]any{"pid": os.Getpid()}
		if text != "" {
			act := map[string]any{"details": clampText488(text), "timestamps": map[string]any{"start": since}}
			if d.plain < 1 {
				act["status_display_type"] = 2 // Discord's list of friends shows this line, not only the application's name
			}
			if d.plain < 2 { // (friends can press it: Discord shows nobody the buttons of their own status)
				act["buttons"] = []map[string]any{{"label": "Get Clipper", "url": "https://github.com/ImperialOverlord/Clipper"}}
			}
			args["activity"] = act
		}
		if err := d.write(opFrame488, map[string]any{"cmd": "SET_ACTIVITY", "nonce": nonce, "args": args}); err != nil {
			return err
		}
		for end := time.After(d.times.answer); ; {
			select {
			case f, ok := <-d.frames:
				if !ok || f.op == opClose488 {
					return io.ErrUnexpectedEOF
				}
				if n, has := f.m["nonce"].(string); has && n != nonce { // (a late answer to another one)
					continue
				}
				if f.m["evt"] == "ERROR" && text != "" && d.plain < 2 {
					d.plain++
					break
				}
				return nil
			case <-end: // (written, and the pipe is fine: a client that doesn't answer these)
				return nil
			}
			break
		}
	}
}

// clampText488: Discord takes 2 to 128 characters
func clampText488(s string) string {
	r := []rune(strings.Join(strings.Fields(s), " "))
	if len(r) > 128 {
		r = append(r[:127], '…')
	}
	for len(r) < 2 {
		r = append(r, ' ')
	}
	return string(r)
}

func findAndMeet488(app string, t presenceTimes488) (*discord488, error) {
	err := errors.New("no Discord here")
	for _, dial := range findDiscord488() {
		c, e := dial()
		if e == nil {
			var d *discord488
			if d, e = meet488(c, app, t); e == nil {
				return d, nil
			}
		}
		if !errors.Is(err, errRefused488) {
			err = e
		}
	}
	return nil, err
}

func runPresence488(ch <-chan presenceState488, t presenceTimes488) {
	var d *discord488
	var app string
	var want presenceState488
	shown := "" // what Discord shows of us
	since := time.Now().Unix()
	var told time.Time
	var later <-chan time.Time // the next look, or the next update; nil: nothing until something changes
	drop := func() {
		if d != nil {
			d.c.Close()
		}
		d, shown = nil, ""
	}
	defer drop()
	for {
		later = nil
		switch {
		case d != nil && want.text != "" && want.app != app:
			drop()
			continue
		case d == nil && want.text != "":
			var err error
			if d, err = findAndMeet488(want.app, t); err == nil {
				app = want.app
				continue
			}
			later = time.After(t.look)
			if errors.Is(err, errRefused488) {
				later = time.After(t.refused)
			}
		case d != nil && shown != want.text:
			if rest := t.between - time.Since(told); rest > 0 {
				later = time.After(rest)
				break
			}
			if d.tell(want.text, since) != nil { // Discord was closed: looked for again
				drop()
				later = time.After(min(t.look, 5*time.Second))
				break
			}
			shown, told = want.text, time.Now()
			continue
		case d != nil && want.text == "": // off: gone already, and after a while the connection too
			later = time.After(t.linger)
		}
		var frames <-chan discordFrame488
		if d != nil {
			frames = d.frames
		}
		select {
		case w, ok := <-ch:
			if !ok {
				return
			}
			want = w
		case f, ok := <-frames:
			if !ok || f.op == opClose488 { // Discord closed (it may just be updating itself)
				drop()
				select {
				case w, ok := <-ch:
					if !ok {
						return
					}
					want = w
				case <-time.After(min(t.look, 5*time.Second)):
				}
			}
		case <-later:
			if d != nil && want.text == "" && shown == "" {
				drop()
			}
		}
	}
}

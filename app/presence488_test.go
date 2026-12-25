package main

import (
	"errors"
	"net"
	"strings"
	"testing"
	"time"
)

func TestPresenceText488(t *testing.T) {
	for _, c := range []struct {
		rec, buf   bool
		game, want string
	}{
		{false, false, "", "Clipping with Clipper"}, {false, false, "Minecraft", "Clipping with Clipper"},
		{false, true, "", "Clipping with Clipper"}, {false, true, "Minecraft", "Clipping Minecraft with Clipper"},
		{true, true, "Minecraft", "Recording Minecraft with Clipper"}, {true, true, "", "Recording with Clipper"},
		{false, true, "Desktop", "Clipping with Clipper"}, {true, false, "desktop ", "Recording with Clipper"},
	} {
		if got := presenceText488(c.rec, c.buf, c.game); got != c.want {
			t.Errorf("%+v: %q", c, got)
		}
	}
}

// a Discord on the other end of the pipe: handshake, each change of text, off, and Discord closed and opened again
func TestPresencePipe488(t *testing.T) {
	seen := make(chan string, 50)
	up := make(chan bool, 1)
	conns := make(chan net.Conn, 10)
	up <- true
	old := findDiscord488
	defer func() { findDiscord488 = old }()
	dial := func() (discordPipe488, error) {
		on := <-up
		up <- on
		if !on {
			seen <- "no discord"
			return nil, errors.New("closed")
		}
		a, b := net.Pipe()
		conns <- b
		go func() {
			defer func() { seen <- "closed" }()
			if op, m, err := discordRead488(b); err != nil || op != 0 || m["client_id"] != "1585700029799334130" && m["client_id"] != "123" {
				seen <- "bad hello"
				return
			} else {
				seen <- "application " + m["client_id"].(string)
			}
			discordWrite488(b, 1, map[string]any{"evt": "READY"})
			for {
				_, m, err := discordRead488(b)
				if err != nil {
					return
				}
				act, _ := m["args"].(map[string]any)["activity"].(map[string]any)
				if act["status_display_type"] != nil { // (an older one: that field is refused)
					discordWrite488(b, 1, map[string]any{"evt": "ERROR", "nonce": m["nonce"]})
					continue
				}
				if act != nil {
					if l, _ := act["buttons"].([]any); len(l) != 1 || l[0].(map[string]any)["label"] != "Get Clipper" || l[0].(map[string]any)["url"] != "https://github.com/ImperialOverlord/Clipper" {
						seen <- "bad button"
					}
				}
				discordWrite488(b, 3, map[string]any{"are you": "there"}) // (a ping in between)
				if op, p, err := discordRead488(b); err != nil || op != 4 || p["are you"] != "there" {
					seen <- "no pong"
				}
				discordWrite488(b, 1, map[string]any{"cmd": "SET_ACTIVITY", "nonce": m["nonce"]})
				if act == nil {
					seen <- "nothing"
				} else {
					seen <- act["details"].(string)
				}
			}
		}()
		return a, nil
	}
	findDiscord488 = func() []func() (discordPipe488, error) {
		return []func() (discordPipe488, error){func() (discordPipe488, error) { return nil, errors.New("somebody else's") }, dial}
	}
	u := newUI(newEngine(nil), defaultSettings())
	defer func(w presenceTimes488) { presenceWait488 = w }(presenceWait488)
	presenceWait488 = presenceTimes488{30 * time.Millisecond, time.Hour, time.Millisecond, time.Second, time.Second, 50 * time.Millisecond}
	next := func(want string) {
		t.Helper()
		for end := time.After(5 * time.Second); ; {
			select {
			case s := <-seen:
				if s == want {
					return
				}
				if strings.Contains(strings.ToLower(s), "desktop") {
					t.Fatal(s)
				}
			case <-end:
				t.Fatal("never came: " + want)
			}
		}
	}
	mc, desk := gameProfile{Match: `C:\mc\javaw.exe`, Folder: "Minecraft"}, gameProfile{Folder: "Desktop"}
	u.set.NoPresence = true
	u.presence488(mc)
	if u.tools.presenceCh != nil {
		t.Fatal("turned off: Discord isn't even looked for")
	}
	u.set.NoPresence = false
	u.presence488(mc)
	next("application 1585700029799334130") // (Clipper's own)
	u.set.DiscordApp = "123"
	st := func(rec, clip int) {
		u.eng.st.mu.Lock()
		u.eng.st.misc.Rec, u.eng.st.misc.Clip = rec, clip
		u.eng.st.mu.Unlock()
	}
	u.presence488(mc)
	next("application 123")
	next("Clipping with Clipper")
	st(0, 1)
	u.presence488(mc)
	next("Clipping Minecraft with Clipper")
	st(1, 1)
	u.presence488(mc)
	next("Recording Minecraft with Clipper")
	u.presence488(desk)
	next("Recording with Clipper")
	st(0, 1)
	u.presence488(desk)
	next("Clipping with Clipper")
	u.set.NoPresence = true
	u.presence488(mc)
	next("nothing") // (taken away at once, the connection a little later)
	next("closed")
	u.set.NoPresence = false
	u.presence488(mc)
	next("Clipping Minecraft with Clipper")
	<-up
	up <- false
	for len(conns) > 1 {
		<-conns
	}
	(<-conns).Close()
	next("no discord")
	<-up
	up <- true
	next("Clipping Minecraft with Clipper") // (by itself)
}

func TestShadowPlay488(t *testing.T) {
	old := shadowDir488
	shadowDir488 = func() string { return `D:\NV` }
	defer func() { shadowDir488 = old }()
	u := newUI(newEngine(nil), defaultSettings())
	if !u.set.SortGames || u.set.NoPresence {
		t.Fatal("defaults")
	}
	u.eng.st.mu.Lock()
	u.eng.st.ctl[IDC_DIR] = Ctl{T: `C:\Mine`, E: 1}
	u.eng.st.mu.Unlock()
	u.shadowToggle488()
	cmds := strings.Join(drainAll488(u.eng), "")
	if !u.set.NvidiaDir || u.set.NvidiaPrev != `C:\Mine` && u.ui.ctl(IDC_DIR).T == `C:\Mine` || !strings.Contains(cmds, "NV") {
		t.Fatal(u.set.NvidiaPrev, cmds)
	}
}

// Game Capture stays as set; the two hook warnings come when it's turned on, not at a start
func TestHookKept488(t *testing.T) {
	t.Setenv("APPDATA", t.TempDir())
	u := newUI(newEngine(nil), defaultSettings())
	key := `C:\mc\javaw.exe`
	u.set.Profiles = []gameProfile{{Folder: "Desktop"}, {Match: key, Folder: "Minecraft"}}
	yes := func() {
		t.Helper()
		for _, id := range []string{"gcap1", "gcap2"} {
			if u.dialog == nil || u.dialog.id != id {
				t.Fatal("no warning", id)
			}
			u.finishQuestion(true)
		}
	}
	u.setCapture488(key, 2)
	yes()
	if err := u.saveForUpdate(); err != nil {
		t.Fatal(err)
	}
	u2 := newUI(newEngine(nil), loadSettings())
	if p := u2.profile(key); p.Capture != 2 || u2.dialog != nil {
		t.Fatal("not kept", p)
	}
	u = u2
	u.setCapture488(key, 2)
	if u.dialog != nil {
		t.Fatal("asked though it was on")
	}
	u.setCapture488(key, 0)
	if p := u.profile(key); p.Capture != 0 || p.LastCapture != 2 {
		t.Fatal(p)
	}
	defer u.saveForUpdate() // (what's still being written, before its folder goes)
	u.setCapture488(key, max(u.profile(key).LastCapture, 1))
	yes()
	if u.profile(key).Capture != 2 {
		t.Fatal("off and on")
	}
	// found again in another place: the two entries become one, with the hook
	if ps := dedupeProfiles48([]gameProfile{{Match: `D:\x.exe`, Folder: "Minecraft"}, *u.profile(key)}); len(ps) != 1 || ps[0].Capture != 2 {
		t.Fatal(ps)
	}
}

func TestPresenceClamp488(t *testing.T) {
	long := presenceText488(true, true, strings.Repeat("Ünï ", 60))
	if n := len([]rune(long)); n > 128 || !strings.HasSuffix(long, "… with Clipper") {
		t.Fatal(n, long)
	}
	for _, s := range []string{"", "x", "a\n b", strings.Repeat("é", 400)} {
		if n := len([]rune(clampText488(s))); n < 2 || n > 128 {
			t.Fatal(n, s)
		}
	}
}

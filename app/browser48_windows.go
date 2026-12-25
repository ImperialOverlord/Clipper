package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"image"
	"image/png"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"

	"github.com/gorilla/websocket"
)

func browsers483() []string {
	var paths []string
	for _, rel := range []string{`Google\Chrome\Application\chrome.exe`, `Microsoft\Edge\Application\msedge.exe`} {
		for _, base := range []string{os.Getenv("ProgramFiles"), os.Getenv("ProgramFiles(x86)"), os.Getenv("LOCALAPPDATA")} {
			if !filepath.IsAbs(base) {
				continue
			}
			p := filepath.Join(base, rel)
			if fi, err := os.Stat(p); err == nil && fi.Mode().IsRegular() {
				paths = append(paths, p)
				break
			}
		}
	}
	return paths
}
func browserPath48() string {
	if paths := browsers483(); len(paths) > 0 {
		return paths[0]
	}
	return ""
}

// Only offer loopback access for a direct link to the supported widget.
// Chromium scopes this permission to the origin, not an individual port.
func localWidget48(raw string) bool {
	if !validURL48(raw) || !strings.HasPrefix(raw, widgetOrigin48+"/") {
		return false
	}
	u, _ := url.Parse(raw)
	if u.Path != "/" || u.Query().Get("cfg") == "" {
		return false
	}
	host, port, e := net.SplitHostPort(u.Query().Get("ws"))
	n, err := strconv.Atoi(port)
	return e == nil && err == nil && n > 0 && n <= 65535 && (host == "localhost" || host == "127.0.0.1" || host == "::1")
}

var errPermission48 = errors.New("Local access unavailable · Update Edge or Chrome")
var errStorage48 = errors.New("Browser cache full · Remove and add the layer again")

func browserMessage48(err error) string {
	var path *os.PathError
	switch {
	case errors.Is(err, errStorage48), errors.Is(err, errPermission48), errors.Is(err, errFrame48):
		return err.Error()
	case errors.As(err, &path):
		return "Browser storage error · Check free space and permissions"
	case os.IsTimeout(err) || strings.Contains(err.Error(), "timed out"):
		return "Browser timed out · Check connection and retry"
	case strings.HasPrefix(err.Error(), "net::ERR_"):
		code := strings.TrimPrefix(err.Error(), "net::ERR_")
		if len(code) <= 48 && strings.IndexFunc(code, func(r rune) bool { return !(r >= 'A' && r <= 'Z' || r == '_') }) < 0 {
			return "Widget load failed · " + code
		}
	case strings.HasPrefix(err.Error(), "Chrome startup"), strings.HasPrefix(err.Error(), "Edge startup"):
		return err.Error()
	case errors.Is(err, context.Canceled):
		return "Browser session closed · Retry in Layers"
	}
	return "Browser capture interrupted · Retry in Layers"
}

func validURL48(raw string) bool {
	u, e := url.Parse(raw)
	return e == nil && (u.Scheme == "https" || u.Scheme == "http") && u.Hostname() != "" && u.User == nil && !strings.ContainsAny(raw, "\r\n\t\\") && len(raw) <= 8192
}

// Chromium only exposes a random loopback debugging port in a disposable
// profile. Never attach to a user's tabs or send keyboard/mouse events.
type page48 struct {
	ws   *websocket.Conn
	next int
}

func (p *page48) call(method string, params any, result any) error {
	p.next++
	wait := 6 * time.Second
	if method == "Page.navigate" {
		wait = 20 * time.Second
	}
	deadline := time.Now().Add(wait)
	p.ws.SetWriteDeadline(deadline)
	if e := p.ws.WriteJSON(map[string]any{"id": p.next, "method": method, "params": params}); e != nil {
		return e
	}
	p.ws.SetReadDeadline(deadline)
	for {
		var r struct {
			ID     int
			Result json.RawMessage
			Error  *struct{ Message string }
		}
		if e := p.ws.ReadJSON(&r); e != nil {
			return e
		}
		if r.ID != p.next {
			continue
		}
		if r.Error != nil {
			return errors.New(r.Error.Message)
		}
		if result != nil {
			return json.Unmarshal(r.Result, result)
		}
		return nil
	}
}
func connect48(ctx context.Context, dir string) (*page48, error) {
	cl := http.Client{Transport: &http.Transport{DisableKeepAlives: true}, Timeout: time.Second}
	tick := time.NewTicker(70 * time.Millisecond)
	defer tick.Stop()
	timeout := time.NewTimer(15 * time.Second)
	defer timeout.Stop()
	for {
		select {
		case <-ctx.Done():
			return nil, ctx.Err()
		case <-timeout.C:
			return nil, errors.New("browser did not start")
		case <-tick.C:
		}
		b, err := os.ReadFile(filepath.Join(dir, "DevToolsActivePort"))
		if err != nil {
			continue
		}
		fields := strings.Fields(string(b))
		if len(fields) < 1 {
			continue
		}
		port, err := strconv.Atoi(fields[0])
		if err != nil || port < 1 || port > 65535 {
			continue
		}
		addr := "127.0.0.1:" + itoa(port)
		req, _ := http.NewRequestWithContext(ctx, "GET", "http://"+addr+"/json/list", nil)
		resp, err := cl.Do(req)
		if err != nil {
			continue
		}
		var targets []struct{ Type, WebSocketDebuggerURL string }
		err = json.NewDecoder(resp.Body).Decode(&targets)
		resp.Body.Close()
		if err != nil {
			continue
		}
		for _, t := range targets {
			if t.Type != "page" || !strings.HasPrefix(t.WebSocketDebuggerURL, "ws://"+addr+"/") {
				continue
			}
			d := websocket.Dialer{HandshakeTimeout: 2 * time.Second}
			ws, _, err := d.DialContext(ctx, t.WebSocketDebuggerURL, nil)
			if err != nil {
				continue
			}
			ws.SetReadLimit(12 << 20)
			return &page48{ws: ws}, nil
		}
	}
}

// browserArgs48: a browser with nothing in it but the page. What a normal one starts beside it (a crash reporter, a spare page process
// kept warm, its own background pages, updaters, separate audio) is a process each, or work now and then, for nothing here.
func browserArgs48(dir string) []string {
	return []string{"--headless=new", "--user-data-dir=" + dir, "--remote-debugging-port=0", "--remote-debugging-address=127.0.0.1",
		"--no-first-run", "--no-default-browser-check", "--mute-audio", "--disable-background-networking", "--disable-sync", "--disable-extensions",
		"--disable-notifications", "--disable-breakpad", "--disable-crash-reporter", "--disable-component-update", "--disable-default-apps",
		"--disable-component-extensions-with-background-pages", "--disable-client-side-phishing-detection", "--disable-domain-reliability", "--no-pings",
		"--disable-features=msEdgeFirstRunExperience,msEdgeStartupBoost,SpareRendererForSitePerProcess,AudioServiceOutOfProcess,Translate,OptimizationHints,MediaRouter,BackForwardCache",
		"--window-size=800,450", "about:blank"}
}
func runPage48(parent context.Context, raw string, allow bool, onFrame func([]byte, bool) error) error {
	return runBrowser483(parent, raw, allow, onFrame, 0)
}
func runBrowser483(parent context.Context, raw string, allow bool, onFrame func([]byte, bool) error, attempt int) error {
	return openPage48(parent, raw, allow, attempt, func(ctx context.Context, p *page48) error { return streamPage48(ctx, p, onFrame) })
}

// openPage48: a browser of its own with the page in it, for as long as use runs
func openPage48(parent context.Context, raw string, allow bool, attempt int, use func(context.Context, *page48) error) error {
	if !validURL48(raw) {
		return errors.New("use an HTTP or HTTPS widget URL")
	}
	paths := browsers483()
	if len(paths) == 0 {
		return errors.New("Microsoft Edge or Chrome is required")
	}
	exe := paths[attempt%len(paths)]
	name := "Edge"
	if strings.EqualFold(filepath.Base(exe), "chrome.exe") {
		name = "Chrome"
	}
	dir, err := os.MkdirTemp("", "ClipperWidget-")
	if err != nil {
		return err
	}
	defer os.RemoveAll(dir)
	ctx, cancel := context.WithCancel(parent)
	defer cancel()
	cmd := exec.CommandContext(ctx, exe, browserArgs48(dir)...)
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
	if err = cmd.Start(); err != nil {
		return errors.New(name + " startup failed · Could not launch")
	}
	done := make(chan struct{})
	// A launcher may hand off to a new process (including Edge switching
	// integrity levels). The private DevTools endpoint owns the session.
	go func() { _ = cmd.Wait(); close(done) }()
	defer func() { cancel(); <-done }()
	p, err := connect48(ctx, dir)
	if err != nil {
		if parent.Err() != nil {
			return parent.Err()
		}
		select {
		case <-done:
			return fmt.Errorf("%s startup failed · Exit %d", name, cmd.ProcessState.ExitCode())
		default:
		}
		return errors.New(name + " startup timed out · Debug port unavailable")
	}
	defer p.ws.Close()
	// Browser.close also reaches a handed-off process. Only this disposable
	// profile is connected, never any of the user's existing browser tabs.
	defer func() {
		p.ws.SetWriteDeadline(time.Now().Add(250 * time.Millisecond))
		_ = p.ws.WriteJSON(map[string]any{"id": p.next + 1, "method": "Browser.close"})
		select {
		case <-done:
		case <-time.After(400 * time.Millisecond):
		}
	}()
	for _, op := range []struct {
		method string
		args   map[string]any
	}{
		{"Page.enable", map[string]any{}},
		{"Browser.setDownloadBehavior", map[string]any{"behavior": "deny"}},
		{"Emulation.setDeviceMetricsOverride", map[string]any{"width": 800, "height": 450, "deviceScaleFactor": 1, "mobile": false}},
		{"Emulation.setDefaultBackgroundColorOverride", map[string]any{"color": map[string]int{"r": 0, "g": 0, "b": 0, "a": 0}}},
		{"Page.addScriptToEvaluateOnNewDocument", map[string]any{"source": `addEventListener('DOMContentLoaded',()=>{if(self!==top)return;for(const el of [document.documentElement,document.body])if(el){el.style.setProperty('background','transparent','important');el.style.setProperty('overflow','hidden','important')}})`}},
	} {
		if err = p.call(op.method, op.args, nil); err != nil {
			return fmt.Errorf("%s: %w", op.method, err)
		}
	}
	if allow && localWidget48(raw) {
		if err = p.call("Browser.setPermission", map[string]any{"origin": widgetOrigin48, "permission": map[string]string{"name": "loopback-network"}, "setting": "granted"}, nil); err != nil {
			return errPermission48
		}
	}
	var nav struct{ ErrorText string }
	if err = p.call("Page.navigate", map[string]string{"url": raw}, &nav); err != nil {
		return err
	}
	if nav.ErrorText != "" {
		return errors.New(nav.ErrorText)
	}
	until := time.Now().Add(15 * time.Second)
	for {
		if time.Now().After(until) {
			return errors.New("browser page timed out")
		}
		var ready struct{ Result struct{ Value bool } }
		if err = p.call("Runtime.evaluate", map[string]any{"expression": "document.URL!=='about:blank' && document.readyState!=='loading'"}, &ready); err != nil {
			return err
		}
		if ready.Result.Value {
			break
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(50 * time.Millisecond):
		}
	}
	if err = p.call("Emulation.setDefaultBackgroundColorOverride", map[string]any{"color": map[string]int{"r": 0, "g": 0, "b": 0, "a": 0}}, nil); err != nil {
		return err
	}
	// Wait for the transparent compositor surface instead of saving the navigation flash.
	if err = p.call("Runtime.evaluate", map[string]any{"expression": "new Promise(resolve=>requestAnimationFrame(()=>requestAnimationFrame(()=>resolve(true))))", "awaitPromise": true}, nil); err != nil {
		return err
	}
	return use(ctx, p)
}

// streamPage48 (1.48): the page's own compositor pushes every frame it draws (Page.startScreencast) - the widget's full
// frame rate, and nothing at all while it's still (no polling). Each frame is acknowledged before the next comes, so a busy
// PC gets fewer frames instead of a backlog. A screenshot fills in when nothing came for 2 s (a still page), and if this
// browser's screencast frames lose the page's transparency, each one that differs is followed by a screenshot instead.
func streamPage48(ctx context.Context, p *page48, onFrame func([]byte, bool) error) error {
	var base struct{ Data []byte }
	if err := p.call("Page.captureScreenshot", map[string]any{"format": "png", "fromSurface": true}, &base); err != nil {
		return err
	}
	// (a screenshot makes the page send its frame once more, and one of a still page is the last one again: neither is news)
	var lastCast, lastShot []byte
	var quiet atomic.Int64 // how long without a new picture before a look: 2 s, then every 10 s of a page that stands still
	quiet.Store(int64(2 * time.Second))
	premul, sure := false, false // the frames' see-through colours come multiplied by their opacity (Chrome), a screenshot's don't
	looks, looked := 0, time.Time{}
	shotSays := 0 // the last screenshot: 0 not looked at, 1 doesn't say, 2 its colours aren't multiplied
	deliver := func(b []byte, cast bool) error {
		last := &lastShot
		if cast {
			last = &lastCast
		}
		if !cast && !sure && len(lastCast) > 0 { // (a page standing still: the two are of the same picture)
			if m, ok := multiplied48(b, lastCast); ok {
				premul, sure = m, true
			}
		}
		if len(b) == 0 || bytes.Equal(*last, b) {
			return nil
		}
		*last = b
		quiet.Store(int64(2 * time.Second))
		if !cast {
			shotSays = 0
		} else if now := time.Now(); !sure && (looks < 30 || now.Sub(looked) >= 250*time.Millisecond) {
			// (each look decodes the picture once more: a page with nothing bright and see-through never says, and was looked
			// at with every frame, twice - over half of what an overlay cost)
			looks++
			looked = now
			if m, ok := multiplied48(lastShot, b); ok {
				premul, sure = m, true
			} else if straight48(b) {
				sure = true
			} else {
				if shotSays == 0 {
					shotSays = 1
					if straight48(lastShot) {
						shotSays = 2
					}
				}
				if shotSays == 2 {
					premul, sure = true, true
				}
			}
		}
		return onFrame(b, cast && premul)
	}
	if err := deliver(base.Data, false); err != nil {
		return err
	}
	clear := hasAlpha48(base.Data)
	if err := p.call("Page.startScreencast", map[string]any{"format": "png", "maxWidth": 800, "maxHeight": 450, "everyNthFrame": 1}, nil); err != nil {
		return err
	}
	var wmu sync.Mutex
	write := func(m map[string]any) error {
		wmu.Lock()
		defer wmu.Unlock()
		p.ws.SetWriteDeadline(time.Now().Add(3 * time.Second))
		return p.ws.WriteJSON(m)
	}
	var lastFrame, lastMsg, asked atomic.Int64
	var shot atomic.Int64
	lastFrame.Store(time.Now().UnixNano())
	lastMsg.Store(time.Now().UnixNano())
	ids := atomic.Int64{}
	ids.Store(int64(p.next) + 1000)
	stop := make(chan struct{})
	keeper := make(chan struct{})
	go func() { // still page: a screenshot now and then; a browser that stopped answering: closed (the feed starts it again)
		defer close(keeper)
		defer caught48("overlay page")
		t := time.NewTicker(500 * time.Millisecond)
		defer t.Stop()
		for {
			select {
			case <-ctx.Done():
				p.ws.Close()
				return
			case <-stop:
				return
			case <-t.C:
			}
			now := time.Now().UnixNano()
			if a := asked.Load(); a != 0 && now-lastMsg.Load() > int64(10*time.Second) && now-a > int64(8*time.Second) {
				p.ws.Close()
				return
			}
			if now-lastFrame.Load() > quiet.Load() && now-asked.Load() > int64(2*time.Second) {
				id := ids.Add(1)
				shot.Store(id)
				asked.Store(now)
				_ = write(map[string]any{"id": id, "method": "Page.captureScreenshot", "params": map[string]any{"format": "png", "fromSurface": true}})
			}
		}
	}()
	defer func() { close(stop); <-keeper }()
	p.ws.SetReadDeadline(time.Time{}) // (frames come only when the page changes: no deadline - the keeper above watches)
	first, shots := true, false       // shots: the frames only tell when to take a screenshot
	var own int64                     // the screenshot on its way
	again := false
	take := func() error {
		own, again = ids.Add(1), false
		return write(map[string]any{"id": own, "method": "Page.captureScreenshot", "params": map[string]any{"format": "png", "fromSurface": true, "optimizeForSpeed": true}})
	}
	for {
		var m struct {
			ID     int64
			Method string
			Params struct {
				Data      []byte
				SessionID int `json:"sessionId"`
			}
			Result struct{ Data []byte }
		}
		if err := p.ws.ReadJSON(&m); err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			return err
		}
		lastMsg.Store(time.Now().UnixNano())
		switch {
		case m.Method == "Page.screencastFrame":
			if err := write(map[string]any{"id": ids.Add(1), "method": "Page.screencastFrameAck", "params": map[string]any{"sessionId": m.Params.SessionID}}); err != nil {
				return err
			}
			if first {
				first = false
				shots = clear && !hasAlpha48(m.Params.Data) // (frames without the page's see-through parts: not usable)
			}
			lastFrame.Store(time.Now().UnixNano())
			asked.Store(0)
			if shots {
				if bytes.Equal(lastCast, m.Params.Data) {
					continue
				}
				lastCast = m.Params.Data
				if own != 0 {
					again = true
				} else if err := take(); err != nil {
					return err
				}
				continue
			}
			if err := deliver(m.Params.Data, true); err != nil {
				return err
			}
		case m.ID != 0 && m.ID == own:
			own = 0
			if err := deliver(m.Result.Data, false); err != nil {
				return err
			}
			if again {
				if err := take(); err != nil {
					return err
				}
			}
		case m.ID != 0 && m.ID == shot.Load():
			asked.Store(0)
			lastFrame.Store(time.Now().UnixNano())
			quiet.Store(int64(10 * time.Second)) // (deliver: 2 s again if this one is news)
			if err := deliver(m.Result.Data, false); err != nil {
				return err
			}
		}
	}
}

// multiplied48: a screenshot and a frame of the same picture, side by side: are the frame's colours multiplied by their opacity?
func multiplied48(shot, cast []byte) (yes, ok bool) {
	a, e1 := png.Decode(bytes.NewReader(shot))
	b, e2 := png.Decode(bytes.NewReader(cast))
	m, ok1 := a.(*image.NRGBA)
	n, ok2 := b.(*image.NRGBA)
	if e1 != nil || e2 != nil || !ok1 || !ok2 || m.Rect != n.Rect || len(m.Pix) != len(n.Pix) {
		return false, false
	}
	off, asIs, times, seen := 0, 0, 0, 0
	dif := func(a, b int) int { return max(a-b, b-a) }
	for i := 0; i+3 < len(m.Pix); i += 4 {
		o := int(m.Pix[i+3])
		if dif(o, int(n.Pix[i+3])) > 2 {
			off++
		} else if o > 8 && o < 247 {
			for k := i; k < i+3; k++ {
				if c := int(m.Pix[k]); c-c*o/255 > 5 { // (black is black either way)
					seen++
					asIs += dif(c, int(n.Pix[k]))
					times += dif(c*o/255, int(n.Pix[k]))
				}
			}
		}
	}
	if off > len(m.Pix)/4/500 || seen < 60 || max(asIs, times) < 3*seen {
		return false, false // (it moved meanwhile, or nothing to tell them apart by)
	}
	return times < asIs, true
}

// straight48: see-through pixels are brighter than their opacity (more than rounding makes them), so the colours aren't
// multiplied by it
func straight48(b []byte) bool {
	img, err := png.Decode(bytes.NewReader(b))
	m, ok := img.(*image.NRGBA)
	if err != nil || !ok {
		return false
	}
	clear, bright := 0, 0
	for i := 0; i+3 < len(m.Pix); i += 4 {
		if a := int(m.Pix[i+3]); a > 0 && a < 255 {
			clear++
			if int(max(m.Pix[i], m.Pix[i+1], m.Pix[i+2])) > a+24 {
				bright++
			}
		}
	}
	return bright > clear/50
}

// hasAlpha48: the PNG has see-through pixels
func hasAlpha48(b []byte) bool {
	img, err := png.Decode(bytes.NewReader(b))
	if err != nil {
		return false
	}
	switch m := img.(type) {
	case *image.NRGBA:
		for i := 3; i < len(m.Pix); i += 4 {
			if m.Pix[i] != 255 {
				return true
			}
		}
	case *image.RGBA:
		for i := 3; i < len(m.Pix); i += 4 {
			if m.Pix[i] != 255 {
				return true
			}
		}
	}
	return false
}

// framePNG48: a picture as a file (colours not multiplied by opacity)
func framePNG48(f *Frame) ([]byte, error) {
	m := image.NewNRGBA(image.Rect(0, 0, 800, 450))
	for i := 0; i+3 < len(m.Pix); i += 4 {
		m.Pix[i], m.Pix[i+1], m.Pix[i+2], m.Pix[i+3] = f.Pix[i+2], f.Pix[i+1], f.Pix[i], f.Pix[i+3]
	}
	var b bytes.Buffer
	err := (&png.Encoder{CompressionLevel: png.BestSpeed}).Encode(&b, m)
	return b.Bytes(), err
}

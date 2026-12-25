package main

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
)

// eval runs a line of script in the page (an async one is waited for) and reads what it returns
func (p *page48) eval(js string, out any) error {
	var r struct {
		Result           struct{ Value json.RawMessage }
		ExceptionDetails *struct{ Text string }
	}
	if err := p.call("Runtime.evaluate", map[string]any{"expression": js, "awaitPromise": true, "returnByValue": true}, &r); err != nil {
		return err
	}
	if r.ExceptionDetails != nil {
		return errors.New("page script: " + r.ExceptionDetails.Text)
	}
	if out == nil {
		return nil
	}
	return json.Unmarshal(r.Result.Value, out)
}

// shot: the page as it is now, only what's drawn of it
func (p *page48) shot() (sprite48, error) {
	if err := p.eval("new Promise(r=>requestAnimationFrame(()=>requestAnimationFrame(()=>r(1))))", nil); err != nil {
		return sprite48{}, err
	}
	var s struct{ Data []byte }
	if err := p.call("Page.captureScreenshot", map[string]any{"format": "png", "fromSurface": true}, &s); err != nil {
		return sprite48{}, err
	}
	f, err := pngFrame48(s.Data, 0, false)
	if err != nil {
		return sprite48{}, err
	}
	b := box48{f.W, f.H, 0, 0}
	for i := 3; i < len(f.Pix); i += 4 {
		if a := uint32(f.Pix[i]); a > 0 {
			x, y := i/4%f.W, i/4/f.W
			b = box48{min(b.x0, x), min(b.y0, y), max(b.x1, x+1), max(b.y1, y+1)}
			for k := i - 3; k < i; k++ {
				f.Pix[k] = uint8((uint32(f.Pix[k])*a + 127) / 255)
			}
		}
	}
	if b.empty() {
		return sprite48{}, nil
	}
	o := sprite48{X: b.x0, Y: b.y0, W: b.x1 - b.x0, H: b.y1 - b.y0}
	for y := b.y0; y < b.y1; y++ {
		o.Pix = append(o.Pix, f.Pix[(y*f.W+b.x0)*4:(y*f.W+b.x1)*4]...)
	}
	return o, nil
}

// bakeInput48 opens the overlay's page once and takes a picture of each part, idle and pressed. The page is connected to a server of
// Clipper's own meanwhile, which presses its keys one way or the other: nothing of the page itself is changed but what's in view.
func bakeInput48(ctx context.Context, raw string, c *inputCfg48, attempt int) (*inputBake48, error) {
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return nil, err
	}
	u, err := url.Parse(raw)
	if err != nil {
		l.Close()
		return nil, err
	}
	origin := u.Scheme + "://" + u.Host
	q := u.Query()
	q.Set("ws", "localhost:"+itoa(l.Addr().(*net.TCPAddr).Port))
	u.RawQuery = q.Encode()
	var mu sync.Mutex
	var conn *websocket.Conn
	joined := make(chan struct{}, 8)
	up := websocket.Upgrader{CheckOrigin: func(r *http.Request) bool { return r.Header.Get("Origin") == origin }}
	srv := &http.Server{ReadHeaderTimeout: 5 * time.Second, Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		ws, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		mu.Lock()
		if conn != nil {
			conn.Close()
		}
		conn = ws
		mu.Unlock()
		for i := 0; ; i++ {
			if _, _, err := ws.ReadMessage(); err != nil {
				return
			}
			if i == 0 { // (its hello)
				joined <- struct{}{}
			}
		}
	})}
	go srv.Serve(l)
	defer srv.Close()
	defer func() {
		mu.Lock()
		defer mu.Unlock()
		if conn != nil {
			conn.Close()
		}
	}()
	send := func(f string, a ...any) error {
		mu.Lock()
		defer mu.Unlock()
		if conn == nil {
			return errors.New("the page isn't connected")
		}
		conn.SetWriteDeadline(time.Now().Add(2 * time.Second))
		return conn.WriteMessage(websocket.TextMessage, []byte(fmt.Sprintf(f, a...)))
	}
	ctx, cancel := context.WithTimeout(ctx, 60*time.Second)
	defer cancel()
	var b *inputBake48
	err = openPage48(ctx, u.String(), true, attempt, func(ctx context.Context, p *page48) error {
		pause := func(d time.Duration) error {
			select {
			case <-ctx.Done():
				return ctx.Err()
			case <-time.After(d):
				return nil
			}
		}
		select {
		case <-joined:
		case <-time.After(12 * time.Second):
			return errors.New("the page didn't connect")
		case <-ctx.Done():
			return ctx.Err()
		}
		b, err = bakePage48(p, c, send, pause)
		return err
	})
	if err != nil {
		return nil, err
	}
	if !b.ok(c) {
		return nil, errors.New("the page's parts weren't all there")
	}
	return b, nil
}

func bakePage48(p *page48, c *inputCfg48, send func(string, ...any) error, pause func(time.Duration) error) (*inputBake48, error) {
	b := &inputBake48{V: inputBakeV48, Keys: map[int]string{}, Buttons: map[int]string{}, Parts: make([]inputPart48, len(c.els))}
	var codes struct{ K, M [][]any }
	if err := p.eval(`(async()=>{const m=await import(new URL('scripts/consts.js',location.href).href);const f=l=>[...l].map(k=>[k.rawcode,k.codename]);return{K:f(m.KEY_CODES),M:f(m.MOUSE_CODES)}})()`, &codes); err != nil {
		return nil, err
	}
	number := map[string]int{}
	read := func(l [][]any, to map[int]string) {
		for _, k := range l {
			if len(k) == 2 {
				n, ok1 := k[0].(float64)
				s, ok2 := k[1].(string)
				if ok1 && ok2 && to[int(n)] == "" { // (the first one of a number counts)
					to[int(n)] = s
					if _, had := number[s]; !had {
						number[s] = int(n)
					}
				}
			}
		}
	}
	read(codes.K, b.Keys)
	read(codes.M, b.Buttons)
	// its fonts and pictures in, everything at its size, the connection's box out of the way, the wheel's count out of the pictures
	var n int
	if err := p.eval(`(async()=>{const s=document.createElement('style');s.textContent='#status-wrapper{display:none!important}.scroll-count:not(.clipper){visibility:hidden!important}';document.head.append(s);
const T=window.clipperParts=[...document.getElementById('keyboard-target').children];
await Promise.race([Promise.all([document.fonts.ready,...[...document.images].map(i=>i.decode().catch(()=>0))]),new Promise(r=>setTimeout(r,5000))]);
window.dispatchEvent(new Event('resize'));await new Promise(r=>setTimeout(r,250));
window.clipperOnly=n=>T.forEach((e,i)=>i==n?e.style.removeProperty('display'):e.style.setProperty('display','none','important'));
window.clipperBox=n=>{const r=T[n].getBoundingClientRect();return[r.x,r.y,r.width,r.height]};return T.length})()`, &n); err != nil {
		return nil, err
	}
	if n != len(c.els) {
		return nil, fmt.Errorf("%d parts on the page, %d in the link", n, len(c.els))
	}
	only := func(i int) error { return p.eval("clipperOnly("+itoa(i)+")", nil) }
	settle := time.Duration(150*100/c.speed+90) * time.Millisecond
	for i, e := range c.els {
		pt := &b.Parts[i]
		if err := only(i); err != nil {
			return nil, err
		}
		if err := p.eval("clipperBox("+itoa(i)+")", &pt.Box); err != nil {
			return nil, err
		}
		pt.SX, pt.SY = 1, 1
		if e.kind == "pad" {
			var g []float64
			if err := p.eval(`(()=>{const e=clipperParts[`+itoa(i)+`],c=e.querySelector('canvas'),r=c.getBoundingClientRect(),s=getComputedStyle(e),q=e.getBoundingClientRect(),k=q.width/e.offsetWidth,w=parseFloat(s.borderTopWidth)*k;c.style.setProperty('visibility','hidden','important');
return[r.x,r.y,r.width/parseFloat(c.style.width),q.x+w,q.y+w,q.width-2*w,q.height-2*w,Math.max(0,parseFloat(s.borderTopLeftRadius)*k-w)]})()`, &g); err != nil {
				return nil, err
			}
			if len(g) != 8 {
				return nil, errors.New("no mouse pad")
			}
			copy(b.Pad[:], g[:3])
			copy(b.Clip[:], g[3:])
		}
		s, err := p.shot()
		if err != nil {
			return nil, err
		}
		pt.Pic[0] = s
	}
	press := func(e inputEl48, on bool) error {
		for _, k := range e.keys {
			num, ok := number[k]
			if !ok {
				continue
			}
			what, field := "key_", "rawcode"
			if strings.HasPrefix(k, "mouse_") {
				what, field = "mouse_", "button"
			}
			how := "released"
			if on {
				how = "pressed"
			}
			return send(`{"event_type":"%s%s","%s":%d}`, what, how, field, num)
		}
		return nil
	}
	take := func(i, face int) error {
		if err := only(i); err != nil {
			return err
		}
		pt := &b.Parts[i]
		var r [4]float64
		if err := p.eval("clipperBox("+itoa(i)+")", &r); err != nil {
			return err
		}
		if pt.Box[2] > 0 && pt.Box[3] > 0 {
			pt.SX, pt.SY = r[2]/pt.Box[2], r[3]/pt.Box[3]
		}
		s, err := p.shot()
		pt.Pic[face] = s
		return err
	}
	if err := only(-1); err != nil { // (a press' animation runs whether it's in view or not only when it is)
		return nil, err
	}
	if err := p.eval("clipperParts.forEach(e=>e.style.removeProperty('display'))", nil); err != nil {
		return nil, err
	}
	for i, e := range c.els {
		if e.kind == "pad" || e.kind == "scroll" && len(e.keys) == 0 {
			continue
		}
		face := 1
		if e.kind == "scroll" {
			face = 3
		}
		if err := only(i); err != nil {
			return nil, err
		}
		if err := press(e, true); err != nil {
			return nil, err
		}
		if err := pause(settle); err != nil {
			return nil, err
		}
		if err := take(i, face); err != nil {
			return nil, err
		}
		if err := press(e, false); err != nil {
			return nil, err
		}
	}
	wheels := false
	for i, e := range c.els {
		if e.kind != "scroll" {
			continue
		}
		wheels = true
		if err := only(i); err != nil {
			return nil, err
		}
		for face, dir := range map[int]int{1: -1, 2: 1} {
			if e.dir != 0 && e.dir != dir {
				continue
			}
			// its arrow as the first step shows it (the page makes it smaller with every further one)
			if err := send(`{"event_type":"mouse_wheel","rotation":%d}`, dir); err != nil {
				return nil, err
			}
			if err := pause(40 * time.Millisecond); err != nil {
				return nil, err
			}
			if err := p.eval(`(()=>{const a=clipperParts[`+itoa(i)+`].querySelector('.scroll-arrow'),s=window.clipperArrow=document.createElement('style');s.textContent='.scroll-arrow{transform:'+a.style.transform+'!important}';document.head.append(s)})()`, nil); err != nil {
				return nil, err
			}
			stop, done := make(chan struct{}), make(chan struct{})
			go func() { // (it lets go of itself a moment after the last step)
				defer close(done)
				for {
					_ = send(`{"event_type":"mouse_wheel","rotation":%d}`, dir)
					select {
					case <-stop:
						return
					case <-time.After(25 * time.Millisecond):
					}
				}
			}()
			err := pause(settle)
			if err == nil {
				err = take(i, face)
			}
			close(stop)
			<-done
			if err == nil {
				err = p.eval("clipperArrow.remove()", nil)
			}
			if err != nil {
				return nil, err
			}
			if err := pause(settle + time.Duration(250*100/c.speed)*time.Millisecond); err != nil {
				return nil, err
			}
		}
	}
	if wheels {
		if err := bakeCount48(p, b, only); err != nil {
			return nil, err
		}
	}
	if c.tex != "" && c.padW > 0 {
		if err := bakeTexture48(p, b, c); err != nil {
			b.TexFailed = true // (the page has none then either)
		}
	}
	return b, nil
}

// bakeCount48: the figures of the wheel's count ("3x"), and where it stands
func bakeCount48(p *page48, b *inputBake48, only func(int) error) error {
	var off []float64
	if err := only(-1); err != nil {
		return err
	}
	if err := p.eval(`(()=>{const d=clipperParts.find(e=>e.querySelector('.scroll-count'));if(getComputedStyle(d.querySelector('.scroll-count')).display=='none')return[];d.style.removeProperty('display');
const at=k=>{const c=document.createElement('span');c.className='scroll-count clipper '+k;c.style.cssText='animation:none!important;transform:none!important';c.textContent='1x';d.append(c);const r=c.getBoundingClientRect();c.remove();return r};
const u=at('scroll-up'),w=at('scroll-down');
const h=document.createElement('div');h.className='scroll-display';h.style.cssText='position:absolute!important;left:0;top:0;width:auto!important;min-width:0!important;max-width:none!important;height:auto!important;padding:0!important;border:none!important;background:none!important;box-shadow:none!important;display:block!important';
const c=document.createElement('span');c.className='scroll-count clipper';c.style.cssText='position:static!important;display:inline-block!important;opacity:1!important;animation:none!important;transform:none!important';h.append(c);d.parentNode.append(h);d.style.setProperty('display','none','important');
window.clipperFigure=s=>{c.textContent=s;const r=c.getBoundingClientRect();return[r.x,r.y,r.width,r.height]};return[u.left,u.top,w.right,w.bottom]})()`, &off); err != nil {
		return err
	}
	if len(off) != 4 { // (switched off in the link)
		return nil
	}
	copy(b.Up[:], off[:2])
	copy(b.Down[:], off[2:])
	for i, ch := range "0123456789x" {
		var r [4]float64
		if err := p.eval("clipperFigure('"+string(ch)+"')", &r); err != nil {
			return err
		}
		s, err := p.shot()
		if err != nil {
			return err
		}
		// (kept from its own corner: the shot is moved by whole pixels, the rest goes into its place)
		s.X, s.Y = s.X-int(r[0]+.5), s.Y-int(r[1]+.5)
		if s.X < 0 || s.Y < 0 { // its shadow outside: the figure starts that much later
			s = padSprite48(s, max(0, -s.X), max(0, -s.Y))
		}
		b.Digits[i], b.Wide[i], b.Tall = s, r[2], r[3]
	}
	return nil
}

// padSprite48 cuts what's left of and above (0, 0)
func padSprite48(s sprite48, dx, dy int) sprite48 {
	o := sprite48{X: s.X + dx, Y: s.Y + dy, W: max(0, s.W-dx), H: max(0, s.H-dy)}
	for y := dy; y < s.H; y++ {
		if dx < s.W {
			o.Pix = append(o.Pix, s.Pix[(y*s.W+dx)*4:(y+1)*s.W*4]...)
		}
	}
	if o.W == 0 || o.H == 0 {
		return sprite48{}
	}
	return o
}

// bakeTexture48: the mouse pad's picture (whatever kind the browser reads), tinted with the overlay's colour
func bakeTexture48(p *page48, b *inputBake48, c *inputCfg48) error {
	src, _ := json.Marshal(c.tex)
	var r struct {
		W, H int
		D    string
	}
	// (made no larger than it's shown: more would only shimmer; and not past 2048 either way)
	if err := p.eval(fmt.Sprintf(`(async()=>{const i=new Image();i.crossOrigin='anonymous';i.src=%s;await i.decode();const k=Math.min(1,%g,2048/Math.max(i.naturalWidth,i.naturalHeight));const c=document.createElement('canvas');
c.width=Math.max(1,Math.round(i.naturalWidth*k));c.height=Math.max(1,Math.round(i.naturalHeight*k));const x=c.getContext('2d');x.imageSmoothingQuality='high';x.drawImage(i,0,0,c.width,c.height);const d=x.getImageData(0,0,c.width,c.height).data;
let s='';for(let n=0;n<d.length;n+=32768)s+=String.fromCharCode(...d.subarray(n,n+32768));return{W:i.naturalWidth,H:i.naturalHeight,D:c.width+','+c.height+','+btoa(s)}})()`, src, b.Pad[2]*c.zoom), &r); err != nil {
		return err
	}
	f := strings.SplitN(r.D, ",", 3)
	if len(f) != 3 {
		return errors.New("no picture")
	}
	pix, err := base64.StdEncoding.DecodeString(f[2])
	if err != nil {
		return err
	}
	fmt.Sscan(f[0], &b.TexW)
	fmt.Sscan(f[1], &b.TexH)
	if len(pix) != b.TexW*b.TexH*4 || len(pix) == 0 {
		b.TexW, b.TexH = 0, 0
		return errors.New("bad picture")
	}
	for i := 0; i < len(pix); i += 4 {
		a := float64(pix[i+3]) / 255
		var o [3]uint8
		for k := range o { // a 13 % veil of the colour multiplied over it, then cut back to the picture's own opacity
			v, g := float64(pix[i+k])/255, float64(c.glow[k])/255
			o[k] = uint8(255*a*(.13*(1-a)*g+.13*a*g*v+.87*a*v) + .5)
		}
		pix[i], pix[i+1], pix[i+2], pix[i+3] = o[2], o[1], o[0], uint8(255*a*(.13+.87*a)+.5)
	}
	b.Tex, b.TexNW = pix, r.W
	return nil
}

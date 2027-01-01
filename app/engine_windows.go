//go:build windows

package main

// The engine process: Clipper's own C++ engine (GPU capture, NVENC, the blur, exports), carried inside this exe
// and run hidden. It's supervised: if it ever stops unexpectedly it's started again within
// a second and the window carries on. Pictures come through shared memory, read without locks (seqlock).

import (
	"bufio"
	"bytes"
	"compress/gzip"
	"crypto/rand"
	"crypto/sha256"
	_ "embed"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"
)

//go:embed engine/ClipperEngine.gz
var engineExe []byte

var (
	pOpenFileMappingW = kernel32.NewProc("OpenFileMappingW")
	pMapViewOfFile    = kernel32.NewProc("MapViewOfFile")
)

type enginePlat struct {
	token      string
	viewMu     sync.Mutex
	generation uint64
	shm        unsafe.Pointer
	ringMu     sync.RWMutex
	ring       unsafe.Pointer // the screen view's pictures (viewRing488)
	alive      atomic.Bool
	pid        atomic.Int32
	up         chan struct{} // unrest -> supervise
}

func newEnginePlat() enginePlat { return enginePlat{up: make(chan struct{}, 1)} }

var slotBytes = [slots18]int{4 << 20, 4 << 20, 24 << 20}

func (e *Engine) running() bool { return e.plat.alive.Load() }

// extractEngine writes the engine next to the app's data, once per version. again: the one that's there doesn't start (a disk error,
// something that changed it): written afresh
func extractEngine(again ...bool) (string, error) {
	if len(engineExe) < 18 {
		return "", io.ErrUnexpectedEOF
	}
	// Its name comes from the packed file's end, which holds the checksum and size of what's inside: nothing needs the other 40 MB read.
	sum := sha256.Sum256(engineExe[max(0, len(engineExe)-1<<16):])
	base := os.Getenv("LOCALAPPDATA")
	if base == "" {
		base = os.TempDir()
	}
	dir := filepath.Join(base, "Clipper", "engine")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return "", err
	}
	p := filepath.Join(dir, "ClipperEngine-"+hex.EncodeToString(sum[:6])+".exe")
	// Gzip ISIZE is the original byte count modulo 4 GiB. The engine is a single small member.
	size := int64(binary.LittleEndian.Uint32(engineExe[len(engineExe)-4:]))
	if st, err := os.Stat(p); err == nil && st.Size() == size && len(again) == 0 {
		return p, nil
	}
	z, err := gzip.NewReader(bytes.NewReader(engineExe))
	if err != nil {
		return "", err
	}
	defer z.Close()
	tmp, err := os.CreateTemp(dir, "engine-*.tmp")
	if err != nil {
		return "", err
	}
	defer os.Remove(tmp.Name())
	n, err := io.Copy(tmp, z) // Reading to EOF verifies the embedded CRC.
	if err == nil {
		err = tmp.Sync() // (on the disk before it gets its name: a power cut can't leave a file of the right size with nothing in it)
	}
	closeErr := tmp.Close()
	if err != nil {
		return "", err
	}
	if closeErr != nil {
		return "", closeErr
	}
	if n != size {
		return "", io.ErrUnexpectedEOF
	}
	if err = os.Rename(tmp.Name(), p); err != nil {
		// Another instance may have published its copy first.
		if st, e := os.Stat(p); e != nil || st.Size() != size {
			return "", err
		}
	}
	// older versions go
	if l, _ := filepath.Glob(filepath.Join(dir, "ClipperEngine-*.exe")); l != nil {
		for _, f := range l {
			if f != p {
				os.Remove(f)
			}
		}
	}
	return p, nil
}

func (e *Engine) start() {
	loop48("commands", e.writer)
	loop48("engine", e.supervise)
	loop48("pictures", e.frameReader)
}

// writer: the app's commands, in order. One given while the engine is away waits for it (and brings it back when it only rested).
func (e *Engine) writer() {
	for line := range e.out {
		if e.resting() && housekeeping48(line) { // (told again anyway when there's an engine again)
			continue
		}
		e.unrest()
		var w io.Writer
		for w = e.stdin(); w == nil && !e.quit.Load(); w = e.stdin() {
			time.Sleep(20 * time.Millisecond)
		}
		if w == nil {
			continue
		}
		if n, err := w.Write([]byte(line)); err != nil || n != len(line) {
			if line != restLine48+"\n" {
				e.deliveryError()
			}
		}
		if line == restLine48+"\n" { // it goes, or it stays: what comes next is for whoever is there then
			for i := 0; i < 500 && e.rest.Load() == asked48 && !e.quit.Load(); i++ {
				time.Sleep(10 * time.Millisecond)
			}
			e.rest.CompareAndSwap(asked48, awake48)
		}
	}
}

// unrest: the engine is needed. The first call starts it again, at once
func (e *Engine) unrest() {
	if e.rest.CompareAndSwap(resting48, awake48) {
		select {
		case e.plat.up <- struct{}{}:
		default:
		}
		if e.wake != nil {
			e.wake()
		}
	}
}

var curStdin atomic.Pointer[io.WriteCloser]

func (e *Engine) stdin() io.Writer {
	p := curStdin.Load()
	if p == nil {
		return nil
	}
	return *p
}

// how one engine process ended
type engineEnd struct {
	err     error // it couldn't be started
	code    int
	hello   bool // it got as far as talking to the app
	hung    bool // it was ended for not answering
	rested  bool // it went on purpose (rest48.go)
	started time.Time
}

// supervise keeps one engine running: started again whenever it stops, whatever stopped it
func (e *Engine) supervise() {
	logDir := filepath.Dir(settingsPath())
	os.MkdirAll(logDir, 0o755)
	keep := newKeepRoot()
	var crashes []time.Time
	var again []bool // unpack the engine afresh
	bad := 0         // starts in a row that came to nothing
	var ended time.Time
	for !e.quit.Load() {
		for e.resting() && !e.quit.Load() { // (unrest, or Exit)
			<-e.plat.up
		}
		if e.quit.Load() {
			return
		}
		path, err := extractEngine(again...)
		again = nil
		if err != nil {
			e.setDown("Couldn't unpack Clipper's engine: " + err.Error() + ". Trying again...")
			e.nap(3 * time.Second) // (a full drive, a security program holding the file)
			continue
		}
		r := e.runEngine(path, logDir, keep)
		if e.quit.Load() {
			return
		}
		if r.err != nil || !r.hello && r.code != 0 && r.code != 3 {
			if bad++; bad%2 == 1 { // (the file itself may be at fault)
				again = []bool{true}
			}
		} else {
			bad = 0
		}
		switch {
		case r.err != nil:
			log.Print("engine: ", r.err)
			e.setDown("Couldn't start Clipper's engine: " + r.err.Error() + ". Trying again...")
			e.nap(time.Duration(min(bad, 10)) * time.Second)
			continue
		case r.code == 3:
			if time.Since(ended) < 30*time.Second {
				e.setDown("Waiting for the engine that stopped to go...")
				e.nap(500 * time.Millisecond)
				continue
			}
			e.setDown("The classic Clipper window is open. Close it (Clipper keeps one engine at a time) and this window takes over.")
			e.nap(2 * time.Second)
			continue
		case r.rested: // the window keeps showing what it showed
			continue
		case r.code == 0: // asked to restart (Settings > Restart the engine) or closed normally
			e.setDown("")
			continue
		}
		ended = time.Now()
		why := fmt.Sprintf("it stopped (0x%08X)", uint32(r.code))
		if r.hung {
			why = "it had stopped answering"
		}
		log.Printf("engine: %s after %v; %d buffer(s) kept", why, ended.Sub(r.started).Round(time.Second), keep.left())
		if m := e.st.Misc(); m.Rec == 1 || m.Pending == 1 { // (what it had recorded is finished by the new engine: recoverRecordings)
			e.resumeRec.Store(true)
		}
		crashes = append(crashes, ended)
		for len(crashes) > 0 && ended.Sub(crashes[0]) > time.Minute {
			crashes = crashes[1:]
		}
		switch {
		case len(crashes) >= 5: // something's badly wrong: don't spin
			e.setDown("Clipper's engine keeps stopping. Details are in " + filepath.Join(logDir, "engine.log"))
			e.nap(30 * time.Second)
		case len(crashes) == 1 && r.hello: // back in a moment: the window stays as it is, and says so once it is
			e.back.Store(true)
			time.AfterFunc(4*time.Second, func() {
				if e.back.Load() {
					e.setDown("Clipper's engine stopped; starting it again...")
				}
			})
		default:
			e.setDown("Clipper's engine stopped; starting it again...")
			e.nap(700 * time.Millisecond)
		}
	}
}

// nap: a pause that Exit cuts short
func (e *Engine) nap(d time.Duration) {
	for end := time.Now().Add(d); !e.quit.Load() && time.Now().Before(end); {
		time.Sleep(min(100*time.Millisecond, time.Until(end)+time.Millisecond))
	}
}

// engineLog: engine.log, begun again when it has grown past 4 MB (the last one is kept beside it)
func engineLog(dir string) *os.File {
	p := filepath.Join(dir, "engine.log")
	if st, err := os.Stat(p); err == nil && st.Size() > 4<<20 {
		os.Remove(filepath.Join(dir, "engine.old.log"))
		if os.Rename(p, filepath.Join(dir, "engine.old.log")) != nil {
			os.Truncate(p, 0)
		}
	}
	f, err := os.OpenFile(p, os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o644)
	if err != nil {
		return nil
	}
	fmt.Fprintf(f, "\n===== engine start %s =====\n", time.Now().Format(time.RFC3339))
	return f
}

// runEngine: one engine process, from start to end
func (e *Engine) runEngine(path, logDir string, keep *keepRoot) (r engineEnd) {
	startMark("engine asked for")
	r.started = time.Now()
	tok := make([]byte, 8)
	rand.Read(tok)
	e.plat.token = hex.EncodeToString(tok)
	cmd := exec.Command(path, "--engine", e.plat.token)
	self, _ := os.Executable()
	cmd.Env = append(append(os.Environ(), "CLIPPER_APP="+self, "CLIPPER_SCENES="+sceneDir48()), keep.env()...)
	cfg := loadSettings()
	if filepath.IsAbs(cfg.blurOutput()) {
		cmd.Args = append(cmd.Args, "--blur-dir", cfg.BlurDir)
	}
	if cfg.MixClips {
		cmd.Args = append(cmd.Args, "--mix-clips")
	}
	if cfg.ClipOnly {
		cmd.Args = append(cmd.Args, "--clip-only")
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
	in, err := cmd.StdinPipe()
	if err != nil {
		r.err = err
		return
	}
	out, err := cmd.StdoutPipe()
	if err != nil {
		in.Close()
		r.err = err
		return
	}
	if lf := engineLog(logDir); lf != nil {
		defer lf.Close()
		cmd.Stderr = lf
	}
	if r.err = cmd.Start(); r.err != nil {
		in.Close()
		return
	}
	e.plat.pid.Store(int32(cmd.Process.Pid))
	e.plat.alive.Store(true)
	pAllowSetFg.Call(uintptr(cmd.Process.Pid)) // its dialogs (folder pickers, confirmations) may come to the front
	curStdin.Store(&in)
	enqueueScene, drainScenes := e.sceneWriter487()
	over := make(chan struct{})
	var hung atomic.Bool
	if keep.mem != nil {
		loop48("engine watch", func() {
			if e.watchEngine(keep, over) {
				hung.Store(true)
				cmd.Process.Kill()
			}
		})
	}
	sc := bufio.NewScanner(out)
	sc.Buffer(make([]byte, 64<<10), 64<<20)
	for sc.Scan() {
		b := sc.Bytes()
		func() {
			defer caught48("engine line")
			switch e.engineLine(b, enqueueScene) {
			case "hello":
				r.hello = true
				startMark("engine answered")
			case "rest":
				r.rested = true
			}
		}()
	}
	if sc.Err() != nil { // (a line that can't be read: this engine can't be followed any more)
		log.Print("engine: ", sc.Err())
		cmd.Process.Kill()
	}
	close(over)
	drainScenes()
	err = cmd.Wait()
	curStdin.Store(nil)
	e.plat.alive.Store(false)
	e.replaceView(nil)
	e.dropRing488()
	r.hung, r.code = hung.Load(), -1
	var ee *exec.ExitError
	if errors.As(err, &ee) {
		r.code = ee.ExitCode()
	} else if err == nil {
		r.code = 0
	}
	if r.hung && r.code == 0 {
		r.code = 1
	}
	return
}

// watchEngine: true when the engine has stopped answering (hangWatch)
func (e *Engine) watchEngine(keep *keepRoot, over <-chan struct{}) bool {
	var w hangWatch
	t := time.NewTicker(5 * time.Second)
	defer t.Stop()
	last := time.Now()
	for {
		select {
		case <-over:
			return false
		case <-t.C:
		}
		if gap := time.Since(last); gap > 12*time.Second { // the PC slept, or was too busy to run this: that says nothing about the engine
			w = hangWatch{}
		}
		last = time.Now()
		m := e.st.Misc()
		capture := m.Clip == 1 || m.Rec == 1 || m.Pending == 1
		if w.step(keep.beat(), keep.packets(), e.st.Hellos() > 0 && !e.quit.Load() && (capture || !e.hidden.Load()), capture) {
			log.Printf("engine: no answer for %d s, no frames for %d s: ended", w.still*5, w.frozen*5)
			return true
		}
		if w.asked && len(e.out) == 0 {
			e.Send("ping")
		}
	}
}

// engineLine: one line from the engine; "hello": its first, "rest": it's going, as agreed
func (e *Engine) engineLine(b []byte, enqueueScene func([]byte)) (what string) {
	switch {
	case bytes.HasPrefix(b, []byte(`{"ovReady":`)): // 1.48: the engine draws the overlays into the frames itself
		ovEngine48.Store(bytes.Contains(b, []byte("true")))
		job48("overlay history", keepWeb48)
	case bytes.HasPrefix(b, []byte(`{"savedScene":`)):
		enqueueScene(b)
		return
	case bytes.HasPrefix(b, []byte(`{"rest":`)):
		if bytes.HasPrefix(b, []byte(`{"rest":1`)) {
			what = "rest"
			e.rest.CompareAndSwap(asked48, resting48)
		} else {
			e.rest.CompareAndSwap(asked48, awake48)
		}
	case bytes.HasPrefix(b, []byte(`{"captureEvent":`)), bytes.HasPrefix(b, []byte(`{"confirm":`)):
		e.captureMessage(b)
		return
	case bytes.HasPrefix(b, []byte(`{"completedExport":`)):
		var event struct {
			Path string `json:"completedExport"`
		}
		if json.Unmarshal(b, &event) == nil {
			e.share(event.Path, true)
		}
		return
	default:
		if bytes.HasPrefix(b, []byte(`{"hello":`)) {
			what = "hello"
			e.openShm()
		}
		e.st.apply(b)
	}
	if e.wake != nil {
		e.wake()
	}
	return
}

func (e *Engine) setDown(why string) {
	e.st.mu.Lock()
	e.st.up, e.st.err = false, why
	e.st.mu.Unlock()
	e.st.gen.Add(1)
	if e.wake != nil {
		e.wake()
	}
}

func (e *Engine) openShm() {
	e.openRing488()
	total := 0
	for _, b := range slotBytes {
		total += b
	}
	h, _, _ := pOpenFileMappingW.Call(0x0006 /* FILE_MAP_READ|WRITE */, 0, uintptr(unsafe.Pointer(u16("Local\\ClipperEngine-"+e.plat.token))))
	if h == 0 {
		return
	}
	p, _, _ := pMapViewOfFile.Call(h, 0x0006, 0, 0, uintptr(total))
	syscall.CloseHandle(syscall.Handle(h))
	if p != 0 {
		base := previewBase(p)
		if base == nil {
			syscall.UnmapViewOfFile(p)
			log.Print("Invalid preview mapping")
			return
		}
		e.replaceView(base)
	}
}

// VirtualQuery supplies a native pointer and verifies that each header is
// committed in the same mapping. Pixel pages are committed by the producer.
// This runs only on attachment, never in the polling loop.
func previewBase(p uintptr) unsafe.Pointer {
	var info struct {
		base, allocation     unsafe.Pointer
		allocationProtect    uint32
		size                 uintptr
		state, protect, kind uint32
	}
	query := kernel32.NewProc("VirtualQuery")
	var base unsafe.Pointer
	for _, size := range slotBytes {
		n, _, _ := query.Call(p, uintptr(unsafe.Pointer(&info)), unsafe.Sizeof(info))
		if n < unsafe.Sizeof(info) || info.state != 0x1000 || info.protect&0x104 != 4 || info.kind != 0x40000 {
			return nil
		}
		if base == nil {
			base = info.base
		}
		if info.allocation != base || p < uintptr(info.base) || p+64 > uintptr(info.base)+info.size {
			return nil
		}
		p += uintptr(size)
	}
	return base
}

func nv12Size(w, h, capacity int) int {
	if w < 2 || h < 2 || w%2 != 0 || h%2 != 0 || int64(w)*int64(h) > int64(capacity)*2/3 {
		return 0
	}
	return w * h * 3 / 2
}

// The reader holds viewMu while using the mapping. A restarted engine may
// reuse both the same virtual address and the same frame sequence numbers.
func (e *Engine) replaceView(p unsafe.Pointer) {
	e.plat.viewMu.Lock()
	defer e.plat.viewMu.Unlock()
	if old := e.plat.shm; old != nil {
		if err := syscall.UnmapViewOfFile(uintptr(old)); err != nil {
			log.Printf("release preview mapping: %v", err)
		}
	}
	e.plat.generation++
	e.plat.shm = p
	for i := range slotBytes {
		e.putFrame(i, nil)
	}
}

// Convert the latest completed shared frame directly for its view.
func (e *Engine) frameReader() {
	var last [slots18]uint32
	var lastSize [slots18]uint64

	var generation uint64
	parked := false
	idle := 0
	var lastRing uint32
	poll := func() bool {
		e.plat.viewMu.Lock()
		defer e.plat.viewMu.Unlock()
		base := e.plat.shm
		if e.hidden.Load() {
			if !parked {
				e.fmu.Lock()
				e.frames = [slots18]*Frame{}
				e.fmu.Unlock()
				parked = true
			}
			return false
		}
		if parked || generation != e.plat.generation {
			parked = false
			generation = e.plat.generation
			last, lastRing = [slots18]uint32{}, 0
			lastSize = [slots18]uint64{}

			idle = 0
		}
		if base == nil {
			return false
		}
		if e.reconvert.Swap(false) {
			last, lastSize, lastRing = [slots18]uint32{}, [slots18]uint64{}, 0
		}
		if e.want[2].Load() == 0 && e.bgBuf[0] != nil { // (no screen view in the window's own picture: no pixels kept)
			e.bgBuf = [3][]byte{}
		}
		if n := e.ringNewest488(); e.want[2].Load() != 0 && n != 0 && n != lastRing && !e.surface.Load() {
			if f := e.ringFrame488(n); f != nil {
				idle, lastRing = 0, n
				e.putFrame(2, f)
			}
		}
		off := uintptr(0)
		for i := range slotBytes {
			hdr := (*[16]int32)(unsafe.Add(base, off))
			seq := uint32(atomic.LoadInt32(&hdr[0]))
			want := e.want[i].Load()
			// Convert directly inside the view lock. Publish only if the writer's
			// sequence still matches, including when the target size changed.
			if seq&1 == 0 && (seq != last[i] || want != lastSize[i]) {
				idle = 0
				w, h := int(hdr[2]), int(hdr[3])
				var f *Frame
				if n := nv12Size(w, h, slotBytes[i]-64); n > 0 && want != 0 {
					src := unsafe.Slice((*byte)(unsafe.Add(base, off+64)), n)
					if f = scaleNV12(src, w, h, int(want>>32), int(uint32(want)), seq); f != nil {
						f.T = int64(uint32(hdr[6])) | int64(hdr[7])<<32 // (when the engine made it)
						f.Item = int(hdr[9])
					}
				}
				if uint32(atomic.LoadInt32(&hdr[0])) == seq {
					last[i], lastSize[i] = seq, want
					if i >= 2 {
						atomic.StoreInt32(&hdr[1], int32(seq))
					}
					if f != nil || w == 0 && h == 0 {
						e.putFrame(i, f)
					}
				}
			}
			off += uintptr(slotBytes[i])
		}
		return true
	}
	for !e.quit.Load() {
		if !poll() {
			if e.hidden.Load() {
				e.showing.wait()
			} else {
				time.Sleep(50 * time.Millisecond)
			}
			continue
		}
		// 1.48: no view showing a picture: look 10 times a second (was 125). Pictures coming: every 2 ms (was every 1 ms
		// for a quarter second after each one, 1000 wake-ups a second through any playback); silence: back off to 16 ms.
		wanted := false
		for i := range e.want {
			wanted = wanted || e.want[i].Load() != 0
		}
		switch {
		case !wanted:
			time.Sleep(100 * time.Millisecond)
		case idle < 120:
			idle++
			time.Sleep(2 * time.Millisecond)
		default:
			time.Sleep(16 * time.Millisecond)
		}
	}
}

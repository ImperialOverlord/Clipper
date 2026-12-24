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
	"runtime/debug"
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
}

var slotBytes = [3]int{4 << 20, 4 << 20, 24 << 20}

func (e *Engine) running() bool { return e.plat.alive.Load() }

// extractEngine writes the engine next to the app's data, once per version
func extractEngine() (string, error) {
	sum := sha256.Sum256(engineExe)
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
	if len(engineExe) < 18 {
		return "", io.ErrUnexpectedEOF
	}
	size := int64(binary.LittleEndian.Uint32(engineExe[len(engineExe)-4:]))
	if st, err := os.Stat(p); err == nil && st.Size() == size {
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
	go e.writer()
	go e.supervise()
	go e.frameReader()
}

func (e *Engine) writer() {
	var w io.Writer
	for line := range e.out {
		for {
			w = e.stdin()
			if w != nil || e.quit.Load() {
				break
			}
			time.Sleep(50 * time.Millisecond) // the engine is (re)starting: hold the command
		}
		if w != nil {
			if n, err := w.Write([]byte(line)); err != nil || n != len(line) {
				e.deliveryError()
			}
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

func (e *Engine) supervise() {
	path, err := extractEngine()
	if err != nil {
		e.setDown("Couldn't unpack Clipper's engine: " + err.Error())
		return
	}
	logDir := filepath.Dir(settingsPath())
	os.MkdirAll(logDir, 0o755)
	var crashes []time.Time
	for !e.quit.Load() {
		tok := make([]byte, 8)
		rand.Read(tok)
		e.plat.token = hex.EncodeToString(tok)
		cmd := exec.Command(path, "--engine", e.plat.token)
		self, _ := os.Executable()
		cmd.Env = append(os.Environ(), "CLIPPER_APP="+self, "CLIPPER_SCENES="+sceneDir48())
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
		in, _ := cmd.StdinPipe()
		out, _ := cmd.StdoutPipe()
		lf, lerr := os.OpenFile(filepath.Join(logDir, "engine.log"), os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o644)
		if lerr == nil {
			fmt.Fprintf(lf, "\n===== engine start %s =====\n", time.Now().Format(time.RFC3339))
			cmd.Stderr = lf
		}
		if err := cmd.Start(); err != nil {
			e.setDown("Couldn't start Clipper's engine: " + err.Error())
			time.Sleep(3 * time.Second)
			continue
		}
		e.plat.alive.Store(true)
		e.plat.pid.Store(int32(cmd.Process.Pid))
		pAllowSetFg.Call(uintptr(cmd.Process.Pid)) // its dialogs (folder pickers, confirmations) may come to the front
		curStdin.Store(&in)
		e.st.mu.Lock()
		e.st.ctl = map[int]Ctl{}
		e.st.mu.Unlock()
		enqueueScene, drainScenes := e.sceneWriter487()
		sc := bufio.NewScanner(out)
		sc.Buffer(make([]byte, 1<<20), 64<<20)
		for sc.Scan() {
			b := sc.Bytes()
			if bytes.HasPrefix(b, []byte(`{"ovReady":`)) { // 1.48: the engine draws the overlays into the frames itself
				ovEngine48.Store(bytes.Contains(b, []byte("true")))
				go keepWeb48()
				if e.wake != nil {
					e.wake()
				}
				continue
			}
			if bytes.HasPrefix(b, []byte(`{"savedScene":`)) {
				enqueueScene(b)
				continue
			}
			if bytes.HasPrefix(b, []byte(`{"captureEvent":`)) || bytes.HasPrefix(b, []byte(`{"confirm":`)) {
				e.captureMessage(b)
				continue
			}
			if bytes.HasPrefix(b, []byte("{\"completedExport\":")) {
				var event struct {
					Path string `json:"completedExport"`
				}
				if json.Unmarshal(b, &event) == nil {
					e.share(event.Path, true)
				}
				continue
			}
			if len(b) > 9 && string(b[:9]) == `{"hello":` {
				e.openShm()
			}
			func() {
				defer func() {
					if r := recover(); r != nil {
						log.Printf("engine line: %v\n%s", r, debug.Stack())
					}
				}()
				e.st.apply(b)
			}()
			if e.wake != nil {
				e.wake()
			}
		}
		drainScenes()
		err := cmd.Wait()
		if lf != nil {
			lf.Close()
		}
		curStdin.Store(nil)
		e.plat.alive.Store(false)
		e.replaceView(nil)
		e.dropRing488()
		if e.quit.Load() {
			return
		}
		var ee *exec.ExitError
		code := -1
		if errors.As(err, &ee) {
			code = ee.ExitCode()
		} else if err == nil {
			code = 0
		}
		if code == 3 {
			e.setDown("The classic Clipper window is open. Close it (Clipper keeps one engine at a time) and this window takes over.")
			time.Sleep(2 * time.Second)
			continue
		}
		if code == 0 { // asked to restart (Settings > Restart the engine) or closed normally
			e.setDown("")
			continue
		}
		if m := e.st.Misc(); m.Rec == 1 || m.Pending == 1 { // (what it had recorded is finished by the new engine: recoverRecordings)
			e.resumeRec.Store(true)
		}
		now := time.Now()
		crashes = append(crashes, now)
		for len(crashes) > 0 && now.Sub(crashes[0]) > time.Minute {
			crashes = crashes[1:]
		}
		e.setDown("Clipper's engine stopped (" + fmt.Sprint(code) + "); starting it again...")
		if len(crashes) >= 5 { // something's badly wrong: don't spin
			e.setDown("Clipper's engine keeps stopping. Details are in " + filepath.Join(logDir, "engine.log"))
			time.Sleep(30 * time.Second)
		} else {
			time.Sleep(700 * time.Millisecond)
		}
	}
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
	defer func() { // never the end of the app: log it and start reading again
		if r := recover(); r != nil {
			log.Printf("frameReader: %v\n%s", r, debug.Stack())
			time.Sleep(100 * time.Millisecond)
			go e.frameReader()
		}
	}()
	var last [3]uint32
	var lastSize [3]uint64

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
				e.frames = [3]*Frame{}
				e.fmu.Unlock()
				parked = true
			}
			return false
		}
		if parked || generation != e.plat.generation {
			parked = false
			generation = e.plat.generation
			last, lastRing = [3]uint32{}, 0
			lastSize = [3]uint64{}

			idle = 0
		}
		if base == nil {
			return false
		}
		if e.reconvert.Swap(false) {
			last, lastSize, lastRing = [3]uint32{}, [3]uint64{}, 0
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
		for i := 0; i < 3; i++ {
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
					}
				}
				if uint32(atomic.LoadInt32(&hdr[0])) == seq {
					last[i], lastSize[i] = seq, want
					if i == 2 {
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
			time.Sleep(50 * time.Millisecond)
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

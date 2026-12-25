package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"math"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

type media48 struct {
	W, H     int
	Duration float64
	Codec    string
	Packets  int
	FPS      float64 // 1.48: the source's own frame rate (previews play at it)
	Pix      string  // its pixel format: a 4:4:4 recording is exported 4:4:4
}

// outPix48: the pixel format an export keeps (4:4:4 stays 4:4:4)
func outPix48(pix string) string {
	if strings.Contains(pix, "444") {
		return "yuv444p"
	}
	return "yuv420p"
}

func probe48(ctx context.Context, path string, count ...bool) (media48, error) {
	var data struct {
		Streams []struct {
			Width, Height int
			Packets       string `json:"nb_read_packets"`
			Codec         string `json:"codec_name"`
			Rate          string `json:"avg_frame_rate"`
			Pix           string `json:"pix_fmt"`
		}
		Format struct{ Duration string }
	}
	args := []string{"-v", "error", "-protocol_whitelist", "file", "-select_streams", "v:0", "-show_entries", "stream=width,height,codec_name,nb_read_packets,avg_frame_rate,pix_fmt:format=duration", "-of", "json"}
	if len(count) > 0 && count[0] {
		args = append(args, "-count_packets")
	}
	b, err := tool48(ctx, "ffprobe", append(args, path)...).Output()
	if err != nil || json.Unmarshal(b, &data) != nil || len(data.Streams) == 0 {
		return media48{}, errors.New("cannot read video or picture")
	}
	v := data.Streams[0]
	d, _ := strconv.ParseFloat(data.Format.Duration, 64)
	if v.Width < 1 || v.Height < 1 {
		return media48{}, errors.New("invalid dimensions")
	}
	n, _ := strconv.Atoi(v.Packets)
	fps := 0.0
	if a, b, ok := strings.Cut(v.Rate, "/"); ok {
		num, _ := strconv.ParseFloat(a, 64)
		den, _ := strconv.ParseFloat(b, 64)
		if den > 0 {
			fps = num / den
		}
	}
	return media48{v.Width, v.Height, d, v.Codec, n, fps, v.Pix}, nil
}
func dims48(l layer48, m media48, w, h int) (int, int) {
	f := min(float64(w)*l.W/float64(m.W), float64(h)/float64(m.H))
	return max(2, int(math.Round(f*float64(m.W)/2))*2), max(2, int(math.Round(f*float64(m.H)/2))*2)
}
func dec48(n float64) string { return strconv.FormatFloat(n, 'f', 7, 64) }

// still48: a picture (PNG, JPG, BMP, WebP...), not a video. FFmpeg gives a PNG no length and a JPG one frame's (0.04 s):
// looped and seeked like a video, a JPG gave no picture at all, and a PNG ended after its one frame while the overlay
// asked for frame 150 - both showed nothing (GIFs, real animations, worked).
func still48(m media48) bool { return m.Duration < 0.2 && m.Codec != "gif" }

func input48(l layer48, m media48, t float64) []string {
	a := []string{"-protocol_whitelist", "file,pipe", "-threads", "2"}
	if still48(m) {
		return append(a, "-i", l.Path) // (one picture: shown throughout - overlays repeat a stream's last picture)
	}
	if m.Duration > 0 {
		a = append(a, "-stream_loop", "-1")
		if pos := math.Mod(max(0, t-l.Start), m.Duration); pos > 0 {
			a = append(a, "-ss", dec48(pos))
		}
	}
	return append(a, "-i", l.Path)
}

type decoder48 struct {
	sync.Mutex
	m     media48
	frame *Frame
	bad   bool
	req   chan float64
}

// The decoder closes each stream on seek, inactivity, error, or return.
func previewContext48() (context.Context, context.CancelFunc) {
	return context.WithCancel(context.Background())
}
func (d *decoder48) run(l layer48, wake func()) {
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	m, err := probe48(ctx, l.Path)
	cancel()
	d.Lock()
	d.m = m
	d.bad = err != nil
	d.Unlock()
	if wake != nil {
		wake()
	}
	if err != nil {
		log.Printf("overlay %s: can't be read: %v", filepath.Base(l.Path), err)
		return
	}
	log.Printf("overlay %s: %s %dx%d, %.3f s, %.2f fps, picture %v", filepath.Base(l.Path), m.Codec, m.W, m.H, m.Duration, m.FPS, still48(m))
	// 1.48: at the source's own rate (up to 240) and up to 1280 px, not 30 fps in 540 px
	w, h := dims48(layer48{W: 1}, m, min(1280, m.W), min(1280, m.H))
	if still48(m) { // a picture: decoded once, kept for as long as the layer is
		ctx, stop := context.WithTimeout(context.Background(), 15*time.Second)
		defer stop()
		cmd := tool48(ctx, "ffmpeg", "-v", "error", "-nostdin", "-protocol_whitelist", "file,pipe", "-i", l.Path, "-frames:v", "1", "-an",
			"-vf", fmt.Sprintf("scale=%d:%d:flags=bicubic", w, h), "-pix_fmt", "bgra", "-f", "rawvideo", "pipe:1")
		var errb strings.Builder
		cmd.Stderr = &errb
		b, err := cmd.Output()
		d.Lock()
		if err == nil && len(b) >= w*h*4 {
			d.frame = &Frame{Pix: b[:w*h*4], W: w, H: h, Seq: 1}
		} else {
			d.bad = true
			log.Printf("overlay %s: picture not decoded (%d of %d bytes): %v %s", filepath.Base(l.Path), len(b), w*h*4, err, strings.TrimSpace(errb.String()))
		}
		d.Unlock()
		if wake != nil {
			wake()
		}
		return
	}
	rate := 30.0
	if m.FPS >= 1 {
		rate = min(240, m.FPS)
	}
	var cmd *exec.Cmd
	var pipe io.ReadCloser
	var stop context.CancelFunc
	closeStream := func() {
		if cmd != nil {
			stop()
			pipe.Close()
			cmd.Wait()
			cmd = nil
		}
	}
	defer closeStream()
	var next int64
	var seq uint32
	for {
		select {
		case t, ok := <-d.req:
			if !ok {
				return
			}
			target := int64(math.Floor(max(0, t-l.Start) * rate))
			if cmd != nil && target == next-1 {
				continue
			}
			if cmd == nil || target < next || float64(target-next) > rate*.4 {
				closeStream()
				ctx, stop = previewContext48()
				args := append([]string{"-v", "error", "-nostdin"}, input48(l, m, t)...)
				args = append(args, "-an", "-vf", fmt.Sprintf("scale=%d:%d:flags=bicubic,fps=%s", w, h, dec48(rate)), "-pix_fmt", "bgra", "-f", "rawvideo", "pipe:1")
				cmd = tool48(ctx, "ffmpeg", args...)
				pipe, err = cmd.StdoutPipe()
				if err != nil || cmd.Start() != nil {
					stop()
					cmd = nil
					d.Lock()
					d.bad = true
					d.Unlock()
					return
				}
				next = target
			}
			b := make([]byte, w*h*4)
			for next <= target {
				timer := time.AfterFunc(6*time.Second, stop)
				_, err = io.ReadFull(pipe, b)
				timer.Stop()
				if err != nil {
					if d.frame == nil {
						log.Printf("overlay %s: no picture from the video stream: %v", filepath.Base(l.Path), err)
					}
					closeStream()
					d.Lock()
					d.bad = d.frame == nil
					d.Unlock()
					return
				}
				next++
			}
			seq++
			d.Lock()
			d.frame = &Frame{Pix: b, W: w, H: h, Seq: seq}
			d.Unlock()
			if wake != nil {
				wake()
			}
			if m.Duration <= 0 {
				return
			}
		case <-time.After(1500 * time.Millisecond):
			closeStream()
			d.Lock()
			d.req = nil
			d.Unlock()
			return
		}
	}
}

func renderJob48(a []string) int {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	ev, _, _ := k48.NewProc("CreateEventW").Call(0, 1, 0, uintptr(unsafe.Pointer(u16("Local\\ClipperStop48-"+itoa(os.Getpid())))))
	if ev != 0 {
		go func() {
			defer syscall.CloseHandle(syscall.Handle(ev))
			for ctx.Err() == nil {
				r, _ := syscall.WaitForSingleObject(syscall.Handle(ev), 100)
				if r == 0 {
					cancel()
					return
				}
			}
		}()
	}
	if os.Args[1] == "--queue487" {
		if err := sequence487(ctx, a[0], a[1]); err != nil {
			return 1
		}
		return 0
	}
	start, _ := strconv.ParseFloat(a[2], 64)
	mb, _ := strconv.ParseFloat(a[3], 64)
	b, err := os.ReadFile(a[0])
	var sc scene48
	if err == nil {
		err = json.Unmarshal(b, &sc)
		sc.migrate()
	}
	if err == nil {
		err = sc.render(ctx, a[1], start, mb)
	}
	if err != nil {
		os.WriteFile(filepath.Join(sceneDir48(), "render-error.txt"), []byte(err.Error()), 0600)
		return 1
	}
	return 0
}

// Refer only to validated PNG basenames in the offline capture folder.
// File durations are the measured QPC deltas, including static periods.
func browserList48(id string, frames []shot48, start, end float64) (string, error) {
	if !hexID48(id, 24) || len(frames) == 0 {
		return "", errors.New("invalid browser track")
	}
	var list strings.Builder
	list.WriteString("ffconcat version 1.0\n")
	for i := max(0, shotIndex48(frames, start+1e-7)); i < len(frames) && frames[i].T < end; i++ {
		p := frames[i]
		if !hexID48(p.File, 64) {
			return "", errors.New("invalid browser frame")
		}
		until := end
		if i+1 < len(frames) {
			until = min(until, frames[i+1].T)
		}
		if until <= start {
			continue
		}
		file := p.File + ".png"
		if _, err := os.Stat(filepath.Join(webDir48(id), file)); err != nil {
			return "", err
		}
		absolute := filepath.ToSlash(filepath.Join(webDir48(id), file))
		fmt.Fprintf(&list, "file 'file:%s'\noption framerate 1000\nduration %.6f\n", strings.ReplaceAll(absolute, "'", "'\\''"), max(.001, until-max(start, p.T)))
	}
	f, err := os.CreateTemp(webDir48(id), "render-*.ffconcat")
	if err != nil {
		return "", err
	}
	_, err = f.WriteString(list.String())
	ce := f.Close()
	if err == nil {
		err = ce
	}
	if err != nil {
		os.Remove(f.Name())
		return "", err
	}
	return f.Name(), nil
}
func (s scene48) render(ctx context.Context, path string, start, mb float64) error {
	return s.renderWith(ctx, path, start, mb, false)
}

// burn (1.48): the overlays drawn into the clip itself, right after it's saved - every player, the Library and anything
// you share show them. (They used to live only beside the clip and appear only in an export "with overlays", so a clip
// never showed them.) The GPU's encoder at the clip's own bitrate; the CPU's if none works.
func (s scene48) burn(ctx context.Context, path string) error {
	return s.renderWith(ctx, path, 0, 0, true)
}

func (s scene48) renderWith(ctx context.Context, path string, start, mb float64, burn bool) error {
	before, _ := os.Stat(path)
	m, err := probe48(ctx, path, true)
	if err != nil {
		return err
	}
	args := []string{"-nostdin", "-v", "error", "-xerror", "-y", "-protocol_whitelist", "file", "-i", path}
	if burn { // 1.48: in the background, gently - the GPU decodes, two threads at most (it took half the CPU)
		args = []string{"-nostdin", "-v", "error", "-y", "-threads", "2", "-hwaccel", "auto", "-protocol_whitelist", "file", "-i", path}
	}
	if m.Duration <= 0 || m.Packets <= 0 {
		return errors.New("cannot determine export duration or frame count")
	}
	graph := "[0:v]setpts=PTS-STARTPTS[base0];"
	n := 0
	for _, l := range s.Layers {
		if l.Off || l.End > 0 && l.End <= start || l.From >= start+m.Duration {
			continue
		}
		from := max(0, l.From-start)
		info := media48{W: 800, H: 450}
		src := itoa(n+1) + ":v"
		if l.Web != "" {
			frames := s.Web[l.Web]
			if !hexID48(l.Web, 24) || len(frames) == 0 {
				return errors.New("no browser frames saved")
			}
			from = max(from, frames[0].T-start)
			if from >= m.Duration || l.End > 0 && from >= l.End-start {
				continue
			}
			end := start + m.Duration
			if l.End > 0 {
				end = min(end, l.End)
			}
			list, err := browserList48(l.Web, frames, start+from, end)
			if err != nil {
				return err
			}
			defer os.Remove(list)
			args = append(args, "-protocol_whitelist", "file", "-threads", "1", "-f", "concat", "-safe", "0", "-i", list)
		} else {
			if !filepath.IsAbs(l.Path) {
				return errors.New("invalid overlay file")
			}
			info, err = probe48(ctx, l.Path)
			if err != nil {
				return fmt.Errorf("%s: %w", l.Path, err)
			}
			if info.Duration > 0 {
				args = append(args, "-t", dec48(m.Duration-from+.2))
			}
			args = append(args, input48(l, info, start+from)...)
		}
		w, h := dims48(l, info, m.W, m.H)
		enable := "gte(t," + dec48(from) + ")"
		if l.End > 0 {
			enable += "*lt(t," + dec48(l.End-start) + ")"
		}
		graph += fmt.Sprintf("[%s]settb=AVTB,setpts=PTS-STARTPTS+%s/TB,format=rgba,scale=%d:%d[lay%d];[base%d][lay%d]overlay=x='round((W-w)*%s)':y='round((H-h)*%s)':enable='%s':format=auto:eof_action=repeat:shortest=0[base%d];", src, dec48(from), w, h, n, n, n, dec48(l.X), dec48(l.Y), enable, n+1)
		n++
	}
	if n == 0 {
		return nil
	}
	graph += fmt.Sprintf("[base%d]trim=end_frame=%d[finished]", n, m.Packets)
	args = append(args, "-filter_complex", graph, "-map", "[finished]", "-map", "0:a?", "-map_metadata", "0", "-c:a", "copy", "-pix_fmt", outPix48(m.Pix), "-fps_mode", "passthrough", "-t", dec48(m.Duration))
	var cpu []string
	switch m.Codec {
	case "av1":
		cpu = []string{"-c:v", "libaom-av1", "-cpu-used", "8", "-row-mt", "1"}
	case "vp9":
		cpu = []string{"-c:v", "libvpx-vp9", "-speed", "5"}
	case "hevc":
		cpu = []string{"-c:v", "libx265", "-preset", "veryfast", "-x265-params", "log-level=error"}
	default:
		cpu = []string{"-c:v", "libx264", "-preset", "veryfast"}
	}
	encs := [][]string{}
	if burn {
		kbps := 8000
		if fi, e := os.Stat(path); e == nil && m.Duration > 0 {
			kbps = max(2000, int(float64(fi.Size())*8/1000/m.Duration))
		}
		rate := []string{"-b:v", itoa(kbps) + "k", "-maxrate", itoa(kbps*3/2) + "k", "-bufsize", itoa(kbps*2) + "k", "-threads", "2", "-filter_complex_threads", "1"}
		if m.Codec == "hevc" || m.Codec == "h264" {
			c := map[bool]string{true: "hevc", false: "h264"}[m.Codec == "hevc"]
			for _, e := range []string{"_nvenc", "_amf", "_qsv"} {
				encs = append(encs, append([]string{"-c:v", c + e}, rate...))
			}
		}
		encs = append(encs, append(cpu, rate...))
	} else if mb > 0 && m.Duration > 0 {
		encs = append(encs, append(cpu, "-b:v", itoa(max(64, int(mb*7800/m.Duration)-192))+"k"))
	} else {
		encs = append(encs, append(cpu, "-crf", "17"))
	}
	tmpDir := filepath.Dir(path)
	if burn { // 1.48: never a stray file beside the clip - the temporary folder (same drive), or a hidden one on its drive
		tmpDir = tempNear48(path)
	}
	tmp, err := os.CreateTemp(tmpDir, ".clipper-*.part"+filepath.Ext(path))
	if err != nil {
		return err
	}
	tmp.Close()
	defer os.Remove(tmp.Name())
	for i, enc := range encs {
		cmd := tool48(ctx, "ffmpeg", append(append(append([]string(nil), args...), enc...), tmp.Name())...)
		if burn {
			cmd.SysProcAttr.CreationFlags |= 0x4000 // BELOW_NORMAL_PRIORITY_CLASS (idle was starved by a game: it never finished)
		}
		var msg strings.Builder
		cmd.Stderr = &msg
		if err = cmd.Run(); err == nil {
			break
		}
		if ctx.Err() != nil || i == len(encs)-1 {
			return fmt.Errorf("%w: %s", err, msg.String())
		}
	}
	if ctx.Err() != nil {
		return ctx.Err()
	}
	check, err := probe48(ctx, tmp.Name(), true)
	if err != nil || check.Packets != m.Packets || check.W != m.W || check.H != m.H || math.Abs(check.Duration-m.Duration) > .12 {
		return errors.New("incomplete overlay render")
	}
	if err = ctx.Err(); err != nil {
		return err
	}
	if strings.EqualFold(filepath.Ext(path), ".mkv") { // (the pointer's data: for blurring it later. Without it the clip is whole all the same)
		if e := keepAttachments48(path, tmp.Name()); e != nil {
			log.Print("overlay: the pointer's data wasn't kept: ", e)
		}
	}
	if err = flush48(tmp.Name()); err != nil { // (on the disk before it takes the clip's place)
		return err
	}
	// (the clip was replaced meanwhile - extended by another Save clip: this render is of the old one, so it's dropped)
	if now, e := os.Stat(path); before == nil || e != nil || now.Size() != before.Size() || !now.ModTime().Equal(before.ModTime()) {
		return errClipChanged48
	}
	for try := 0; ; try++ { // (the clip may be open in the Library for a moment)
		if err = os.Rename(tmp.Name(), path); err == nil || try == 40 {
			return err
		}
		if try == 0 && filepath.VolumeName(tmp.Name()) != filepath.VolumeName(path) {
			return errors.New("temporary file on another drive")
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(250 * time.Millisecond):
		}
	}
}

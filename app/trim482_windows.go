package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"hash/fnv"
	"io"
	"math"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync/atomic"
	"time"
)

const limiter488 = ",alimiter=limit=0.98:level=disabled"

func mixArgs482(tracks int, gains ...int) []string {
	if tracks < 1 {
		return []string{"-an"}
	}
	if tracks == 1 && len(gains) == 0 {
		return []string{"-map", "0:a:0"}
	}
	var mix strings.Builder
	for i := 0; i < tracks; i++ {
		gain := 100
		if i < len(gains) {
			gain = gains[i]
		}
		mix.WriteString("[0:a:" + itoa(i) + "]volume=" + dec48(float64(gain)/100) + "[t" + itoa(i) + "];")
	}
	for i := 0; i < tracks; i++ {
		mix.WriteString("[t" + itoa(i) + "]")
	}
	mix.WriteString("amix=inputs=" + itoa(tracks) + ":duration=longest:dropout_transition=0")
	if tracks > 1 { // (each at its own level, as the engine mixes them - not a half or a third of it - and turned down where that is too loud)
		mix.WriteString(":normalize=0" + limiter488)
	}
	mix.WriteString("[out]")
	return []string{"-filter_complex", mix.String(), "-map", "[out]"}
}

// fullGains488: a master volume other than 100% needs the volume filters even for one untouched track
func fullGains488(tracks, master int, gains []int) []int {
	if master == 100 || len(gains) >= tracks {
		return gains
	}
	out := make([]int, tracks)
	for i := range out {
		out[i] = 100
		if i < len(gains) {
			out[i] = gains[i]
		}
	}
	return out
}

// masterArgs488: the mix at the master volume; turned up, a limiter keeps loud parts from clipping
func masterArgs488(args []string, tracks, master int) []string {
	if master == 100 || tracks < 1 || len(args) < 2 || args[0] != "-filter_complex" {
		return args
	}
	mix, limited := strings.CutSuffix(strings.TrimSuffix(args[1], "[out]"), limiter488)
	mix += ",volume=" + dec48(float64(master)/100)
	if limited || master > 100 {
		mix += limiter488
	}
	args[1] = mix + "[out]"
	return args
}

// exportTrim482: fps > 0 sets the frame rate, mb > 0 fits the file to about that many MB (1.48: the Tracks panel's choices)
func exportTrim482(ctx context.Context, path string, from, to float64, progress func(int), fps, mb int, gains ...int) (string, error) {
	return exportTrim488(ctx, path, from, to, progress, fps, mb, 100, "", trim18{}, gains...)
}

// trim18: what else a trim is given: the tracks lined up or made mono (levels483.how18; nil: as they are), and whose clip it is (its comment)
type trim18 struct {
	how  []int
	game string
}

// mixer: the trim's sound as it's played: the same mixer, fed by a decoder of its own
func (h trim18) mixer(ctx context.Context, path string, from, to float64, tracks, master int, gains []int) (io.Reader, *exec.Cmd, error) {
	l := newLevels483(make([]string, tracks))
	for i := range l.gain {
		if i < len(gains) {
			l.gain[i].Store(int32(gains[i]))
		}
		if 2*i+1 < len(h.how) {
			l.late[i].Store(int32(h.how[2*i]))
			l.mono[i].Store(h.how[2*i+1] != 0)
		}
	}
	if master == 0 {
		l.muted.Store(true)
	}
	cmd := tool48(ctx, "ffmpeg", append(append(inputWatch482(path, from), splitAudio483(tracks)...), "-vn", "-ar", "48000", "-f", "s16le", "pipe:1")...)
	rd, err := cmd.StdoutPipe()
	if err == nil {
		err = cmd.Start()
	}
	return io.LimitReader(&mixer483{src: rd, l: l, master: master}, int64(math.Round((to-from)*48000))*4), cmd, err
}

// exportTrim488: at a master volume (%), and through a filter first (teal bars painted black)
func exportTrim488(ctx context.Context, path string, from, to float64, progress func(int), fps, mb, master int, clean string, more trim18, gains ...int) (string, error) {
	_, _, d, tracks, err := probeWatch482(ctx, path)
	if err != nil || from < 0 || to <= from || to > d+.05 {
		return "", errors.New("Invalid trim range")
	}
	dir := filepath.Dir(path)
	file, err := os.CreateTemp(dir, ".clipper-*.part.mp4")
	if err != nil {
		return "", errors.New("Cannot write in the source folder")
	}
	tmp := file.Name()
	file.Close()
	defer os.Remove(tmp)
	args := inputWatch482(path, from)
	var sound io.Reader
	if more.how != nil && tracks > 0 {
		child, stop := context.WithCancel(ctx)
		var dec *exec.Cmd
		if sound, dec, err = more.mixer(child, path, from, to, tracks, master, gains); err != nil {
			stop()
			return "", errors.New("Cannot start trim export")
		}
		defer func() { stop(); dec.Wait() }()
		args = append(args, "-f", "s16le", "-ar", "48000", "-ac", "2", "-i", "pipe:0", "-y", "-xerror", "-t", dec48(to-from), "-map", "0:v:0", "-map", "1:a:0")
	} else {
		args = append(args, "-y", "-xerror", "-t", dec48(to-from), "-map", "0:v:0")
		args = append(args, masterArgs488(mixArgs482(tracks, fullGains488(tracks, master, gains)...), tracks, master)...)
	}
	pix := "yuv420p" // (a 4:4:4 recording stays 4:4:4: libx264's High 4:4:4)
	if mi, e := probe48(ctx, path); e == nil {
		pix = outPix48(mi.Pix)
	}
	vf, quality, audio := "pad=ceil(iw/2)*2:ceil(ih/2)*2", []string{"-crf", "17"}, 256
	if fps > 0 {
		vf = "fps=" + itoa(min(fps, 360)) + "," + vf
	}
	vf = clean + vf
	if mb > 0 {
		audio = 160
		rate := int(float64(mb)*8000*.96/(to-from)) - audio // kbit/s for the picture, a little under the target
		if rate < 64 {
			return "", errors.New("Choose a larger size or a shorter trim")
		}
		quality = []string{"-b:v", itoa(rate) + "k", "-maxrate", itoa(rate) + "k", "-bufsize", itoa(2*rate) + "k"}
	}
	args = append(args, "-map_metadata", "-1", "-map_chapters", "-1", "-metadata", "comment="+more.game, "-c:v", "libx264", "-threads", "4", "-preset", "veryfast")
	args = append(args, quality...)
	args = append(args, "-vf", vf, "-pix_fmt", pix, "-c:a", "aac", "-ac", "2", "-b:a", itoa(audio)+"k", "-movflags", "+faststart", "-progress", "pipe:1", tmp)
	cmd := tool48(ctx, "ffmpeg", args...)
	cmd.Stdin = sound
	rd, err := cmd.StdoutPipe()
	if err != nil || cmd.Start() != nil {
		return "", errors.New("Cannot start trim export")
	}
	lines := bufio.NewScanner(rd)
	for lines.Scan() {
		if v, ok := strings.CutPrefix(lines.Text(), "out_time_us="); ok {
			us, _ := strconv.ParseFloat(v, 64)
			progress(min(94, max(0, int(us*94/1e6/(to-from)))))
		}
	}
	if cmd.Wait() != nil || lines.Err() != nil {
		return "", errors.New("Trim failed. Check disk space and source file")
	}
	progress(95)
	if b, e := os.ReadFile(sceneFile48(path)); e == nil {
		var sc scene48
		if json.Unmarshal(b, &sc) != nil {
			return "", errors.New("Cannot read overlays")
		}
		sc.migrate()
		if len(sc.Layers) > 0 && sc.render(ctx, tmp, from, 0) != nil {
			return "", errors.New("Could not render the saved overlays")
		}
	} else if !os.IsNotExist(e) {
		return "", errors.New("Cannot access the overlay file")
	}
	check, e := probe48(ctx, tmp, true)
	if e != nil || check.Packets < 1 || math.Abs(check.Duration-(to-from)) > .2 {
		return "", errors.New("Trim failed verification")
	}
	if tracks > 0 {
		_, _, _, n, e := probeWatch482(ctx, tmp)
		if e != nil || n != 1 {
			return "", errors.New("Trim audio failed verification")
		}
	}
	if ctx.Err() != nil {
		return "", ctx.Err()
	}
	for i := 1; i <= 1000; i++ {
		suffix := " (trim)"
		if i > 1 {
			suffix += " " + itoa(i)
		}
		out := filepath.Join(dir, stem(path)+suffix+".mp4")
		if _, e := os.Stat(sceneFile48(out)); !os.IsNotExist(e) {
			continue
		}
		if e := moveWatch482(tmp, out); e == nil {
			progress(100)
			return out, nil
		} else if !os.IsExist(e) {
			return "", errors.New("Cannot save the finished trim")
		}
	}
	return "", errors.New("Choose a shorter name or clear old exports")
}

func stripDir482() string {
	d := os.Getenv("LOCALAPPDATA")
	if d == "" {
		d = os.TempDir()
	}
	return filepath.Join(d, "Clipper", "strips")
}

// pruneStrips482: the cache keeps the 300 most recently opened clips' strips (about 110 MB at most)
func pruneStrips482() {
	es, err := os.ReadDir(stripDir482())
	if err != nil || len(es) <= 300 {
		return
	}
	type f struct {
		name string
		t    time.Time
	}
	var fs []f
	for _, e := range es {
		if i, err := e.Info(); err == nil {
			fs = append(fs, f{e.Name(), i.ModTime()})
		}
	}
	sort.Slice(fs, func(a, b int) bool { return fs[a].t.Before(fs[b].t) })
	for _, x := range fs[:len(fs)-300] {
		os.Remove(filepath.Join(stripDir482(), x.name))
	}
}

type strip482 struct {
	pix     [10]atomic.Pointer[Frame]
	made    [10]*Frame // the same without the clip's bars (barsFor: which bars)
	barsFor bars488
}

// clean (UI thread): picture i without the clip's bars, stretched back over its place
func (s *strip482) clean(i int, f *Frame, b bars488, src [2]int) *Frame {
	if !b.any() || src[0] < 2 || src[1] < 2 {
		return f
	}
	if s.barsFor != b {
		s.made, s.barsFor = [10]*Frame{}, b
	}
	if s.made[i] != nil {
		return s.made[i]
	}
	// (the strip's pictures are the clip scaled to cover them, its middle kept)
	W, H, w, h := float64(src[0]), float64(src[1]), float64(f.W), float64(f.H)
	k := math.Max(w/W, h/H)
	ox, oy := (W*k-w)/2, (H*k-h)/2
	x0, y0 := clampI(int(math.Ceil(float64(b.l)*k-ox)), 0, f.W/2), clampI(int(math.Ceil(float64(b.t)*k-oy)), 0, f.H/2)
	x1, y1 := clampI(int((W-float64(b.r))*k-ox), f.W/2, f.W), clampI(int((H-float64(b.b))*k-oy), f.H/2, f.H)
	if x1-x0 < 2 || y1-y0 < 2 {
		return f
	}
	o := &Frame{W: x1 - x0, H: y1 - y0, Pix: make([]byte, (x1-x0)*(y1-y0)*4)}
	for y := 0; y < o.H; y++ {
		copy(o.Pix[y*o.W*4:(y+1)*o.W*4], f.Pix[((y0+y)*f.W+x0)*4:])
	}
	s.made[i] = o
	return o
}

// 1.48: all ten in one go - one FFmpeg that decodes only the keyframes (one every 2 s of a clip: a fraction of its
// frames) and hands out the ten pictures across the clip as they come; a clip seen before: at once from a small cache
// (it was ten FFmpegs in a row, each opening the file and seeking, started only once the clip was playing)
func (s *strip482) load(ctx context.Context, path string, d float64, wake func()) {
	const n, fw, fh = 10, 128, 72
	cache := ""
	if fi, err := os.Stat(path); err == nil {
		h := fnv.New64a()
		fmt.Fprintf(h, "%s|%d|%d", strings.ToLower(path), fi.Size(), fi.ModTime().UnixNano())
		cache = filepath.Join(stripDir482(), fmt.Sprintf("%016x.strip", h.Sum64()))
		if b, err := os.ReadFile(cache); err == nil && len(b) == n*fw*fh*4 {
			for i := range s.pix {
				s.pix[i].Store(&Frame{W: fw, H: fh, Pix: b[i*fw*fh*4 : (i+1)*fw*fh*4 : (i+1)*fw*fh*4]})
			}
			now := time.Now()
			os.Chtimes(cache, now, now) // (recently used: kept)
			wake()
			return
		}
	}
	vf := fmt.Sprintf("fps=%s,scale=%d:%d:force_original_aspect_ratio=increase,crop=%d:%d", dec48(float64(n)/math.Max(d, .1)), fw, fh, fw, fh)
	cmd := tool48(ctx, "ffmpeg", "-v", "error", "-nostdin", "-skip_frame", "nokey", "-i", path, "-an", "-vf", vf, "-frames:v", itoa(n), "-pix_fmt", "bgra", "-f", "rawvideo", "pipe:1")
	cmd.SysProcAttr.CreationFlags |= 0x4000 // BELOW_NORMAL: never in the way of playback
	if out, err := cmd.StdoutPipe(); err == nil && cmd.Start() == nil {
		all := make([]byte, 0, n*fw*fh*4)
		got := 0
		for got < n {
			b := make([]byte, fw*fh*4)
			if _, err := io.ReadFull(out, b); err != nil {
				break
			}
			s.pix[got].Store(&Frame{W: fw, H: fh, Pix: b})
			all = append(all, b...)
			got++
			wake()
		}
		if cmd.Wait() == nil && got > 0 { // (no keyframe near the end: the last one is what's there)
			last := s.pix[got-1].Load()
			for ; got < n; got++ {
				s.pix[got].Store(last)
				all = append(all, last.Pix...)
			}
			wake()
		}
		if got == n {
			if cache != "" && os.MkdirAll(filepath.Dir(cache), 0o755) == nil {
				os.WriteFile(cache, all, 0o644)
				pruneStrips482()
			}
			return
		}
	}
	// (that didn't work - an unusual file: one picture at a time, as before)
	for i := range s.pix {
		if s.pix[i].Load() != nil {
			continue
		}
		if ctx.Err() != nil {
			return
		}
		args := inputWatch482(path, d*(float64(i)+.5)/10)
		args = append([]string{"-skip_frame", "nokey"}, args...)
		cmd := tool48(ctx, "ffmpeg", append(args, "-an", "-frames:v", "1", "-vf", "scale=128:72:force_original_aspect_ratio=increase,crop=128:72", "-pix_fmt", "bgra", "-f", "rawvideo", "pipe:1")...)
		out, e := cmd.Output()
		if e != nil || len(out) != 128*72*4 {
			continue
		}
		s.pix[i].Store(&Frame{W: 128, H: 72, Pix: out})
		wake()
	}
}

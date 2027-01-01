package main

// The app's own settings (how it looks and behaves). Everything Clipper records and exports with stays in the
// engine's clipper.ini, exactly as before.

import (
	"bytes"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"reflect"
	"runtime"
	"sync"
	"syscall"
	"time"
)

type Settings struct {
	SavedBy       string `json:"savedBy,omitempty"` // the version that wrote the file (keep.go: an older one drops this)
	SequenceQueue bool
	PastFolders   []string `json:"pastFolders,omitempty"` // other folders with clips: scanned for All clips, never shown as folders
	NamesMoved    bool     `json:"namesMoved,omitempty"`  // the one-time clean-up of renamed game folders has run (gamerename.go)
	NoPresence    bool     `json:"noPresence,omitempty"`  // Discord isn't told (it is by default)
	DiscordApp    string   `json:"discordApp,omitempty"`  // another Discord application ID than the built-in one
	NvidiaDir     bool     `json:"nvidiaDir,omitempty"`   // saving where ShadowPlay did; NvidiaPrev: the folder before that
	NvidiaPrev    string   `json:"nvidiaPrev,omitempty"`
	BlurDir       string
	BlurEnabled   bool
	ShowStatus    bool
	SortGames     bool
	Profiles      []gameProfile
	Gains         []deviceGain
	ReplayKeys    [8]replayBind
	Extend        int
	Keys          [32]int
	Favorites     [3]bool
	SetupPending  bool                      `json:"setupPending,omitempty"`
	Sounds        [3]int                    `json:"sounds"`
	ShowSave      bool                      `json:"showSave"`
	SavePosition  int                       `json:"savePosition"`
	LegacyLinks   bool                      `json:"legacyLinks"`
	PomfAll       bool                      `json:"pomfAll"`
	InlineLive    string                    `json:"inlineLive"` // empty until the user chooses yes or no
	AutoLink      bool                      `json:"autoLink"`
	Theme         string                    `json:"theme"`
	Glass         GlassSettings             `json:"glass"`
	PreviewFPS    int                       `json:"previewFps"`            // Show screen: pictures a second (0: as the monitor)
	PreviewWays   map[string]int            `json:"previewWays,omitempty"` // how it's drawn, measured, by the monitors' refresh rates (present488)
	LiveMs        int                       `json:"liveMs"`                // live view: -1 off, 0 every newest frame, else every N ms
	NumericProg   bool                      `json:"numericProgress"`       // percentages (as the classic window) instead of the smooth bar
	ShowPreview   bool                      `json:"showPreview"`           // the blur preview's second view stays open
	CloseExits    bool                      `json:"closeExits"`            // the close button quits instead of going to the tray
	StartShown    bool                      `json:"startShown"`            // started with Windows: open the window (else just the tray)
	LiveStatus    bool                      `json:"liveStatus"`            // the status line under the Live page (hidden unless turned on)
	Noob          bool                      `json:"noob,omitempty"`        // migration only
	MixClips      bool                      `json:"mixClips"`
	ClipOnly      bool                      `json:"clipOnly"` // Clipping only: no blur anywhere - a simple Home page with the screen view
	HomeFull      bool                      `json:"homeFull"` // 1.48: Home with its Recording and Audio panels (simple, without them, by default)
	HideHome      bool                      `json:"hideHome"` // 1.48: no Home tab (it's shown beside Clips by default) // 1.48: Home without the beginner panels (recording, save folder, audio devices)
	Yuv444        bool                      `json:"yuv444"`
	TracksHidden  bool                      `json:"tracksHidden"`         // 1.48: Library's Tracks panel closed (open by default)
	PlainCards    bool                      `json:"plainCards"`           // the Library's clips without their game's colour behind them
	GameColors    map[string]string         `json:"gameColors,omitempty"` // colours picked by hand, by game
	IconColors    map[string]string         `json:"iconColors,omitempty"` // and read from the games' icons (once each)
	TrimFPSOff    bool                      `json:"trimFpsOff"`           // Library exports keep the video's own frame rate
	TrimFPS       int                       `json:"trimFps"`              // else this rate (0: 60)    // 1.48: record full-colour 4:4:4 (NVIDIA)
	MasterVol     int                       `json:"masterVol"`            // 1.48: Library's master volume (%), for every clip
	WinX          int                       `json:"winX"`
	WinY          int                       `json:"winY"`
	WinW          int                       `json:"winW"`
	WinH          int                       `json:"winH"`
	Maximized     bool                      `json:"maximized"`
	Page          int                       `json:"page"`
	Custom        []CustomTheme             `json:"customThemes"`
	BuiltinGlass  *GlassSettings            `json:"builtinGlass,omitempty"` // (older versions)
	SharedGlass   *GlassSettings            `json:"sharedGlass,omitempty"`  // every theme's glass, while one with its own is showing
	ThemeGlass    map[string]GlassSettings  `json:"themeGlass,omitempty"`   // built-in themes given their own glass (Save to theme)
	SwitchSet     bool                      `json:"switchSet,omitempty"`    // the default page switch has been put on once (switchfx.go)
	PageSwitch    *SwitchSettings           `json:"pageSwitch,omitempty"`   // how pages change, now (switchfx.go)
	SharedSwitch  *SwitchSettings           `json:"sharedSwitch,omitempty"` // every theme's, while one with its own is showing
	ThemeSwitch   map[string]SwitchSettings `json:"themeSwitch,omitempty"`  // themes given their own
	Folds         map[string]bool           `json:"folds,omitempty"`        // the Clips panel's folds kept open or shut (panel18.go)
	HideGameBox   bool                      `json:"hideGameBox,omitempty"`  // Home without the settings of the game being played
	CfgW          float64                   `json:"cfgW,omitempty"`         // the config window's size (its settings alone)
	CfgH          float64                   `json:"cfgH,omitempty"`
	CfgPW         float64                   `json:"cfgPW,omitempty"` // and with the preview beside them
	CfgPH         float64                   `json:"cfgPH,omitempty"`
	CfgX          float64                   `json:"cfgX,omitempty"` // where it sits (from the middle of the app)
	CfgY          float64                   `json:"cfgY,omitempty"`
	CfgPvLen      float64                   `json:"cfgPvLen,omitempty"` // the preview's length (3 or 5 s)
}

func defaultSettings() Settings {
	return Settings{Theme: "amoled_dark", Glass: defaultGlass(), LiveMs: 1000, WinW: 0, WinH: 0, Page: pageClips, MasterVol: 100, SortGames: true}
}

func settingsPath() string {
	d := os.Getenv("APPDATA")
	if d == "" {
		d, _ = os.UserConfigDir()
	}
	return filepath.Join(d, "Clipper", "app.json")
}

func (s *Settings) blurOutput() string {
	if s.BlurEnabled {
		return s.BlurDir
	}
	return ""
}

func loadSettings() Settings {
	s := defaultSettings()
	p := settingsPath()
	for _, name := range []string{p, p + ".bak", p + ".pre-1.48.2"} {
		b, err := os.ReadFile(name)
		if err != nil || !json.Valid(b) || len(bytes.TrimSpace(b)) == 0 || bytes.TrimSpace(b)[0] != '{' {
			continue
		}
		// Keep compatible fields even if an unrelated legacy field changed type.
		_ = json.Unmarshal(b, &s)
		var old struct{ BlurEnabled *bool }
		if s.BlurDir != "" && json.Unmarshal(b, &old) == nil && old.BlurEnabled == nil {
			s.BlurEnabled = true
		}
		break
	}
	var lib libraryPreferences
	if b, err := os.ReadFile(libraryPath(p)); err == nil && json.Unmarshal(b, &lib) == nil && lib.Schema == 1 {
		s.Profiles, s.PastFolders, s.SortGames, s.BlurDir, s.BlurEnabled = lib.Profiles, lib.PastFolders, lib.SortGames, lib.BlurDir, lib.BlurEnabled
		s.NamesMoved = s.NamesMoved || lib.NamesMoved
	}
	keepApart18(readApart18())
	s.Profiles = dedupeProfiles48(s.Profiles) // 1.48: one profile (and folder) per game
	if s.Noob {
		if s.Page == pageRecording {
			s.Page = pageClips
		}
		s.ClipOnly, s.Noob = true, false
	}
	if s.ClipOnly { // 1.48: Noob mode is gone - its Home is the Home tab now, beside Clips
		if s.Page == pageClips || s.Page == pageLive {
			s.Page = pageHome
		}
		s.ClipOnly, s.HideHome = false, false
	}
	if !s.HideHome { // 1.48: Clipper opens on Home
		s.Page = pageHome
	}
	if s.Page == pageHome && (s.ClipOnly || s.HideHome) {
		s.Page = pageClips
	}
	if s.ClipOnly && s.Page == pageLive {
		s.Page = pageClips
	}
	if s.SharedGlass == nil && s.BuiltinGlass != nil {
		s.SharedGlass = s.BuiltinGlass
	}
	s.BuiltinGlass = nil
	ok := themes[s.Theme] != nil
	for _, c := range s.Custom {
		ok = ok || s.Theme == "c:"+c.ID
	}
	if !ok {
		s.Theme = "liquid_blue"
	}
	return s
}

// saveSettings writes in the background: a slider dragged at full frame rate never waits on the disk
type saveRequest struct {
	path     string
	settings Settings
	done     chan error
}

var saveCh = make(chan saveRequest, 1)

type libraryPreferences struct {
	Schema      int
	Profiles    []gameProfile
	PastFolders []string
	SortGames   bool
	BlurDir     string
	BlurEnabled bool
	NamesMoved  bool `json:",omitempty"`
	SavedBy     string
}

func libraryPath(p string) string { return filepath.Join(filepath.Dir(p), "library-settings.json") }

func writeSettings(p string, s Settings) error {
	s.SavedBy = appVersion
	b, err := json.MarshalIndent(s, "", "  ")
	if err != nil {
		return err
	}
	if err = os.MkdirAll(filepath.Dir(p), 0755); err != nil {
		return err
	}
	old, err := os.ReadFile(p)
	if err != nil && !os.IsNotExist(err) {
		return err
	}
	b = withUnknown(b, old, reflect.TypeOf(s))
	if len(old) > 0 && !bytes.Equal(old, b) {
		if _, e := os.Stat(p + ".pre-1.48.2"); os.IsNotExist(e) {
			if e = publishSettings(p+".pre-1.48.2", old); e != nil {
				return e
			}
		}
		if json.Valid(old) && bytes.HasPrefix(bytes.TrimSpace(old), []byte("{")) {
			if err = publishSettings(p+".bak", old); err != nil {
				return err
			}
		}
	}
	// A previous executable may rewrite app.json without these fields.
	lp := libraryPath(p)
	prefs, err := json.MarshalIndent(libraryPreferences{1, s.Profiles, s.PastFolders, s.SortGames, s.BlurDir, s.BlurEnabled, s.NamesMoved, appVersion}, "", "  ")
	if err != nil {
		return err
	}
	prior, err := os.ReadFile(lp)
	if err != nil && !os.IsNotExist(err) {
		return err
	}
	prefs = withUnknown(prefs, prior, reflect.TypeOf(libraryPreferences{}))
	defer keepSoon()
	if !bytes.Equal(prior, prefs) {
		if err = publishSettings(lp, prefs); err != nil {
			return err
		}
	}
	if bytes.Equal(old, b) {
		return nil
	}
	return publishSettings(p, b)
}

var publishing sync.Mutex // (one at a time: they'd share the temporary file)

func publishSettings(p string, b []byte) (err error) {
	publishing.Lock()
	defer publishing.Unlock()
	f, err := os.OpenFile(p+".tmp", os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0644)
	if err != nil {
		return err
	}
	if _, err = f.Write(b); err == nil {
		err = f.Sync() // (on the disk before it takes the old one's place: a power cut leaves one or the other, never half of one)
	}
	if e := f.Close(); err == nil {
		err = e
	}
	if err != nil {
		return err
	}
	// A Windows reader may briefly deny replacement. Retry on the writer
	// goroutine, preserving the previous settings until publication succeeds.
	for attempt := 0; ; attempt++ {
		err = os.Rename(p+".tmp", p)
		if err == nil || runtime.GOOS != "windows" || attempt >= 6 || (!errors.Is(err, os.ErrPermission) && !errors.Is(err, syscall.Errno(32))) {
			return err
		}
		time.Sleep(time.Millisecond << attempt)
	}
}
func (u *UI) saveForUpdate() error {
	u.saveBook18(true) // (the games' list waits a moment otherwise)
	done := make(chan error, 1)
	saveCh <- saveRequest{settingsPath(), u.settingsSnapshot(), done}
	return <-done
}

func init() {
	loop48("settings", func() {
		for req := range saveCh {
			func() {
				err := errors.New("settings not written")
				defer func() {
					if req.done != nil {
						req.done <- err
					}
				}()
				err = writeSettings(req.path, req.settings)
			}()
		}
	})
}

func saveSettings(snapshot Settings) {
	s := saveRequest{path: settingsPath(), settings: snapshot}
	select {
	case saveCh <- s:
	default: // a save is pending: replace it with the newest
		select {
		case pending := <-saveCh:
			if pending.done != nil {
				saveCh <- pending
				return
			}
		default:
		}
		select {
		case saveCh <- s:
		default:
		}
	}
}

package main

// The app's own settings (how it looks and behaves). Everything Clipper records and exports with stays in the
// engine's clipper.ini, exactly as before.

import (
	"encoding/json"
	"os"
	"path/filepath"
)

type Settings struct {
	SetupPending bool                     `json:"setupPending,omitempty"`
	Sounds       [3]int                   `json:"sounds"`
	ShowSave     bool                     `json:"showSave"`
	SavePosition int                      `json:"savePosition"`
	LegacyLinks  bool                     `json:"legacyLinks"`
	PomfAll      bool                     `json:"pomfAll"`
	InlineLive   string                   `json:"inlineLive"` // empty until the user chooses yes or no
	AutoLink     bool                     `json:"autoLink"`
	Theme        string                   `json:"theme"`
	Glass        GlassSettings            `json:"glass"`
	LiveMs       int                      `json:"liveMs"`          // live view: -1 off, 0 every newest frame, else every N ms
	NumericProg  bool                     `json:"numericProgress"` // percentages (as the classic window) instead of the smooth bar
	ShowPreview  bool                     `json:"showPreview"`     // the blur preview's second view stays open
	CloseExits   bool                     `json:"closeExits"`      // the close button quits instead of going to the tray
	StartShown   bool                     `json:"startShown"`      // started with Windows: open the window (else just the tray)
	LiveStatus   bool                     `json:"liveStatus"`      // the status line under the Live page (hidden unless turned on)
	Noob         bool                     `json:"noob"`
	ClipOnly     bool                     `json:"clipOnly"` // Clipping only: no blur anywhere - a simple Home page with the screen view
	WinX         int                      `json:"winX"`
	WinY         int                      `json:"winY"`
	WinW         int                      `json:"winW"`
	WinH         int                      `json:"winH"`
	Maximized    bool                     `json:"maximized"`
	Page         int                      `json:"page"`
	Custom       []CustomTheme            `json:"customThemes"`
	BuiltinGlass *GlassSettings           `json:"builtinGlass,omitempty"` // (older versions)
	SharedGlass  *GlassSettings           `json:"sharedGlass,omitempty"`  // every theme's glass, while one with its own is showing
	ThemeGlass   map[string]GlassSettings `json:"themeGlass,omitempty"`   // built-in themes given their own glass (Save to theme)
	CfgW         float64                  `json:"cfgW,omitempty"`         // the config window's size (its settings alone)
	CfgH         float64                  `json:"cfgH,omitempty"`
	CfgPW        float64                  `json:"cfgPW,omitempty"` // and with the preview beside them
	CfgPH        float64                  `json:"cfgPH,omitempty"`
	CfgX         float64                  `json:"cfgX,omitempty"` // where it sits (from the middle of the app)
	CfgY         float64                  `json:"cfgY,omitempty"`
	CfgPvLen     float64                  `json:"cfgPvLen,omitempty"` // the preview's length (3 or 5 s)
}

func defaultSettings() Settings {
	return Settings{Theme: "amoled_dark", Glass: defaultGlass(), LiveMs: 1000, WinW: 0, WinH: 0, Page: pageClips}
}

func settingsPath() string {
	d := os.Getenv("APPDATA")
	if d == "" {
		d, _ = os.UserConfigDir()
	}
	return filepath.Join(d, "Clipper", "app.json")
}

func loadSettings() Settings {
	s := defaultSettings()
	if b, err := os.ReadFile(settingsPath()); err == nil {
		json.Unmarshal(b, &s)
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
	settings Settings
	done     chan error
}

var saveCh = make(chan saveRequest, 1)

func writeSettings(s Settings) error {
	b, err := json.MarshalIndent(s, "", "  ")
	if err != nil {
		return err
	}
	p := settingsPath()
	if err = os.MkdirAll(filepath.Dir(p), 0755); err != nil {
		return err
	}
	if err = os.WriteFile(p+".tmp", b, 0644); err != nil {
		return err
	}
	return os.Rename(p+".tmp", p)
}
func (u *UI) saveForUpdate() error {
	done := make(chan error, 1)
	saveCh <- saveRequest{u.settingsSnapshot(), done}
	return <-done
}

func init() {
	go func() {
		for req := range saveCh {
			err := writeSettings(req.settings)
			if req.done != nil {
				req.done <- err
			}
		}
	}()
}

func saveSettings(snapshot Settings) {
	s := saveRequest{settings: snapshot}
	select {
	case saveCh <- s:
	default: // a save is pending: replace it with the newest
		select {
		case <-saveCh:
		default:
		}
		select {
		case saveCh <- s:
		default:
		}
	}
}

# Clipper 1.85

Clipper records your Windows desktop or a single game, keeps a replay buffer for instant clips, and lets you trim, blend
(motion blur), export and share videos. It runs without an installer: one executable holds the Go interface and the C++
capture, encoding and rendering engine.

## Contents
- [Quick start](#quick-start)
- [Requirements](#requirements)
- [The window](#the-window)
- [Recording](#recording)
- [Games](#games)
- [Game Capture](#game-capture)
- [Overlays](#overlays)
- [Frame blending (motion blur)](#frame-blending-motion-blur)
- [Getting the best blur](#getting-the-best-blur)
- [Keeping recording light](#keeping-recording-light)
- [Exports](#exports)
- [Sharing](#sharing)
- [Library](#library)
- [DaVinci Resolve](#davinci-resolve)
- [Themes and liquid glass](#themes-and-liquid-glass)
- [How the app stays smooth](#how-the-app-stays-smooth)
- [Files and folders](#files-and-folders)
- [Interrupted saves](#interrupted-saves)
- [Discord](#discord)
- [Closing Clipper](#closing-clipper)
- [Updating](#updating)
- [Troubleshooting](#troubleshooting)
- [Building from source](#building-from-source)
- [Licenses and credits](#licenses-and-credits)

## Quick start
1. Start `Clipper.exe`. Clipper unpacks its engine under `%LOCALAPPDATA%\Clipper\engine` and checks for updates.
2. On first launch, choose **Simple setup**, or open **Settings → Simple setup** (at the top right) at any time. Pick a save folder,
   display, capture method, resolution, frame rate, replay length, shortcuts, audio devices and recording quality. Use
   **Back** and **Next** to review your choices.
3. Press **Apply** at the end of the guide to use your choices. The first page can also save where NVIDIA ShadowPlay does,
   with a subfolder per game.
4. With the replay buffer on, press **Alt+F10** (the default) or **Save clip** to save recent footage. Use **Record** and
   **Stop** for a longer recording.
5. Find saved videos in **Library**. To edit, open a clip in **Clips**, trim it and choose **Blur now** or
   **Export only**.

## Requirements
- **OS:** Windows 10 or 11, 64-bit.
- **NVIDIA:**
  - Recording and exports use NVENC; the editor and thumbnails use NVDEC. Driver 522 or newer is needed (NVENC API 12.0).
  - Blending runs as CUDA kernels compiled for `sm_52`, so a GTX 900 series card or newer.
  - AV1 output needs an RTX 40-series card or newer.
  - Full-colour 4:4:4 recording needs a GPU whose NVENC encodes 4:4:4.
- **AMD / Intel:**
  - Recording uses the GPU's own HEVC or H.264 encoder through Windows Media Foundation.
  - Blurring runs on the GPU through OpenCL, which comes with the graphics driver: AMD cards from about 2014 on, Intel graphics from about
    2015 on. The first blur prepares the GPU's own version of the kernels once. Before a blur uses the GPU, a small scene is blurred on both the GPU and the
    CPU, and the GPU is only used if they agree. Otherwise the CPU does the blur, which takes much longer, and the result's comment says why.
  - These paths follow Microsoft's, AMD's, Intel's and Khronos' documentation and were checked in software. They haven't been tested on AMD or Intel hardware.
  - Only on NVIDIA: AV1 exports, 4:4:4 recording and constant quality (CQ).
- **Laptops with two GPUs:** Clipper records with the GPU the screen is wired to and blurs on the NVIDIA GPU if there is one. Not tested on such a laptop.

## The window

By default, closing the window sends Clipper to the system tray; in Settings you can choose to exit on close instead. The
tray menu can reopen Clipper, save a replay, start or stop recording, toggle the buffer or exit.

In the tray with the replay buffer off and nothing left to do (no recording, blur, upload or watch folder), Clipper rests: its
engine closes and the app sleeps without a single timer until Windows has something for it. Opening it, the tray menu or
starting Clipper again wakes it within a second, with the page, the clip list and the open clip as you left them.

Drag empty header space to move the window or double-click it to maximize. The minimum window size is 900 × 600 at 100%
display scaling. The page tabs stay centred on every page; on narrow windows the buttons on the right shorten their labels
first, then the tabs switch to icons. Buttons without room for their whole name use a shorter one, and the clip controls take
two rows.

**Across the top:**
- The page tabs: Home, Clips, Live, Library, Recording, Themes and Settings. **Ctrl+1** to **Ctrl+7** switch pages (hold
  Ctrl a moment to see the numbers). A tab switches the moment you press it.
- **Replay buffer**: the switch that turns clipping on or off.
- **Save clip** and **Record**. Record turns into **Stop** while recording.
- The light in the corner shows what's running. Hover over it to see the recorder's own words, such as how long it's been
  recording.

| Light | Meaning |
|---|---|
| Slow red pulse | Recording |
| Steady green | Replay buffer running |
| Dim | Idle |

The bottom status line is hidden by default. In Settings, turn on **Status line at the bottom** to see the latest
engine message. Hover over a control for help.

### Home
Home is the page Clipper opens on: your screen, as large as it fits, and beside it a panel exactly as tall. Over the screen is the overlay
toolbar (**Show screen**, **Add overlay**, **Layers**); a click on the empty view shows the screen too. The panel has the replay buffer's
state, **Save clip**, **Record**, their hotkeys, the frame rate and the clip length, and at its foot **All recording settings**, which opens
the Recording page. Turn on **Save folder and audio devices on Home** (Settings → Interface) to have those there too, or turn off **Home
page** to hide the tab.

While a game with its own settings is running, a card under the screen shows its name and its own **FPS**, **Clip s**,
**Mbps** and **CQ**, editable right there, plus **Use Game Capture** with its method and a status light (see
[Game Capture](#game-capture)). **All games…** opens the full list on the Recording page. **Hide settings** folds the card away and **Show
settings** brings it back; Clipper remembers which.

**Show screen** previews what's being captured. It's off each time Clipper starts; capture and live overlays work the same
either way:
- With the replay buffer or a recording running, it shows the capture itself (game, pointer and live overlays as they're
  recorded).
- With the buffer off, Clipper captures the chosen monitor just for the view with Windows Graphics Capture (Desktop
  Duplication where that isn't available), without an encoder. It runs only while the view is shown.
- The list at the right end of the toolbar sets the preview's frame rate. **Match monitor** (the default) follows the refresh
  rate of the monitor Clipper's window is on, also when you move it to another one. Or pick 30 to 360 fps, or **Custom…** to
  type any number. The preview never goes above that monitor's refresh rate or the frame rate you record at: recording at
  144 fps, it runs at 144 on a 360 Hz monitor and at 60 on a 60 Hz one. It doesn't change what's recorded.
- Watching doesn't take frames from the recording. The capture thread makes one copy on the GPU for each picture shown, and
  a thread with its own GPU device does the rest: scaling to the view's size, reading back and handing over. If the GPU is
  too busy for the preview, the preview skips pictures, not the recording. A still screen sends nothing new.
- A separate thread in the app draws the preview in step with the monitor's refresh. When you record at one and a half times
  the preview's rate or more, each frame is taken just in time for the refresh that shows it, so the preview is as close to
  live as copying a picture allows. The higher the recording rate, the shorter the delay.
- With monitors of different refresh rates, drawing on the slow one can make windows on the fast one stutter, depending on
  Windows and the graphics driver. Clipper has two ways to draw the preview (Direct3D, or a plain Windows copy).
  The first time you use it with a pair of refresh rates, it measures for half a second what one costs the desktop, tries
  the other if that's too much, and remembers the best. `app.log` has the measurements.
- While a menu, a dialog or the **Layers** list is over the preview, it runs at up to 30 fps.
- If the picture ever stops updating while capture runs, the view restarts itself within about a second.

### Clips
Everything for one clip: pick it, trim it, preview the blur, choose its audio tracks, and blur or export it. The view
only ever shows full-sharpness frames (up to 1920 px wide). Wherever the playhead goes, the frame there is decoded: a
step forward carries on from the last frame, a jump shows the keyframe before it at once and then the exact frame,
and the last 16 are kept. While the playhead is dragged, what has been decoded on the way is kept too (20 pictures a second of clip, in half
size, up to 80), so going back over it shows each picture at once, and the exact frame as soon as the pointer rests. **Play** plays the clip at its own frame rate (a 1000 fps recording at 1000 fps), decoded
ahead and put up as each frame is due; late frames are dropped, never the clock. Closing or removing a clip lets go
of its file at once.

**Your clips (top):**
- A row of cards, newest first, each with a picture from the clip, its game or name, when it was made and how it's doing: a dot is amber
  while it waits, green when it's done (with the video's rate and size) and red when it failed; a bar shows a blur that's running. Turn
  the wheel over the row to go along it. The picked card is filled like the open page's tab, and the fill slides to the next one you click. **Add…** brings videos in, and so does dropping them on the window.
- The **×** on a card takes the clip out of the row; the file stays. **Clear done** takes out the finished ones.
- Opens .mkv, .mp4, .mov and .m4v files with H.264, HEVC or AV1 video, from Clipper, OBS or anything else. OBS's **Hybrid MP4** and
  fragmented MP4s work too, also one that was cut off by a crash or a power cut: everything up to there is used. Sound can be AAC, Opus,
  FLAC, AC-3 or PCM. AV1 is decoded by the GPU from the RTX 30 series on; on any other GPU, and for 10-bit AV1, by the FFmpeg that
  comes with Clipper, which takes longer.
- A clip whose file is gone (deleted or recycled from the Library, or in Explorer) comes off the list within a second.
- Drag a selection box or Ctrl+click to pick several clips. Right-click a clip for *Open file*, *Open export* (done clips only), *Show in folder*,
  *Copy file* and *Create link*.
- **Sequence queue** under **More options** joins two or more successful exports from the current **Blur queue** run in queue order. It saves an additional `Sequence_….mkv` beside the first output and keeps every individual export. Compatible outputs join without re-encoding. Mixed formats use H.264 at the first output’s dimensions and stereo audio, with silence for clips without sound. Cancelled or failed batches skip the join. The separate Sequence editor still works independently.
- The row of clips, each clip's trim, volumes and file name, and the open clip survive a restart of Clipper's engine.

**The view (under them):**
- One view of the clip, played by the same player as the Library's: with sound at your track levels, every speed, zoom
  (scroll to zoom into the spot under the pointer, drag to move) and single frames (Q and E). Press **Preview blur** (or **P**) and a second view opens with 2.5 s of blur rendered around the
  playhead. The two views sit side by side in a wide window and stacked in a tall one. Close the second view with its ×,
  or keep it open from Settings.
  Zooming the original or its blur preview zooms both into the same spot. The live picture of a running blur zooms the same way,
  here and on **Live**, at any live rate.
- Under the view is the timeline: the clip's filmstrip, each audio track's waveform (dimmed when left out), the blur
  preview's range and the playhead. Click or drag on it to seek: the playhead stays exactly where you put it. Drag the handles at its ends to
  trim.
- Under that are play, mute, the master volume, the playback speeds, set start, set end, clear trim and the blur preview.

**The panel (right)** goes from top to bottom the way a clip is made. What's set once in a while is folded away under a line that says what
it's set to; click the line to open it. Clipper remembers which ones you keep open.
- **Blur:** the config (1, 2 or 3; a star marks your favorite; scroll over its name to go to the one before or after), Edit config, Auto config, Smart Blur and, under it, Smart Blur Quality and Turbo. (Drag lock, blend as light and the pixel debug view are in the
  config: `drag lock: true`, `blend as light: false` and `pixel debug view: false` under `- clipper`.) The sharp HUD is always on.
- **Sound** (with a clip open): drag each slider to change its volume for blur, export and sequences. 0% removes the track, 100% keeps the original level and 200% doubles it. Use **Mono** beside a slider to send that track to both ears in the export. When two tracks carry the same voice and one of them is late, **Sync** shows up beside Mono on
  the late one: it lines it up in what you hear and in every export, and pressing it again takes that back. The clip itself isn't changed. It's offered only
  when the match is certain and the delay stays the same from start to end, on FLAC and PCM tracks (Clipper's own recordings). Tracks that cannot be decoded have only off and original levels.
- **File:** the output filename, size (with a Custom size slider), file type, 4K, copy when done and auto-create link. The
  filename shows the suggested name: enter your own, or clear the field for the automatic one. The format determines the
  extension.
- **More options:** AV1 (smaller files, RTX 40-series and newer), date exports now, delete original after export,
  Sequence queue and [Config chain](#config-chain). Opening it scrolls all of it into view. Its line says how many are on.
- **Sequence** joins clips into one video: see [Exports](#exports).
- **Blur now**, **Add to queue** and **Export only** (export without blur). Everything stays where it is when a blur is done, so you can pick another config and
  blur the same part again. Each result gets a name of its own (`… (blur).mkv`, `… (blur) (2).mkv`); no earlier one is replaced. Once the blur is done and the export runs, the live view goes blank and says "Blur done - exporting...".
- **Blur queue** comes up over **Blur now** while clips are queued, and blurs all of them. While a blur runs it's two buttons: **Cancel** (stops it
  and deletes the unfinished file) and **Keep progress** (stops it where it is and finishes the file properly as `... (partial)`, audio cut
  to the same length, ready to watch; with Turbo that's what is in one piece from the start; waiting clips stay in the list).
- **Copy**, **Link**, **Folder** and **DaVinci** at the foot take the picked clip somewhere: a done clip's export, any other clip (raw recordings
  too) as it is. Copy puts the file on the clipboard, Link uploads it and copies the link, Folder shows it in Explorer.

**Keys:**

| Key | Action |
|---|---|
| Q / E | One frame back / forward |
| Left / Right | The same. Hold Shift for 1 s steps, Ctrl for 10 s |
| [ / ] | Slower / faster playback |
| Home / End | Jump to the start / end |
| Space | Play or pause |
| M | Mute |
| I / O | Set start / end |
| P | Preview blur |
| A | Add to queue |
| Delete | Remove |
| Ctrl+C | Copy file |

The keys work whenever you aren't typing in a box.

### Live

Watch an active blur and its progress in **Live**. The list above the picture sets how often it refreshes: Off, every 1 s, every 0.5 s or every frame. With "every frame" the picture is always the newest one made, in the clip's own order. Lower rates reduce preview work. The bar under the picture is the clip from end to end, filled up to the frame you see. Turbo works on several stretches at once: they fill side by side, and the picture is always the newest frame of the first one that's still being made, marked on the bar. **Cancel** and **Keep progress** are beside the list. The export after the blur has the bar to itself. **Settings → Interface** can also show progress as numbers.

Clips can show the render in the clip player too; Clipper asks the first time. The list beside **Layers** on the Clips page turns it on or off and sets how often it refreshes; off there leaves the Live page on. Clipper remembers your choice across updates.

### Clip alerts and sounds

Under **Settings → Sounds and alerts**, choose from 20 clip sounds and 10 sounds each for recording start and save. Use **Preview** to
try a sound or **Off** to silence that event. Use the arrows beside a sound to hear the previous or next choice. Sounds
play through the Windows default output and may be captured with desktop audio. A burst of clip saves plays one sound
until there's a pause of at least 750 ms.

Enable **Show when a clip or recording is saved** and choose one of six screen positions. The "Clip saved" popup shows
the moment you press the key, even when the clip takes a few seconds to finish (joining footage from before a game
started, drawing overlays in). A green dot marks a saved clip. A pulsing red dot indicates recording start and fades into a
check mark on save. The overlay stays hidden if Windows cannot confirm capture exclusion.

### Recording page
**Basics** at the top is always out: resolution, frame rate, clip length, quality (or bitrate), and what that comes to in MB a minute. Under
it are six folders (Capture, Encoding, Audio tracks, Hotkeys, Folders, Games), in two columns where there's room, each with what's set in it
at the moment. Press a folder's head to open it, and again to shut it.

Together they hold the monitor, capture method, cursor, buffer mode, codec, rate control, highest bitrate, preset, full-colour 4:4:4, audio
format, hotkeys, save folder, watch folder, the Explorer menu, the recorded audio devices and every game's own settings. Changes are used at
once, or when a running recording stops. Footage already in
the replay buffer is kept. The recording FPS is also on **Home**, under **Save clip** and
**Record**: scroll or drag its wheel, or click it and type. It only takes effect with **Apply** at its right, which
lights up while the rate shown isn't the saved one.

**Audio tracks** defaults to desktop audio. Add a microphone to include your voice. The **+** opens a list of your audio
devices; each one you pick becomes a track, and the **+** moves below it. Drag a track by its handle to reorder; each has
its capture volume, a level meter, a Mono switch and a **×** to remove it.

In **Audio tracks** or Simple setup, **Mix replay clips into one audio track** combines the devices so you hear them together in
any player that supports the clip. Where the devices together would be too loud, the level is eased down just before the peak
instead of clipping. Leave it off to edit each device separately. Full recordings keep separate tracks.

### Themes and Settings
See [Themes and liquid glass](#themes-and-liquid-glass).

**Settings** holds the app itself on one page: startup and tray, interface, updates and files, sounds and alerts, keyboard shortcuts, sharing links and Ultimate Windows Utility, with **Simple setup** beside the search box. Search by feature; it also finds what's on the Recording page.

Choose **Keyboard shortcuts** to reassign navigation, playback, trim, queue and Library commands. Global capture shortcuts are separate.

**Not getting enough fps?** gets [Ultimate Windows Utility](https://github.com/ImperialOverlord/UltimateWindowsUtility), an app that optimizes Windows 11: **Download** saves the .exe of its newest release in your Downloads folder, checked against the release's own checksum, and **Show in folder** takes you to it. Clipper doesn't start it. Until there is a release, it says so.

**Startup and tray:** **Start Clipper with Windows** has the replay buffer and hotkeys ready from sign-in. It starts in the tray unless **Open the window when it starts with Windows**, shown while it's on, is on too.

**Recording → Folders → Save blurred videos to a custom folder** lets you select a folder for future blurred videos: turn it on, then press the button under it. Until you choose a folder, or while the switch is off, videos save beside their sources. Turning it off keeps the folder choice. Plain exports retain their usual locations.

**Recording → Hotkeys → Replay shortcuts and extension** lets you bind up to eight extra replay lengths in seconds. The longest requested length plus the extension window determines buffer duration. Set extension to 0 for separate saves. With extension enabled, repeating the same length inside the window from the first press can extend that file if its beginning is still buffered and the file hasn’t changed. A successful extension uses the Clip extended alert and a variation of your chosen sound when enabled.

**Recording → Audio tracks** also sets each device's volume for new recordings and replay audio: drag the slider in its row, or type a percentage from 0 to 300. 100% preserves the incoming level. The Recording page estimates data per minute, replay size and free minutes. Allow extra free space to finish a recording. Quality-based encoding varies with the scene.

Menus with more choices than fit show a scrollbar. Use the wheel over the list, drag the thumb or click the track. The page behind the menu stays still.

## Recording
- **Capture methods:**
  - **Windows Graphics Capture** is the default. It queues every update with the time Windows made it, so none are lost
    when Clipper is a moment late. The pointer is left out of Windows' picture and drawn by Clipper into each frame, so
    the mouse never lags while capturing.
  - Above 60 fps, Graphics Capture needs Windows 11 24H2 or newer: before that, Windows gives it 60 updates a second at most,
    so Clipper records with Desktop Duplication there and says so. Graphics Capture stays selected.
  - **Desktop Duplication** uses DXGI. Try it if Graphics Capture is unavailable or unreliable on your system.
  - **Game Capture** takes only one game, per game: see [Game Capture](#game-capture).
- **Fullscreen games:** Graphics Capture makes Windows draw the mouse pointer, and Windows draws nothing over a game that owns the screen (exclusive fullscreen): its
  picture would stop and the pointer would be gone from your own screen. So while the program in front fills its screen, Clipper reads the screen with Desktop
  Duplication, which leaves the pointer alone, and goes back to Graphics Capture a second after. The recording carries on through the change.
  - Some Windows 11 PCs with two or more screens can't duplicate a screen a game owns. There Clipper makes the game's window one pixel taller, off the
    screen: the game looks the same and stays in front, but Windows shows it like a borderless window, and that can cost it a few frames per second. It's put back
    when recording stops or you leave the game.
  - Changing resolution, refresh rate or HDR, moving the game to another screen and a game restarting its graphics are followed the same way. A capture that has gone quiet while you're
    playing is opened again within about 1.5 s.
- **Frame rate:**
  - From 1 to 1000 fps, for the main setting and for each game. Clip times are kept to the millisecond, and every frame up
    to 1000 fps keeps its own exact time.
  - The encoder's top level caps the rate at large sizes: about 2000 fps at 1080p, 1160 fps at 1440p and 515 fps at 4K.
    Clipper records at the most it allows and says so.
  - Screen capture only gets frames as fast as Windows composes the desktop (at most the monitor's refresh rate, and only
    if the game draws that many). Game Capture's hook takes the game's own frames, so it can record faster than the
    monitor.
  - A busy encoder can still miss frames. A saved clip's message says how many are missing and which rate would keep every
    frame.
- **Recording codec:** HEVC or H.264, in Matroska (`.mkv`). NVIDIA GPUs that encode 4:4:4 can record **Full colour (4:4:4)**.
  4:4:4 clips can be scrubbed, trimmed (they stay 4:4:4), blurred and exported to a size on a GPU that decodes 4:4:4 (RTX 20
  series and newer). Blurred and size-limited videos come out 4:2:0, which every player opens, with the colour reduced once at the very end.
- **Rate control:**
  - *Quality* (constant quality, CQ 1-51, default 24) uses the bitrate as a cap.
  - *CBR* (constant bitrate) records at exactly the bitrate.
  - On AMD / Intel, Quality becomes capped VBR.
- **Replay buffer:**
  - The replay buffer keeps recent encoded video and audio in RAM by default; the temporary file option reduces RAM use.
    RAM use follows what's actually buffered (bitrate × length), not a fixed worst case.
  - The buffer holds the longest clip length any game asks for, so switching games never shortens it.
  - A watchdog restarts capture that stopped delivering, retries failed starts and can switch capture methods. Graphics Capture
    that goes quiet while you're using the PC is opened again.
  - The buffer outlives Clipper's engine: if the engine crashes, hangs or is ended, the app starts it again and the next clip
    still reaches back to before that. A clip that was being saved at that moment is saved after all.
  - Footage from before a restart (a game starting, a settings change, a driver reset) is kept. A clip that reaches back
    past it is joined into one file at the active game's settings; the parts are prepared in the background as soon as
    they're kept, so the save is quick.
- **Clips:**
  - Named after the game in front, e.g. `Overwatch 2_YYYY-MM-DD_HH-MM-SS.mkv`, or `Desktop_…` outside a game (see
    [Games](#games)). If that name exists, `_2`, `_3` and so on are added; nothing is overwritten.
  - The start snaps to a keyframe. Clipper records one every 2 s.
  - A clip that needs joining or overlays drawn in is finished in a hidden `.clipper-tmp` folder on the same drive, then
    moved into place complete, so a half-made file never appears. A file briefly held open by antivirus or the indexer is
    retried for up to 15 s.
  - Pressing **Save clip** again soon after extends the same clip when nothing else changed.
  - If the save folder isn't available (drive unplugged, full, read-only), the clip goes to `Videos\Clips`, or to a
    `Clipper` folder on the drive with the most room, and the status line says so. While no drive takes it, Clipper keeps
    trying for several seconds with the clip held in memory.
  - Many clips can be saved in a row: each is safe on disk at once, and joining or encoding them takes turns.
  - A shortcut that another program has taken still works: Clipper watches the keys itself until it's free.
- **Record:**
  - Records from the moment you press it until you press it again. The replay buffer keeps running, so you can still save
    clips during a recording.
  - The result is `Overwatch 2 recording_YYYY-MM-DD_HH-MM-SS.mkv` (`Desktop recording_…` outside a game), a normal clip in
    every other way. It belongs to the game that was in front the longest while it ran.
  - It starts at the last keyframe, up to 2 s before you press.
  - Until the recording is finished, the save drive needs about twice the recording's size free.
  - If the drive fills up or stops responding, the recording is finished there and carries on in a new file on another
    drive. If capture is interrupted (the PC locked, a driver update, Clipper's engine restarting) or the PC sleeps, it is
    saved up to that point and carries on in a new file as soon as capture is back.
  - When Windows shuts down, the recording is finished first; what doesn't fit in the time Windows gives is finished the
    next time Clipper starts. The same goes for clips and recordings cut off by a crash or a power cut.
- **Audio:**
  - Any number of tracks, each from an output (loopback) or an input, each named after its device inside the file.
  - Saved as 48 kHz, 16-bit, lossless FLAC (or PCM). Devices at another rate are resampled. Where a device's sound breaks
    off and comes back, it fades over 2 ms instead of clicking.
  - A track can be recorded as mono, so both ears get the same sound.
  - Each device's volume (Recording → Audio tracks) goes from 0 to 300% for new recordings and replays. The meters show every
    listed device's level right away, also with the buffer off.
- **Cursor** controls whether the pointer appears in captured footage. Clipper draws the pointer only while Windows is
  showing one, with every capture method: a game that hides it is recorded without it. The pointer's exact path is saved
  along with the video, and the blender uses it to draw clean pointer streaks. The path stays with a clip that's joined
  across a game switch, brought to a game's frame rate, given overlays, cut without re-encoding or recovered after a crash.
- **Keeping up with the frame rate:** if the encoder is too slow for the frame rate you set, Clipper moves to a faster
  encoder setting on its own (a faster preset, then no B-frames) so no frames are lost. The quality target stays the same;
  files get a little larger. It starts from your own preset again the next time Clipper opens. A recording in progress is
  never cut for this: the next one uses it.
- **GPU priority:** while a game is in front (one Clipper knows, or any program covering the whole monitor except browsers and
  video players), Clipper's GPU work runs at high priority so frames aren't dropped; on the
  desktop it runs at normal priority so dragging windows stays smooth.

## Games

**Recording → Games** lists every detected game, and Desktop for everything else, each with its own **FPS**, **Clip s**,
**Mbps**, **CQ** and **Game Capture**. Blank uses the main Recording settings.

- **Detection:** Clipper watches the running programs, not just the window in front. If a game is already running when
  Clipper opens, or starts while it runs, its settings apply within about a second, before its window even shows. A game
  protected by anti-cheat is still found by its program name.
- **Locked while it runs:** capture keeps a game's settings for as long as the game runs, in front or not. Tabbing out to
  the desktop doesn't restart the encoder, so clips stay whole. If several games run, the most recently started one wins;
  when it closes, Clipper goes back to the other one, then to Desktop.
- **Where a clip goes** follows what's in front when you save: the game's folder when you press the key in game, the
  Desktop folder when you save from the desktop or Clipper.
- **Footage from before a game started** is joined into its clips at the game's settings, as one file.
- **One game, one entry.** A game keeps its number, name, color, settings and folder wherever it runs from. Minecraft Java is one game with every launcher and version
  (the official launcher, Modrinth, CurseForge, Prism): a Java program is asked what it's running, so other Java programs aren't taken for it. A program Clipper
  can't be sure about stays unknown until you add it. Several can run at once; the one in front is captured.
- **Rename a game:** click its name under **Recording → Games**, type and press Enter (Esc cancels). Giving it another game's name combines the two after asking.
- **Combine and split:** open a game in **Game folders…** to see the places it runs from. **Split** makes one of them a game of its own, and **Undo** takes
  back the last change. Your choice always counts over what Clipper finds.
- **Clips never move.** Renaming, combining and splitting games, and choosing another folder, change only where new clips go and how the Library groups them.
- **Clips know their game.** Clipper writes the game into each file's Comments (`Game: Minecraft [clipper-game:…]`), and blurs, trims and exports take it along, so a clip keeps its game and color
  when it's renamed, also in Explorer. For files that can't carry it (older clips, WebM), the Library remembers it by size and date. To
  change it, right-click a clip and choose **Game: …**; the file isn't touched.
- **Organize clips by game** (on by default) saves clips and full recordings in each game's own folder. Recognized games use names like
  `Apex Legends_2026-12-14_05-09-12.mkv`, even in the default folder; custom apps use their folder name; everything
  outside a game is `Desktop_…`.
- **Color clips by game** puts a faint background behind each clip in the Library in its game's color, taken from the
  icon of the game's `.exe`. It works for every scanned, detected or added game. Click a game's color in the list, or
  right-click a clip, to pick another with the color wheel; **Use the icon's color** goes back.
- **Scan, add apps and choose folders…** finds installed games (Roblox, Steam, Epic and common folders) or adds an app's
  `.exe`. Exact executable matches take priority over installation folders. Use the game process, not its launcher. Pick a
  game to rename its folder, choose its location, use the default save location, or set **Use Desktop settings for this
  app** to ignore it without losing its profile. Duplicate profiles for one game (two Roblox installs, Bloxstrap) are
  combined into one; the folder of the oldest is used from then on, and you can change it. Changes affect future clips only.
- New Roblox version folders under the same installation are recognized as the same game.

## Game Capture

Per game, **Game Capture** captures only that game while it's in front, instead of the whole screen. Set it in
**Recording → Games** or on the Home card (the two are the same setting):

| Method | How it works | Risk |
|---|---|---|
| **Off** | The screen, as chosen in Recording. | None |
| **Window** | Windows Graphics Capture of the game's window only. Nothing is loaded into the game, and windows over it don't show. | None |
| **Hook** | Clipper's `hook48.dll` is loaded into the game and takes each frame as the game presents it, straight from the GPU (Direct3D 11 and 12, and OpenGL through `WGL_NV_DX_interop`), like OBS's Game Capture. | **Games with anti-cheat may ban you.** |

- **Game Capture** stays as you set it for each game until you change it.
- **Hook warnings:** turning Hook on shows two warnings, one after the other, each with its accept button held for 5 seconds.
  Cancel works at once and changes nothing. Only use Hook for games without anti-cheat, such as Minecraft Java.
- **The light** beside **Use Game Capture** on Home: green *Hook active* or *Window capture active*; amber *Hook loading…*
  or *Hook failed · window capture*; grey *Waiting for <game> in front*.
- **Switching:** capture moves to the game the moment it comes to the front and back to the screen when it leaves (a change
  holds 80 ms first, so quick alt-tabbing doesn't restart anything). Only one capture runs at a time: the screen's stops
  while the game's runs, and a hook takes over only once its first frame is in, so nothing freezes in between.
- **The hook does as little as it can in the game:** a frame the recording doesn't need costs a look at the clock. A frame it does need is one copy on the
  GPU, queued behind the game's own work; the game's thread never waits for the graphics card. A fence says when the picture is finished, and only then does Clipper read it. Nothing is
  read back to the CPU. Where a driver's OpenGL can't share a picture with Direct3D without waiting (Intel's), a thread of the hook's own does the sharing and the
  waiting. SwapBuffers is caught through the game's import tables, so the game's code isn't patched. It needs Windows 10 1703 or newer.
- **Fullscreen:** when the game's window covers the captured monitor (borderless or exclusive), Window mode captures the
  screen instead, which is the same picture. The hook follows a game that makes its graphics anew (another resolution, in or out of fullscreen), and one that stops
  delivering is set up again.
- **When it can't:** a 32-bit game, Direct3D 10 or Vulkan, a driver without OpenGL sharing, a game on another GPU, or a
  game that blocks loading: Clipper says why and uses Window capture for that game.
- **Leaving:** when Clipper closes, or if it ever stops unexpectedly, the hook removes itself, frees what it made and
  unloads from the game.

## Overlays

On **Home** or **Clips**, choose **Add overlay** for a picture, transparent graphic, animated GIF, video or web page. Drag a
layer to move it. Drag its lower-right handle to resize. **Layers** lists every overlay with a switch per layer (off keeps
it but neither shows nor records it), plus size, front, retry and remove buttons. Media loops from its start time with its
audio muted. Video and GIF overlays preview at their own frame rate in up to 1280 px.

**Live layers** (added with **Show screen** on) are part of what's captured: the engine draws them into the frames on the
GPU as they're recorded, so every clip and recording has them in place. If the GPU can't, they're drawn into each clip
right after it's saved. Live layers are recorded with **Show screen** on or off and last until removed; Clipper restores their positions, sizes and sources on startup
(Windows protects the layout and browser URLs for your account in `scenes48/live-layout.dat`). Moving or resizing a live
layer commits the new placement when you release the mouse.

**Layers on a saved clip** (added in Clips with a clip open) are kept beside the clip, not in it. The Clips renderer first
processes the clean video, then composites visible layers in order at the matching source times. The overlay pass
re-encodes video and copies audio; size targets are approximate. The final filename, automatic sharing and original
recycling wait for the overlay pass. A failed pass leaves the base available and writes diagnostics to
`%APPDATA%\Clipper\scenes48\render-error.txt`. Layout, media references and timestamped transparent browser images live
under `%APPDATA%\Clipper\scenes48`, keyed to the source path; keep that folder, the source and any linked media in place
until export. Browser images are only written while the overlays can't be drawn as they're recorded, and ones no saved layout
uses are removed when Clipper starts.

### Web browser

1. In **Clips → Add overlay → Web browser**, paste a trusted HTTPS or local HTTP widget URL and click **Add**. Clipper opens the live screen preview for future captures. Wait for the widget to load before saving a clip.
2. Drag it into place and resize it with the lower-right handle. Press **×** on its row in **Layers** to remove it. Hiding the preview keeps the layer: it's still recorded. Switched on, it's in what's recorded at once, whether the screen is shown or not. A page that needs a browser takes about a second to come back, and switching its layer off closes that browser completely. The browser runs only while the replay buffer or a recording is on, or the preview is on screen; otherwise it closes after a few seconds and is back about a second after it's needed.
3. Record or save a replay. Open the resulting clip and choose **Blur now** or **Export only**. Share the exported video to include the widget.

For [GirlGlock Input Overlay](https://overlay.girlglock.com/), start **input-overlay-ws** on the same PC and copy the generated browser source URL with its local port. When Clipper asks, choose **Allow & remember** only if you trust the site. This lets that origin reach services on this PC for this layer, including the input server. The permission is scoped to that site and layer and restored when Clipper starts. Remove the layer to revoke access. Each browser session uses a temporary profile. Cancel leaves your URL in the editor. If a browser layer fails, press **↻** (Retry browser) on its row in **Layers**. A failed initial connection retries once automatically.

Clipper draws an Input Overlay link itself, without a browser: its page is opened once, for a few seconds, to take a picture of every key, button and the mouse pad, idle and pressed (kept in `scenes48/input`; taken ahead of time for a layer that's switched off). From then on Clipper listens to input-overlay-ws, puts those pictures together up to 60 times a second, draws the mouse trail, and does nothing at all while nothing is pressed or moved. The layer is there the moment it's switched on. If input-overlay-ws isn't running, the live preview says so (a clip never shows that) and Clipper connects when it is. Links with gamepad parts, analog key depth, an input history, side buttons in one block, the mouse distance or an animated mouse pad run in the browser like any other page.

Every other page runs in a browser: a muted, isolated Chrome session with Edge as a fallback. One of those browsers must be installed in its standard Windows location. Clipper clears the page and body backgrounds. Elements drawn by the widget itself can still be opaque. The browser viewport is 800 × 450 and its picture refreshes up to 60 times a second. Use a URL intended for browser sources. A keyboard display needs a service that supplies its own input. Clipper does not forward game keypresses, mouse input or your normal browser cookies to the page. Pages requiring focus or a login may not work. Only load pages you trust.

FFmpeg and ffprobe are included in Clipper. They unpack on demand under `%LOCALAPPDATA%\Clipper\media`. No PATH setup
is required.

## Frame blending (motion blur)
It runs on NVIDIA GPUs through CUDA and on AMD and Intel GPUs through OpenCL, with the same calculations; without either, on the CPU.

Clipper blends high-frame-rate clips into smooth motion blur on the GPU, configured like Blur:
- **Configs:** three Blur-format configs, `blur-config.cfg`, `blur-config-2.cfg` and `blur-config-3.cfg` in
  `%APPDATA%\Clipper`. *Edit config* opens the config window over the app:
  - Every setting is a row, and one highlight glides to the row under the pointer. A row opens a wheel of every value it takes; it scrolls endlessly (it wraps round), a
    mouse-wheel notch moves one value, a drag flings it and it settles on a value. Up / Down move the open wheel.
  - Every change is written to the file at once (it stays in Blur's format, so Blur can read it, and edits made in
    another editor show up in the window). *Open file* opens it in Notepad. The 1 / 2 / 3 switch picks the config.
  - With a clip open, *Preview blur* widens the window: the settings on the left, a 3 or 5 second blurred preview
    round the playhead on the right, which renders again by itself a moment after a setting changes. *Export
    preview* blurs and exports just that part.
  - Right-click 1 / 2 / 3 for *Copy to Config N* and *Reset to default...* (asked again before it's done).
  - The first time Clipper is ever used on a PC, all three start with the same ready-made config. Configs that exist are never replaced.
  - Drag the title to move it, any edge or corner to resize it; the full-size button (or a double click on the title,
    or F11) fills the app with it. Esc closes it.
- **The steps for each clip:**
  1. Optional deduplication of repeated frames.
  2. Clipper's own motion-compensated interpolation up to the *interpolated fps*.
  3. Blur's frame window and weights, sampled continuously along the motion between interpolated steps.
  4. Encoding with NVENC (HEVC, or AV1 with the AV1 box ticked).
- **Gap-free at every recording rate:** real frames alone are separate instants, and anything that moves fast shows them as
  layered copies, at 60 fps or at 1000. With **Auto config** or **Smart Blur** on, Clipper always blends continuously:
  each output frame is one unbroken streak covering its whole frame time, so consecutive frames' streaks meet with no gap
  and no layering.
- **Auto config** analyzes a sample of each clip's frames first (frame rate, size, how fast things move, repeated frames, the HUD, the recorded
  pointer and mouse) and sets:
  - **Interpolated fps:** a whole multiple of both the recording's and the output's frame rate (real frames sit exactly on
    steps, every output frame has whole steps), with at least 32 steps per output frame and at most 64 per pair of real
    frames. For example 60 → 60 uses 1920 or more, 600 → 60 uses 2400 and 1000 → 60 or 30 uses 3000.
  - **Blur amount:** the full frame time (a 360° shutter): the only exposure that leaves no gap at every speed.
  - **Dynamic exposure:** for recordings up to 500 fps, each output frame takes just the blur its own motion needs to close
    the gap, so slow scenes aren't smeared. A small fast thing (a bullet over a still scene) counts too. Above 500 fps a frame moves less than a pixel, too little to measure safely,
    and the full frame time is used.
  - **Deduplication:** turned on when a recording repeats frames (recorded faster than the game drew), with its range and
    threshold from the repeats it found.
  - Output fps, weighting, HUD and encoder stay as your blur config says.
- **Smart Blur** uses motion estimates from neighbouring frames to tell camera movement, moving objects and stationary
  interface apart. In a fast moment it can't follow, it smooths the motion field to avoid visible block edges; a fast moment
  it follows well keeps every edge. With Smart Blur on and Auto config off, a config with interpolation off still blends continuously.
  - **Smart Blur Quality** (it slides out while Smart Blur is on)**:** three stops, **Fast**, **Middle** and **Perfect** (the default). On graphics that are part of the processor (most Intel PCs) Fast is the one to use: Perfect takes many times longer there. They set how much work goes into each
    frame: how finely motion is searched and cleaned up, how closely streaks are sampled, how carefully edges and the HUD are
    told apart. **Fast** draws the blur a lighter way of its own, much quicker: a little softer, and where motion can't be told
    it smooths rather than guesses. **Middle** and **Perfect** draw every streak pixel by pixel and smooth only
    where nothing in one frame looks like anything in the next; Middle cleans up the motion once, Perfect twice and with a closer look for small things. The blur's
    strength is the same at every stop. Drag it, click a stop, or press Tab and use the arrow keys, Home and End. It applies to the next clip that's blurred and is kept
    apart from the three blur configs.
  - **Turbo** (off by default, under Smart Blur) uses as much of the PC as it safely can, at any stop, for when little else is
    open. The clip is blurred in several stretches at once and put together in order; each stretch first looks at the frames before
    it, so that it knows the HUD and the view by its first picture. The settings and the quality are the same as without. It works with every graphics card and without one, at every setting. Two stretches run at once from the start; how many
    are best is found by counting finished frames: one more is added while that makes the blur faster and leaves at least 2 GB of memory (or an eighth), 768 MB of graphics memory (or a tenth),
    processor threads and an encoder free, and dropped again when it doesn't. When what they've made ahead piles up, or a recording or the replay buffer starts (two at most then), the others wait. What was best is remembered for the next time. The comment in the finished video says how long the stretches ran together, how long the start took and how much work the processor had. Nothing is changed that outlasts the
    blur. If anything goes wrong the clip starts again without Turbo.
  - **Your mouse:** clips recorded by Clipper carry the mouse's movement. Where the view turns with the mouse, the turn's
    direction and speed come from it, corrected on the picture. How far a count of the mouse turns the view is learnt from the clip,
    and again when it changes (another sensitivity, aiming). Everything that doesn't move with the mouse keeps the motion found in the picture: other
    players, projectiles, your weapon, the HUD, a still scene under a moving cursor. Without mouse data, or with data that doesn't
    match, the picture alone decides.
  - **Turns that speed up or slow down** between two frames are blurred with that change, not at one even speed.
  - **Fast turns at low frame rates** are found on a small copy of the whole picture first, so a flick isn't mistaken for a scene cut.
  - **A weapon or a hand moving on its own** is followed as one solid thing, turning included: it leaves one even streak and doesn't come apart into
    squares. What it uncovers is taken from the frame before or after, where it can be seen.
  - **High frame rates** (240, 360, 480 fps and up): between two frames most of the picture moves as one, by a few pixels.
    Those parts are found once per pair of frames and drawn straight away, and the work goes to where things move differently.
    Each output frame reads only the recorded frames its own time covers.
  - **Small fast things** (bullets, casings, sparks, up to about 24 px across) are followed as things, not as blocks: each is
    found in both frames, paired one to one, and drawn as a streak along its way over a clean background. Icons that fade or
    change in place are told apart and stay put. This works while the view turns slowly (up to 24 px a frame).
  - **Things moving on their own in a fast turn** (hands, a weapon, another player) keep their own motion while the turn's is smoothed.
  - Something that spins far between two frames (more than about 15°) can still show faint copies: the frames
    in between were never recorded.
- **Smooth gradients:** with an automatic mode on, slow gradients (skies, fog, dark walls) get less than one level of fine
  noise as the blurred frame is rounded to 8 bits, so they don't show bands. That's only where one level is at least about four
  pixels wide; steeper gradients, detail and flat areas are left alone.
- <a id="config-chain"></a>**Config chain** (More options) runs two or three configs one after the other on a clip: it starts empty, **+** lists the configs to
  pick from, **×** takes one out, and the rows are dragged into order. With one in it, clips are blurred with that one; with none, with the config picked above. For example a 60 fps clip through a config at 360 fps, then one at 60, then one at 24. Each step works on what the step before gives, at its own config's output fps;
  the clip is encoded once, with the last one's rate and export settings.
  - All steps are worked out first and drawn as one blur straight from the recorded frames: the result is what the steps would give, without
    the copies of copies between them. The mouse, the HUD and the timing stay the recording's own, the HUD is handled once, and it takes little longer than a single config with the same shutter.
  - Auto config and Smart Blur work at every step. Length, sound and frame count are right for uneven steps too (60 → 24, 23.976, 59.94).
  - The clip's comment lists each step. Your configs aren't changed.
- **Manual blending:** turn off both automatic modes to blend exactly as the config says, one real or interpolated frame per
  weight, with nothing added and no gap filled.
- **Any frame rate to any other:** input and output rates don't have to divide (100 → 60, 144 → 60, 59.94 → 60, 30 → 60). In a
  recording whose frames don't come evenly (a variable frame rate, a stutter), each frame counts for the time it was really on
  screen. Nothing is blended across a scene cut.
- **Sharp HUD** keeps the interface out of the blur. Clipper finds it by itself, from what stays where it is while the picture
  behind it moves: health, ammo, abilities, score, kill feed, minimap, crosshair and scope lines, text and icons, also thin,
  see-through and glowing ones.
  - The scene behind it is blurred as if the HUD weren't there, and the HUD goes on top as recorded, so there's no halo round it
    and no smear out of it. A see-through panel (minimap, scoreboard, chat box) keeps its colour while the scene behind it blurs:
    how much shows through is measured on the picture as it passes behind the panel, and the panel's rim is drawn the same way. A counter or an icon that changes shows its real states instead of a mix.
  - Something that pops in, disappears or jumps to another place (a row of the kill feed) is known from the first frame it's in: the blur looks a few
    frames ahead, and a box near the HUD whose change has nothing to do with the picture's motion is shown as recorded.
  - It takes a moving view to tell a HUD from the scene. While nothing moves there's no blur to keep it out of either.
    Something in the scene that keeps its place on screen, like a weapon held steady, stays sharp too. Fast turns at low
    frame rates are the hardest case: check with **Preview blur** before rendering a long video.
- **Advanced config** includes `drag lock` for moving windows, `blend as light` for highlights and `pixel debug view` to
  visualize motion processing (under `- clipper` in the config).
- **Crash protection:** each blur runs in its own process. If the video driver crashes or hangs, recording carries on, the
  unfinished file is deleted and the clip starts again by itself in a safer way, three tries at most; after that it stops and says why.
  A blur cut off by Clipper itself closing unexpectedly starts again the next time Clipper opens.
- **First blur:** the GPU code for GTX 10 to RTX 50 cards comes ready-made, so a blur starts at once. On any other NVIDIA GPU
  from the GTX 900 series on, or with a driver too old for the ready-made code, the driver compiles it once, in the background a few seconds after Clipper starts. The first blur after Clipper starts also
  tries two builds of its heaviest steps and keeps the ones your GPU runs faster, and checks the GPU's picture against the
  same small scene worked out on the CPU. The result is in the blurred clip's comment.
- **The clip's comment** (Explorer: Properties → Details → Comments) starts with what matters: the mode, the frame rates and the
  time it took (`0.15x real time`). Under a line, *Details* lists every setting Clipper chose, the GPU, the path the blur took, what it fell back to and why, and the time of each step.
- **Output:** next to the original, e.g. `Overwatch 2_... (blur).mkv` or `(blur, trimmed).mkv`, or in the folder chosen for blurred videos.
- **On AMD and Intel GPUs** the driver builds the kernels once, before the first blur (it can take a minute or two; the status line shows how far it is), and Clipper keeps them until
  it or the driver changes. If the driver has no OpenCL, every button that blurs says so in a pop-up first: *Continue* blurs on the CPU, *Cancel* doesn't.
- **10-bit and HDR clips** aren't blurred, because the blur works in 8-bit SDR and would change their colors: Clipper says so instead. **Export only** at Original quality keeps them as they
  are, with their HDR information.
- **Delete original after export:** the original is moved to the Recycle Bin only after the output is checked: it opens,
  has video, every kept audio track, and the full length.
- **Watch folder:** new clips in a folder are blurred as they arrive. Files already there, and blurred outputs, are left
  alone.
- **Explorer menu:** adds *Frame blend with Clipper* to the right-click menu of .mkv, .mp4, .mov and .m4v files. The clips go to
  the queue of the Clipper that's running, or start it. On Windows 11 it's under *Show more options*. It's registered for your
  account only.

## Getting the best blur
- **Record at a high frame rate.** More real frames per output frame means less of each streak is interpolated. 240-1000
  fps gives the cleanest results; Game Capture's hook can record a game faster than your monitor shows it.
- **Keep every frame.** If a saved clip says frames are missing, lower the frame rate or resolution until it doesn't: a
  dropped frame is a guess in the blur. Use the encoder the status line names, and keep the GPU from being maxed out.
- **Use a rate the output divides into** where you can (for example 240, 480, 600 or 960 for 60 fps output), so
  interpolation stays light.
- **Leave Auto config and Smart Blur on.** They pick the interpolation, exposure and deduplication for each clip.
- **Record the cursor.** Clipper's own pointer path gives clean pointer streaks instead of guessed ones. With Auto
  config or Smart Blur on, the pointer is never blurred with the picture, and one that stands frozen in a recording while the
  mouse is used elsewhere is taken out of the blurred video.
- **Spend bits on detail:** a lower CQ (or a higher bitrate) and Full colour 4:4:4 keep fine edges and coloured text that
  motion search relies on.
- **Check with Preview blur** (P) before a long render, and use **Export preview** in the config window to try settings on
  a few seconds.
- Very high recording rates take longer to blur, because every real frame is motion-tracked.

## Keeping recording light
- **Buffer in RAM or a temporary file:** RAM is fastest; the temporary file option keeps memory low for long buffers.
- **Resolution and frame rate** set the encoder's work. Record at the rate you'll use; the encoder's limits are shown when
  you go over.
- **Game Capture's hook** costs the game almost nothing and captures only the game. **Window** capture avoids drawing the
  whole desktop.
- **Show screen** costs nothing when hidden: the view's capture and copies stop with it.
- **In the tray with the buffer off** Clipper rests: no engine process, no timers and no processor time. With the buffer on, only
  capture runs, and the app looks after it once a second.
- **Only what's on the page is kept up to date.** Your audio devices are listened to for level meters only while meters are
  showing. Input overlays are drawn by Clipper itself, only where something changed. Any other web overlay's browser runs only
  while the overlay is switched on and recorded or in view, without anything a page doesn't need, and an unchanged page does
  next to no work.
- **Clipper's helpers** (FFmpeg, ffprobe, overlay browsers) run at below-normal priority and end with Clipper.

## Exports

Mark a favorite blur configuration with the star; the configs are always listed 1, 2, 3. The time remaining estimate updates after the renderer reports enough progress.

Open **Sequence** in the panel on Clips. Add selected clips, arrange the rows and export a combined stereo MKV. Use two to 128 entries with the same resolution. Repeated entries share source trims and levels. Compatible full clips copy video. Precise trims use H.264. Loud moments are turned down just before they come, so the mix never crackles. Use PCM or FLAC audio and set unsupported tracks to 0%. Open the saved MKV to apply blur.

Use **Ctrl+Z** and **Ctrl+Y** to undo and redo trim marks, volume changes, filenames and sequence arrangement during the session. Reopen the relevant clip to undo its edits. They do not reverse file operations.

- **Size** offers Original quality, Discord presets of 10, 50, 100 and 500 MB, and Custom size. Use the slider for 1 MB to 1 GB or type a value up to 4000 MB. For size-limited exports, Clipper adjusts encoding to fit the target.
  - The video bitrate is the limit minus the audio, divided by the length, with a 6% margin.
  - The frame rate is capped at 60, and the kept audio tracks are mixed into one AAC track, held under full
    volume without clipping.
  - A file that still comes out too big is redone smaller.
- **File type** (tick it and pick one): MP4, MOV, MKV, WebM (AV1) or AV1 (.mp4). It works with or without blur, and with a
  Discord size: the size limit stays, only the type changes.
  - *MP4 / MOV* copy the video without re-encoding and mix the audio into one AAC track.
  - *MKV* keeps every track.
  - *WebM and AV1* need AV1 video: a blur is made in AV1 directly; other clips are re-encoded (RTX 40-series or newer).
  - *WebM audio* is 16-bit PCM, because Windows has no Opus encoder. Chrome, Discord, VLC and mpv play it.
- **Export at 4K:** scales to fit 3840 x 2160 with the framing unchanged, every frame at the clip's fps, at about 1.2x the
  clip's own bitrate. This is for YouTube, which gives 4K uploads a better codec and a higher bitrate.
- **Export without blur** at Original quality copies the packets as they are. The start goes to the keyframe at or before
  your start; the end is exact.
- **Copy when done** puts the finished file on the clipboard.
- **Date exports now** (on by default): an export is dated when it was made. Off: it keeps the original's dates.

## Sharing

**Create link** uploads the selected file to a public host and copies the returned link to the clipboard. Choose it in the Library or with **Link** on Clips. To upload completed renders automatically, turn on **Auto-create link** under **File**. The progress indicator stays visible while the upload finishes. If the connection breaks, the upload starts over by itself, twice at most.

Clipper sends the original file without an extra compression pass. Anyone with the link may be able to view or download it. Share only footage you intend to make public. Keep a local copy. Hosting availability, retention and in-chat playback depend on the service and player.

The default host is SAVEDLY. Settings also offers Catbox for files up to 200 MB and Pomf for larger files up to 1 GiB, or Pomf for all uploads.

## Library

Library lists videos from the save, watch, blur and configured game folders. The list at the left shows all of them, one game's clips
(found by their name or folder wherever they are saved), clips from outside games (**Desktop**), or one folder, one click each, with how many
there are; in a narrow window it's a menu over the clips. Or search by filename. **Game folders…** under the list sets where each game saves. Refresh or F5 rescans. A clip's thumbnail, with its length in the corner, is made once, when its card first comes near the view, and kept (`%LOCALAPPDATA%\Clipper\cache\thumbs`), so a page that's opened again, or Clipper started again, has it at once.

When a clip is deleted its card fades out and the ones after it slide along into the gap, one after the other: out at the end of a row
and in at the start of the next. A clip saved while the Library is open comes in the same way. Every clip that was already there keeps
its thumbnail and length; nothing is loaded again. Choosing a game, searching and sorting glide the same way: clips that stay move to their new place, the others
fade. Thumbnails fade in as they load. The slide follows *Animation speed* under Liquid glass.

Point at a clip for three buttons on its thumbnail: watch it, edit it in **Clips**, and **⋯** for everything else (the same menu as a right-click). With a clip picked, the same things are buttons under the grid, **Delete** apart from the others.

### Watch, trim and share

Select a video and choose **Watch**, double-click it or press Enter. Use the round arrows or Left and Right to cycle
through the current Library results. The clip's thumbnail grows into the player and goes back to its place in the grid when you
close it. Space plays or pauses, M mutes, and Escape returns to the grid. Click the large title
above the video or press F2 to rename the file; Enter or clicking away saves and Escape cancels. The extension and saved
overlays follow the file. Remove files from the Clips queue before renaming them.

**Delete**, at the top right, or the Delete key moves the clip you're watching to the Recycle Bin, and the next one slides in
(after the last clip, the one before it). It only ever takes the clip on screen, whatever is selected in the grid. A double-click or
a held key deletes one clip. A clip that's being blurred or exported can't be deleted until that's done, and one that another
app has open stays where it was.

The timeline's thumbnails come in at once: all ten are made in one pass over the clip's keyframes, as soon as it opens,
and kept in a small cache (`%LOCALAPPDATA%\Clipper\strips`, the 300 most recently opened clips), so a clip seen before
shows them instantly. Click anywhere on the timeline, outside the trim too: the playhead
stays exactly there, the picture of that spot shows at once, and a video that was playing goes on from it. Audio plays on Windows' default
output device.

- **One frame at a time:** E goes one frame forward and Q one back. If the video is playing, it pauses there first.
- **Speed:** 0.1×, 0.25×, 0.5×, 1×, 1.5× and 2×, beside the playback buttons, or [ and ] for slower and faster. A new speed
  applies at once, and voices keep their pitch.
- **Zoom:** scroll over the video to zoom into the spot under the pointer, up to 16×, playing or paused. Drag to move the
  picture; scroll out for the whole picture again.
- **Side bars:** when a game ran at another shape than the recording, the bars at its sides aren't shown: the picture stands on
  the theme.

Drag the ends of the filmstrip or press I and O at the playhead to set the start and end. **Reset trim** selects the whole
recording. **Export trim** creates a separate H.264 MP4 beside the source, with saved overlays applied and audio mixed to
stereo (4:4:4 recordings stay 4:4:4). Mute affects playback only. **Share trim** exports the selected range and uploads
that copy publicly using Create link. After export, **Create link** shares the finished copy without rendering again.
Anyone with the link can access the file. The player uses the original resolution and targets the source frame rate, with
Direct3D 11 hardware decoding where available and a software fallback.

The **Tracks** panel stays open beside the video (Tracks hides it). **Master volume** (0 to 200%) sets the loudness of every
clip in the Library: playback, trims and shared links. Loud parts are held back so they don't distort, above 100% and where
several tracks together would be too loud. The panel also adjusts individual audio tracks from 0 (off)
to 100% (as recorded) and holds **Custom file size** and **Custom FPS** (on, 60 FPS by default) for trims and links. Levels affect
playback and new trim exports and stay with each video while you cycle through. The original files are unchanged. A file
recorded as one mixed track has one slider. **Mono** and, for a late microphone, **Sync** work as on the Clips page.

- Click to select, Ctrl+click to change individual selections, or drag a box across clips. Hold Ctrl while dragging to
  extend the selection.
- Use **Edit** to open the video in Clips.
- The buttons under the grid appear once a clip is selected. They and the right-click menu offer actions including **Copy**, **Show in folder**, **Create link**, **Add to clip
  list** and **To DaVinci**.
- Press **Delete**, use **Delete...** or choose **Move to Recycle Bin...** to request recycling. **Delete permanently...**
  skips the Recycle Bin. Both ask you to confirm. Clips being blended cannot be deleted until the job stops.
- **Custom share size**, beside **Game folders…**, makes shared copies fit a size you set with its slider.

## DaVinci Resolve
**To DaVinci** makes one WAV per audio track, named after its device, in `%TEMP%\Clipper\Audio tracks`. It also installs a
small script, *Clipper Import*, in Resolve's *Workspace > Scripts > Utility* menu. Run it in Resolve:
- The clip goes on V1 at the playhead.
- Each device goes on its own audio track below it, lined up.
- The timeline is set to the clip's frame rate.

**Clear DaVinci's WAVs** in **Settings → Updates and files** deletes them after you confirm.

A second script, *Clipper Fix Audio*, remakes a timeline clip's WAVs after it was moved or trimmed. The free Resolve only runs
scripts from inside Resolve, so the last click happens there.

## Themes and liquid glass
**Themes** has its themes, each with its own colours, backdrop and card style (AMOLED Dark is the default):
- Liquid Blue
- Minimal Light
- Minimal Dark
- Blush Glass
- Minimalist Red
- Charcoal Orange
- Prism Glow
- AMOLED Dark
- White

The title bar takes each theme's colours on Windows 11.

**Liquid glass:** every button, dropdown, the page tabs and the menus are liquid glass:
- **The bend:** a rounded-box refraction ((1 - depth / band)^2.2 towards the rim), red, green and blue bent
  slightly apart, sharp at the rim and frosted inside, with saturation and brightness.
- **The material:** layers on top: the pointer light, gloss and tint.
- **The edges:** a rim light and a drop shadow.
- **What's behind:** the glass bends and frosts whatever is really behind it in the window.

**The glass settings** are under Themes > Liquid glass:
- Clear ↔ Tinted (clarity)
- Glass blur
- Specular rim light
- Highlights
- Refraction
- Panel opacity
- Wallpaper and wallpaper blur; backdrop dim, tint colour and tint strength
- Film grain
- Accent from the theme, or a custom accent. A custom accent tints glass the way coloured glass
  does: white is perfectly clear glass with no tint at all, and text on accent fills turns dark or light to stay
  readable. Click either colour swatch (tint or accent) for the colour picker: a square for saturation and
  brightness, a hue strip, the hex code and an eyedropper that picks any colour in the window (Escape cancels). The
  theme follows as you drag.
- Animation speed
- Progress bar inside the live view 

The defaults: Clear ↔ Tinted -90, a 2 px glass blur, highlights 0.00×, refraction 1.00×, 0% panels, wallpaper blur 0 px, normal animation speed, and backdrop dim, tint and grain at zero; specular rim light, the progress bar inside the live view and the accent from the theme or wallpaper are on.
*Reset glass* restores them.

**Your own themes:** the **+** after the last theme makes a new theme from what's showing: its look, every liquid
glass setting and its own copy of the wallpaper, all kept separately, so each of your themes comes back exactly as
you left it. Name it, pick the theme it's built on, or delete it, under the themes. Its card shows its own backdrop;
that picture is made once and kept (as a PNG next to the settings), and made again only when something it shows
changes.

The liquid glass settings are one folder under the themes, shut until you open it. They're shared by every theme
until you press **Save to theme**: from then on that theme keeps its own (Use shared glass undoes it). Custom themes
always keep their own.

**Wallpaper:** choose an image (PNG, JPG or GIF) in Themes > Liquid glass, or drop one
anywhere on the window. It covers the window behind everything, blurred by *Wallpaper blur*, with the tint, dim and
grain over it; with *Accent from the theme or wallpaper* on, the accent becomes the wallpaper's dominant vivid colour
(from a hue histogram). *Remove wallpaper* goes back to the theme's backdrop.

**The glass's frost** is made like a GPU blur: what's behind at full size, shrunk by
sigma / 3, a 13-tap gaussian there, read back with bilinear filtering (sigma = Glass blur x 1.36). Menus and the colour
picker are floating glass: frosted all through, bent only at the rim.

**Page switches** are how one page gives way to the next, in a folder of their own under Themes. One is on at a time: switching one on
switches the other off, and with none on pages change at once.
- **Rise:** the new page's cards, and a list's rows one by one, rise 22 px into place and fade in (420 ms each, 32 ms
  apart; 70 ms on Recording).
- **Glide:** the new page glides in from its side as the old one drifts away.
- **Whip pan** (the default, at 3× speed): a fast camera pan from one page to the next.
- **Silk:** the page is pulled across like a sheet of silk, its top first.
- **Stream:** every card flows in from the side on its own.
- **Depth:** you fly through the old page to the new one behind it.
- **Turn:** the two pages are sides of a cube that turns.
- **Focus pull:** the old page goes out of focus and the new one comes into it.
- **Ripple:** a drop of water where you click: its ring bends the old page and leaves the new one behind.
- **Liquid:** a wave of glass sweeps across and leaves the new page behind.
- **Blend:** the two pages melt into each other.

**Preview**, beside each, walks through a few pages with it and comes back to the same spot, with the same folders open and the page
scrolled where it was. Clicks, keys and the wheel do nothing until it's back. **Animation speed** goes from 0.25× to 3× (the default is 3×). **Reset page
switches** goes back to the default, **Save to theme** keeps the choice and its speed for the theme that's on, and **Use shared switch**
gives that theme back the one all the others share.

The pages move over a backdrop that stands still, by fractions of a pixel, and what moves fast is blurred along its way for as long as a
film camera's shutter is open. They go the way the tabs lie. Home's top bar has other buttons than the rest: from Home
and back to it, they leave and come in with the page, whichever switch is on. A slow frame holds an animation up for a moment instead of skipping part of
it, and pressing another tab halfway carries on from what's on screen.

**Animations:**
- **Opening the window:** the page comes up out of the pointer with a soft edge (0.5 s). The page is there, and can be used, from the first picture.
- **Everything that moves is blurred along its way** by its real speed, and is sharp the moment it stops: folders and what they push down, the
  highlight in menus and lists, and the pill in the top bar. Lists and pages you scroll stay sharp. On a PC where that would take too long, it's left out.
- **Changing theme:** the new theme spreads in a circle from where you clicked, with a soft glow at its edge. The whole window goes along with it, the
  top bar and the window's border too.
- **Opening a clip from the Library:** its picture leaves its card and grows into the player while the page behind it changes over; closing it takes the
  same way back. Turning round halfway carries on from where it is.
- **Switches:** they flip the moment you press, not when you let go. The knob springs over and stretches while held, a
  ripple spreads across the track from where you pressed, and the knob glows.
- **Buttons:** a press squishes the button and sends a ripple from the pointer; a glow fades out round it.
- **Dropdowns and the right-click menu:** liquid glass like the buttons, frosted with the floating-glass
  blur and tinted by the accent. They fade in sliding 8 px down, with a ripple from the pointer. One highlight glides to
  the row under the pointer, setting off in the same frame and at your screen's own refresh rate (in the tray icon's
  menu, the config window's settings and the clips queue too), and a picked row ripples before the menu fades and acts. Clicking away fades it out upwards.
- **The page dock:** each page has an icon and a label, Settings a gear after a divider. The pill
  slides to the open page, its leading edge first (250 ms) and the trailing one after (60 ms later, 330 ms), thinning a
  little while it's stretched; labels turn white exactly where it covers them. Hovering lifts and tints a label,
  pressing shrinks it, letting go opens the page. Hold Ctrl for a moment to see each page's number.
- **Recording's folders** unroll pictures of their rows, taken as the folder starts to move, so a
  folder full of controls moves as smoothly as an empty one. A taller folder takes a little longer, and a page that gets shorter than where it's
  scrolled to glides back.
- **A changed dropdown choice** crossfades. **A new status message** fades in.

## How the app stays smooth

- **The interface** tracks changed regions and redraws only those into a bitmap. Animations follow the refresh of the monitor
  the window is on. It caches reusable shapes and refreshes glass only when the pixels behind it change. Menus are drawn once
  into their own layer, so opening, hovering and ripples never repaint the page underneath. Layers are put together four pixels
  at a time with SSE2. Direct3D 11 accelerates large glass blur passes, with CPU paths as a fallback.
- **Starting:** the window is there with its whole page in its first picture. What the page showed last time (its settings, the clip list, the newest clips) is kept
  in a small cache and used until the engine has answered, a moment later; clicks on settings made before that are carried out then. The cache is ignored if it's damaged, from another
  version, or older than the settings. Capture, the replay buffer and the shortcuts start with the engine and wait for nothing in the window.
  The tray icon, the overlays, sounds, the update check and the libraries come after the first picture. How long each start took is in `app.log`.
- **The engine** runs in a separate process. Commands travel through a queue; pictures come through shared memory. Work that can
  wait on a drive, the network or another program is kept off both programs' main threads.
  It tells the app only what changed: with nothing going on it doesn't ask its controls, or a big library's list, again.
- **Capture comes first:** its thread runs in Windows' own priority class for capture and only hands frames to the encoder;
  NVENC's finished frames are collected on a thread of their own. Overlays and the pointer are drawn
  on the GPU, the screen view has a thread and a GPU device of its own, and nothing on the capture path waits for the
  interface. The encoder has room for about 70 ms of frames, so a
  game holding up the GPU for a moment costs none. With Windows Graphics Capture, a late moment is caught up on from the
  updates Windows kept.
- **Memory:** leaving a page lets go of its pictures, screen surface and player, and the memory goes back to Windows once
  you stop switching. Timeline and preview images use bounded memory.
- **Blur:** Smart Blur checks for scene changes, and repeated renders reuse Auto config scan summaries.

## Files and folders
| What | Where |
|---|---|
| Recording, blur and export settings (the engine's) | `%APPDATA%\Clipper\clipper.ini` |
| Blur configs | `%APPDATA%\Clipper\blur-config.cfg`, `-2.cfg`, `-3.cfg` |
| The app's settings (theme, glass, window, live view) | `%APPDATA%\Clipper\app.json` |
| Game profiles, folder history and blur destination | `%APPDATA%\Clipper\library-settings.json` |
| Backup of the app's settings | `%APPDATA%\Clipper\app.json.bak` |
| Second copy of all settings and blur configs, and the one before it | `%APPDATA%\Clipper Settings\current`, `previous` |
| Your games: numbers, names, places, and which clip is whose | `%APPDATA%\Clipper\games.json` |
| The blur's kernels as an AMD or Intel driver built them (safe to delete: built again) | `%LOCALAPPDATA%\Clipper\gpu` |
| Overlay layouts and saved overlay images | `%APPDATA%\Clipper\scenes48` |
| How your input overlay's keys look (safe to delete: taken again) | `%APPDATA%\Clipper\scenes48\input` |
| Logs (each saved clip, where it went and why, and what each captured frame cost with and without the preview, are in `engine.log`; what came before its last 4 MB in `engine.old.log`) | `%APPDATA%\Clipper\app.log`, `engine.log`, `engine.old.log` |
| The unpacked engine | `%LOCALAPPDATA%\Clipper\engine\ClipperEngine-<version>.exe` (older versions are removed) |
| FFmpeg and ffprobe | `%LOCALAPPDATA%\Clipper\media` |
| What the window showed last (safe to delete) | `%LOCALAPPDATA%\Clipper\cache\window.dat` |
| Game Capture's hook | `%LOCALAPPDATA%\Clipper\hook48_<id>.dll` |
| Library timeline thumbnails | `%LOCALAPPDATA%\Clipper\strips` |
| Library thumbnails | `%LOCALAPPDATA%\Clipper\cache\thumbs` |
| What the first blur found out about the graphics card | `%LOCALAPPDATA%\Clipper\gpu\known.bin` |
| Clips being finished | a hidden `.clipper-tmp` folder in the save folder (leftovers older than 30 minutes are cleared) |
| Track WAVs for Resolve | `%TEMP%\Clipper\Audio tracks` |

**Going back to an older Clipper** and returning keeps your settings. An older version drops the settings it doesn't know when it
saves, so Clipper keeps a second copy of everything in a folder of its own, and at the start puts back what an older version left out or
reset: settings, custom games with their names and colours, and the three blur configs. What you change or remove in this version stays that way.
The file it replaces goes to `Clipper Settings\replaced`. Settings that only a newer version knows are left in the files.

## Interrupted saves

**Starting…** waits for a fresh capture keyframe. Press again to cancel. Recording requires at least 256 MiB available at startup and attempts to reserve 64 MiB for finalization. If capture stalls, Clipper can switch capture methods and save separate recovery segments. A recording that was running waits up to 4 hours for capture to come back; one just asked for waits a minute. Check the status line for what was saved where.

Leave unfinished recording files ending in `.recording` in place. Free enough space for another copy: Clipper tries again every 2 minutes, and whenever it starts. It checks the save folder, the games' folders, `Videos\Clips` and the `Clipper` folder of each drive. Look for `_recovered.mkv` and verify playback before discarding any `.damaged` files. A `.mkv.ready` file is awaiting publication. A `.part` file may be incomplete.

**If Clipper's engine stops**, the app starts it again within seconds, with the replay buffer, the clip list, trims and volumes as
they were. A recording is finished up to that point and carries on in a new file. An engine that no longer answers is noticed
within a minute and replaced. What happened, and where in the code, is in `engine.log`. Half-written copies that a crash or a
power cut leaves behind are cleared at the next start; a clip that was cut off while being written is kept as
`…_recovered.mkv` if at least a second of it can be played.

## Discord
With **Settings → Show Clipper on Discord** on (the default), friends see "Clipping Minecraft with Clipper" or "Recording Minecraft
with Clipper", using the game's name in Clipper. The desktop is never named: then it's "Clipping with Clipper" or "Recording with Clipper". A **Get Clipper** button
under it opens Clipper's GitHub page (Discord shows it to your friends, not to you). It works with Discord, Discord PTB and
Canary, and Discord Phoenix, whether Discord is opened before or after Clipper. It talks only to the Discord app on your PC, and sends
something only when it changes. The name and the picture friends see are those of Clipper's application on Discord's developer portal
(`discordApp488` in `app/presence488.go`; `"discordApp"` in `app.json` puts another one in its place).

## Closing Clipper
**Exit** in the tray menu (or closing the window, if set to exit) ends everything: in-flight clips get up to 15 seconds to
finish (a recording being written gets up to 10 minutes), then the engine, Game Capture hooks, FFmpeg and overlay browsers
all end. Nothing stays behind in Task Manager.

Only one Clipper runs at a time. Starting it again brings the open one to the front, out of the tray too.

## Updating
Clipper checks GitHub for updates on startup. You can also open **Settings → Updates and files → Check for updates**. If you accept an update, Clipper downloads it (a broken connection is taken up where it stopped), verifies the executable and restarts. A release older than the Clipper you're running is never offered. Your settings carry over. A separate prompt asks whether to remove the previous executable.

## Troubleshooting
- **"The classic Clipper window is open":** the engine and the classic `ClipperEngine.exe` window can't run at the same
  time, because they share hotkeys and the capture. Close the classic window and the app takes over within 2 s.
- **Fewer frames than you set:** make the high-refresh monitor the primary display, keep Discord's window off a 60 Hz
  screen, and try Windows Graphics Capture, or Game Capture for a single game.
- **Game Capture's light stays amber or grey:** grey means the game isn't in front. *Hook failed* means the game or driver
  doesn't allow it; the status line says why, and Window capture is used.
- **A clip seems missing:** `engine.log` has one line per saved clip with where it went and why.
- **The engine keeps stopping:** details are in `%APPDATA%\Clipper\engine.log`.
- **Dialogs** use the app theme for confirmations. File and folder pickers use Windows controls.

## Building from source

*For the author and people with written permission only - see [LICENSE](LICENSE).*

On Windows, run `build-windows.ps1` with x64 UCRT LLVM-MinGW and Go 1.24 or newer. Keep `app/media48.part0` and `part1` (FFmpeg and ffprobe, packed together in parts under 25 MB; `go run ./cmd/packff ffmpeg.exe ffprobe.exe` in `app` makes them, with `xz`) and `app/vendor` with the source. The script rebuilds the native engine, packs it, runs tests and writes `Clipper.exe` in this folder. Set `CLIPPER_BROWSER_TEST=1` to include the local headless browser tests.

**Engine** (`src/`, C++17)
- Linux: `sh build.sh` with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) on the `PATH`. It builds the engine, `ClipperEngine.exe`,
  and then the app, `Clipper.exe`.
- Windows: `build.bat` from an "x64 Native Tools" prompt. The MSVC build isn't tested.

**GPU kernels:**
- `python3 gen_ptx.py` regenerates `src/kernels_ptx.z` (and `kernels_ptx.h`, the same for compilers without `.incbin`). It needs clang with the NVPTX backend; no CUDA toolkit.
  With `PTXAS=<path to ptxas>` (pip package `nvidia-cuda-nvcc-cu12`) it also makes `src/kernels_sm*.z`, the ready-made
  code for each NVIDIA generation. They are packed; `src/unpack.h` opens the one a GPU needs when a blur starts.
- `python3 tools/gen_cl.py` turns the same kernels into OpenCL C, `src/kernels_cl.h`, for AMD and Intel GPUs (`src/clrt.h`); `--check` compares without writing.
- `python3 gen_hip.py` regenerates `src/kernels.hipfb` (AMD kernels through HIP; not in the program). It needs clang 18+ with the AMDGPU target.
- Run the first two after changing `kernels.cu` or an `interp_*.h`. Their outputs are checked in.

**Game Capture hook:** `src/hook48_dll.h` is `hook48.dll`, built from `src/hook48/hook48.cpp` and embedded in the engine
(checked in). After changing the hook, rebuild it with llvm-mingw and regenerate the header:
```
clang++ --target=x86_64-w64-mingw32 -std=c++17 -O2 -municode -shared -fuse-ld=lld -s -static src/hook48/hook48.cpp -o hook48.dll -luser32 -lgdi32
```
then write its bytes into `src/hook48_dll.h` as `hook48_dll[]` and `hook48_dll_len`.

**Checks** (`test/`): each file's first lines say what it proves and how to build it. `blend_regress.cpp` blurs a synthetic scene on
the CPU copy of the kernels and prints a fingerprint and the PSNR of every mode against the ideal blur; `lowfps_objects.cpp` does it for a square, a turning
bar, a bullet and a silhouette at 15 to 60 fps, with a score for ghost copies; `clip_blur.cpp` blurs frames of a real clip and
compares them with an earlier result; `blur_weights.cpp` checks every frame weighting against its definition; `sequence_mix.cpp` covers sequences; `turbo_pace.cpp` runs Turbo's choice of how many stretches against made-up PCs; `blur_process.cpp`
(Windows) crashes, hangs and cancels a blur's process on purpose; `fidelity_check.cpp`
covers banding and 4:4:4 colour, `sound_check.cpp` and `mix_check.cpp` the audio path, `mux_check.cpp` and `open_check.cpp`
clip files, `ringtest.cpp` the replay buffer, `keepbuf.cpp` (Windows) kills and crashes an engine and checks that the next one has its
buffer back byte for byte, `recording_recovery.cpp` (Windows) recovery limits, `artifacts.cpp` seams, borders, thin things, see-through panels and the
HUD at every kind of frame rate ratio, `fps_matrix.cpp` sharpness and time for any input and output rate, `nvidia_paths.md` which GPU takes which path and NVIDIA's pages that say so, `lowmem.cpp` a blur running out of memory at any point, `mouse_menu.cpp` the mouse over a still menu, `pointer.cpp` the pointer in recordings, through joins, cuts and other frame rates, `overlay_edge.cpp` and `hook_ring.cpp` (Windows) overlays and the game hook.

**App** (`app/`, Go 1.24+, with an amd64 assembly fast path):
```
cp ClipperEngine.exe app/engine/ClipperEngine.exe
cd app && go run ./cmd/pack && GOOS=windows GOARCH=amd64 go build -trimpath -ldflags "-s -w -H windowsgui" -o ../Clipper.exe .
```
- **Icon and manifest:** `app/rsrc_windows_amd64.syso`, made from `app/app.rc` with `windres`.
- **Control ids:** `app/ids.go` has the engine's control ids, generated from `src/main.cpp`.
- **Off Windows,** `go build` makes a tool that renders every page to PNG with sample data (`main_other.go`), for checking the
  layout.

**Engine mode:** run `ClipperEngine.exe --engine <token>`. It runs hidden and talks to the app through stdin/stdout and the shared
memory `Local\ClipperEngine-<token>`; see `src/engine_ipc.h`. Started on its own, `ClipperEngine.exe` is still the classic window.

## Licenses and credits
- **Clipper itself:** proprietary - see [LICENSE](LICENSE). The source and this README are published for viewing only;
  running the official release for personal use is allowed. Copying, modifying or building it, or using the code or the
  explanations of how Clipper works to make another app, needs written permission.
- **FFmpeg and ffprobe** from [Gyan’s Windows essentials build](https://www.gyan.dev/ffmpeg/builds/), version 9.1. Clipper
  unpacks and invokes these unmodified, separate programs. See the [GPL v3 license](third_party/ffmpeg/LICENSE),
  [build details](third_party/ffmpeg/README.txt) and [FFmpeg source revision](https://github.com/FFmpeg/FFmpeg/tree/74e4393595).
  The bundled archive omits ffplay.
- **Input Overlay** by GirlGlock is a separate project: Clipper connects to its server and pictures its page, and contains none of its code.
- **Gorilla WebSocket** v1.5.3 provides the browser control connection and the one to input-overlay-ws. See the
  [BSD license](app/vendor/github.com/gorilla/websocket/LICENSE) and [authors](app/vendor/github.com/gorilla/websocket/AUTHORS).
- **Microsoft Edge** and **Google Chrome** are used from the system installation under their own terms.
- **NVENC header:** `src/nvEncodeAPI.h` and the `ffnvcodec` headers are NVIDIA's MIT-licensed headers from
  FFmpeg/nv-codec-headers.
- **Windows Graphics Capture:** the interface ID for `MinUpdateInterval` (Windows 11 24H2) is the one FFmpeg's
  `gfxcapture` filter uses.
- **Game Capture:** Clipper's own code (`src/hook48/`). Its approach, a Present / SwapBuffers hook handing frames over in
  shared GPU textures and OpenGL frames through `WGL_NV_DX_interop`, follows OBS Studio's Game Capture; no OBS code is
  used. `WGL_NV_DX_interop` is a graphics driver extension from NVIDIA, also implemented by AMD and Intel.
- **Blur configs:** the format, with its settings and the names of the weightings, follows [Blur](https://github.com/f0e/blur) by f0e. Clipper contains none of its code.
- **Go:** the app is built with Go and contains its runtime and standard library, under the [BSD license](third_party/go/LICENSE).
- **MinGW-w64 and GCC runtimes:** the engine contains parts of the [MinGW-w64](https://www.mingw-w64.org) runtime (Zope Public License, MIT and public domain) and of GCC's
  libstdc++ and libgcc (GPL v3 with the GCC Runtime Library Exception).

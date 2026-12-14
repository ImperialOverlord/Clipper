# Clipper

[Version 31 sharing, rendering and verification](RELEASE-31.md)

A replay-buffer clipper, recorder, frame blender (motion blur) and clip editor for Windows 10/11.

Clipper is one exe, `Clipper.exe`, about 19 MB for the version 31 x64 build, with no installer or runtime. It's two parts:

- **The app** draws the window. It's written in Go with no cgo and no third-party modules.
- **The engine** does everything Clipper does: capture, encoding, the replay buffer, hotkeys, blending, exports, the editor
  and the library. It's Clipper's own C++ engine (about 26 MB, most of it the GPU kernels), carried inside the app and run
  hidden.

See [Version 29 performance and verification](PERFORMANCE-29.md) for build measurements and limitations.

## Contents
- [Quick start](#quick-start)
- [Requirements](#requirements)
- [The window](#the-window)
- [Recording](#recording)
- [Frame blending (motion blur)](#frame-blending-motion-blur)
- [Exports](#exports)
- [Library](#library)
- [DaVinci Resolve](#davinci-resolve)
- [Themes and liquid glass](#themes-and-liquid-glass)
- [How the app stays smooth](#how-the-app-stays-smooth)
- [Files and folders](#files-and-folders)
- [Troubleshooting](#troubleshooting)
- [Building from source](#building-from-source)
- [Licenses and credits](#licenses-and-credits)

## Quick start
1. Run `Clipper.exe`. The first start unpacks the engine to `%LOCALAPPDATA%\Clipper\engine\`, which takes a moment once.
2. Open **Recording**. Pick the monitor, the frame rate and the clip length, set a hotkey, then press **Apply**.
3. Play. Press the clip hotkey (default **Alt+F10**) or **Save clip** at the top. The last *clip length* seconds are saved
   to your save folder as `Clip_YYYY-MM-DD_HH-MM-SS.mkv`.
4. Open **Clips**. Pick a clip, trim it, and press **Blur now**, or **Add to queue** and then **Blend queue**.
5. Open **Live** to watch the blur being made.

Windows SmartScreen may warn on the first run because the exe isn't code-signed. Click *More info*, then *Run anyway*.

## Requirements
- **OS:** Windows 10 or 11, 64-bit.
- **NVIDIA:**
  - Recording and exports use NVENC; the editor and thumbnails use NVDEC. Driver 522 or newer is needed (NVENC API 12.0).
  - Blending runs as CUDA kernels compiled for `sm_52`, so a GTX 900 series card or newer.
  - AV1 output needs an RTX 40-series card or newer.
- **AMD / Intel:**
  - Recording uses the GPU's own HEVC or H.264 encoder through Windows Media Foundation.
  - Blending runs on Radeon GPUs from RDNA1 (RX 5000) on through HIP, otherwise on the CPU.
  - This path follows Microsoft's and AMD's documentation but hasn't been tested on AMD or Intel hardware.
- **Not supported:** hybrid-GPU laptops whose screen is wired to the integrated GPU.

## The window

Closing the window sends Clipper to the tray, where it keeps recording and buffering. Click the tray icon to bring it back; right-click it for the glass menu: Open Clipper, Save replay, Start/Stop recording, Turn replay buffer on/off, and Exit (which closes Clipper for real).

The window draws its own title bar (minimize, maximize and close in the top right), so the top strip follows every theme, true black on AMOLED Dark. Drag an empty part of the header to move the window and double-click it to maximize; the edges resize and Snap still works.
A normal Windows window. Resize it to any size down to 900 x 600, maximize it, or snap it. The layout reflows as you drag,
and the window remembers its size and place.

**Across the top:**
- The page tabs. **Ctrl+1** to **Ctrl+6** switch pages.
- **Replay buffer**: the switch that turns clipping on or off.
- **Save clip** and **Record**. Record turns into **Stop** while recording.
- The light in the corner shows what's running. Hover over it to see the recorder's own words, such as how long it's been
  recording.

| Light | Meaning |
|---|---|
| Slow red pulse | Recording |
| Steady green | Replay buffer running |
| Dim | Idle |

The engine's last message is along the bottom. Hover over any control for a tooltip; the tooltips are the classic window's own
text.

### Clips
Everything for one clip: pick it, trim it, preview the blur, choose its audio tracks, and blur or export it. The view
only ever shows full-sharpness frames (up to 1920 px wide). Wherever the playhead goes, the frame there is decoded: a
step forward carries on from the last frame, a jump shows the keyframe before it at once and then the exact frame,
and the last 16 are kept. **Play** plays the clip at its own frame rate (a 360 fps recording at 360 fps), decoded
ahead and put up as each frame is due; late frames are dropped, never the clock. Closing or removing a clip lets go
of its file at once.

**The list (left):**
- Bar colours: grey not queued, amber waiting, accent working, green done, red failed.
- A clip whose file is gone (deleted or recycled from the Library, or in Explorer) comes off the list within a second.
- Ctrl+click picks several clips. Right-click a clip for *Open file*, *Open export* (done clips only), *Show in folder* and
  *Copy file*.
- **Blend queue** blurs every queued clip. While a blur runs it splits in two: **Cancel** (stops it and deletes the
  unfinished file) and **Keep progress** (stops it where it is and finishes the file properly as `... (partial)`, audio cut
  to the same length, ready to watch; waiting clips stay in the list).
- **Copy file** copies the picked clips to the clipboard: a done clip's export, any other clip (raw recordings too) as it
  is.
- **Open folder** becomes **Show in folder** while a clip is picked.
- **Remove**, **Clear done** and **DaVinci** (To DaVinci).

**The view (middle):**
- One view of the clip. Press **Preview blur** (or **P**) and a second view opens with 2.5 s of blur rendered around the
  playhead. The two views sit side by side in a wide window and stacked in a tall one. Close the second view with its ×,
  or keep it open from Settings.
- Under the view is the timeline: each audio track's waveform (dimmed when left out), the trim, the blur preview's range
  and the playhead. Click or drag on it to seek.
- Under that are the transport buttons: step, play, 1/4 speed, set start, set end, clear trim.

**The column (right):**
- **Blur:** the config (1-3), Edit config, Auto config, Auto blur. (Drag lock, blend as light and the pixel debug view are in the
  config: `drag lock: true`, `blend as light: false` and `pixel debug view: false` under `- clipper`.) The sharp HUD is always on.
- **Audio tracks:** keep or leave out each track, and make it mono in the export.
- **Export:** size (with a Custom size slider), file type, 4K, AV1 (smaller files, RTX 40-series and newer), copy when done,
  date exports now, delete original after export.
- **Blur now**, **Add to queue** and **Export only** (export without blur). Once the blur is done and the export runs, the live view goes blank and says "Blur done - exporting...".

**Keys:**

| Key | Action |
|---|---|
| Left / Right | Step one frame. Hold Shift for 1 s steps, Ctrl for 10 s |
| Home / End | Jump to the start / end |
| Space | Play |
| I / O | Set start / end |
| P | Preview blur |
| Q | Add to queue |
| Delete | Remove |
| Ctrl+C | Copy file |

The keys work whenever you aren't typing in a box.

### Live
The output of the blur that's running, nearly full window, with a progress bar under it.
- **The bar** follows the real rate of progress. It never jumps back, and it springs to the end when the blur finishes.
  Settings can show percentages instead, as the classic window did.
- **How often the view updates:** *Off*, *Every 1 s*, *Every 0.5 s* or *Every frame*. Change it here or in Settings.
- **What it costs:** frames are copied only while this page is open, straight from the GPU into one overwritten slot in
  memory, and never written to disk. The blur never waits for the view.
  - *Every 1 s* and *Every 0.5 s* cost nothing measurable.
  - *Every frame* copies at most about 60 frames a second, roughly 1-2% of a blur's speed (an estimate, not measured).

### Home and simple controls

Enable **Noob mode (simple Home)** in Settings to open Home with the replay buffer, Save last clip, Start recording,
Recording FPS, clip length and Audio Devices. Use + to add speakers or headphones for game sound and your microphone
for voice. With no devices selected Clipper saves silent video. Apply changes before starting the next recording.
In Settings → Sounds and save alerts, choose from 20 clip sounds and 10 sounds each for recording start and save.
Sounds play on the Windows default playback device and may be recorded with desktop audio.
The notification is hidden if Windows cannot confirm capture exclusion.

Applying changes restarts an enabled replay buffer. Turn Noob mode off to restore advanced Recording controls.

**Clipping only** hides Clips and Live, pauses folder monitoring and makes Library play videos in your player.
Jobs already submitted may finish. With Noob mode off, Home also offers an optional live screen view.
With Clipping only off, Noob mode keeps Clips and Live available separately.

### Library
Every clip in your save folder and watch folder, newest first, each with a picture.
- **Search** filters the list.
- Click picks a clip and Ctrl+click picks several. Drag on the empty space between clips for a selection box (like Explorer;
  hold Ctrl to add to what's selected). Double-click (or Enter) opens a clip on the Clips page.
- **Right-click** a clip (or any of the selected ones): Open, Show in folder, Copy, Move to Recycle Bin... and Delete
  permanently... - both deletes ask first.
- **Buttons:** Open, Add to clip list, Copy, Show in folder, To DaVinci, Delete... (to the Recycle Bin), Refresh (F5) and
  Clear all WAVs.

### Recording
Five folders (Capture, Encoding, Hotkeys, Folders, Audio tracks), each with a short
description and, where it has switches, how many are on. Press a folder's head to fold it up or open it again.

Together they hold the monitor, capture method, resolution, fps, clip length, cursor, buffer mode, codec, rate control,
bitrate or quality, preset, audio format, hotkeys, save folder, watch folder, the Explorer menu and the recorded audio
devices. Changes take effect with **Apply**.

**Audio tracks** starts empty. The **+** opens a list of your audio devices; each one you pick becomes a track, and the
**+** moves below it. Drag a track by its handle to reorder; each has a Mono switch and a **×** to remove it.

### Themes and Settings
See [Themes and liquid glass](#themes-and-liquid-glass).

**Settings has:**
- start with Windows, open the window then, close to the tray, **Clipping only**
- **Hotkeys and recording:** Save clip / Record / To DaVinci hotkeys, recording FPS, clip length, resolution (with Apply &
  restart)
- the live view's update rate
- numeric progress
- keep the preview view open
- restart the engine
- reload tooltips

## Recording
- **Capture methods:**
  - *Desktop Duplication* (DXGI), the default.
  - *Windows Graphics Capture*. Windows queues every desktop update with its timestamp, so none are lost when Clipper is a
    moment late. Clipper asks Windows for updates every 1 ms (`MinUpdateInterval`), which lifts the 60-a-second default on
    Windows 11 24H2.
- **Frame rate:**
  - The setting goes from 1 to 360 fps. The engine clamps it to that range; 1080p at 360 fps is well inside HEVC level 6.2.
  - Either method only gets frames as fast as Windows composes the desktop. The real rate is at most your monitor's refresh
    rate, and only if the game draws that many frames.
  - Desktop Duplication can lose an update that arrives while it's still busy with the last one. Graphics Capture doesn't,
    so use it to record at the full refresh rate.
  - The status line shows what was really captured.
- **Codec:** HEVC (default) or H.264 on every GPU; AV1 on NVIDIA. Clips are Matroska (`.mkv`).
- **Rate control:**
  - *Constant quality* (CQ 1-51, default 24) uses the bitrate as a cap.
  - *Constant bitrate* records at exactly the bitrate.
  - On AMD / Intel, constant quality becomes capped VBR.
- **Replay buffer:**
  - By default the last *clip length* seconds of video and audio are kept in RAM, in 2 MB chunks locked with `VirtualLock`.
    Windows never pages them to disk, so recording writes nothing to your drive.
  - Memory follows what the encoder really produces, plus a little for the keyframe before the start. The bitrate cap sets
    a hard ceiling.
  - *Temp-file buffer* keeps it in a temporary file instead, which uses less RAM.
  - **Always filling while it's on:** a watchdog checks the capture every 1.5 s. If it isn't running it's started; if no
    new frame has come for 3 s it's restarted; a start that fails keeps being retried. Whatever happened before (a blur
    using the encoder, a display change, clipping switched off and on quickly), the buffer is filling whenever clipping
    is on.
  - **Nothing buffered is lost on a restart:** before the capture is restarted, what was already in the buffer is kept
    aside. Saving a clip in the next clip-length + 10 s saves that part too, as `<name>_before_restart.mkv` next to the
    clip (or on its own if the new buffer is still empty).
  - **Record while capture isn't running:** capture is started and the recording begins the moment it runs.
  - **A Save clip that finds nothing is never forgotten:** it saves by itself as soon as there's something - what was kept
    from before a restart at once, otherwise the new buffer once it holds a few seconds (up to 2 minutes after the press).
  - **A recording carries on** through a capture restart, in a new file.
  - **A capture method that keeps failing** (no frames after two restarts in a row, or it won't start): the other one -
    Windows Graphics Capture or Desktop Duplication - is used for the rest of the session.
- **Clips:**
  - Saved as `Clip_YYYY-MM-DD_HH-MM-SS.mkv`. If that name exists, `_2`, `_3` and so on are added; nothing is overwritten.
  - The start snaps to a keyframe. Clipper records one every 2 s.
  - If the save folder isn't available (drive unplugged, full, read-only), the clip goes to `Videos\Clips` and the status
    line says so.
- **Record:**
  - Records from the moment you press it until you press it again. The replay buffer keeps running, so you can still save
    clips during a recording.
  - The result is `Recording_YYYY-MM-DD_HH-MM-SS.mkv`, a normal clip in every other way.
  - It starts at the last keyframe, up to 2 s before you press.
  - Until the recording is finished, the save drive needs about twice the recording's size free.
- **Audio:**
  - Any number of tracks, each from an output (loopback) or an input, each named after its device inside the file.
  - Saved as 48 kHz, 16-bit, lossless FLAC (or PCM).
  - A track can be recorded as mono, so both ears get the same sound.
- **Cursor:** Clipper stores the pointer's position and image for every frame as a small Matroska attachment that players
  ignore. Blending uses it to draw the pointer's streak exactly - also while something is dragged (a window, a selection
  box): the pointer is always drawn from its own exact path, never warped along with the dragged thing.
- **Comments:** every clip, recording and export carries Clipper's message about it inside the file. In Explorer:
  Properties > Details > Comments.

## Frame blending (motion blur)
Clipper blends high-frame-rate clips into smooth motion blur on the GPU, configured like Blur:
- **Configs:** three Blur-format configs, `blur-config.cfg`, `blur-config-2.cfg` and `blur-config-3.cfg` in
  `%APPDATA%\Clipper`. *Edit config* opens the config window over the app:
  - Every setting is a row. A row opens a wheel of every value it takes; it scrolls endlessly (it wraps round), a
    mouse-wheel notch moves one value, a drag flings it and it settles on a value. Up / Down move the open wheel.
  - Every change is written to the file at once (it stays in Blur's format, so Blur can read it, and edits made in
    another editor show up in the window). *Open file* opens it in Notepad. The 1 / 2 / 3 switch picks the config.
  - With a clip open, *Preview blur* widens the window: the settings on the left, a 3 or 5 second blurred preview
    round the playhead on the right, which renders again by itself a moment after a setting changes. *Export
    preview* blurs and exports just that part.
  - Right-click 1 / 2 / 3 for *Copy to Config N* and *Reset to default...* (asked again before it's done).
  - Drag the title to move it (the glass stays full quality while it moves), any edge or corner to resize it; the full-size button (or a double click on the title,
    or F11) fills the app with it. Esc closes it.
- **The steps for each clip:**
  1. Optional deduplication.
  2. Clipper's own motion-compensated interpolation up to the *interpolated fps*.
  3. Blur's frame window and weights.
  4. Encoding with NVENC (HEVC, or AV1 with the AV1 box ticked).
- **Pointer, drags and HUD:** the recorded pointer, windows dragged with it and still HUD elements get their own handling, so
  they stay sharp or streak exactly instead of being warped.
  - A dragged window's step from one frame to the next is measured exactly, to the pixel, from the window itself (the
    desktop moves windows by whole pixels). A step 1-2 px off used to be accepted when it "mostly" fit, which drew two
    copies of the window a little apart.
  - Windows reads the pointer's position when it composes a frame, out of step with the capture, so an evenly moving
    pointer is recorded at uneven steps. Its redrawn streak follows a path smoothed over a few frames: the same trajectory at
    even speed, so it doesn't break up into bright lumps that look like separate pointers. Stops and jumps stay as recorded.
  - Where the pointer holds a window, what's under it is never visible in any frame; it's filled from the pixels around it
    instead of an old view of that spot.
- **Modes:**
  - *Auto blur* (on by default): the best quality, slower, and everything automatic (no switches of its own). Output:
    `(auto blur).mkv`. Turned off, the plain mode is faster and simpler.
    It turns on:
    - **Per-pixel motion:** each pixel follows the block motion that looks like it (an edge-aware filter of the motion
      field), so motion edges follow the picture's outlines, not the 8x8 grid - in calm moments; it fades out in fast turns
      where the smooth streak matters more.
    - **The camera model** at every frame rate, from the picture and the recorded mouse, blended in gradually where the
      picture follows the turn (never switched on and off spot by spot).
    - **Never show blocks (Auto):** in fast moments (the fastest motion over 1.5-3% of the width per frame) the motion is
      smoothed so it can't jump from one block to the next - no blocks, a soft streak instead.
    - **Frame timing from the motion** (where the capture's pacing was uneven), more candidate motions at every edge,
      twice the samples and sharp detail. (Sharp HUD is on in both modes.)
  - *Auto config* (on by default): the blur amount, interpolated fps and deduplication are chosen from each clip, and it
    turns on **Dynamic config**: each output frame gets just the blur amount its motion needs - the fastest thing in the
    picture and the pointer decide - so there's never a gap between frames at any output fps or speed, and slow motion stays
    sharp. (It's a config setting - the blur amount - so it belongs to Auto config: Auto blur with your own config keeps
    your config's blur amount.)
  - *Upgrading from an older build:* Auto blur and Auto config are switched on once (before this build the Auto blur
    switch was ignored, so its old setting meant nothing). Everyone gets the same blur from then on.
  - *Drag lock* (config key `drag lock`, on by default): a dragged window moves as one piece. *Blend as light* (config key
    `blend as light`): highlights stay bright in the blur.
  - *Pixel debug view* (config key `pixel debug view: true`): tints each pixel by how it was drawn.
- **How Clipper gets a better blur** (everything below is on with Auto blur and Auto config, both on by default):
  - **Motion between every pair of frames:** each 8x8 block's motion is searched both ways (A to B and B to A), coarse
    to fine, with extra candidates at every edge (the neighbours', the camera's, the last pair's). Each block keeps a short
    list of good candidates, and each pixel picks the one that fits it best - motion edges follow the picture's outlines,
    not the block grid.
  - **Cleaning the motion before it's used:** repeating textures (a block matching a copy of the pattern further on), the
    screen's edges, blocks whose forward and backward motion disagree, blocks that disagree with every block round them,
    and blocks whose motion swings about from pair to pair while the area round them moves steadily all take their area's
    motion. Flat areas with no texture take their textured neighbours' motion when those agree.
  - **The camera model:** in a turn the whole picture moves together; the camera's motion is worked out from the picture
    (and the recorded mouse, when there is one) and blended in where the picture follows it - never switched on and off
    spot by spot. A desktop recording isn't treated as a camera.
  - **Things moving on their own:** a casing flying out, the marker over a running teammate, a cone the view flies past.
    Their motion is found by jumping between the places where each frame has pixels the background's motion can't explain
    (up to 240 px a frame, in fast turns too - things standing still on screen are left to the HUD logic), confirmed in
    both frames, and drawn as their own layer along a curved path set by their motion in the pairs before and after (a
    thrown casing's arc, a hand's ease in and out): one streak, never two fading copies.
  - **Never show blocks:** where nothing can tell the motion, the in-between picture is smeared along the motion instead
    of showing two copies or a square; in fast moments the motion is smoothed so it can't jump from block to block.
  - **Dynamic config** (with Auto config): each output frame gets just the exposure its motion needs (the fastest thing in the picture and the
    pointer decide), so there's never a gap between frames at any output fps or speed, and slow motion stays sharp.
  - **Sharp HUD (always on):** still HUD parts (crosshair, ammo, minimap) are found from how they stay put while the
    picture moves behind them, and pasted sharp from the nearest real frame. The crosshair's spot at the very centre is
    held once found - through a colour change on a target or a player running behind it.
  - **Pointer and drags:** the recorded pointer is lifted out of the frames and drawn again from its exact recorded path
    (smoothed over the uneven steps Windows records it at), as one continuous streak - also while something is dragged. A
    dragged window moves as one piece, its step measured to the pixel.
  - **Timing:** duplicate frames are dropped, and where the capture's pacing was uneven the frames are placed by their real
    content time, so the motion stays even.
  - **Twice the samples and sharp detail:** more in-between frames per output frame than plain mode, sampled at full detail.
- **First blur after an update:** the NVIDIA driver compiles the blur for your GPU once. Clipper does that in the
  background a few seconds after it starts; if a blur starts first, the status line says "Preparing the GPU blur...".
- **Output:** next to the original, e.g. `Clip_... (blur).mkv` or `(blur, trimmed).mkv`.
- **Delete original after export:** the original is moved to the Recycle Bin only after the output is checked: it opens, has
  video, every kept audio track, and the full length.
- **Watch folder:** new clips in a folder are blurred as they arrive. Files already there, and blurred outputs, are left
  alone.
- **Explorer menu:** adds *Frame blend with Clipper* to the right-click menu of .mkv, .mp4, .mov and .m4v files. On
  Windows 11 it's under *Show more options*. It's registered for your account only.

## Exports
- **Size:** *Original quality*, a Discord limit - 10 MB (free), 50 MB (Nitro Basic), 100 MB (boosted server) or 500 MB
  (Nitro) - or *Custom size*: a slider (1 MB - 1 GB) and a box to type any size up to 4000 MB.
  - The video bitrate is the limit minus the audio, divided by the length, with a 6% margin.
  - The frame rate is capped at 60, and the kept audio tracks are mixed into one AAC track.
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

## Library
See [Library](#library) under *The window*. Thumbnails, durations and sizes are read in the background, so a big folder
never freezes the window. Leaving the page stops the thumbnails at once (nothing keeps loading in the background), so
switching pages quickly never stalls.

## DaVinci Resolve
**To DaVinci** makes one WAV per audio track, named after its device, in `%TEMP%\Clipper\Audio tracks`. It also installs a
small script, *Clipper Import*, in Resolve's *Workspace > Scripts > Utility* menu. Run it in Resolve:
- The clip goes on V1 at the playhead.
- Each device goes on its own audio track below it, lined up.
- The timeline is set to the clip's frame rate.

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
- Page intros
- Animation speed
- Progress bar inside the live view 

The defaults: Clear ↔ Tinted -90, a 2 px glass blur, highlights 0.00×, refraction 1.00×, 0% panels, wallpaper blur 0 px, normal animation speed, and backdrop dim, tint and grain at zero; specular rim light, page intros, the progress bar inside the live view and the accent from the theme or wallpaper are on.
*Reset glass* restores them.

**Your own themes:** the **+** after the last theme makes a new theme from what's showing: its look, every liquid
glass setting and its own copy of the wallpaper, all kept separately, so each of your themes comes back exactly as
you left it. Name it, pick the theme it's built on, or delete it, under the themes. Its card shows its own backdrop;
that picture is made once and kept (as a PNG next to the settings), and made again only when something it shows
changes.

The liquid glass settings are one folder under the themes, shut until you open it. They're shared by every theme
until you press **Save to theme**: from then on that theme keeps its own (Use shared glass undoes it). Custom themes
always keep their own.

**AMOLED Dark** (true black) and **White** sit with the other themes.

**Wallpaper:** choose an image (PNG, JPG or GIF) in Themes > Liquid glass, or drop one
anywhere on the window. It covers the window behind everything, blurred by *Wallpaper blur*, with the tint, dim and
grain over it; with *Accent from the theme or wallpaper* on, the accent becomes the wallpaper's dominant vivid colour
(from a hue histogram). *Remove wallpaper* goes back to the theme's backdrop.

**The glass's frost** is made like a GPU blur: what's behind at full size, shrunk by
sigma / 3, a 13-tap gaussian there, read back with bilinear filtering (sigma = Glass blur x 1.36). Menus and the colour
picker are floating glass: frosted all through, bent only at the rim.

**Animations:**
- **Opening the window:** a ripple opens it from the pointer, with rings riding its edge (1.35 s).
- **Opening a page:** its cards, and a list's rows one by one, rise 22 px into place and fade in (420 ms each, 32 ms
  apart; 70 ms on Recording). Turn this off with *Page intros*.
- **Changing theme:** the diagonal wipe, with its glow, sheen and sparks.
- **Switches:** they flip the moment you press, not when you let go. The knob springs over and stretches while held, a
  ripple spreads across the track from where you pressed, and the knob glows.
- **Buttons:** a press squishes the button and sends a ripple from the pointer; a glow fades out round it.
- **Dropdowns and the right-click menu:** liquid glass like the buttons, frosted with the floating-glass
  blur and tinted by the accent. They fade in sliding 8 px down, with a ripple from the pointer. Rows light up
  under the pointer, and a picked row ripples before the menu fades and acts. Clicking away fades it out upwards.
- **The page dock:** each page has an icon and a label, Settings a gear after a divider. The pill
  slides to the open page, its leading edge first (250 ms) and the trailing one after (60 ms later, 330 ms), thinning a
  little while it's stretched; labels turn white exactly where it covers them. Hovering lifts and tints a label,
  pressing shrinks it, letting go opens the page. Hold Ctrl for a moment to see each page's number.
- **Recording's folders** unroll pictures of their rows, taken as the folder starts to move, so a
  folder full of controls moves as smoothly as an empty one.
- **A changed dropdown choice** crossfades. **A new status message** fades in.

## How the app stays smooth
**Clipper's app draws its themes in compiled Go:**
- **One thread owns the window.** It handles input, lays out, paints into its own bitmap and shows only the parts that
  changed (`BitBlt`).
- **Two passes per frame.** The first lays out and handles input (about 0.02 ms in tests). The second repaints only what
  looks different. A still window doesn't repaint at all and sleeps until input or the engine wakes it. Each input event
  gets its own layout pass, so a fast burst of clicks never drops one.
- **Refresh-rate timing.** While anything moves, each frame waits for the display's next refresh (`DwmFlush`), so motion is
  in step with your monitor at any rate. Only the recording light's slow pulse runs at about 60 frames a second.
- **Caching.**
  - The backdrop is drawn once per size and theme.
  - Cards, shadows and glass are drawn once and copied after. Hovering a button copies its glass and adds the pointer's
    light.
  - New glass gets at most 6 ms of each frame and a quick stand-in until it's done, so resizing and theme changes never
    stall.
- **The engine never blocks the window.** Commands go into a queue that a separate thread writes to the engine. The engine
  sends back only what changed, read on its own thread. Pictures come through shared memory, scaled on other cores.
  - A click shows its result at once, even before the engine has answered.
  - If the engine ever stops, it's restarted within a second and the window carries on.

**Measured in an off-Windows test build:** 2-core container, 2560 x 1440 window, a stand-in font.
- An idle frame lays out in about 0.02 ms and repaints nothing.
- Hovering a button repaints in about 1-2 ms.
- A full repaint with everything cached takes about 22 ms.

## Files and folders
| What | Where |
|---|---|
| Recording, blur and export settings (the engine's) | `%APPDATA%\Clipper\clipper.ini` |
| Blur configs | `%APPDATA%\Clipper\blur-config.cfg`, `-2.cfg`, `-3.cfg` |
| The app's settings (theme, glass, window, live view) | `%APPDATA%\Clipper\app.json` |
| Logs | `%APPDATA%\Clipper\app.log`, `engine.log` |
| The unpacked engine | `%LOCALAPPDATA%\Clipper\engine\ClipperEngine-<version>.exe` (older versions are removed) |
| Track WAVs for Resolve | `%TEMP%\Clipper\Audio tracks` |

## Interrupted saves in version 28

Leave files ending in .cp28.recording in the save folder. Free enough space for another copy of the recording,
then restart Clipper. It checks that folder and Videos\Clips for recoverable packets. A recovered MKV ends
in _recovered.mkv. Damaged tails can leave a .damaged file. Preserve it until you have checked playback.
A .mkv.ready file is a finished clip awaiting publication. A .part file may be incomplete.
See [the audit](AUDIT-28.md) for limits, test results and the file map.

## Troubleshooting
- **"The classic Clipper window is open":** the engine and the classic `ClipperEngine.exe` window can't run at the same time,
  because they share hotkeys and the capture. Close the classic window and the app takes over within 2 s.
- **Fewer frames than you set:** make the high-refresh monitor the primary display, keep Discord's window off a 60 Hz
  screen, and try Windows Graphics Capture.
- **The engine keeps stopping:** details are in `%APPDATA%\Clipper\engine.log`.
- **Dialogs** (folder pickers, confirmations) are the engine's own Windows dialogs. They aren't themed.

## Building from source

For the tested Windows x64 build, put LLVM-MinGW and Go on PATH and run ./build-windows.ps1 in PowerShell. It writes Clipper.exe in this directory.
*For the author and people with written permission only - see [LICENSE](LICENSE).*

**Engine** (`src/`, C++17):
- Linux: `sh build.sh` with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) on the `PATH`. It builds the engine, `ClipperEngine.exe`,
  and then the app, `Clipper.exe`.
- Windows: `build.bat` from an "x64 Native Tools" prompt. The MSVC build isn't tested and can't embed the AMD kernels, so AMD
  then blurs on the CPU.

**GPU kernels:**
- `python3 gen_ptx.py` regenerates `src/kernels_ptx.h`. It needs clang with the NVPTX backend; no CUDA toolkit.
- `python3 gen_hip.py` regenerates `src/kernels.hipfb`. It needs clang 18+ with the AMDGPU target.
- Run both after changing `kernels.cu` or `interp_core.h`. Both outputs are checked in.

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

## Updating
- **Settings > Engine and files > Check for updates** looks at the newest release on GitHub (ImperialOverlord/Clipper). If its
  .exe is a different file from the one you're running (compared by checksum), it's downloaded next to it and checked, Clipper
  closes (the engine saves anything in flight first) and opens the new version, and - if you say yes - the old one is deleted.

## Licenses and credits
- **Clipper itself:** proprietary - see [LICENSE](LICENSE). The source and this README are published for viewing only;
  running the official release for personal use is allowed. Copying, modifying or building it, or using the code or the
  explanations of how Clipper works to make another app, needs written permission.
- **NVENC header:** `src/nvEncodeAPI.h` and the `ffnvcodec` headers are NVIDIA's MIT-licensed headers from
  FFmpeg/nv-codec-headers.
- **Blur configs:** the format follows Blur by f0e.

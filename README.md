# Clipper 1.48.8

Clipper records your Windows desktop, keeps a replay buffer for instant clips, and lets you trim, blend, export and share videos. Run the executable without an installer. It includes the Go interface and the C++ capture and rendering engine.


## What's new in 1.48.8

- **Smoother menus and buttons.** Dropdown and right-click menus are drawn once into their own layer and composited over the window, so opening, closing, hovering and ripples never repaint the page underneath.
- **Centred top bar.** The page tabs stay centred on every page and with every setting. On narrow windows the buttons on the right shorten their labels first, then the tabs switch to icons.
- **One place for each setting.** Everything about recording is on the **Recording** page: Capture, Encoding (with **Full colour 4:4:4**), Audio tracks (with the capture mixer), Hotkeys (with extra replay lengths), Folders and the new **Games** folder. **Settings** groups the app itself under Interface, Alerts, Output and App, and a search there also finds Recording items.
- **Clean Home.** Under **Settings → Interface**, turn on **Clean Home** to hide the Recording and Audio devices panels in Noob mode.
- **Games folder.** **Recording → Games** lists every detected game (and Desktop) with its own FPS, clip length, bitrate and quality. Duplicate profiles for the same game, such as two Roblox installs, are merged into one profile and one folder.
- **Whole clips across game switches.** Switching games no longer restarts the replay buffer for a clip-length change. A game's own FPS, bitrate or quality takes effect after it has been in front for 2 seconds. A clip that spans a restart is joined into one file in the active game's folder, with no separate `_before_restart` file.
- **Show screen at full rate.** With the buffer or a recording running, the screen view is drawn on the GPU at the recording's frame rate, up to the refresh rate of the monitor the window is on. It follows the window to another monitor. No dark ring appears round the picture, and the desktop picture used while the buffer is off is read off the UI thread.
- **Layers.** **Layers** is always shown. It opens a list with a switch per overlay (off keeps the overlay but neither shows nor records it), plus size, front, retry and remove buttons. Video and GIF overlays preview at their own frame rate in up to 1280 px, and web overlays refresh 60 times a second.
- **4:4:4 recording.** NVIDIA GPUs that encode 4:4:4 can record full-colour HEVC or H.264. Library's Export trim and overlay exports keep 4:4:4. Blur and size exports still need 4:2:0 and say so.
- **Instant tabs.** A tab switches the moment you press it. Click through tabs as fast as you like: a switch during the last one's animation shows the page at once. Leaving a page lets go of its pictures, screen surface and player, and the memory goes back to Windows once you stop switching.
- **Library player.** A click on the timeline while playing seeks and keeps playing. Seeks no longer probe the file again. Audio plays on the output device the clip was recorded from. The Tracks panel stays open and holds **Custom file size** and **Custom FPS** (on, 60 FPS by default). Click the large title above the video to rename the clip; Enter or clicking away saves.

## Overlays

On **Clips**, open a clip and choose **Add overlay** for a picture, transparent graphic, animated GIF or video. Drag a layer to move it. Drag its lower-right handle to resize. Use **Layers** to select a covered layer, change its size, bring it to the front or remove it. Media loops from its start time. Its audio is muted.

For new captures, click **Show screen** first. This temporarily replaces the progress preview, even during a blur job. **Hide screen** restores the previous view. With capture off, the preview uses the primary desktop. With replay or recording active, it uses the capture feed. Live layers last until removed or Clipper closes. Moving or resizing a live layer commits a new placement when you release the mouse.

### Web browser

1. In **Clips → Add overlay → Web browser**, paste a trusted HTTPS or local HTTP widget URL and click **Add**. Clipper opens the live screen preview for future captures. Wait for the widget to load before saving a clip.
2. Drag it into place and resize it with the lower-right handle. Choose **Layers → Remove selected** to stop that browser. Hiding the preview keeps the layer running.
3. Record or save a replay. Open the resulting clip and choose **Blur now** or **Export only**. Share the exported video to include the widget.

For [GirlGlock Input Overlay](https://overlay.girlglock.com/), start **input-overlay-ws** on the same PC and copy the generated browser source URL with its local port. When Clipper asks, choose **Allow & remember** only if you trust the site. This lets that origin reach services on this PC for this layer, including the input server. The permission is scoped to that site and layer and restored when Clipper starts. Remove the layer to revoke access. Each browser session uses a temporary profile. Cancel leaves your URL in the editor. If a browser layer fails, select it and choose **Layers → Retry browser**. A failed initial connection retries once automatically.

The browser is a muted, isolated Chrome session with Edge as a fallback. One of those browsers must be installed in its standard Windows location. Clipper clears the page and body backgrounds. Elements drawn by the widget itself can still be opaque. The browser viewport is 800 × 450 at up to 30 snapshots per second. Use a URL intended for browser sources. A keyboard display needs a service that supplies its own input. Clipper does not forward game keypresses, mouse input or your normal browser cookies to the page. Pages requiring focus or a login may not work. Only load pages you trust.

Clipper restores live overlay positions, sizes and sources on startup. Windows protects the live layout and browser URLs for your Windows account in `scenes48/live-layout.dat`. Choose **Layers → Remove selected** to stop restoring a layer. Saved browser frames are separate from this live layout.

Clipper stores the original video without these layers. Layout, media references and timestamped transparent browser images live under `%APPDATA%\Clipper\scenes48`. The scene is keyed to the source path. Keep that folder, the source and any linked media in place until export. Browser tracks replay offline, without saving the URL in the layout. They cannot reconstruct input from before the layer was active. Removing a live layer stops future capture. Saved scenes keep their images. Each browser layer allows up to 512 MiB of distinct PNGs per session. Unsaved images are cleaned up at normal exit. A constantly changing page costs more CPU and disk than a mostly static widget.

The Clips renderer first processes the clean video, then composites visible layers in order at the matching source times. A keyframe-aligned trim uses the actual start frame. Video already present in the original, including any burned-in graphics, is processed with the base. The overlay pass re-encodes video and copies audio. Size targets are approximate. The final filename, automatic sharing and original recycling wait for the overlay pass. A failed pass leaves the base available and writes diagnostics to `%APPDATA%\Clipper\scenes48\render-error.txt`. Sequence export uses the source videos. Export individual clips with layers first if needed.

FFmpeg and ffprobe are included in Clipper. They unpack on demand under `%LOCALAPPDATA%\Clipper\media`. No PATH setup is required.

## Contents
- [Overlays](#overlays)
- [Quick start](#quick-start)
- [Requirements](#requirements)
- [The window](#the-window)
- [Recording](#recording)
- [Frame blending (motion blur)](#frame-blending-motion-blur)
- [Exports](#exports)
- [Sharing](#sharing)
- [Library](#library)
- [DaVinci Resolve](#davinci-resolve)
- [Themes and liquid glass](#themes-and-liquid-glass)
- [How the app stays smooth](#how-the-app-stays-smooth)
- [Files and folders](#files-and-folders)
- [Interrupted saves](#interrupted-saves)
- [Updating](#updating)
- [Troubleshooting](#troubleshooting)
- [Building from source](#building-from-source)
- [Licenses and credits](#licenses-and-credits)

## Quick start
1. Start `Clipper.exe`. Clipper unpacks its engine under `%LOCALAPPDATA%\Clipper\engine` and checks for updates.
2. On first launch, choose **Simple setup** or open **Settings → Run simple setup** at any time. Pick a save folder, display, capture method, resolution, frame rate, replay length, shortcuts, audio devices and recording quality. Use **Back** and **Next** to review your choices.
3. Press **Apply** to save capture settings. This restarts an enabled replay buffer. Save any replay you want to keep before applying changes.
4. With the replay buffer on, press **Alt+F10** by default or choose **Save clip** to save recent footage. Use **Record** and **Stop** for a longer recording.
5. Find saved videos in **Library**. For editing, open a clip in **Clips**, trim it and choose **Blur now** or **Export only**. Turn off **Noob mode** in Settings if you need the editor.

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

By default, closing the window sends Clipper to the system tray. In Settings, you can choose to exit on close. The tray menu can reopen Clipper, save a replay, start or stop recording, toggle the buffer or exit.

Drag empty header space to move the window or double-click to maximize. The minimum window size is 900 × 600 at 100% display scaling. Narrow layouts use icons for the tabs.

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

The bottom status line is hidden by default. In Settings, turn off **Hide the bottom status line** to see the latest engine message. Hover over a control for help.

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
- Drag a selection box or Ctrl+click to pick several clips. Right-click a clip for *Open file*, *Open export* (done clips only), *Show in folder* and
  *Copy file*.
- **Sequence queue** under **Export** joins two or more successful exports from the current **Blend queue** run in queue order. It saves an additional `Sequence_….mkv` beside the first output and keeps every individual export. Compatible outputs join without re-encoding. Mixed formats use H.264 at the first output’s dimensions and stereo audio, with silence for clips without sound. Cancelled or failed batches skip the join. The separate Sequence editor still works independently.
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
- **Output filename** shows the suggested name. Enter a custom name or clear the field to restore automatic naming. The format determines the extension.
- **Blur:** the config (1-3), Edit config, Auto config, Smart Blur. (Drag lock, blend as light and the pixel debug view are in the
  config: `drag lock: true`, `blend as light: false` and `pixel debug view: false` under `- clipper`.) The sharp HUD is always on.
- **Audio tracks:** drag each slider to change its volume for blur, export and sequences. 0% removes the track, 100% keeps the original level and 200% doubles it. Use **Mono** beside a slider to send that track to both ears in the export. Tracks that cannot be decoded have only off and original levels.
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

Watch an active blur and its progress in **Live**. Under **Settings → Views**, set the preview refresh rate to Off, Every 1 second, Every 0.5 seconds or Every newest frame. Lower rates reduce preview work. You can also show progress as numbers.

**Live preview in Clips** shows the render in the clip player. Choose Yes, No or Ask on first export. Clipper remembers your choice across updates.

### Home and simple controls

Enable **Noob mode** in Settings to open Home with the replay buffer, Save last clip, Start recording,
Recording FPS, clip length and Audio Devices. Use + to add speakers or headphones for game sound and your microphone
for voice. With no devices selected Clipper saves silent video. Apply changes before starting the next recording.

Under **Settings → Clip audio, sounds and save alerts**, choose from 20 clip sounds and 10 sounds each for recording start and save. Use **Preview** to try a sound or **Off** to silence that event. Sounds play through the Windows default output and may be captured with desktop audio.

Enable **Show when a clip or recording is saved** and choose one of six screen positions. A green dot marks a saved clip. A pulsing red dot indicates recording start and fades into a check mark on save. The overlay stays hidden if Windows cannot confirm capture exclusion.

Noob mode replaces Clips and Live with Home. Recording settings are on the left, the optional screen preview is in the middle and audio devices are on the right. Library plays videos in your player. Folder monitoring pauses and submitted jobs can finish. The full Recording tab stays available.

### Recording
Six folders (Capture, Encoding, Audio tracks, Hotkeys, Folders, Games), each with a short
description and, where it has switches, how many are on. Press a folder's head to fold it up or open it again.

Together they hold the monitor, capture method, resolution, fps, clip length, cursor, buffer mode, codec, rate control,
bitrate or quality, preset, audio format, hotkeys, save folder, watch folder, the Explorer menu and the recorded audio
devices. Changes take effect with **Apply**.

**Audio tracks** defaults to desktop audio. Add a microphone to include your voice. The **+** opens a list of your audio devices; each one you pick becomes a track, and the
**+** moves below it. Drag a track by its handle to reorder; each has a Mono switch and a **×** to remove it.

In Settings or Simple setup, **Mix replay clips into one audio track** combines the devices so you hear them together in any player that supports the clip. Leave it off to edit each device separately. Full recordings keep separate tracks.

### Themes and Settings
See [Themes and liquid glass](#themes-and-liquid-glass).

Search Settings by feature. Choose **Keyboard shortcuts** to reassign navigation, playback, trim, queue and Library commands. Global capture shortcuts are separate.

**Blur output** lets you select a folder for future blurred videos. Choose a location before or after enabling the switch. Until you choose a folder, or while the switch is off, videos save beside their sources. Turning it off keeps the folder choice. Plain exports retain their usual locations.

**Recording → Hotkeys → Replay shortcuts and extension** lets you bind up to eight extra replay lengths in seconds. The longest requested length plus the extension window determines buffer duration. Set extension to 0 for separate saves. With extension enabled, repeating the same length inside the window from the first press can extend that file if its beginning is still buffered and the file hasn’t changed. A successful extension uses the Clip extended alert and a variation of your chosen sound when enabled.

**Recording → Audio tracks → Capture mixer** adjusts incoming devices for new recordings and replay audio. Drag the slider or type a percentage from 0 to 300. 100% preserves the incoming level. Meters follow active capture. The Recording page estimates data per minute, replay size and free minutes. Allow extra free space to finish a recording. Quality-based encoding varies with the scene.

Use the arrows beside a sound to hear the previous or next choice. Off silences that event. A burst of clip saves plays one sound until there's a pause of at least 750 ms.

Menus with more choices than fit show a scrollbar. Use the wheel over the list, drag the thumb or click the track. The page behind the menu stays still.

## Recording
- **Capture methods:**
  - **Windows Graphics Capture** is the default. It queues timestamped updates and is a good starting point for high refresh rates.
  - **Desktop Duplication** uses DXGI. Try it if Graphics Capture is unavailable or unreliable on your system.
- **Frame rate:**
  - The setting goes from 1 to 360 fps. The engine clamps it to that range; 1080p at 360 fps is well inside HEVC level 6.2.
  - Either method only gets frames as fast as Windows composes the desktop. The real rate is at most your monitor's refresh
    rate, and only if the game draws that many frames.
  - A busy encoder or capture thread can still miss frames. Lower the frame rate or output resolution if needed.
  - The status line shows what was really captured.
- **Recording codec** options include HEVC and H.264. Clips and recordings use Matroska (`.mkv`).
- **Rate control:**
  - *Constant quality* (CQ 1-51, default 24) uses the bitrate as a cap.
  - *Constant bitrate* records at exactly the bitrate.
  - On AMD / Intel, constant quality becomes capped VBR.
- **Replay buffer:**
  - The replay buffer keeps recent encoded video and audio in RAM by default. The temporary file option reduces RAM use.
  - The capture watchdog retries failed starts and can switch capture methods. A restarted recording continues in a separate file.
  - Before restarting, Clipper tries to preserve buffered footage. A subsequent save may produce a second file ending in `_before_restart.mkv`. If the buffer is still filling, a save request can wait for footage.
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
- **Cursor** controls whether the pointer appears in captured footage. When pointer metadata is available, the blender uses it to reconstruct cursor motion.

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
- **Smart Blur** uses motion estimates from neighboring frames to distinguish camera movement, moving objects and stationary interface elements. Where motion is uncertain, Clipper smooths the motion field to reduce visible block boundaries.
- **Auto config** analyzes the clip to choose interpolation, duplicate-frame handling and blur strength. Dynamic exposure follows changes in motion. With Auto config off, the selected config controls blur strength. Disable both automatic modes for manual blending.
- **Sharp HUD** tries to preserve stationary text, crosshairs and other screen overlays. Clipper uses recorded pointer data when available. Fast turns, low frame rates, occlusion and changing HUD elements can make motion ambiguous. Check the result with **Preview blur** before rendering a long video.
- **Advanced config** includes `drag lock` for moving windows, `blend as light` for highlights and `pixel debug view` to visualize motion processing.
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

Pin a favorite blur configuration with the star. Other configs appear in recent order. The time remaining estimate updates after the renderer reports enough progress.

Open **Sequence** beneath the clip list. Add selected clips, arrange the rows and export a combined stereo MKV. Use two to 128 entries with the same resolution. Repeated entries share source trims and levels. Compatible full clips copy video. Precise trims use H.264. Use PCM or FLAC audio and set unsupported tracks to 0%. Open the saved MKV to apply blur.

Use **Ctrl+Z** and **Ctrl+Y** to undo and redo trim marks, volume changes, filenames and sequence arrangement during the session. Reopen the relevant clip to undo its edits. They do not reverse file operations.

- **Size** offers Original quality, Discord presets of 10, 50, 100 and 500 MB, and Custom size. Use the slider for 1 MB to 1 GB or type a value up to 4000 MB. For size-limited exports, Clipper adjusts encoding to fit the target.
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

## Sharing

**Create link** uploads the selected file to a public host and copies the returned link to the clipboard. Choose it from Library or the clip list. To upload completed renders automatically, turn on **Auto-create link** in the export controls. The progress indicator stays visible while the upload finishes.

Clipper sends the original file without an extra compression pass. Anyone with the link may be able to view or download it. Share only footage you intend to make public. Keep a local copy. Hosting availability, retention and in-chat playback depend on the service and player.

The default host is SAVEDLY. Settings also offers Catbox for files up to 200 MB and Pomf for larger files up to 1 GiB, or Pomf for all uploads.

## Library

Library lists videos from the save, watch, blur and configured game folders. Choose **All folders** to filter by location, or search by filename. Refresh or F5 rescans. Library thumbnails load near the viewport.

### Watch, trim and share

Select a video and choose **Watch**, double-click it or press Enter. Use the round arrows or Left and Right to cycle through the current Library results. Space plays or pauses, M mutes, and Escape returns to the grid. Click the large title above the video or press F2 to rename the file. Enter saves and Escape cancels. The extension and saved overlays follow the file. Remove files from the Clips queue before renaming them.

Drag the ends of the filmstrip or press I and O at the playhead to set the start and end. **Reset trim** selects the whole recording. **Export trim** creates a separate H.264 MP4 beside the source, with saved overlays applied and audio mixed to stereo. Mute affects playback only. **Share trim** exports the selected range and uploads that copy publicly using Create link. After export, **Create link** shares the finished copy without rendering again. Anyone with the link can access the file. Library links use a 60 FPS MP4. Enable **Custom share size** to set a maximum in MB. Local videos stay unchanged. The player uses the original resolution and targets the source frame rate. It uses Direct3D 11 hardware decoding and presentation where available, with a software fallback. Actual displayed FPS depends on the decoder, system load and monitor.

The **Tracks** panel stays open beside the video (Tracks hides it). Use it to adjust individual audio tracks from 0 (off) to 100%. The sliders affect playback and new trim exports. Levels stay with each video while cycling through the current viewing session. The original files are unchanged. A file recorded as one mixed track has one slider.

### Game folders and profiles

In **Library → Game folders**, turn on **Organize clips by game** to save replays under the foreground game’s folder. This is off by default and also available during setup. Unrecognized apps use Desktop. Recognized games use names like `Apex Legends_2026-12-14_05-09-12.mkv`, even when saving to the default folder. Clipper uses the profile folder name for custom apps without a known title. Desktop clips keep the `Clip_` prefix. Full recordings stay in the recording folder.

Clipper imports profiles and blur preferences from the previous installation automatically. It also checks for Roblox Player when opening Library and recognizes new version directories under the same Roblox installation.

1. Scan installed games or choose **Add app** and select the game executable. Exact executable matches take priority over installation folders. Use the game process instead of its launcher.
2. Choose the game or Desktop. Edit **Folder name** and optionally **Choose location** to pick the parent directory. Turn on **Use default save location** to save directly in the main recording folder and keep the app’s recording settings. Turn it off to return to the custom subfolder. Check the destination shown below. Changes affect future clips and leave existing files in place.
3. Under **Customize recording settings**, enter FPS, clip length, bitrate or quality. Blank fields inherit the main recording settings. A change that needs a new encoder restarts the replay buffer. Active full recordings keep their starting settings until stopped. Profiles work independently of folder sorting.

- Click to select, Ctrl+click to change individual selections, or drag a box across clips. Hold Ctrl while dragging to extend the selection.
- Use **Edit** to open the video in Clips when the editor is enabled.
- The buttons and right-click menu offer actions including **Copy**, **Show in folder**, **Create link**, **Add to clip list** and **To DaVinci**.
- Press **Delete**, use **Delete...** or choose **Move to Recycle Bin...** to request recycling. **Delete permanently...** skips the Recycle Bin. Both ask you to confirm. Cancel or press Escape to keep the files. Clips being blended cannot be deleted until the job stops.
- **Clear all WAVs** cleans up extracted track files after confirmation.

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

Direct3D 11 can accelerate theme wipes and large glass blur passes. CPU paths remain available. Smart Blur checks for scene changes, and repeated renders can reuse Auto Config scan summaries. Timeline and preview images use bounded memory. Long previews can use smaller images without changing export resolution.

The interface tracks changed regions and redraws them into a bitmap. It uses the Windows compositor for animation timing, caches reusable shapes and refreshes glass when the pixels behind it change. The capture engine runs in a separate process. Commands travel through a queue and video previews use shared memory.

## Files and folders
| What | Where |
|---|---|
| Recording, blur and export settings (the engine's) | `%APPDATA%\Clipper\clipper.ini` |
| Blur configs | `%APPDATA%\Clipper\blur-config.cfg`, `-2.cfg`, `-3.cfg` |
| The app's settings (theme, glass, window, live view) | `%APPDATA%\Clipper\app.json` |
| Game profiles, folder history and blur destination | `%APPDATA%\Clipper\library-settings.json` |
| Prior settings and original migration snapshot | `%APPDATA%\Clipper\app.json.bak` and `app.json.pre-1.48.2` |
| Logs | `%APPDATA%\Clipper\app.log`, `engine.log` |
| The unpacked engine | `%LOCALAPPDATA%\Clipper\engine\ClipperEngine-<version>.exe` (older versions are removed) |
| Track WAVs for Resolve | `%TEMP%\Clipper\Audio tracks` |

## Interrupted saves

**Starting…** waits for a fresh capture keyframe. Press again to cancel. Recording requires at least 256 MiB available at startup and attempts to reserve 64 MiB for finalization. If capture stalls, Clipper can switch capture methods and save separate recovery segments. Automatic recording recovery allows two retries in 45 seconds, with a 12-second timeout per start request. Disk errors and critically low space stop automatic resumption. Check the status line and the saved segments before continuing.


Leave unfinished recording files ending in `.recording` in place. Free enough space for another copy and restart Clipper. It checks the save folder and `Videos\Clips` for recoverable data. Look for `_recovered.mkv` and verify playback before discarding any `.damaged` files. A `.mkv.ready` file is awaiting publication. A `.part` file may be incomplete.

## Troubleshooting
- **"The classic Clipper window is open":** the engine and the classic `ClipperEngine.exe` window can't run at the same time,
  because they share hotkeys and the capture. Close the classic window and the app takes over within 2 s.
- **Fewer frames than you set:** make the high-refresh monitor the primary display, keep Discord's window off a 60 Hz
  screen, and try Windows Graphics Capture.
- **The engine keeps stopping:** details are in `%APPDATA%\Clipper\engine.log`.
- **Dialogs** use the app theme for confirmations. File and folder pickers use Windows controls.

## Building from source

For a Windows x64 build, put LLVM-MinGW and Go on PATH and run ./build-windows.ps1 in PowerShell. It writes Clipper.exe in this directory.
*For the author and people with written permission only - see [LICENSE](LICENSE).*

On Windows, run `build-windows.ps1` with x64 UCRT LLVM-MinGW and Go 1.24 or newer. Keep `app/ffmpeg48.zip.part0` to `part3` (the FFmpeg archive in parts under 25 MB, embedded and read as one) and `app/vendor` with the source. The script rebuilds the native engine, packs it, runs tests and builds the GUI. Set `CLIPPER_BROWSER_TEST=1` to include the local headless browser tests.

**Engine** (`src/`, C++17)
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
Clipper checks GitHub for updates on startup. You can also open **Settings → Engine and files → Check for updates**. If you accept an update, Clipper verifies the downloaded executable and restarts. Your settings carry over. A separate prompt asks whether to remove the previous executable.

## Licenses and credits
- **FFmpeg and ffprobe** from [Gyan’s Windows essentials build](https://www.gyan.dev/ffmpeg/builds/), version 9.1. Clipper unpacks and invokes these unmodified, separate programs. See the [GPL v3 license](third_party/ffmpeg/LICENSE), [build details](third_party/ffmpeg/README.txt) and [FFmpeg source revision](https://github.com/FFmpeg/FFmpeg/tree/74e4393595). The bundled archive omits ffplay.
- **Gorilla WebSocket** v1.5.3 provides the browser control connection. See the [BSD license](app/vendor/github.com/gorilla/websocket/LICENSE) and [authors](app/vendor/github.com/gorilla/websocket/AUTHORS).
- **Microsoft Edge** and **Google Chrome** are used from the system installation under their own terms.
- **Clipper itself:** proprietary - see [LICENSE](LICENSE). The source and this README are published for viewing only;
  running the official release for personal use is allowed. Copying, modifying or building it, or using the code or the
  explanations of how Clipper works to make another app, needs written permission.
- **NVENC header:** `src/nvEncodeAPI.h` and the `ffnvcodec` headers are NVIDIA's MIT-licensed headers from
  FFmpeg/nv-codec-headers.
- **Blur configs:** the format follows Blur by f0e.

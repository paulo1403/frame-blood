# frame-blood UI redesign for a final release — design

Date: 2026-12-29
Status: approved approach (A), pending user review of this spec.

## Objective

Turn the BloodHeroUI control panel (`frame-blood-ui`) from a two-tab library stub into a final-quality desktop panel that exposes everything the engine has gained (native Wallpaper Engine scene renderer, Workshop library support, MP4 video textures, stock effects, custom Workshop shaders, MP4/image/video wallpapers, playlist rotation) and controls the active wallpaper host.

## Non-goals

- No change to the renderer features or candidate lists.
- No merging of engine and UI processes (the detached host stays).
- No i18n; UI text stays English.
- No new BloodHeroUI widgets or changes to pinned dependencies (`BloodHeroUI v0.1.4`, `ui` from Blood `v0.0.23`).

## Constraints and facts

- BloodHeroUI v0.1.4 has no image component; the underlying `ui` package exposes `ui.View.image(key, size, ImageId)` and `ui.Window.upload_external(slot, pixels, w, h, PixelOrder.Bgra8)` (slots 1..64), but `ui.app.run` hides the window shell. The panel must use the lower-level `ui.app.Runner` loop (pattern in `pkg/ui/examples/smoke.blood`) so it can call `r.sh.upload_external(...)`.
- Engine host loops live in `main.blood` (`live_host_windows`, `run_video`, `run_scene`) using `frame_blood.win.*` FFI; tray actions come from `poll_action`, pause via `toggle_pause`, exit via `live_destroy`.
- Persistent files live in `%APPDATA%\frame-blood\` on Windows (`$HOME/.config/frame-blood` elsewhere via `frame_blood.config.config_file`).
- Scene composition exists in `c/win_scene.cpp` (CPU path used by selftests); video decode via Media Foundation exists (`c/win_video.cpp`, M3.63); WIC image decode exists (`c/win_desktop.cpp` / `win_scene.cpp`).

## Architecture

### 1. Host state and control (files in `%APPDATA%\frame-blood\`)

`host.json` written by the active host:

```json
{
  "pid": 1234,
  "kind": "scene",
  "path": "C:\\...\\scene-proj",
  "title": "Scene name",
  "paused": false,
  "shuffle": false,
  "every_secs": 0,
  "volume": 0,
  "index": 0,
  "count": 1,
  "monitors": 1,
  "heartbeat_ms": 1700000000000
}
```

- Written on host start, on every state transition (pause toggle, next track, volume change, playlist step) and refreshed at least every ~1 s while running (`heartbeat_ms` from `std.perf.now_ns`-based or wall clock).
- Deleted on clean exit (`live_destroy` path).
- UI treats it as stale when `now - heartbeat_ms > 3000` or when the file is missing.

`host.cmd` written by the UI, consumed by the host:

- One command per line: `toggle_pause`, `next`, `stop`, `volume <0..100>`.
- Host polls at each loop iteration (16/33/200 ms loops): reads whole file, applies commands in order, truncates/deletes the file. Unknown lines ignored.
- Semantics:
  - `toggle_pause`: calls existing `toggle_pause` and flips `paused` in `host.json`.
  - `next`: live rotation advances to next track immediately; scene/video ignore it.
  - `stop`: host calls `live_destroy`, deletes `host.json`, exits 0.
  - `volume N`: video/live-with-video hosts apply the new volume through a new FFI `fb_win_set_volume(host, volume)` implemented in the C++ video/desktop layer (MF audio client volume); scene/image hosts update the field only.

Host control is implemented as shared Blood helper functions in a new module (`hostctl.blood`) used from the host loops, so live/video/scene share the same write/poll logic.

### 2. Engine CLI additions

- `frame-blood status`: prints `host.json` content (or `not running` + exit 1).
- `frame-blood stop`: writes `stop` to `host.cmd`; exit 0 (1 when no live host).
- `frame-blood preview <path> --out <file.rgba> --width W --height H [--time T]`:
  - `<path>` is an image, a video file or a Wallpaper Engine project folder (scene or video project).
  - Scene: CPU compose the scene at `W x H` (orthogonal projection scaled to the output aspect; full renderer: stock effects, particles, puppets, models, SceneScript, Workshop custom shaders, MP4 textures) at time `T` seconds (default 0), write raw BGRA (`W*H*4` bytes) to `<file>`.
  - Video: decode the frame at `T` (default 0) via Media Foundation and scale to `W x H` BGRA.
  - Image: WIC decode and scale to `W x H` BGRA.
  - Errors print one line to stderr and exit non-zero without writing partial garbage.
  - Implemented as a new C++ entry point (`fb_win_preview_file` or similar) exposed through the existing FFI table, wrapped by a new CLI command parsed in `cli.blood`.
- Existing commands (`apply`, `live`, `video`, `scene`, `autostart`, `resume*`, `ui`, `doctor`) keep their behaviour.

### 3. UI (`uiapp/`)

Modules:

- `uiapp/sources.blood` (pure, VM tests): source definitions and scanning.
  - Auto-detected sources: Steam Workshop `...\steamapps\workshop\content\431960` (scenes, video projects, images), Wallpaper Engine projects `...\steamapps\common\wallpaper_engine\projects`, `Pictures\frame-blood`, `Pictures`, `Videos` (user folders via `USERPROFILE`). Steam root detection checks common paths (`C:\Program Files (x86)\Steam`, `C:\Program Files\Steam`, `$STEAM_PATH`) and hides missing ones silently.
  - Custom folders from `ui.json`.
  - Entry model: `path, label, kind (image|video|scene), source label, detail`.
  - Media classification extended: images png/jpg/jpeg/bmp/gif/webp, videos mp4/mkv/webm/avi/mov/m4v, scene project dirs containing `scene.json`, WE video projects (`project.json` with video kind) treated as video.
- `uiapp/hostctl.blood` (pure helpers + thin FFI wrappers):
  - `HostState` struct + JSON encode/decode, staleness check, command file formatting/parsing.
- `uiapp/preview.blood`:
  - Deterministic cache key from `(path, mtime-or-size, W, H)` (e.g. FNV-1a hex), cache files `%LOCALAPPDATA%\frame-blood\thumbs\<key>.rgba`, `ensure_preview(engine_exe, path, out_raw, w, h)` spawning `frame-blood preview ...` synchronously (`.Capture`, wait), then reading the raw bytes.
- `uiapp/settings.blood`: `ui.json` load/save (theme dark, enabled sources, custom folders, playback defaults volume/every/shuffle).
- `uiapp/panel.blood`: model, messages, views and the `ui.app.Runner` loop.
  - On start: load `ui.json`, scan sources, read `host.json`.
  - Periodic tick (`Cmds.after` ~1 s): refresh host state, heartbeat check.
  - Preview rendering: when selection changes (or Home shows an active host), compute cache key; if missing, invoke engine preview synchronously, then upload via `r.sh.upload_external(slot, bytes, w, h, .Bgra8)`; `v.image("preview", size, ui.ImageId.external(slot))` draws it. One slot for the Library preview and one for Home (`slot 1`, `slot 2`).
  - Views (hero components only):
    - Header: logo, title, version chip (current package version), dark/light toggle.
    - **Home** tab: host card (preview, kind chip, title, path, Playing/Paused chip, Pause/Resume, Next, Stop, volume slider for video/playlists) or empty state; rotation card (folder input, every seconds, shuffle switch, volume slider, Start → `live <folder> --every N [--shuffle] [--volume V]`).
    - **Library** tab: kind filter chips (All/Scenes/Videos/Images), source filter, search, list (hero list_box), preview + metadata for the selection, Apply (images only) / Play / Open folder, Add folder input, Rescan.
    - **Settings** tab: Appearance (theme), Startup (autostart), Library sources (toggle switches for each detected source, custom folders list with remove, Add folder), Playback defaults (volume, every seconds, shuffle), About (version, engine capability summary, Doctor output).
  - All failures surface as hero toasts with clear text; missing engine binary shows a persistent warning card; missing sources hidden; empty library shows guidance alert.
  - UI English, concise labels.

### 4. Data flow examples

- User clicks Play on a Workshop scene: UI writes `ui.json` defaults if needed, spawns `frame-blood.exe scene <path>` detached; host starts, writes `host.json`; Home tab (tick) shows preview + Playing; Pause writes `toggle_pause` into `host.cmd`, host applies and updates `host.json`.
- Selecting a library entry: UI computes cache key; on miss runs `frame-blood.exe preview <path> --out <cache>.rgba --width 320 --height 180`; reads bytes; uploads slot 1; `v.image` shows the 16:9 frame.

## Error handling

- Preview command failures (missing file, decode error, scene compose failure): placeholder icon + detail text in the preview card, toast once, retry available on Rescan.
- Corrupt/stale `host.json`: treated as "not running".
- `host.cmd` write failure: toast; controls remain usable via tray.
- Engine exe missing next to UI: warning card with build hint; Library still browses, Play/Apply disabled.
- Scanning permission errors: source skipped silently, count shown in Rescan toast.

## Testing and verification

- Engine: C++ probe selftests for state/command file handling and `preview` output (scene/video/image, expected BGRA pixels); CLI VM tests for `status`, `stop`, `preview` argument parsing; `blood check`, `blood test --engine vm` (62/62 + new tests); headless corpus probe stays 309/309.
- UI: VM tests for pure modules (source scan classification, host state JSON, command formatting, preview key, settings round-trip); `blood build frame_blood_ui.main -o frame-blood-ui.exe` builds; `blood check`; live window smoke left to the user (no window automation while the user is at the PC).
- CI green on windows-latest and ubuntu-latest per slice; docs bullets in README / docs/m3-plan.md / spec; version bumps.

## Delivery slices

1. **M3.66** host state + command file + `fb_win_set_volume` + `status`/`stop` commands + tests.
2. **M3.67** `preview` CLI + C++ preview entry point (scene CPU, video MF, image WIC) + tests.
3. **M3.68** UI pure modules (`sources`, `hostctl`, `preview`, `settings`) + `ui.json` + VM tests.
4. **M3.69** panel redesign with `ui.app.Runner` loop, external-texture previews, Home/Library/Settings views, final polish, docs, version bump.

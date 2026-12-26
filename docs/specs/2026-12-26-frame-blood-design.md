# frame-blood design

Date: 2026-12-26
Status: M0 accepted, M1+ sketch

## Goal

A lightweight open-source wallpaper manager / live wallpaper engine written in Blood, for Windows 10/11 and Linux. Long-term ambition is a frame-rust-like feature set (static images, video/animated wallpapers, playlists, multi-monitor, maybe Wallpaper Engine scenes); immediate goal is a solid, testable foundation that compiles and runs in Blood's pre-alpha toolchain.

## Constraints

- Blood `0.0.23` is early pre-alpha: no backward compatibility before 1.0; Windows support is experimental; changing syntax/API between releases.
- No external crates/dependencies exist for Blood like Rust's crates.io; FFI is limited and explicit (`extern service`, `ffi: Ffi { symbols: [...] }`).
- License: GPL-3.0-only (keeps compatibility with frame-rust if code is ever ported, avoids ambiguity with the `frame-*` name).
- Independent project, credited to frame-rust as inspiration.
- YAGNI: ship a small working slice per milestone, no speculative abstraction.

## Architecture (M0)

Single Blood package `frame_blood`:

| File | Responsibility |
|---|---|
| `cli.blood` | Pure argument parsing (`parse(args) -> Command`), help/version text. |
| `linux.blood` | Pure Linux planning: env detection (`XDG_CURRENT_DESKTOP`, `XDG_SESSION_TYPE`) -> `Vec<Invocation>` of commands, `describe(...)` for doctor. |
| `win.blood` | Windows Win32 FFI: `extern service User32 { SystemParametersInfoW }`, `apply_static(path)`. |
| `main.blood` | Entry point, `provide { User32 }`, I/O, Linux command execution via `std.sys.Process`, `doctor`. |
| `package.blood` | Package manifest + FFI allowlist (`SystemParametersInfoW`, `windows: Link { libs: ["user32"] }`). |

### CLI contract

- `frame-blood` / `--help` / `-h` / `help` -> help text, exit 0.
- `--version` / `-V` / `version` -> `frame-blood 0.1.0`, exit 0.
- `doctor` -> OS + detected Linux desktop/session/backend, exit 0.
- `apply <image>` -> checks image exists, resolves absolute path, applies static wallpaper. Exit 0 on success, 1 on failure/unsupported desktop, 2 on bad command line.
- Unknown command -> error to stderr + help to stdout, exit 2.

### Platform behaviour

Windows:
- `SystemParametersInfoW(SPI_SETDESKWALLPAPER=0x0014, 0, utf16_nul(path), SPIF_UPDATEINIFILE|SPIF_SENDCHANGE=0x03)`.
- Path converted with `std.sys.utf8_to_utf16_nul`.

Linux (priority order, case-insensitive desktop match):
1. GNOME/Unity (`gnome`, `unity`): two `gsettings set org.gnome.desktop.background picture-uri{,-dark} file://<abs>` calls.
2. KDE/Plasma (`kde`, `plasma`): `plasma-apply-wallpaperimage <abs>`.
3. Sway (`sway`): `swaybg -i <abs> -m fill`.
4. X11 session (`x11`): `feh --bg-fill <abs>`.
5. Otherwise: unsupported.

Every invocation must exit zero; otherwise the error names the program and its stderr.

## Testing

- Pure logic (CLI parser, Linux planner, ASCII case-insensitive search) is unit-tested inline and runs with `blood test --engine vm` without Clang.
- CI builds natively on `ubuntu-latest` and `windows-latest` to prove the FFI and platform branches link on both targets.
- Real wallpaper application is manual smoke testing (it changes the desktop).

## Review focus (M0)

- Linux path with spaces/spelling in `XDG_CURRENT_DESKTOP` (e.g. `ubuntu:GNOME`, `KDE`, `sway`, `Hyprland` unsupported).
- Relative path passed to `apply` must be resolved to absolute before Linux `file://` URI or Win32 call.
- Missing file and unsupported desktop must print a clear message and return non-zero without touching the wallpaper.
- `SystemParametersInfoW` failure on Windows must not crash (returns false, message, exit 1).
- Windows cross-compile: Linux build must not reference `SystemParametersInfoW` (guarded by `if std.os.target() is .Windows`).

## M1 implementation notes

- **Windows live host (`frame-blood live <image>`)**:
  - `c/win_desktop.cpp` (C++20, compiled through Blood's `ffi.windows.Link.c_sources`) owns the desktop window, decoding (`stb_image`) and rendering; Blood orchestrates via `extern service Desktop` (`fb_win_desktop_create/present/pump/destroy`).
  - Raised desktop (Win11 24H2+/25H2, build 26300 tested): `Progman` has `WS_EX_NOREDIRECTIONBITMAP`; `SHELLDLL_DefView` and the shell `WorkerW` are its children. Plain GDI, `WS_EX_LAYERED` children and `UpdateLayeredWindow` were all composed invisibly on build 26300. Working path: `WS_EX_NOREDIRECTIONBITMAP` child of `Progman`, slotted below `SHELLDLL_DefView`, with a DirectComposition visual hosting a `CreateSwapChainForComposition` swapchain (`FLIP_SEQUENTIAL`, `B8G8R8A8_UNORM`, `PREMULTIPLIED`); frames are bilinear cover-scaled into a D3D11 staging texture and copied to the backbuffer.
  - Classic layout (Win10 / Win11 ≤ 23H2): GDI child of the top-level `WorkerW` behind `SHELLDLL_DefView`.
  - `0x052C` is sent to `Progman` with `(0xD, 1)` and `(0, 0)` to make Explorer rebuild the wallpaper layer.
  - Pixel convention: decode RGBA → premultiplied BGRA for both DIB and swapchain; cover crop centered.
- **Config/volume follow-up (0.9.0)**: `Config` gained `volume: u64 = 0` (old JSON without it decodes as 0); config is saved for any validated `live` path (folder playlist, single image or single video), not only folders. CLI adds `--volume 0-100` to `live`; `live_host_windows(paths, every_secs, volume)` passes it to `video_open` for video items (images ignore it). `live --resume` restores path/every/shuffle/volume. Verified: `live mix --every 3 --volume 50` runs clean and writes `volume: 50`; single-image `live` writes config and resumes; `live --volume 101` exits 2. Tests: 33 VM tests.
- **Persistent config + `live --resume`**: `config.blood` (`frame_blood.config.Config { path, every_secs, shuffle }`, `@derive(std.Json)`); file at `%APPDATA%\frame-blood\config.json` (fallback `$HOME/.config/...`). Folder `live` runs save best-effort after validation; `live --resume` (`.Resume` command) loads it and calls `run_live`; missing config prints a hint and exits 1.
- **Tray icon (Windows)**: hidden `FrameBloodTray` window + `Shell_NotifyIconW` (IDI_APPLICATION, tooltip "frame-blood", `TaskbarCreated` re-add). Left-click toggles pause; right-click menu Pause/Resume, Next, Quit via `TrackPopupMenu`. Host exports `fb_win_desktop_poll_action` (0 none, 1 toggle-pause, 2 next, 3 quit) and `fb_win_desktop_toggle_pause`; `user_paused` is merged into the pause policy in `tick`. Blood `live_host_windows`/`run_video` poll the action each tick (Next rotates folder playlists only; Quit destroys the host and exits 0). Link lib `shell32`.
- **Optional video audio**: `video <file> [--volume 0-100]` default 0 (muted; no audio client/decoder created). When volume > 0, a second `IMFSourceReader` decodes the audio stream to PCM 16-bit/48 kHz/stereo and a WASAPI shared-mode `IAudioClient` on the default render endpoint plays it, with `ISimpleAudioVolume::SetMasterVolume(volume/100)`. Feeding is non-blocking from `fb_win_desktop_tick` (pending PCM buffer → render client when space), audio reader seeks to 0 on EOF for looping, and the existing pause policy calls `Stop()+Reset()` on pause and `Start()` on resume. Link lib `mmdevapi`. Later (0.9.0) `live --volume` passes volume to video items; (0.10.0) loops are tied: video frames are paced from sample presentation timestamps relative to a play epoch (with one-frame lookahead, nominal-fps fallback), audio EOF only stops feeding, and on video EOF `fb_video_restart` restarts video + audio together from 0 (pending PCM cleared, WASAPI queue flushed, epoch reset), so they no longer loop independently. Residual limits: within a loop audio is clocked by the sound card and video by QPC (small drift on very long clips), and pause drops queued WASAPI audio and resumes from pending PCM.
- **Wallpaper Engine video projects (M3 start)**: `we.blood` (`frame_blood.we`): `Kind { Video, Scene, Web, Application, Unknown }`, `Project { kind, file }`, pure `parse_project(json)` via `std.json.Cursor` (7 VM tests), `load_project(dir)`, `video_file(dir)`. `run_video` treats a directory as a WE project: video type resolves `project.json.file` and plays it; other kinds print `Wallpaper Engine <kind> projects are not supported yet (M3); only video projects are supported` and exit 1; non-project dirs get a clear error. `run_live` routes WE project dirs to `run_video`. Research/milestones for scene support: `docs/m3-scenes-research.md`.
- **Windows video auto-pause**: `fb_video_should_pause()` in `c/win_desktop.cpp` pauses when
  `GetSystemPowerStatus().ACLineStatus == 0` (on battery) or when `GetForegroundWindow()` is a
  visible, non-minimized app window (not Progman/WorkerW/taskbars/FrameBloodHost) whose rect
  covers an entire monitor. `fb_win_desktop_tick` skips decoding while paused and resets each
  video deadline to `now + frame_period`, so playback resumes on the next frame without
  fast-forwarding. Verified locally: secondary monitor pixel diff 1172/5885 playing →
  0/5885 with a fullscreen foreground window on the primary → 570/5885 after closing it.
- **Linux (deferred)**: all further Linux work is paused by owner decision until the Arch
  Linux (Ryoku) machine is available; backlog and resume steps live in `docs/linux-status.md`.
  Linux CI build + Xvfb smoke test remain green.
- **Windows video wallpapers (`video <file>`, `c/win_video.cpp`)**:
  - `fb_video_open`: Media Foundation `MFCreateSourceReaderFromURL` with `MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING=TRUE`, selects first video stream, negotiates `MFVideoFormat_RGB32`, reads frame size/stride/fps from the current media type.
  - `fb_video_read_frame`: first video stream samples → contiguous buffer → copies rows to top-down BGRA (handles negative or positive stride from MF), forces alpha 255. `fb_video_restart` seeks to 0 on EOF for looping.
  - Host: `fb_win_desktop_video_open(handle, monitor, path)` opens one decoder per monitor; `fb_win_desktop_tick(handle, timeout_ms)` pumps messages, sleeps until the earliest frame deadline, paces frames by `fps` (`frame_period_ms` via QueryPerformanceCounter), and presents through the same DirectComposition swapchain (or GDI for classic).
  - CLI: `frame-blood video <file>`; Windows-only (Linux prints pending mpv/GStreamer).
  - Verified locally with Big Buck Bunny 360p MP4: motion, colors (BGR order correct), icons above video, both monitors, loop past 10s, no decode errors. Link libs added: `mfplat`, `mfreadwrite`, `mfuuid`.
  - Mixed image+video playlists (Windows): `playlist.blood` adds `is_video_name`, `fill_media`, `media_in_folder` (images + `.mp4 .m4v .mov .wmv .avi`, visible files only). `live_host_windows` picks `video_open` for video items and `live_present` for image items; `live_present` stops any active decoder on that monitor; `fb_win_desktop_tick` handles both message pumping (no-video sleep in the same timeout path) and video frame pacing. Verified on two monitors: secondary image `01-horizon` + primary video `b.mp4` → after interval secondary video + primary image `02-peak`, no errors. Linux live playlists stay image-only until video support exists.
- **Windows polish (0.12.0)**: single-instance named mutex `Local\FrameBloodInstance` in `fb_win_desktop_create` (clear stderr message + host==0 on duplicate; handle released in destroy/failure paths); `autostart on|off|status` via Win32 registry FFI (`fb_win_autostart_on/off/query`, `GetModuleFileNameW`, HKCU Run value `frame-blood` = quoted exe path, advapi32); auto-pause also when `GetForegroundWindow()==NULL` (lock screen/secure desktop). 
- **M3.0.1 scene parallax**: `fb_win_scene_open/compose/close` cached `FbScene` (layers + decoded textures + canvas); one-shot `fb_win_scene_render_bgra` = compose(cursor 0,0). Per-monitor cursor state in `FbMonitor`; `tick` recomposites ≤30 fps only when cursor moved, skipped while auto/user paused; tray Pause toggles, Quit exits. Formula: normalized cursor per monitor (-0.5..0.5, 0,0 center), layer offset `dx = clamp(parallax_x * 100 * cameraScale * nx, ±200)`, `dy = -clamp(parallax_y * 100 * cameraScale * ny, ±200)`, `cameraScale = clamp(cameraparallaxamount * cameraparallaxmouseinfluence, 0, 4)`, optional `cameraparallaxdelay` smoothing. `SceneConfig { path }` in `%APPDATA%\frame-blood\scene.json`; `scene` saves, `scene --resume` restores. Fixture extended with `parallax-marker` solid layer + camera parallax fields; offscreen compose checks: 32 changed pixels only inside marker region, one-shot equals compose(0,0). 55 VM tests after merges.
- **M3 breakdown**: `docs/m3-plan.md` (M3.0 done, M3.0.1 done, M3.1a GPU pipeline done, M3.1b TEXS/timeline done, M3.1c effects/particles done effects whitelist/particles, M3.2 shaders/SceneScript/puppet/3D, separate web/Live2D/Linux tracks). Third-party notices in `THIRD_PARTY_NOTICES.md`; release workflow builds Windows/Linux artifacts on tags.
- **M3.1a GPU scene renderer (0.13.0)**: contract in `win_scene.h` (`fb_win_scene_gpu_prepare/draw/release/selftest`, opaque device/context/RTV pointers). `win_scene.cpp`: GPU state on `FbScene` (released from `scene_close`), runtime `D3DCompile` HLSL `vs_4_0`/`ps_4_0` (POSITION NDC + TEXCOORD + COLOR; PS texture*color), one `DXGI_FORMAT_R8G8B8A8_UNORM` texture+SRV per decoded texture uploaded premultiplied (cached by Texture*), 1x1 white texture for solids, per-layer linear/point clamp sampler, dynamic WRITE_DISCARD vertex buffer, blend ONE/INV_SRC_ALPHA, clear from scene clear color; CPU computes quad NDC corners with identical transform/parallax/cover-fit math; draw does not Present. `win_desktop.cpp`: `FbMonitor.scene_gpu`; `fb_gpu_present_scene` GetBuffer(0)->CreateRenderTargetView->prepare/draw->unbind->release->Present; prepare/draw failure logs once + falls back to CPU compose; classic/GDI stays CPU. Selftest: headless D3D11 hardware/WARP, 256x144 & 160x100 targets, CPU vs GPU readback at (0,0) and (0.5,-0.5): max diff 1, 0/36864 pixels >1. Verified live `scene` smoke with GPU active (no fallback warning) + 55 VM tests + `d3dcompiler` lib added.
- **M3.1b scene animation (0.14.0)**: (1) TEXS spritesheets: `fb_decode_tex` now loops every TEXB image (mip 0 decoded; images 1..n-1 in `Texture::extra`) and parses `TEXS0001/0002/0003` (frames: image, seconds, corner + across + down edge vectors in image pixels normalized to UV; formula uv = corner + across*u + down*v). Material pass combo `SPRITESHEET` (=1, case-insensitive) enables playback: cumulative per-frame seconds (rounded 1e-6) loop; zero-duration frames skipped; frames may be turned/sub-rects. Without the combo image 0 is shown static (diagnosed). (2) Timelines: bound property `{value, animation}` on origin/scale/angles/color/alpha/brightness; options fps/length/mode(loop|single|mirror)/wraploop/startpaused, `relative`; channels c0..c3 of keys {frame,value,back,front}; slopes: enabled=false chord, magic=true through-neighbours (wrap via length in wraploop loops), dragged 5*y/(x*span), flat 0; cubic Hermite; loop mod length, mirror triangle, single clamp; channels without keys keep base; relative adds base; unsupported modes refused with diag, unsupported components diag. Parent transforms recomputed per frame in `fb_build_eval` topological order. (3) Clock: `fb_win_scene_set_time/get_time`, `fb_win_scene_is_animated` (sprites or non-paused timelines); CPU compose and D3D11 draw evaluate identical frame state; GPU prepare uploads all images (SRV keyed texture+image). Host: `scene_animated`, `scene_time_ms/clock_ms`; `tick` advances clock only while playing (paused ticks keep clock aligned; auto/tray/lock hold frame) and presents <=30 fps while dynamic or cursor moved. Fixture: mover origin timeline 6->22 linear, fade alpha 1->0.25, 2-image TEXS0002 sprite-check red->green 0.5s each. Verified: C selftests (incl. fixture pixels at t=0/0.6/1.0 and loop reset, TEXS decode, slopes/modes), GPU vs CPU at 4 times x 2 cursors (<=1 LSB), live 2-monitor smoke showed sprite flip and mover/fade motion; 55 VM tests.
- **M3.1c effects whitelist + particle subset (0.15.0)**: (1) Effects: `Layer::effects` (`LayerEffect`): visible `effects[]` of an object matched by kind token in stock file path / project effect definition name / pass material path: Tint (`ui_editor_properties_color` rgb multiplier), Opacity (`ui_editor_properties_opacity`/`_alpha`), Brightness (`ui_editor_properties_brightness`), Scroll (`ui_editor_properties_speed` default 0.2 0.2 and `ui_editor_properties_repeat` default 1 1 → `uv' = uv*repeat + speed*time` after sprite-frame mapping; wrap sampling: GPU wrap samplers, CPU wrapped bilinear texel indices; non-zero speed marks scene dynamic), Blur (`ui_editor_properties_scale` default 1 1 → radius `round(scale*8)` px max 64; layer rendered alone premultiplied into float scratch then running-sum separable box blur H+V and composited). Parameters read from passes' `constantshadervalues` (last pass wins, effect def passes fallback). Hidden effects ignored; unsupported effects counted once per scene with first names diag. `fb_win_scene_gpu_prepare` returns -9 with "scene has blur effects; using the CPU compositor" so host falls back to CPU once; GPU draw applies tint/opacity/brightness in vertex color and scroll in UVs + wrap samplers. (2) Particles: `LayerKind::Particle` + `ParticleSystem` parsed from `particles/<file>.json` + genericparticle material: boxrandom/sphererandom emitters (rate/origin/distance/directions/speed/burst), initializers lifetimerandom/sizerandom/alpharandom/colorrandom/velocityrandom/rotationrandom/angularvelocityrandom (min/max/exponent), operators movement (gravity/drag)/alphafade/sizechange/alphachange/colorchange, one texture + overbright, blending translucent/additive/normal, TEXS frames sequence*multiplier or randomframe (equal frame size), flags 0/1 world-space; other features refused with diag. Deterministic 1/60 s CPU simulation stored in ParticleSystem (LCG seed, starttime warmup, reset on backward time, >4 s jump resyncs with 2 s history, maxcount capped 2000) advanced by both CPU compose and GPU draw (`fb_p_advance_to`), sprites sized in scene units through layer world matrix + parallax; CPU rasterizes premultiplied sprites, GPU emits particle quads into the dynamic vertex buffer with additive (ONE/ONE) or premultiplied blend and uploaded per-image SRVs. Fixtures: we-scene dust + sparks particles and fx-gpu layer; loose we-fx effects fixture. Verified by C selftests (effect/blur/scroll pixel values, dust/sparks present & moving, hidden/unsupported diag), GPU-vs-CPU across 4 times x 2 cursors (particles/effects included; <=1% pixels >4 LSB, <=0.1% edge pixels >16 LSB), live 2-monitor smoke/screenshot on D3D11 (no fallback warning), 55 VM tests.
- **M3.2a text layers + M3.2b animated effect values (0.16.0)**: Text objects (`text`, `font`, `pointsize`, `alignment`, object `color`, optional `size`) are rasterized natively with Win32 GDI (`fb_raster_text`): UTF-8 → UTF-16, multi-line split, font = system face or project VFS font file (`AddFontMemResourceEx`, face from basename), pixel height = clamp(pointsize, 4, 512) × kTextSupersample(4); text drawn black on white into a top-down 32-bit DIB (grayscale antialiasing), alpha = 255 − luminance, output white RGBA texture; lines aligned left/center/right; quad logical size = object size or measured bitmap / 4. Layer becomes a regular Image layer (timelines, effects, parallax, parent transforms, GPU texture upload and D3D11 presentation). Fixture `tests/fixtures/we-text`; live screenshot verified sharp white multi-line and red text. Effect constants can be bound `{value, animation}` timelines parsed by `fb_parse_timeline` (tint color c0..c2, opacity/alpha c0, brightness c0, scroll speed c0..c1, scroll repeat c0..c1, blur scale c0..c1); `fb_layer_look` evaluates them at the scene clock (tint/opacity/brightness as multipliers, scroll affine `uv*repeat + speed*t`, blur radii) and playing effect timelines mark the scene dynamic. Fixture `we-fx` brightness timeline 0.5→1.0 verified at t=0.5 pixel 96 (base 64). Verified by C selftests (text glyph pixel counts, we-fx brightness timeline), GPU-vs-CPU selftest unchanged rc=0, 55 VM tests, live smoke.
- **M3.2c particle instance overrides (0.17.0)**: particle object `instanceoverride` object applied at parse time to the ParticleSystem: `count` scales max, `rate` each emitter's rate, `lifetime`/`size`/`alpha` spawn ranges, `speed` spawn velocity + emitter speeds, `colorn`/`color` tint spawn colors (color ignored when colorn present; 0..1 vs 0..255); id and script/animation-bound entries skipped; unknown keys / invalid factors / empty lifetime refuse the layer with diagnostics. Fixture we-scene dust object carries count/rate/lifetime/size/alpha/speed/colorn overrides; verified by selftests/GPU compare.
- **M3.2d GPU blur (0.18.0)**: D3D11 blur pipeline in `win_scene.cpp`: `kFbGpuBlurPS` separable box filter (cbuffer `BlurParams { float2 dir; int radius; float pad; }`, static loop -64..64 masked to ±radius, bilinear clamp sampler at texel centres), `ps_blur`, `blend_none`, 16-byte dynamic `cb_blur`, lazy full-size RGBA8 ping-pong targets `blur_a`/`blur_b` (RTV+SRV, recreated on output size change, released in destroy), one reserved fullscreen composite quad per blur layer (`DrawItem{blur, blur_x, blur_y, comp}`). `gpu_draw`: render layer into A (transparent clear, premultiplied blended), H pass A→B, V pass B→A (skip radius 0), composite final target over main RTV with normal blend. Exact match of CPU clamped running-sum box blur modulo 8-bit rounding. `we-scene` fixture adds `fx-blur-gpu`; GPU-vs-CPU selftest passes 4 times x 2 cursors; live D3D11 smoke/screenshot with no fallback.
- **Linux X11 live host (`c/linux_desktop.cpp`, Linux only)**:
  - One override-redirect window per XRandR monitor (`XRRGetMonitors`, fallback single root-size monitor), `_NET_WM_WINDOW_TYPE_DESKTOP`, lowered; image cover-scaled bilinearly into `XImage` pixels packed from the visual's RGB masks, put into a `Pixmap` set as window background (repaints on Expose).
  - FFI: `fb_linux_desktop_create/count/present/pump/destroy`; Blood wrappers in `linux_host.blood` (namespace `frame_blood.linux_host`, service `Desktop`, `@target(os: "linux")`).
  - X11 sessions only; Wayland is not supported yet. **Status: PAUSED** until real-session testing on Arch Linux (Ryoku); handoff and resume checklist in `docs/linux-status.md`. Playlist/multi-monitor loop in `main.blood` is shared shape with Windows (`live_host_linux`).
  - CI: Ubuntu installs `libx11-dev libxrandr-dev xvfb`; build links `X11` + `Xrandr`; Xvfb smoke test runs `live tests/fixtures/tiny.png` for 3s and expects timeout 124.
  - **M3.0 static WE scenes**: `scene <project-dir>` in `c/win_scene.cpp` (`fb_win_scene_render_bgra`): VFS over `scene.pkg` (PKGV, magic probe at 0 then 4, hardened bounds/names) or loose dir; `.tex` decode incl. raw LZ4 and BC1/BC2/BC3; minimal JSON parser; CPU compositor for image layers (`image`→model `material`→`passes[0].textures[0]` or direct material) and solid/fullscreen layers with transform/alpha/tint/brightness/parent composition; unsupported layers/effects/shaders/particles/animations skipped with a diagnostics string logged by the host. Debug pixel dump via `FRAME_BLOOD_SCENE_DUMP=<ppm path>`. Coordinate notes: object origins are bottom-left WE ortho coordinates (`[0,w]×[0,h]`, +Y up, cover-fit centered to the output) and `angles.z` is in radians (per real WE scene.json conventions/official docs; one constant to flip if a fixture disagrees). Host: `fb_win_desktop_scene_show(handle, monitor, dir)` renders per monitor and feeds the existing DComp/GDI present path; Blood: `run_scene`, `scene <dir>` + `live <scene project dir>` routing; synthetic fixture `tests/fixtures/we-scene/` + `tools/make_scene_fixture.ps1`; selftest hooks in `win_scene.cpp` (LZ4/BC/TEX/JSON/path hardening) and pixel checks via dump.
  - **`video --resume` config**: `config.blood` adds `VideoConfig { path, volume: u64 = 0 }` stored at `%APPDATA%\frame-blood\video.json` (`save_video`/`load_video`, 3 tests); CLI `video --resume`; `run_video` saves resolved video path + volume best-effort; `run_video_resume` restores or exits 1 with hint.
- **Linux**: `apply` remains M0 (gsettings/plasma/swaybg/feh). Wayland live host planned later (layer-shell / compositor-specific).

## M2 implementation notes (part 1: playlists + multi-monitor)

- `playlist.blood`: pure `is_image_name`, `next_index`, `monitor_index(base, monitor, count)`, `fill_images(dir, entries, shuffle, seed)`; `images_in_folder` wraps `Fs.list`. Shuffle uses `std.rand.seeded(seed)` deterministic RNG; all tested in the VM.
- CLI: `frame-blood live <path> [--every SECONDS] [--shuffle]`; a folder requires `--every > 0`; interval loop in Blood (`std.perf.now_ns()` + `pump(200ms)`), Ctrl+C stops.
- Multi-monitor: `EnumDisplayMonitors` + `GetMonitorInfoW`; one `FbMonitor` per screen with its own window, swapchain/staging (DComp) or GDI surface, and cover-fit scaling. Window local position computed with `ScreenToClient(parent)`. Verified on a 2-monitor setup (DISPLAY2 at `-2560..0`, DISPLAY1 primary at `0..2560`): each monitor shows its own cover-fit image; in rotation monitor `m` shows `paths[(idx + m) % count]`.
- FFI: `fb_win_desktop_count(handle)`, `fb_win_desktop_present(handle, monitor_index, path, len)`.

## Review focus (M1/M2)

- Desktop icons stay visible and on top after `live` starts; `Ctrl+C`/kill restores normal desktop automatically.
- Images of any aspect ratio cover the virtual desktop without distortion or R/B swap.
- Windows build links `d3d11`, `dxgi`, `dcomp`; Linux build still compiles without Windows sources.
- Unsupported Linux `live` fails cleanly without side effects.

## M2+ sketch (not implemented)

- Video wallpapers via FFI (planned: mpv render API, or Media Foundation on Windows + GStreamer/VA-API on Linux), pause on fullscreen/battery, playlists/folders with interval, multi-monitor, config file.
- Linux live host (X11 desktop window; Wayland via layer-shell/compositor tools).
- Wallpaper Engine `.pkg` scenes, Live2D, web wallpapers (huge scope; reference architecture in frame-rust; only if Blood ecosystem supports it).

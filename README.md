# frame-blood

Experimental cross-platform wallpaper tool / live-wallpaper engine written in [Blood](https://github.com/anomalyco/blood) (pre-alpha).

> Status: **M3.0 prototype**. Static images, mixed image/video playlists, video with optional audio/auto-pause, tray + config (Windows), X11 Linux live host (paused until Arch/Ryoku), Wallpaper Engine **video projects** and **static scenes (M3.0)**.
>
> Blood is early pre-alpha (`0.0.23` at the time of writing): syntax and stdlib change between releases. This project is not production software.

Inspired by [frame-rust](https://github.com/aliumutidiz/frame-rust) (GPL-3.0). `frame-blood` is an independent project, not affiliated with or endorsed by frame-rust or Anomaly. No frame-rust code is included.

## What works today (M3.0)

```text
frame-blood --help
frame-blood --version
frame-blood doctor
frame-blood apply <image>
frame-blood live <image|video|folder> [--every SECONDS] [--shuffle] [--volume 0-100]
frame-blood live --resume
frame-blood video <file|project-dir> [--volume 0-100]   # Windows: looping video or WE video project
frame-blood video --resume                              # Windows: replay last video + volume
frame-blood scene <project-dir>                         # Windows: static Wallpaper Engine scene
frame-blood scene --resume                              # Windows: replay last scene (parallax)
frame-blood autostart on|off|status                     # Windows: launch at sign-in
```

- **M3.1c effects whitelist + particle subset (0.15.0)**: **Effects** on a layer's `effects[]` (visible only, in list order) are matched by stock path (`effects/<kind>/effect.json`) or project-local effect JSON name/material; parameters come from every pass's `constantshadervalues`:
  - `tint`: `ui_editor_properties_color` (rgb) multiplies layer color.
  - `opacity`: `ui_editor_properties_opacity` (or `_alpha`, default 1) multiplies layer alpha.
  - `brightness`: `ui_editor_properties_brightness` multiplies rgb.
  - `scroll`: `ui_editor_properties_speed` (vec2, default `0.2 0.2`) and `ui_editor_properties_repeat` (vec2, default `1 1`) map `uv' = uv * repeat + speed * time` after sprite-frame mapping with repeating sampling (wrap sampler on GPU; wrapped bilinear on CPU). Non-zero speed makes the scene dynamic.
  - `blur`: `ui_editor_properties_scale` (vec2, default `1 1`) gives a box-blur radius `round(scale * 8)` px (max 64), separable running-sum box blur H+V over the layer rendered into a premultiplied float scratch canvas, then composited. Blur scenes run on the CPU compositor: `fb_win_scene_gpu_prepare` returns -9 so the host logs one fallback note and presents CPU frames.
  - Unsupported effects are counted once per scene (`N unsupported effect(s) skipped (first: ...)`); hidden (`visible: false`) effects are ignored silently.
  **Particles** (`particle: "particles/x.json"`): subset parser + deterministic CPU simulation at 1/60 s steps shared by the CPU and GPU presenters (state lives in the scene, advances with the scene clock, resets when time goes backwards, `starttime` warmup; jumps >4 s resync with 2 s history).
  - Emitters: `boxrandom` (`rate`, `origin`, `distancemin`/`distancemax` vec3, `directions`, `instantaneous` burst) and `sphererandom` (`distancemin`/`distancemax` scalar, `speedmin`/`speedmax` radial).
  - Initializers: `lifetimerandom`, `sizerandom`, `alpharandom`, `colorrandom` (rgb 0-255), `velocityrandom` (vec3), `rotationrandom`, `angularvelocityrandom` (`min`/`max`/`exponent`).
  - Operators: `movement` (`gravity`, exponential `drag`), `alphafade` (`fadeintime`/`fadeouttime` life shares), `sizechange`, `alphachange`, `colorchange` (`starttime`/`endtime` shares, `startvalue`/`endvalue`).
  - Material: `genericparticle` (or omitted shader), no combos, one texture, optional `ui_editor_properties_overbright`; blending `translucent`, `additive` or `normal`; TEXS sprite-sheet frames (`animationmode` sequence + `sequencemultiplier`, or `randomframe`; frames need equal sizes). Flags only 0 or 1 (world-space ignores the layer transform). Child systems, trails and other emitters/initializers/operators are diagnosed and the particle layer is skipped.
  - Particle size is in scene units; positions/rotation go through the layer's world matrix plus cursor parallax; particles draw in layer order. GPU: particle quads go into the dynamic vertex buffer, additive uses a `ONE/ONE` blend state, textures/images upload at prepare.
  - Fixtures: `tests/fixtures/we-scene` adds `dust` (translucent, boxrandom, movement+alphafade), `sparks` (additive, sphererandom, movement+alphafade+sizechange) and `fx-gpu` (tint+opacity+scroll on the checker); `tests/fixtures/we-fx` (loose files, `tools/make_fx_fixture.ps1`) covers tint+opacity, brightness, scroll, blur and an unsupported `bloom` diagnostic. C selftests check effect/blur pixel values, scroll motion, particle presence/motion and diagnostics; GPU selftest compares GPU vs CPU at 4 times × 2 cursors including particles/effects (≤1% pixels >4 LSB, ≤0.1% geometry-edge pixels >16 LSB); live 2-monitor smoke on D3D11 showed particles and tinted layers with no fallback warnings.
- **M3.1b scene animation (0.14.0)**: timelines and sprite sheets play on the scene clock (`%APPDATA%` untouched, `fb_win_scene_set_time`). **TEXS sprite sheets**: `.tex` files with multiple TEXB images and a `TEXS0001`/`0002`/`0003` frame table decode into per-frame images; each frame maps its corner plus `across`/`down` pixel vectors into normalized image UVs, and when the material pass has combo `SPRITESHEET: 1` frames play in sequence by their per-frame seconds (looping; zero-duration frames skipped; frames may be turned/sub-rect). **Timelines**: `origin`, `scale`, `angles`, `color`, `alpha`, `brightness` may be bound objects whose `animation` has `c0..c3` keyframes (`frame`, `value`, `back`/`front` handles) and `options` (`fps`, `length`, `mode: loop|single|mirror`, `wraploop`, `startpaused`, plus `relative`). Handles: `enabled:false` = linear chord to that neighbour, `magic:true` = smooth slope through both neighbours (with wrap-through across a `wraploop` loop), dragged `x/y` = `5*y/(x*span)`; flat default handles ease. Cubic Hermite between keys; single stops at the end, mirror bounces, loop wraps; channels without keys keep the base value; `relative` adds to base. Animating a parent moves its children. The host `tick` advances the scene clock only while playing (auto-pause, tray Pause and lock screen hold the current frame) and re-presents at ≤30 fps whenever the scene is dynamic. Unsupported modes/components are diagnosed and ignored. Verified by C selftests (slopes, modes, wrap, relative, TEXS decode, sprite timing), deterministic fixture pixel checks (mover/alpha/sprite at t=0/0.6/1.0) and GPU-vs-CPU readbacks at 4 times × 2 cursors.
- **M3.1a GPU scene renderer (0.13.0)**: on DirectComposition monitors `scene` layers are now drawn by **Direct3D 11** straight into the swapchain backbuffer RTV (`fb_win_scene_gpu_prepare/draw/release` in `c/win_scene.cpp`): runtime-compiled HLSL (`vs_4_0`/`ps_4_0` via `D3DCompile`), one texture+SRV per decoded texture (premultiplied RGBA8), 1×1 white texture for solids, CPU-projected NDC corners reusing the exactly same transform/parallax/cover-fit math, linear/point clamp sampler per layer, premultiplied blend (`ONE`, `INV_SRC_ALPHA`), dynamic vertex buffer. Host (`c/win_desktop.cpp`) creates an RTV from `GetBuffer(0)`, draws, unbinds, releases and presents; cursor parallax re-draws at ≤30 fps through the same GPU path. Any prepare/draw failure logs once and falls back to the CPU compositor (GDI/classic windows always CPU). Built-in `fb_win_scene_gpu_selftest` renders offscreen headless and compares GPU vs CPU on the fixture: max per-channel diff 1, 0/36864 pixels >1 at cursor (0,0) and (0.5,-0.5).
- **Windows polish (0.12.0)**: single-instance guard (`Local\FrameBloodInstance`: a second live/video/scene process exits with a clear message); `autostart on|off|status` writes/removes the quoted exe path under `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` via Win32 registry FFI; auto-pause also triggers when no foreground window exists (locked screen); `scene --resume` reloads the saved scene from `%APPDATA%\frame-blood\scene.json`.
- **M3.0.1 scene parallax**: `scene` opens a cached scene handle per monitor and `fb_win_desktop_tick` recomposites on cursor movement at ≤30 fps (33 ms) using `parallaxDepth` and `general.cameraparallax*` (calibration constants: 100 scale, ±200 clamp, delay smoothing); layers without `parallaxDepth` stay fixed. Tray Pause/Resume toggles parallax, Quit exits. No recomposition while paused (auto or tray).

- **Wallpaper Engine video projects (M3)**: `frame-blood video <project-dir>` (and `live <project-dir>`) reads a Wallpaper Engine project folder's `project.json`; if `type` is `video` it plays the referenced video file (looping, `--volume` supported). `video --resume` reloads the last video + volume from `%APPDATA%\frame-blood\video.json`. `scene`/`web`/`application` projects are not videos (use `scene` for scenes).
- **Wallpaper Engine static scenes (M3.0)**: `frame-blood scene <project-dir>` (and `live <project-dir>`) renders a `type: scene` project behind the icons on all monitors: reads `scene.pkg` (PKGV table) or loose files, decodes `.tex` (RGBA8888, RG88, R8, BC1/BC2/BC3, raw LZ4, mip 0), parses `scene.json` + model/material JSON, and CPU-composites static image/solid layers (`origin` bottom-left, `scale`, `angles.z` radians, `alpha`, `color`, `brightness`, `parent` transforms, cover-fit ortho, premultiplied BGRA) into the per-monitor DirectComposition host. Unsupported layers/effects/shaders/particles/animations are skipped with diagnostics on stderr; no WE assets/shaders are bundled. Synthetic fixture: `tests/fixtures/we-scene/` (built by `tools/make_scene_fixture.ps1`). Research + next milestones: [docs/m3-scenes-research.md](docs/m3-scenes-research.md).

- **Tray icon (Windows)**: `live` and `video` show a system tray icon `frame-blood`; left-click toggles pause, right-click menu: Pause/Resume, Next, Quit.
- **Persistent config**: any `live` invocation (folder playlist, single image or single video) saves `{path, every_secs, shuffle, volume}` to `%APPDATA%\frame-blood\config.json`; `frame-blood live --resume` reloads and starts it. Old configs without `volume` decode as 0.

- **Windows 10/11**: `apply` sets a static wallpaper through `SystemParametersInfoW` (`user32`). `live` creates **one host window per monitor** behind the desktop icons and renders images (PNG/JPG/BMP/GIF via `stb_image`) with independent cover-fit per screen:
  - Windows 11 24H2+ (build 26100+, "raised desktop"): children of `Progman` slotted below `SHELLDLL_DefView`, each composed with its own DirectComposition + DXGI composition swapchain + D3D11 upload.
  - Classic Windows 10 / Win11 ≤ 23H2: GDI children of top-level `WorkerW`.
  - `live <folder> --every 60 [--shuffle] [--volume 0-100]` rotates the media in the folder; with several monitors each shows a different item from the rotation (`paths[(idx + monitor) % count]`). Rotation timing runs in Blood (`std.perf.now_ns()` + `std.rand.seeded`). On Windows the playlist mixes images and videos (`.mp4 .m4v .mov .wmv .avi`): each monitor switches seamlessly between image `present` and Media Foundation video playback (`video_open` + `tick`); `--volume` applies to the video items (default 0 = muted). `live <video>` also plays a single looping video. On Linux only images are listed for now (`--volume` ignored).
  - `video <file> [--volume 0-100]` plays a video behind the icons on every monitor and loops it (`c/win_video.cpp` decodes via Media Foundation `IMFSourceReader` to RGB32, paced by frame rate in `c/win_desktop.cpp`, frames uploaded through the same DirectComposition swapchain). **Muted by default** (`--volume 0`); with `--volume 1..100` audio is decoded to PCM and played through the default device via WASAPI shared mode (volume mapped to the session master volume). Loops are tied: when the video reaches EOF both video and audio restart together from 0 (audio never loops on its own EOF); within a loop video is paced by presentation timestamps + QPC while audio is clocked by the sound card, so small drift can accumulate on very long clips. Codec/container support is whatever Media Foundation has installed (H.264 MP4/MOV out of the box on Windows 10/11; H.265 needs the HEVC extension). Linux video is pending (mpv/GStreamer).
  - **Auto-pause (video)**: playback pauses automatically when the machine is on battery (`GetSystemPowerStatus().ACLineStatus == 0`) or when a visible foreground window covers an entire monitor (fullscreen/maximized app or game, excluding shell/desktop/our host windows). It resumes on the next frame when the condition clears, without fast-forwarding.
- **Linux**:
  - GNOME/Unity: `gsettings` (`picture-uri` and `picture-uri-dark`)
  - KDE Plasma: `plasma-apply-wallpaperimage`
  - Sway: `swaybg`
  - X11 fallback: `feh --bg-fill`
  - `live` (X11 sessions only): one override-redirect `_NET_WM_WINDOW_TYPE_DESKTOP` window per XRandR monitor, rendered with Xlib + `stb_image`; playlists and per-monitor rotation work the same as on Windows. **Status: paused** until testing on the Arch Linux (Ryoku) machine — see [docs/linux-status.md](docs/linux-status.md) for the handoff/resume checklist. Wayland sessions are not supported yet (`apply` falls back to the commands above).

## Build & test

Requires Blood `0.0.23` (or newer compatible) and:

- Linux x86-64: Clang 16+ (glibc 2.27+), libX11 + libXrandr headers (`libx11-dev libxrandr-dev`) for `live`
- Windows x86-64: Clang 16+ / `lld-link`, MSVC C++ Build Tools and Windows SDK (Blood 0.x Windows support is experimental)

```sh
blood check
blood test --engine vm   # runs without Clang
blood build frame_blood.main -o frame-blood
```

CI runs check, VM tests and native builds on `ubuntu-latest` and `windows-latest`.

## Roadmap

- **M0 (done)**: CLI + static wallpaper on Windows & Linux, with tests.
- **M1 (done, Windows)**: host window behind desktop icons (`frame-blood live <image>`) rendering a static image; DirectComposition path for Win11 24H2+/25H2. Linux live window still pending.
- **Linux (deferred)**: **paused on purpose** until the Arch Linux (Ryoku) machine is available — do not develop Linux features for now. Everything pending (X11 runtime verification/click-through, Wayland, Linux video via mpv/GStreamer, mixed playlists on Linux) is tracked in `docs/linux-status.md`. Linux still builds in CI so it does not rot.
- **M2 (in progress)**: done — playlists (`live <folder> --every N [--shuffle] [--volume 0-100]`, `playlist.blood`), mixed image+video playlists on Windows with per-monitor rotation, multi-monitor (one host window + swapchain per monitor, per-monitor cover fit, different image per monitor in rotation), Windows video wallpapers (`video <file> [--volume]`, Media Foundation decoder, loop, per-monitor), auto-pause for video (foreground fullscreen/maximized app or on battery), optional video audio in `video` and `live` playlists (`--volume 0-100`, muted by default via WASAPI) with tied video/audio loop restart, system tray menu (Pause/Resume, Next, Quit), persistent config for any `live` source incl. volume (`live --resume`, `config.blood`). Linux X11 live host exists but is **deferred/paused** until Arch/Ryoku (`docs/linux-status.md`). Pending — config for the standalone `video` command.
- **M3 (in progress)**: done — M3.0 static scenes (`scene <project-dir>` / `live <project-dir>`), M3.0.1 polish (cached scene handles, cursor parallax at ≤30 fps in `tick`, tray Pause/Resume, `scene --resume`), **M3.1a GPU renderer** (D3D11 quads into the swapchain backbuffer RTV, runtime HLSL, GPU textures/SRVs; CPU fallback), **M3.1b animation** (TEXS sprite sheets + multi-image TEXB, timeline keyframes for origin/scale/angles/color/alpha/brightness with loop/single/mirror, easing/magic/linear handles, relative and wrapping loops; host clock pauses with the wallpaper), and **M3.1c** (effects whitelist: tint/opacity/brightness/scroll/blur; particle subset: box/sphere emitters, lifetime/size/alpha/color/velocity initializers, movement/alphafade/sizechange/alphachange/colorchange operators, genericparticle sprite renderer with additive/translucent blending and TEXS frames). Next: M3.2 (shaders/SceneScript/puppet/3D) in [docs/m3-plan.md](docs/m3-plan.md) ([research](docs/m3-scenes-research.md)). Live2D/web wallpapers remain long term. Third-party notices: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## License

GPL-3.0-only. See [LICENSE](LICENSE).

# frame-blood

Experimental cross-platform wallpaper tool / live-wallpaper engine written in [Blood](https://github.com/anomalyco/blood) (pre-alpha).

> Status: **M1 prototype**. Static image wallpapers on Windows and Linux; Windows also shows a static image in a live host window behind the desktop icons. Animated/video wallpapers and Wallpaper Engine scene playback are roadmap items, not implemented yet.
>
> Blood is early pre-alpha (`0.0.23` at the time of writing): syntax and stdlib change between releases. This project is not production software.

Inspired by [frame-rust](https://github.com/aliumutidiz/frame-rust) (GPL-3.0). `frame-blood` is an independent project, not affiliated with or endorsed by frame-rust or Anomaly. No frame-rust code is included.

## What works today (M1)

```text
frame-blood --help
frame-blood --version
frame-blood doctor
frame-blood apply <image>
frame-blood live <image|video|folder> [--every SECONDS] [--shuffle] [--volume 0-100]
frame-blood live --resume
frame-blood video <file|project-dir> [--volume 0-100]   # Windows: looping video or WE video project
```

- **Wallpaper Engine video projects (M3 start)**: `frame-blood video <project-dir>` (and `live <project-dir>`) reads a Wallpaper Engine project folder's `project.json`; if `type` is `video` it plays the referenced video file (looping, `--volume` supported). `scene`/`web`/`application` projects report `not supported yet (M3)`. Scene format research + milestones: [docs/m3-scenes-research.md](docs/m3-scenes-research.md).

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
- **M3 (started)**: Wallpaper Engine **video projects** (`type: "video"`) supported through `video <project-dir>` / `live <project-dir>` (`we.blood`). Scene/web/application projects report unsupported; scene format research, architecture and milestones (M3.0 static layers → M3.1 effects/particles → M3.2 SceneScript) are in [docs/m3-scenes-research.md](docs/m3-scenes-research.md). Live2D/web wallpapers remain long term.

## License

GPL-3.0-only. See [LICENSE](LICENSE).

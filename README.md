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
frame-blood live <image>     # Windows: behind desktop icons, Ctrl+C to stop
```

- **Windows 10/11**: `apply` sets a static wallpaper through `SystemParametersInfoW` (`user32`). `live` creates a host window behind the desktop icons and renders the image (PNG/JPG/BMP/GIF via `stb_image`):
  - Windows 11 24H2+ (build 26100+, "raised desktop"): child of `Progman` slotted below `SHELLDLL_DefView`, composed with DirectComposition + DXGI composition swapchain + D3D11.
  - Classic Windows 10 / Win11 ≤ 23H2: GDI child of top-level `WorkerW`.
- **Linux**:
  - GNOME/Unity: `gsettings` (`picture-uri` and `picture-uri-dark`)
  - KDE Plasma: `plasma-apply-wallpaperimage`
  - Sway: `swaybg`
  - X11 fallback: `feh --bg-fill`

## Build & test

Requires Blood `0.0.23` (or newer compatible) and:

- Linux x86-64: Clang 16+ (glibc 2.27+)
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
- **M2 (next)**: animated/video wallpapers (planned: mpv render API FFI or Media Foundation on Windows, GStreamer/VA-API on Linux), Linux X11/Wayland live host, playlists/folders, multi-monitor, config file.
- **M3**: Wallpaper Engine scene compatibility, Live2D, web wallpapers (long term; only if Blood and the project grow enough).

## License

GPL-3.0-only. See [LICENSE](LICENSE).

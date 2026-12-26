# frame-blood

Experimental cross-platform wallpaper tool / live-wallpaper engine written in [Blood](https://github.com/anomalyco/blood) (pre-alpha).

> Status: **M0 prototype**. Static image wallpapers on Windows and Linux. Animated/live wallpapers and Wallpaper Engine scene playback are roadmap items, not implemented yet.
>
> Blood is early pre-alpha (`0.0.23` at the time of writing): syntax and stdlib change between releases. This project is not production software.

Inspired by [frame-rust](https://github.com/aliumutidiz/frame-rust) (GPL-3.0). `frame-blood` is an independent project, not affiliated with or endorsed by frame-rust or Anomaly. No frame-rust code is included.

## What works today (M0)

```text
frame-blood --help
frame-blood --version
frame-blood doctor
frame-blood apply <image>
```

- **Windows 10/11**: `apply` sets a static wallpaper through `SystemParametersInfoW` (`user32`).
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

- **M0 (this repo)**: CLI + static wallpaper on Windows & Linux, with tests.
- **M1**: Windows WorkerW host window behind desktop icons + single image rendering; Linux X11 desktop window (`_NET_WM_WINDOW_TYPE_DESKTOP`) and Wayland notes.
- **M2**: video wallpapers via a native playback backend (planned: mpv FFI / hardware decode), playlists, multi-monitor, config file (`playlist` rotation).
- **M3**: Wallpaper Engine scene compatibility, Live2D, web wallpapers (long term; only if Blood and the project grow enough).

## License

GPL-3.0-only. See [LICENSE](LICENSE).

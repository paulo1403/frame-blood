# Linux live host — paused (resume on Arch / Ryoku)

> **OWNER DECISION (2026-12-26): all Linux work is deferred/paused on purpose. Do not
> implement or refactor Linux features until the Arch Linux (Ryoku) machine is available.**
> This file is the single backlog to pick up there. Windows development continues meanwhile.

Status: **PAUSED** — Linux work is set aside and tracked here; resume on Arch Linux (Ryoku).
Implementation is merged and CI-green; it has only been smoke-tested under Xvfb in GitHub
Actions, never on a real Linux desktop.

## Deferred backlog (do these when on Arch/Ryoku)

1. Verify X11 live host on a real session (stacking behind icons, multi-monitor, click-through via XFixes input shape).
2. Wayland live host (`wlr-layer-shell` for Sway/Hyprland; compositor-tools fallback for GNOME/KDE Wayland).
3. Linux video wallpapers (mpv render API or GStreamer; reuse `video`/`live` CLI shape from Windows).
4. Linux mixed image+video playlists (`playlist.media_in_folder` is already OS-agnostic; wire `live_host_linux` to video once a decoder exists).
5. Pause policy for Linux video (fullscreen app / battery), mirroring Windows `fb_video_should_pause`.
6. Linux static `apply` backends: add Hyprland X11/Wayland and other compositors if needed.
7. Keep `linux` CI job green (build + Xvfb smoke test) while deferred; do not remove it.

## What already exists

- `c/linux_desktop.cpp`: X11 host (Xlib + XRandR). One override-redirect window per monitor,
  `_NET_WM_WINDOW_TYPE_DESKTOP`, lowered, `stb_image` decode, bilinear cover scaling,
  visual-mask pixel packing into an `XImage`/`Pixmap` background (Expose clears).
- `linux_host.blood`: `frame_blood.linux_host.Desktop` extern service + wrappers
  (`live_create/count/present/pump/destroy`, `@target(os: "linux")`).
- `main.blood`: `live_host_linux(paths, every_secs)` — same playlist/rotation/multi-monitor
  logic as Windows (`playlist.monitor_index`, `std.perf.now_ns()`).
- CI (`ubuntu-latest`): installs `clang lld libx11-dev libxrandr-dev xvfb`, builds
  `frame-blood`, runs `timeout 3 xvfb-run -a ./frame-blood live tests/fixtures/tiny.png`
  and expects exit 124 (still running).
- `apply` (static images) already covers GNOME (`gsettings`), KDE (`plasma-apply-wallpaperimage`),
  Sway (`swaybg`) and X11 (`feh`).

## Not verified yet (do this first on Ryoku)

1. Real X11 session stacking: window behind desktop icons (XFCE/i3/KDE X11), icon clicks still work.
2. Click-through: override-redirect + lowered may still eat clicks on bare WMs; if so add an
   empty XFixes input shape (`libXfixes`, `XShapeCombineRectangles` with `ShapeInput`).
3. GNOME/KDE: on Wayland sessions `XOpenDisplay` may still work via XWayland but windows will
   not sit behind the real desktop; check `XDG_SESSION_TYPE`.
4. Multi-monitor with XRandR on real hardware.

## Resume steps on Arch Linux (Ryoku)

```sh
# 1) Toolchain + X11 dev libs (clang 16+ needed by Blood)
sudo pacman -S --needed clang lld libx11 libxrandr git
# optional for --needed Wayland work later: wayland wayland-protocols

# 2) Blood 0.0.23 (Linux installer)
curl -fsSLO https://github.com/anomalyco/blood/raw/HEAD/tools/install/install.sh
sh install.sh
export PATH="$HOME/.blood/bin:$PATH"
blood --version

# 3) Clone and check
git clone https://github.com/paulo1403/frame-blood.git
cd frame-blood
blood check
blood test --engine vm
blood build frame_blood.main -o frame-blood

# 4) Try live on X11 session (echo $XDG_SESSION_TYPE -> x11)
./frame-blood doctor
./frame-blood live /path/to/image.png
./frame-blood live /path/to/folder --every 30 --shuffle
```

If X11 link/lib names differ on Arch, adjust `package.blood` `ffi.linux.libs` (`X11`, `Xrandr`
are the pkg-config names and headers come from `libx11`/`libxrandr`).

## Next after runtime testing

- Fix stacking/click-through findings (likely XFixes input shape).
- Wayland live host: layer-shell (`wlr-layer-shell`) on wlroots (Sway/Hyprland), or document
  compositor tools fallback (swaybg/hyprpaper) for GNOME/KDE Wayland.
- Then continue M2 video wallpapers (mpv render API / GStreamer) shared with Windows.

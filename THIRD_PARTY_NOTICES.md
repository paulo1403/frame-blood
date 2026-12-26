# Third-party notices

frame-blood is licensed under GPL-3.0-only (see `LICENSE`). It includes or links the following
third-party components:

## Vendored source

- **stb_image.h** (v2.34, https://github.com/nothings/stb) — public domain / MIT License
  (dual-licensed, choose either). Used for decoding PNG/JPG/BMP/GIF images in `c/win_desktop.cpp`
  and `c/linux_desktop.cpp`. Copyright (c) 2017 Sean Barrett. Full text at the top of
  `c/stb_image.h`.

## Windows system libraries (not redistributed; linked from the OS/SDK)

- `user32`, `gdi32`, `d3d11`, `dxgi`, `dcomp`, `dxguid`, `ole32`, `shell32`, `mfplat`,
  `mfreadwrite`, `mfuuid`, `mmdevapi` — Windows SDK / operating system components used by the
  Windows host (`c/win_desktop.cpp`, `c/win_video.cpp`, `c/win_scene.cpp`).

## Linux system libraries (not redistributed)

- `X11`, `Xrandr` — Xlib/XRandR used by the Linux X11 host (`c/linux_desktop.cpp`).

## Build/test tooling

- **Blood** compiler and standard library (MIT, https://github.com/anomalyco/blood) — build-time
  only.
- **LLVM/Clang** (Apache-2.0 WITH LLVM-exception) and **Microsoft Visual C++ Build Tools / Windows
  SDK** — build-time only.

## Wallpaper Engine content

frame-blood does not bundle any Wallpaper Engine binaries, shaders, effects, assets or sample
wallpapers. Reading user-provided Wallpaper Engine projects (`.pkg`, `.tex`, `scene.json`,
`project.json`) is done at runtime on files the user already owns. Wallpaper Engine is a product
of Kristjan Skutta / Wallpaper Engine GmbH; frame-blood is not affiliated with or endorsed by it.

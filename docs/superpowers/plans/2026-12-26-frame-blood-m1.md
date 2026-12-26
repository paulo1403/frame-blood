# frame-blood M1 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `frame-blood live <image>` shows a static image in a host window behind the Windows desktop icons (M1); Linux keeps `apply`.

**Architecture:** Blood CLI/engine (`cli.blood`, `win.blood`, `main.blood`) calls a small C++ platform shell (`c/win_desktop.cpp`) through `extern service Desktop`. On classic Windows 10/11 pre-24H2 it is a GDI child of top-level `WorkerW`; on Windows 11 24H2+ (build 26100+, raised desktop) it is a `WS_EX_NOREDIRECTIONBITMAP` child of `Progman` slotted below `SHELLDLL_DefView`, presented through DirectComposition + DXGI composition swapchain + D3D11 staging upload. Images are decoded with `stb_image` (PNG/JPG/BMP/GIF).

**Tech Stack:** Blood 0.0.23 FFI (`extern service`, `ffi: Ffi`, `c_sources`, `windows: Link`), C++20 Win32/D3D11/DXGI/DComp, stb_image.

**Spec:** `docs/specs/2026-12-26-frame-blood-design.md` (M1 section + implementation notes below)

## Global Constraints

- Blood 0.0.23, GPL-3.0-only, no frame-rust code copied.
- Linux build must stay green (Windows-only FFI branches pruned).
- Tests in VM must not touch the desktop; manual smoke test via `frame-blood live <image>`.
- Windows FFI entry points use `extern "C"` and `fb_win_*` prefix.

## Review Focus

- Windows 11 24H2/25H2 raised desktop: image must be visible behind icons and icons remain clickable/visible.
- Classic layout (Win10/older Win11): top-level WorkerW sibling path remains available.
- Missing image / decode failure returns non-zero and destroys host.
- Linux `live` prints unsupported and exits 1 without touching Windows FFI.
- Image scaling covers the desktop preserving aspect ratio (center crop) with BGRA premultiplied pixels (no R/B swap).

---

### Task 1: `live` CLI + Blood FFI surface

**Files:** `cli.blood`, `win.blood`, `main.blood`, `package.blood`, `c/win_desktop.cpp`

**Interfaces:** `Command.Live { path }`; `frame_blood.win.Desktop` extern service (`fb_win_desktop_create/present/pump/destroy`); `live_create/live_present/live_pump/live_destroy`; manifest `ffi.symbols = ["SystemParametersInfoW", "fb_win_*"]`, `windows: Link { c_sources: ["c/win_desktop.cpp"], libs: ["user32","gdi32","d3d11","dxgi","dcomp","dxguid","ole32"] }`.

- [x] Add `live <image>` parse + tests (0.2.0, 15 VM tests).
- [x] Add `Desktop` extern service + wrappers + `run_live` loop (`pump(250ms)` until 0, Ctrl+C kills process).
- [x] `blood check`, `blood lint`, `blood test --engine vm` -> PASS.

### Task 2: Working host on Windows 11 25H2

- [x] Attempt 1: Progman child + GDI WM_PAINT -> not composed on build 26300.
- [x] Attempt 2: child of Progman's WorkerW + GDI -> not visible.
- [x] Attempt 3: layered child + SetLayeredWindowAttributes / UpdateLayeredWindow -> composed surface invisible on build 26300.
- [x] Final: raised-desktop detection (`SHELLDLL_DefView` child of `Progman` or `WS_EX_NOREDIRECTIONBITMAP`), window style `WS_CHILD`, `WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW`, `SetParent(progman)`, `SetWindowPos(hwnd, defview, ...)`, DirectComposition target/visual + `CreateSwapChainForComposition(FLIP_SEQUENTIAL, B8G8R8A8_UNORM, PREMULTIPLIED)` + D3D11 staging texture copy + `Present`.
- [x] Image decoded with stb_image, converted RGBA->premultiplied BGRA, bilinear cover-scaled into staging texture.

### Task 3: Verify + docs + push

- [x] Local screenshot with desktop visible: image drawn behind icons.
- [x] Update README + spec M1 notes; bump version to 0.2.0.
- [x] Commit, push to `paulo1403/frame-blood`, CI green on ubuntu-latest + windows-latest (run 51955080176).

## M1 implementation notes (Windows 11 24H2+/25H2)

- Classic `0x052C` WorkerW sibling trick works on Win10/older Win11 (`fb_find_classic_parent`).
- Build 26300 raised desktop: Progman has `WS_EX_NOREDIRECTIONBITMAP`, `SHELLDLL_DefView` is a layered child of Progman, shell `WorkerW` is a child too. GDI/layered child surfaces of that subtree are not composed; DirectComposition swapchain is required (`IDCompositionDesktopDevice`/`IDCompositionDevice`, `CreateTargetForHwnd(hwnd, TRUE)`, visual with swapchain content, commit).
- Window is slotted directly below `SHELLDLL_DefView` via `SetWindowPos(hwnd, defview, 0, 0, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW)`.
- Native stack: `d3d11`, `dxgi`, `dcomp`, `dxguid`; helper compiled as C++20 because `dcomp.h` interfaces are not C-clean.

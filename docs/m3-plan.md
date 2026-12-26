# M3 breakdown — Wallpaper Engine compatibility

Date: 2026-12-26 · Status: plan (M3.0 done, M3.0.1 in progress) · Research: `docs/m3-scenes-research.md`

This splits M3 into independently shippable slices with clear ownership, so each can be
implemented/tested alone and parallelized across agents. Windows-only unless stated; Linux is
deferred (`docs/linux-status.md`).

## Already done

- **M3.0 static scenes** (`scene <project-dir>`, `live <scene-project>`): PKG/TEX/LZ4/BC decoder,
  minimal JSON, CPU compositor for image/solid layers, parent transforms, alpha/color/brightness,
  diagnostics, synthetic fixture (`tests/fixtures/we-scene`), host per-monitor present.
- **WE video projects**: `video <project-dir>` / `live <project-dir>` play `type: video` via
  Media Foundation; `video --resume` uses `%APPDATA%\frame-blood\video.json`.

## Slices

### M3.0.1 — Scene polish (in progress, polish/scene)
- Cached decoded scene per monitor; recomposite with cursor normalized position.
- `parallaxDepth` + `general.cameraparallax*` → cursor parallax at ≤30 fps driven by
  `fb_win_desktop_tick`; skip while paused (auto-pause or tray pause).
- Tray: Pause toggles scene parallax; Quit exits. `scene --resume` via
  `%APPDATA%\frame-blood\scene.json`.
- Done when: fixture with parallax changes pixels on cursor move; `scene --resume` works; 48+
  VM tests; no CPU cost when paused.

### M3.1a — D3D11 quad pipeline (Windows) — next big item
- Keep swapchain/visual per monitor; render scene quads into backbuffer RTV instead of CPU
  BGRA upload (CPU compositor stays for GDI/classic fallback and tests).
- Vertex shader: per-layer model transform (origin/scale/angles.z/parent) + ortho cover-fit to
  RTV size; pixel shader: texture * color * alpha (premultiplied blend state per `blending`).
- Upload decoded textures once (RGBA8); support native BC1/BC3 textures later in this slice.
- Interfaces: `c/win_scene_render_d3d11.cpp` (or split), host gets `FbScene` per monitor and
  `fb_win_scene_draw(scene, rtv, ...)`; Blood unchanged (`scene <dir>` loop only pumps tick).
- Tests: offscreen 64×36 render-target readback compared against CPU compositor reference on
  the synthetic fixture; malformed input still errors; no per-frame CPU upload.
- Risk: medium. No WE shaders yet.

### M3.1b — Spritesheets + timeline animation
- TEXS frame tables (frame rects/times, atlas); object animations/timelines (keyframes for
  origin/scale/angles/alpha/color).
- Tick drives time; pause policy reused (auto-pause + tray).
- Tests: synthetic TEXS fixture + time-stepped deterministic frame index; snapshot diffs.

### M3.1c — Effects whitelist + particles subset
- Built-in HLSL effects only: blend modes, scroll, tint/brightness, simple blur/opacity;
  log skipped `effects[]` once per scene.
- Particle subset: box/sphere emitter, lifetime/size/alpha/color/velocity, sprite renderer;
  CPU or compute-driven; capped particle count.
- Explicit non-goal: general WE shader/GLSL→HLSL translator (XL; see M3.2).

### M3.2 — Deep WE compatibility (separate go/no-go per item)
- Stock WE shader/effect pipeline (needs a shader translator + user's WE `assets/` dir;
  frame-rust reaches ~94.8% of stock shaders — very large).
- SceneScript (embedded QuickJS; property scripts, mouse/time/audio input).
- Puppet `.mdl` skinning, 3D models/lighting, text layers, audio reactivity
  (WASAPI loopback + FFT), MP4-in-TEX textures.
- Real-scene validation corpus: 20–30 Workshop scenes on owner machine, log skipped features.

### Separate tracks (not blocking M3.1)
- **Web wallpapers**: WebView2 host + minimal WE JS API shim (separate track, Windows).
- **Live2D**: Cubism Core SDK (proprietary license) — independent decision.
- **Linux**: X11 verification/click-through, Wayland layer-shell, Linux video (mpv/GStreamer),
  mixed playlists — paused until Arch/Ryoku (`docs/linux-status.md`).
- **Packaging**: release workflow `.github/workflows/release.yml` builds Windows/Linux artifacts.

## Suggested execution order

1. Finish M3.0.1 polish + infra polish (single instance, autostart, notices, toolchain pin).
2. M3.1a GPU quad pipeline (one owner; biggest risk of the "static scenes" line).
3. M3.1b spritesheets/timeline; M3.1c effects whitelist + particles.
4. In parallel if desired: web wallpapers spike (WebView2), real-scene corpus validation.
5. M3.2 items only after M3.1 runs on real scenes and the gaps are measured.

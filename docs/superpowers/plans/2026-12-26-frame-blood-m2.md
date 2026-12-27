# frame-blood M2 Implementation Plan (part 1: playlists + multi-monitor)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `frame-blood live <image|folder> [--every SECONDS] [--shuffle]` with playlist rotation in Blood and one host window per monitor (Windows).

**Architecture:** Pure playlist module (`playlist.blood`) filters/joins/shuffles image entries and computes next/monitor indexes, all VM-testable. Windows host (`c/win_desktop.cpp`) enumerates monitors with `EnumDisplayMonitors`/`GetMonitorInfoW` and creates one `FbMonitor` (window + DirectComposition swapchain on raised desktop, GDI child on classic) per monitor; each is positioned in parent client coordinates via `ScreenToClient`. Blood `run_live` presents one image per monitor using `playlist.monitor_index(idx, m, count)` and rotates every `--every` seconds via `std.perf.now_ns()`.

**Tech Stack:** Blood 0.0.23, C++20 Win32/D3D11/DXGI/DComp, stb_image.

**Spec:** `docs/specs/2026-12-26-frame-blood-design.md`

## Global Constraints

- Blood 0.0.23; `blood check`, `blood lint`, `blood test --engine vm` clean (21 tests at end of part 1).
- GPL-3.0-only; no frame-rust code.
- Tests must stay VM-runnable (no host Fs/Random services in tested paths; shuffle uses `std.rand.seeded(seed)`).
- Windows two-monitor layout: DISPLAY2 at -2560..0, DISPLAY1 (primary) at 0..2560.

## Review Focus

- Both monitors get their own window and cover-fit image (no stretching across the seam).
- Folder without `--every` errors with a hint; empty folder errors.
- Bad `--every` values (missing, 0, non-numeric) are rejected as `Unknown`.
- Hidden files, directories and non-image extensions are skipped.
- Shuffle is deterministic per seed and keeps every image.

---

### Task 1: Playlist module

**Files:** `playlist.blood`

**Interfaces:** `is_image_name(str) -> bool`; `next_index(current, count) -> u64`; `monitor_index(base, monitor, count) -> u64`; `fill_images(dir, entries, shuffle, seed) -> Vec<str>`; `images_in_folder(dir, shuffle, seed) -> Vec<str> needs { std.sys.Fs } fails { std.sys.IoError }`.

- [x] Tests: extension filter case-insensitive; next_index wrap; monitor_index offsets; fill_images hides dirs/hidden/non-images; shuffle deterministic + complete (all VM).
- [x] Implement pure functions; `images_in_folder` wraps `Fs.list` + `fill_images` using `std.rand.seeded(seed)`.

### Task 2: CLI `live` options

**Files:** `cli.blood` (0.3.0)

- [x] Extend `Command.Live { path, every_secs, shuffle }`; parse `--every N` (N > 0) and `--shuffle`; reject bad options as `Unknown`.
- [x] Update help/version text; tests for all cases.

### Task 3: Multi-monitor Windows host

**Files:** `c/win_desktop.cpp`, `win.blood`, `main.blood`, `package.blood`

- [x] `FbDesktop` owns `FbMonitor *mon[]`; enumerate monitors; create one window per monitor with per-monitor `FbDcomp`/GDI; local coords via `ScreenToClient(parent)`.
- [x] FFI: `fb_win_desktop_count`, `fb_win_desktop_present(handle, monitor, path)`.
- [x] `run_live`: per-monitor present with `monitor_index(idx, m, count)`; interval loop with `std.perf.now_ns()`; folder requires `--every > 0`; friendly errors.

### Task 5: Linux X11 live host (M2 part 2)

**Files:** `c/linux_desktop.cpp`, `linux_host.blood`, `main.blood`, `package.blood`, `cli.blood` (0.4.0), `.github/workflows/ci.yml`, `tests/fixtures/tiny.png`

- [x] Xlib + XRandR per-monitor override-redirect desktop windows, stb_image decode, bilinear cover scale, visual-mask pixel pack, Pixmap background + Expose clear.
- [x] FFI service `frame_blood.linux_host.Desktop`; `live_host_linux` loop in Blood with same playlist/rotation semantics; Windows only needs services provided in `main` (both compiled via `@target` pruning).
- [x] CI Ubuntu: `libx11-dev libxrandr-dev xvfb`, link `X11`/`Xrandr`, Xvfb smoke test (`timeout 3 ... live tests/fixtures/tiny.png`, expects 124).
- [x] Pushed commit `bfdc9ca`; CI run `51959186531` green on ubuntu-latest + windows-latest.

### Task 6: Windows video wallpapers (Media Foundation)

**Files:** `c/win_video.h`, `c/win_video.cpp`, `c/win_desktop.cpp`, `win.blood`, `main.blood`, `cli.blood` (0.5.0), `package.blood`

- [x] `FbVideo` decoder: `MFStartup`, `MFCreateSourceReaderFromURL` with `MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING`, RGB32 output, copy frames top-down BGRA with alpha 255, stride-sign handling, seek-to-0 restart for looping.
- [x] Host: per-monitor `video_open`, `tick(handle, timeout_ms)` pacing by fps via QPC, presenting via existing `fb_dcomp_present`/GDI; cleanup in `fb_free_monitor`.
- [x] CLI `video <file>`; tests for parse/help; version 0.5.0; link `mfplat`, `mfreadwrite`, `mfuuid`.
- [x] Local verification with sample MP4 on two monitors (motion + loop + color order); docs; push; CI green.

### Task 7: Mixed image+video playlists (Windows)

**Files:** `playlist.blood`, `c/win_desktop.cpp`, `main.blood`, `cli.blood` (0.6.0), `package.blood`

- [x] `playlist`: `is_video_name`, `fill_media` (images+videos, visible files), `media_in_folder`; tests for video extensions and mixed filtering.
- [x] Host: `live_present` stops active video on the monitor; `tick` waits when no video / paces frames when video is active.
- [x] `live_host_windows`: per-monitor choose `video_open` vs `live_present`, `tick` step (16ms with video, 200ms images); Linux live stays image-only and rejects video files with a clear message.
- [x] Verified two-monitor rotation image↔video; 25 VM tests; check/lint/build; push + CI.

### Task 8: Auto-pause for video (Windows)

**Files:** `c/win_desktop.cpp`, `cli.blood`/`package.blood` (0.7.0)

- [x] `fb_on_battery` (`GetSystemPowerStatus`), `fb_fullscreen_app_active` (foreground window covers its monitor, shell classes ignored), `fb_video_should_pause`.
- [x] `tick`: while paused, skip decode, hold deadlines at now+period; resume cleanly afterwards.
- [x] Verified with a fullscreen WinForms foreground window on the primary monitor while measuring motion on the secondary: playing 1172/5885 → paused 0/5885 → resumed 570/5885.
- [x] Docs: Linux marked deferred with backlog (`docs/linux-status.md`); version 0.7.0; push + CI.

### Task 9: Parallel subagents (DeepSeek opencode-go) — config, tray, audio

- [x] Three isolated worktrees/branches (`m2/config`, `m2/tray`, `m2/audio`) from `53cf7d2`, each implemented by a subagent (`opencode-go/deepseek-v4.1-flash`) with own check/lint/tests/build + smoke: commits `847d5e3`, `2e4a907`, `6e6fe6c`.
- [x] Orchestrator merged `m2/tray` clean, then `m2/audio` (conflicts in `cli.blood` help_text + `package.blood` libs resolved: both `shell32` and `mmdevapi`), then `m2/config` (conflicts in `cli.blood` enum/parse/help/tests + `main.blood` `run_resume`/`run_video`/dispatch resolved).
- [x] Post-merge verification: 31 VM tests, check, lint, build; runtime smoke on two monitors: config save + resume, tray window present, `video --volume 50` runs clean, invalid `--volume 101` exits 2, missing config exit 1.
- [x] Version bumped to 0.8.0; full merged branch pushed; CI green on both OSes; worktrees cleaned up.
- Known limitation noted: audio and video loop independently (drift possible on long runs); mixed live playlists stay muted.

### Task 10: `live --volume`, config for single sources, persisted volume (0.9.0)

**Files:** `config.blood`, `cli.blood`, `main.blood`, `package.blood`, README/spec

- [x] `Config { path, every_secs, shuffle, volume: u64 = 0 }` with legacy-decode test (missing volume → 0).
- [x] CLI: `live ... [--volume 0-100]` parsed/validated; `.Live` carries `volume`; help/tests updated (33 VM tests).
- [x] `run_live(..., volume)` saves config for any validated live path (folder or single file) including volume; `live_host_windows` passes volume to `video_open`; `run_resume` restores volume.
- [x] Verified: folder `live --volume 50` + resume, single image save/resume, invalid volume exit 2.
- [x] Version 0.9.0; push; CI green.

### Task 11: M3 parallel subagents — sync, WE video projects, scenes research (0.10.0)

- [x] `m3/sync` (`f7d1609`): one-frame video lookahead with PTS pacing, audio no self-loop (ended flag), `fb_video_restart` restarts video+audio together (seek, clear pending PCM, flush WASAPI, reset epoch), pause shifts epoch; smoke `video --volume 50` 14s clean.
- [x] `m3/we-video` (`edc0ac1`): `we.blood` (`parse_project`/`load_project`/`video_file`, 7 tests), `video <project-dir>` plays WE type=video, `live <project-dir>` routes to video, clear errors for scene/web/application.
- [x] `m3/scene-research` (`3e3da1e`): `docs/m3-scenes-research.md` (PKG/TEX/scene.json formats, OSS renderers, M3.0 static layers → M3.1 effects/particles → M3.2 SceneScript, architecture `c/win_scene.cpp` + minimal Blood FFI, risks/licensing, sources).
- [x] Merged all three cleanly into main; 40 VM tests, check/lint/build, two-monitor smoke (loop 14s clean; WE video project plays via `video` and `live`; scene project exits 1 with message).
- [x] Version 0.10.0; docs updated; push + CI; worktrees cleaned.

### Task 12: M3.0 parallel subagents — static WE scenes + video --resume (0.11.0)

- [x] `m30/video-resume` (`0bf836d`): `VideoConfig { path, volume=0 }` in `video.json`, `video --resume` exact form, `run_video` saves resolved actual video path + volume, `run_video_resume`; 45 VM tests at branch, smoke OK.
- [x] `m30/scene` (`3a430d4`): `c/win_scene.h/.cpp` (VFS PKG/loose, TEX RGBA8888/RG88/R8/BC1-3/LZ4, minimal JSON, CPU static compositor with image/solid layers, transforms, alpha/color/brightness, parent composition, diagnostics, `FRAME_BLOOD_SCENE_DUMP` PPM dump), host `fb_win_desktop_scene_show`, `win.blood scene_show`, CLI `scene <project-dir>`, `run_scene`, `live <scene project>` routing, synthetic fixture `tests/fixtures/we-scene` + `tools/make_scene_fixture.ps1`; subagent verified pixel checks (12/12), malformed inputs, smoke.
- [x] Orchestrator merged `m30/video-resume` clean, then `m30/scene` resolving conflicts in `cli.blood` (enum/help) and `main.blood` (run_video_resume + run_scene + dispatch).
- [x] Post-merge: 48 VM tests, check/lint/build; smoke scene fixture alive + expected diagnostics; `live <scene project>` alive; video save/resume works; cross-type errors clear; version 0.11.0; CI + cleanup.

### Task 13: Windows polish + M3.0.1 subagents (0.12.0)

- [x] `polish/infra` (`e17a917`): single-instance mutex, Win32 `autostart on|off|status`, lock-screen pause; smoke verified registry add/remove and duplicate launch exit.
- [x] `polish/scene` (`ff2095a`): cached `FbScene` handles, parallaxDepth/cameraparallax compose, tick recomposite ≤30 fps on cursor move, tray Pause, `scene --resume` + `SceneConfig`; fixture parallax marker; smoke verified.
- [x] Orchestrator: THIRD_PARTY_NOTICES.md, release.yml, docs/m3-plan.md; merged infra clean, then scene resolving cli.blood (enum/help/tests) + main.blood (run_scene_resume/autostart/dispatch) conflicts; 55 VM tests, check/lint/build; smoke autostart/single-instance/scene resume; version 0.12.0; CI; cleanup.

### Task 14: M3.1a parallel subagents — D3D11 GPU scene renderer + host integration (0.13.0)

- [x] Contract + stubs committed first (`38d56a8`): `fb_win_scene_gpu_prepare/draw/release/selftest` in `win_scene.h/.cpp`.
- [x] `m31a/scene-gpu` (`a317008`): full D3D11 implementation + selftest (`d3dcompiler` lib; GPU vs CPU max diff 1; 55 VM tests; CPU path unchanged).
- [x] `m31a/host-gpu` (`b58b57d`): `win_desktop.cpp` GPU present path, `scene_gpu` state, one-time fallback to CPU, leak-safe RTV/backbuffer handling; mock-harness validated GPU/fallback paths.
- [x] Orchestrator merged both clean; check/lint/build/55 tests; live `scene` smoke: no fallback warning, GPU-rendered behind icons on both monitors; version 0.13.0; docs updated; CI; cleanup.

### Task 15: M3.1b TEXS spritesheets + timeline animation (0.14.0)

- [x] Decoder: multi-image TEXB (mip 0 per image) + TEXS0001/0002/0003 frame table (corner/across/down normalized); malformed TEXS leaves still texture; removed flags 0x10/0x40 rejection (TEXB header carries video/embedded-image flags).
- [x] Timelines: `fb_parse_timeline` (fps/length/mode/wraploop/startpaused/relative; c0..c3 keys with enabled/magic/xy handles; chord/through/dragged slopes; wrap-through slopes), `fb_tl_frame_at` (loop/single/mirror), `fb_tl_sample_channel` (Hermite + wrap gap), `fb_tl_eval` (base/relative/channels).
- [x] Playback: `fb_build_eval` samples origin/scale/angles/color/alpha/brightness per frame, rebuilds local/world transforms parent-first; sprite frame selection `fb_sprite_frame_at`; CPU compose and GPU draw both use frame state + TEXS UV mapping (GPU SRVs per texture+image, all images uploaded at prepare).
- [x] Clock/API: `fb_win_scene_set_time/get_time`, `fb_win_scene_is_animated` (dynamic flag: sprites or non-paused timelines); host `scene_animated`/`scene_time_ms`/`scene_clock_ms`; `tick` advances only while playing and presents <=30 fps while dynamic or cursor moved.
- [x] Fixture: mover origin timeline (6->22 linear, 10 fps 10 frames loop), fade alpha timeline (1->0.25), sprite-check 2-image TEXS0002 red->green 0.5s, material SPRITESHEET:1; fixture project.json description updated.
- [x] Verification: `fb_win_scene_selftest` extended (wrap slopes 0.5, linear/single/mirror/loop, relative/channels, malformed refused, smoothstep 1.5625, TEXS0001-3 decode incl turned frame, sprite timing [0,0,1,1,2,2,0,0,2], fixture pixel checks mover (6,6)/(15,6), sprite (44,5) red->green, fade (29,7) 51,153,255 -> ~40,107,175, t=1.0 == t=0 within 1 LSB): rc=0. `fb_win_scene_gpu_selftest` (times 0/0.25/0.6/1.3 x cursors 0,0/0.5,-0.5): rc=0. Live smoke 2 monitors: sprite toggled (220,30,30)<->(30,200,60), fade RGB changed, mover strip moved; no GPU fallback warning. `blood check/lint/test --engine vm` (55) + build OK.
- [x] Version 0.14.0, README/spec/m3-plan/plan updated, commit + push + CI watch.

### Task 16: M3.1c effects whitelist + particle subset (0.15.0)

- [x] Effects: `LayerEffect`/`EffectKind`, `fb_parse_layer_effects` (kind token in file/definition/material, params from pass constantshadervalues, hidden ignored, unsupported counted once), `LayerLook`/`fb_layer_look` (tint/opacity/brightness/scroll affine/blur radii), running-sum box blur (`fb_box_blur_h/v`) with full-canvas premultiplied float scratch (`blur_a/blur_b`), CPU compose raster refactor (`raster_layer` lambda; wrapped bilinear indices for scroll; blur layer path composite), GPU tint/opacity/scroll + wrap samplers + blur refusal (-9) in prepare, dynamic flag from scroll.
- [x] Particles: `ParticleSystem` structs (emitter/spawn/operators/alive/runtime), `fb_p_parse` subset parser (box/sphere emitters, initializers, operators, genericparticle material, TEXS frames, flags 0/1; refuses children/trails/unsupported with diag), deterministic sim (`fb_p_spawn_one`, `fb_p_step`, `fb_p_advance_to`, `fb_p_look`), CPU `raster_particles` (premultiplied translucent / additive), GPU particle quads + additive blend state (`blend_add`), srvs for particle images, vb capacity +maxcount*6; open_scene parses particle layers instead of skipping.
- [x] Fixtures: `we-scene` adds particles/dust.json, particles/sparks.json, materials+tex, object fx-gpu (tint/opacity/scroll), fx/scene.pkg regenerated; new loose `tests/fixtures/we-fx` + `tools/make_fx_fixture.ps1` (tint+opacity, brightness, scroll, blur, hidden invert, unsupported bloom).
- [x] Selftests: we-scene dust present & moving (-72/-73), sparks additive present (-74); we-fx diag (-63), dynamic (-64), tint+opacity exact pixel (-66), brightness (-67), scroll toggle (-68), blur center/tail/outside (-69..-71). GPU-vs-CPU compare tolerance updated (<=1% pixels >4 LSB, <=0.1% edge pixels >16 LSB) for particle quad edge pixels.
- [x] Verification: probe selftests rc=0/rc=0; blood check/lint/test (55)/build OK; live smoke 2 monitors: sprite/fade/mover animate, no fallback warning, stderr only missing asset; screenshot shows dust, cyan additive sparks, faded/tinted checker. `frame-blood --version` 0.15.0.
- [x] Docs (README/spec/m3-plan/plan/win_scene.h), version 0.15.0, commit + push + CI watch.

### Task 17: M3.2a text layers + M3.2b animated effect values (0.16.0)

- [x] Text: `fb_raster_text` GDI black-on-white DIB -> white RGBA alpha-coverage texture, system face or VFS font file (AddFontMemResourceEx), multiline, left/center/right alignment, 4x supersampling (`kTextSupersample`), logical quad size = measured/4 or object `size`; open_scene text branch now builds Image layer instead of diag; `text` added to script-bound keys; text alignment suppresses generic box alignment diag. Fixture `tests/fixtures/we-text` (title FRAME\nBLOOD Arial 10 white center, RED Arial 8 red right, hidden text); selftest glyph pixel checks (-75..-77); live screenshot verified sharp text.
- [x] Effect timelines: moved Timeline/AnimKey before LayerEffect; LayerEffect holds anim_color/alpha/brightness/speed/repeat/blur; `fb_passes_const_raw` + `parse_fx_anim` in fb_parse_layer_effects; `fb_layer_look` evaluates timelines per frame (ev1/ev2/ev3 style), clamp ranges; open_scene dynamic includes playing effect timelines. we-fx fx-bright brightness bound timeline 0.5->1.0 (10 fps, 10 frames, loop linear); selftest checks pixel 64 at t=0 and 96 at t=0.5 (-67).
- [x] Docs (README/m3-plan/spec/plan/win_scene.h), version 0.16.0, selftests rc=0/0, check/lint/test(55)/build, commit + push + CI watch.

### Task 18: M3.2c particle instance overrides (0.17.0)

- [x] `fb_p_parse`: apply object `instanceoverride` (count/rate/lifetime/size/alpha/speed factors 0..100, colorn 0..1 / color 0..255 tint, id/scripted/animated skipped, unknown/invalid/empty-lifetime diagnostics).
- [x] Fixture we-scene dust object gets full override set (count 1.25, rate 0.5, lifetime 1.1, size 1.4, alpha 1.0, speed 0.8, colorn "1 0.85 0.95"); selftests rc=0 + gpu selftest rc=0.
- [x] Docs (README/m3-plan/spec/plan/win_scene.h), version 0.17.0, check/lint/test(55)/build, commit + push + CI watch.

### Task 19: M3.2d GPU blur (0.18.0)

- [x] D3D11 blur: `kFbGpuBlurPS` box-blur shader, `ps_blur`, `blend_none`, `cb_blur`, lazy RGBA8 ping-pong targets (`fb_gpu_blur_ensure/release`), extra composite quad per blur layer reserved in vb capacity (`blur_quads*6`), render loop blur branch (layer→A, H/V passes, composite over main RTV); removed -9 CPU-fallback refusal from prepare.
- [x] Fixture: we-scene adds `fx-blur-gpu` (red 4x4, blur scale 0.5 0.5) at origin 52 30; regenerated pkg 8075 bytes.
- [x] Verification: probe selftests scene rc=0, gpu rc=0 (covers blur GPU vs CPU at 4 times x 2 cursors); live D3D11 smoke screenshot shows blurred square, stderr only missing asset; no fallback warning.
- [x] Docs (README/m3-plan/spec/plan/win_scene.h), version 0.18.0, check/lint/test(55)/build, commit + push + CI watch.

### Task 20: M3.2e particle oscillators (0.19.0)

- [x] `ParticleOp` oscillator kinds/fields; parser for oscillatealpha/oscillatesize/oscillateposition; `ParticleAlive.seed`; `fb_phash`/`fb_pfade`; `fb_p_look` picks/swing/displacement; `ParticleLook.dx/dy` applied in CPU raster_particles + GPU particle vertices.
- [x] Fixtures: dust adds oscillatesize (0.8..1.3, 0.8..1.6 Hz, blend 0..0.15..0.85..1) + oscillateposition (reach 0.4..0.9, 0.5..1 Hz, mask 1 1 0, blend 0..0.1..0.9..1); sparks adds oscillatealpha (0.7..1.0, 1..1.5 Hz, blend 0.0..0.1..0.9..1.0). Regenerated pkg 8790 bytes.
- [x] Selftest oscillator math block (-78 alpha, -79 place, -80 blended size); full probe rc=0 scene / rc=0 gpu; live smoke; docs+version 0.19.0; check/lint/test(55)/build; commit+push+CI.

### Task 21: M3.2f turbulence + controlpointattract (0.20.0)

- [x] Noise module (`fb_noise_hash`, `fb_noise3`, `fb_noise_field`), `fb_phash`/`fb_prange_hash` moved before step; structs: ParticleSpawn turbulent, ParticleControl, ParticleSystem controls/noise_seed/sim_clock, ParticleOp Turbulence/ControlPointAttract fields.
- [x] Parser: root controlpoint[] (id/offset/flags/locktopointer), initializer turbulentvelocityrandom, operators turbulence/controlpointattract with validation; spawn adds turbulent velocity; fb_p_step in-order operator simulation with sim_clock and fallback integration.
- [x] Fixtures/checks: we-scene `swirl` particle layer (controlpoint 0 at 6 12; turbulentvelocityrandom; turbulence 0.12; controlpointattract scale 4 threshold 20), loop exclusion & presence/motion checks (-82/-83); unit math checks -84..-87.
- [x] Verification: probe selftests scene rc=0 / gpu rc=0; blood check/lint/test(55)/build; live smoke; docs+version 0.20.0; commit+push+CI.

### Task 22: M3.2g spritetrail renderer (0.21.0)

- [x] ParticleSystem renderer_kind/trail_length/trail_min/trail_max; parser accepts one sprite or spritetrail renderer, refuses others/multiple; ParticleLook.len; fb_p_look trail rotation/stretch; CPU raster_particles & GPU particle verts anisotropic size/len.
- [x] Fixture: sparks.json renderer spritetrail length 0.15 minlength 0.6 maxlength 1.6; pkg regenerated 10252 bytes; selftest region/exclusion updated; unit trail checks (-88/-89).
- [x] Verification: probe scene rc=0 / gpu rc=0; blood check/lint/test(55)/build; live smoke; docs+version 0.21.0; commit+push+CI.

### Task 23: M3.2h SceneScript subset (0.22.0)

- [x] Interpreter block: ScriptValue/ScriptProgram/PropScript (before Layer), Layer sc_* fields + visible_default; tokenizer, update extraction, scriptproperties, JsInterp (expressions/statements/control flow/builtins/step limit), fb_script_eval, conversions & fb_eval_scripts.
- [x] Integration: open_scene visible/alpha script exceptions, parse_prop_script for 7 props, removed script_bound diag, scripts set animated+dynamic; fb_build_eval calls fb_eval_scripts after timelines.
- [x] Fixtures: tests/fixtures/we-script loose (wave origin sin, fader alpha, blink visible, loop let/for/if/value[0], badscript compile diag); we-scene adds script-dot layer; selftest checks pixels at t=0/0.5 and diag (-90..-93); GPU-vs-CPU passes.
- [x] Verification: probe scene rc=0 / gpu rc=0; blood check/lint/test(55)/build; live smoke; docs+version 0.22.0; commit+push+CI.

### Task 24: M3.2i ropetrail renderer (0.23.0)

- [x] History: ParticleHistSample hist[32]/hist_count in ParticleAlive; spawn init; fb_p_step sampling with adaptive interval; parser ropetrail; renderer_kind==2 draw path CPU/GPU via segment quads; VB capacity *32; unit check -97.
- [x] Fixture: comet.json in we-scene at 58,20 moving left with ropetrail 0.5; selftest exclusion + presence/motion checks -95/-96; we-script loop script returns array (fixes -93).
- [x] Verification: probe scene rc=0 / gpu rc=0 (repeated runs), blood check/lint/test(55)/build, live smoke, docs+version 0.23.0, commit+push+CI.

### Task 25: M3.2j SceneScript effect constants + particle override scripts (0.24.0)

- [x] Reordered script structs/runtime before effect/particle helpers; LayerEffect sc_* fields; parse_fx_script in fb_parse_layer_effects; script evaluation after timelines in fb_layer_look; effect scripts set dynamic.
- [x] Particle override refactor: ov_* bases + sc_ov_* scripts parsed; ParticleOv/fb_p_eval_ov; spawn applies count/lifetime/size/alpha/speed/color; step multiplies rate; script_now from advance target; dynamic flag for override scripts.
- [x] Fixtures/checks: we-fx fx-script brightness (128 at t=0 -> 159 at t=0.5, -98); we-scene comet scripted size override; unit override script eval/spawn (-99/-100).
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test(55)/build; live smoke; docs+version 0.24.0; commit+push+CI.

### Task 71: M3.8 corpus compat II: particle flags + _rt_FullFrameBuffer snapshot (0.70.0)

- [x] Particle root flags: ignore bits >= 2 (worldspace bit0 only); verified on snowperspective corpus scenes + we-pflags fixture (-321..-322, GPU -138..-141).
- [x] _rt_FullFrameBuffer snapshot layers (exact texture match) on CPU (canvas scratch) and GPU (CopyResource capture + screen-UV quad); we-rtcompose fixture (-323..-325, GPU -142..-145).
- [x] Corpus re-probe: 378/378 open+compose, zero render-target/particle-flags diagnostics. Verification: probe rc=0; blood check/lint/test/build; live smoke; docs+version 0.70.0; commit+push+CI.

### Task 70: M3.7 real Workshop corpus compat: embedded FreeImage textures + stock assets fallback (0.69.0)

- [x] Corpus probe over installed Workshop library (378 scene projects); fix top blockers: embedded JPEG/PNG TEXB0003/0004 via WIC, solid+image precedence, WE assets fallback, project.json "file" package resolution.
- [x] Fixture tools/make_embeddedtex_fixture.ps1 + tests/fixtures/we-embeddedtex selftest -318..-320; GPU-vs-CPU selftest -134..-137.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build (both exes); live smokes fixture + real APEX scene; docs+version 0.69.0; commit+push+CI.

### Task 69: M3.6 BloodHeroUI control panel (`frame-blood ui`, separate uiapp package) (0.68.0)

- [x] Workspace split: root frame_blood package free of UI deps (VM tests pass 62/62); uiapp/frame_blood_ui package on BloodHeroUI v0.1.4 (ui, ui.app, hero.core/theme/hero) depending on frame_blood via .Path.
- [x] Panel: Library/Settings, discover() scan, search/list_box, path open, Apply/Play (detached sibling engine), toasts, theme + autostart switches; library.blood pure helpers VM-tested; `frame-blood ui` spawns sibling frame-blood-ui.
- [x] Verification: blood check/lint clean; VM tests 62/62; builds frame-blood.exe + frame-blood-ui.exe; live smoke screenshot of the panel window; docs+version 0.68.0; commit+push+CI.

### Task 68: M3.5b 3D multi-part models + per-vertex vn smooth normals + material JSON (0.67.0)

- [x] Part arrays with per-part mesh/texture/material/color/light/ambient/TRS; OBJ vn parsing and per-vertex smooth lighting; per-part texture draw runs on GPU.
- [x] Fixture tools/make_model3d2_fixture.ps1 + tests/fixtures/we-model3d2 selftest -315..-317; GPU-vs-CPU selftest -130..-133.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.67.0; commit+push+CI.

### Task 67: M3.5a 3D model layers: OBJ mesh + perspective camera + directional lighting (0.66.0)

- [x] Model JSON + OBJ subset loader (v/vt/f, polygon fan, negative indices), texture/material/light/ambient; LayerKind::Model + TRS fields.
- [x] Shared projection/lighting/sort helper; CPU barycentric textured rasterizer; GPU triangle emission with per-item vertex count and model texture upload.
- [x] Fixture tools/make_model3d_fixture.ps1 + tests/fixtures/we-model3d selftest -312..-314; GPU-vs-CPU selftest -126..-129.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.66.0; commit+push+CI.

### Task 66: M3.3k SceneScript project modules + scene-global scripts (0.65.0)

- [x] Project JS module import resolution via project files, nested modules, module runtimes with private helpers/globals and exported functions/values.
- [x] Named top-level functions bound as closures; scene.json top-level "scripts" (inline or file) executed before layer scripts sharing `shared`.
- [x] Fixture tools/make_scriptmod_fixture.ps1 + tests/fixtures/we-scriptmod selftest -309..-311; GPU-vs-CPU selftest -122..-125.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.65.0; commit+push+CI.

### Task 65: M3.4n struct declarations in custom shaders (0.64.0)

- [x] Parser: struct declarations, struct-typed decls/params/returns, member assignment paths.
- [x] HLSL: fb_st_* structs + fb_mk_* constructors, struct-typed decls/params/returns/globals; type inference for struct members and constructors.
- [x] CPU: struct values in GlslVal with field read/assign, constructors, default locals, struct-returning helpers.
- [x] Fixture tools/make_shaderstruct_fixture.ps1 + tests/fixtures/we-shaderstruct selftest -306..-308; GPU-vs-CPU selftest -118..-121.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.64.0; commit+push+CI.

### Task 64: M3.4m shader preprocessor conditionals + function-like macros (0.63.0)

- [x] Conditional stack (#if/#ifdef/#ifndef/#elif/#else/#endif), integer constant-expression evaluator with defined(), inactive branch skipping.
- [x] Function-like macros #define F(a,b) body with arg splitting/expansion and token substitution; backslash line continuation.
- [x] Fixture tools/make_shadercond_fixture.ps1 + tests/fixtures/we-shadercond selftest -303..-305; GPU-vs-CPU selftest -115..-117.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.63.0; commit+push+CI.

### Task 63: M3.4l vertex-stage custom shaders: attribute/gl_Position/varying + vs_4_0 compile (0.62.0)

- [x] Parser vertex mode with attribute declarations; vertex HLSL emitter (VSIn/VSOut, uniforms, consts, helpers) compiled vs_4_0 with its own cbuffer b0.
- [x] Pass "vertexshader" loading, uniform value loading for VS, per-pass VS binding/restore in GPU draw.
- [x] CPU reference affine quad/UV map evaluation and per-pixel inverse interpolation.
- [x] Fixture tools/make_shadervert_fixture.ps1 + tests/fixtures/we-shadervert selftest -300..-302; GPU-vs-CPU selftest -111..-114.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.62.0; commit+push+CI.

### Task 62: M3.4k shader #define macros + file-scope const declarations (0.61.0)

- [x] Object-like #define/#undef preprocessor pass with token substitution; other directives dropped.
- [x] Top-level `const type name = expr;` (and local const) with HLSL static const emission and CPU once-per-pass evaluation.
- [x] Fixture tools/make_shaderglobal_fixture.ps1 + tests/fixtures/we-shaderglobal selftest -297..-299; GPU-vs-CPU selftest -107..-110.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.61.0; commit+push+CI.

### Task 61: M3.4j user-defined functions in custom shaders (0.60.0)

- [x] Parser/AST for typed helper functions; HLSL global-scope fb_fn_* emission with per-function type tracking and return-type inference.
- [x] CPU call frames with parameter binding, depth limit and discard propagation.
- [x] Fixture tools/make_shaderfunc_fixture.ps1 + tests/fixtures/we-shaderfunc selftest -294..-296; GPU-vs-CPU selftest -103..-106.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.60.0; commit+push+CI.

### Task 60: M3.4i mat3/mat4 matrix types + matrix uniforms (0.59.0)

- [x] Generalize matrix storage/ops to N=2..4 on CPU and HLSL (constructors, products, unary minus, column index); helpers fb_mat3_*/fb_mat4_*/fb_col3/fb_col4.
- [x] Matrix uniforms `uniform mat2/3/4`: JSON column-major flat array or column arrays, N cbuffer row slots, CPU seeding, GPU row packing.
- [x] Fixture tools/make_shaderxform_fixture.ps1 + tests/fixtures/we-shaderxform selftest -291..-293; GPU-vs-CPU selftest -99..-102.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.59.0; commit+push+CI.

### Task 59: M3.4h mat2 matrix type in custom shaders (0.58.0)

- [x] Parser/type tracking, CPU reference (constructors, mat*mat/mat*vec/vec*mat, unary minus, m[i]), HLSL emitter (mul, fb_col, fb_mat2_* helpers).
- [x] Fixture tools/make_shadermat_fixture.ps1 + tests/fixtures/we-shadermat selftest -288..-290; GPU-vs-CPU selftest -94..-98.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.58.0; commit+push+CI.

### Task 58: M3.4g uniform arrays + extended math builtins (0.57.0)

- [x] Uniform array parsing/compile/cbuffer layout/JSON values/CPU seeding/GPU upload; atan2, mod, normalize, distance, reflect, exp/exp2/log/log2/tan/asin/acos/sign/round.
- [x] Fixture tools/make_shaderlib_fixture.ps1 + tests/fixtures/we-shaderlib selftest -285..-287; GPU-vs-CPU selftest -89..-93.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.57.0; commit+push+CI.

### Task 57: M3.4f shader control flow: while/break/continue/discard/gl_FragCoord (0.56.0)

- [x] Parser/AST/HLSL emitter/CPU evaluator for while, break, continue, discard, gl_FragCoord; clear pass targets on GPU.
- [x] Fixture tools/make_shaderflow_fixture.ps1 + tests/fixtures/we-shaderflow selftest -281..-284; GPU-vs-CPU selftest -84..-88.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.56.0; commit+push+CI.

### Task 56: M3.4e shader loops + local arrays + casts (0.55.0)

- [x] GLSL AST/parser/HLSL emitter/CPU evaluator for for loops, local arrays, indexed assignment, ++/--/compound steps, float()/int() casts.
- [x] Fixture tools/make_shaderloop_fixture.ps1 + tests/fixtures/we-shaderloop selftest -277..-280; GPU-vs-CPU selftest -79..-83.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.55.0; commit+push+CI.

### Task 55: M3.3j SceneScript ES library (0.54.0)

- [x] Array/string methods with lvalue writeback; JSON.stringify/parse (objects/arrays); strict JSON conversion for storage.
- [x] Fixture tools/make_es_fixture.ps1 + tests/fixtures/we-es selftest -273..-276; GPU-vs-CPU selftest -74..-78.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.54.0; commit+push+CI.

### Task 54: M3.3i SceneScript engine.animate (0.53.0)

- [x] LayerTween store, engine.animate call parsing (from/to, options, callbacks, stop handle), easing constants, tween application in fb_eval_scripts.
- [x] Fixture tools/make_animate_fixture.ps1 + tests/fixtures/we-animate selftest -267..-272; GPU-vs-CPU selftest -69..-73.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.53.0; commit+push+CI.

### Task 53: M3.4d MP4 video textures (0.52.0)

- [x] .mp4 texture loading via win_video.cpp, frame selection/loop wrap, CPU sampling, GPU UpdateSubresource per frame, dynamic flag, decoder cleanup.
- [x] Fixture tools/make_video_fixture.ps1 + tests/fixtures/we-video (generated H.264 sample) selftest -261..-266; GPU-vs-CPU selftest -64..-68.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.52.0; commit+push+CI.

### Task 52: M3.3h SceneScript objects + Vec2/Vec3/Vec4 (0.51.0)

- [x] ScriptValue::Obj object literals, member read/write/compound, new Vec2/3/4 + call forms, object return conversion, WEColor/WEVector object args.
- [x] Fixture tools/make_objects_fixture.ps1 + tests/fixtures/we-objects selftest -256..-260; hover script uses object literal/new Vec3 in we-input GPU compare.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.51.0; commit+push+CI.

### Task 51: M3.4c multi-pass custom shader chain + extra textures (0.50.0)

- [x] Multi-sampler parser/HLSL emission/CPU samplers; extra textures from passes[].textures; LayerEffect.shader_passes chain.
- [x] CPU ping-pong pass chain and GPU per-pass render loop with t1.. texture binding; fixture tools/make_shaderchain_fixture.ps1 + tests/fixtures/we-shaderchain selftest -253..-255, GPU selftest -59..-63.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.50.0; commit+push+CI.

### Task 50: M3.4b animated/scripted custom shader uniforms (0.49.0)

- [x] Parse timeline/script bindings on shader uniforms; per-frame uniform evaluation in LayerLook for CPU and GPU upload; dynamic detection.
- [x] CPU premultiplied output convention matching GPU composite; fixture tools/make_shaderanim_fixture.ps1 + tests/fixtures/we-shaderanim selftest -249..-252 and GPU selftest -54..-58.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.49.0; commit+push+CI.

### Task 49: M3.4a clean-room custom shader pass (0.48.0)

- [x] GLSL-subset front-end (tokenizer/parser/AST), HLSL emitter, CPU reference evaluator; EffectKind::CustomShader detection/parse/uniforms.
- [x] CPU compose path + GPU custom pixel shader (D3DCompile, cb_shader, custom_ps) in blur-target pipeline.
- [x] Fixture tools/make_glslfx_fixture.ps1 + tests/fixtures/we-glslfx selftest -245..-248; GPU-vs-CPU selftest -49..-53.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.48.0; commit+push+CI.

### Task 48: M3.3g SceneScript modules WEMath/WEColor/WEVector (0.47.0)

- [x] import parsing/binding, export var top-level, WEMath/WEColor/WEVector functions and constants.
- [x] Fixture tools/make_modules_fixture.ps1 + tests/fixtures/we-modules selftest -240..-244; WEMath import in we-input hover GPU compare.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.47.0; commit+push+CI.

### Task 47: M3.3f SceneScript shared + localStorage (0.46.0)

- [x] shared object (read/write/compound/index, reset per open) + localStorage get/set/delete/clear with screen/global locations and file persistence + 100 KB limit + storage dir override API.
- [x] Fixture tools/make_storage_fixture.ps1 + tests/fixtures/we-storage selftest -235..-239; shared in we-input hover layer GPU compare.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.46.0; commit+push+CI.

### Task 46: M3.3e SceneScript cursor hover + drag events (0.45.0)

- [x] cursorEnter/cursorLeave/cursorMove parsing, hover tracking, drag capture (pressed layer gets cursorMove only), release resync.
- [x] Fixture we-cursor hover layer selftest -227..-234; we-input hover layer in GPU-vs-CPU selftest (-44..-48).
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.45.0; commit+push+CI.

### Task 45: M3.3d SceneScript timers + cursor events (0.44.0)

- [x] Closures (arrow / function expressions), engine.setTimeout/setInterval with cancel handle, scene-clock timer pump.
- [x] cursorDown/cursorUp/cursorClick handlers, hit-testing, topmost layer, press capture, cursorEvent argument.
- [x] Fixtures we-timer (-213..-219) and we-cursor (-220..-226); we-input cursorClick move in GPU-vs-CPU selftest.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smokes; docs+version 0.44.0; commit+push+CI.

### Task 44: M3.3c SceneScript lifecycle events + module state (0.43.0)

- [x] Multi-function extraction (top-level tokens + update/init/applyUserProperties), ScriptRuntime persistent globals, local/module scope in JsInterp.
- [x] init + applyUserProperties(changedUserProperties) one-shot lifecycle, changedProperties.hasOwnProperty/property lookup, console.log no-op.
- [x] Fixture tools/make_events_fixture.ps1 + tests/fixtures/we-events selftest -209..-212; events layer in we-input for GPU-vs-CPU pixel assertion.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.43.0; commit+push+CI.

### Task 43: M3.3b SceneScript cursor input + engine.screenResolution (0.42.0)

- [x] input global (cursorScreenPosition/cursorWorldPosition/cursorLeftDown), engine.screenResolution, vec-like value.x/.y/.z/.w read/write.
- [x] fb_scene_set_view (view size + world cursor mapping) in compose and GPU draw; fb_win_scene_set_input; host feeds cursor + left button.
- [x] Fixture tools/make_input_fixture.ps1 + tests/fixtures/we-input selftest -203..-208; GPU-vs-CPU compare with input on we-input.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke (cursor + left button); docs+version 0.42.0; commit+push+CI.

### Task 42: M3.3a Chromatic Aberration (0.41.0)

- [x] ChromaticAberration kind/token/parse (strength); LayerLook chroma fields; fb_layer_look case; CPU fb_chroma + compose loop path.
- [x] GPU ps_chroma shader/cbuffer pass + DrawItem chroma fields + prepare/open handling.
- [x] Fixture tools/make_chroma_fixture.ps1 + tests/fixtures/we-chroma selftest -199..-202; we-scene fx-chroma for GPU-vs-CPU.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.41.0; commit+push+CI.

### Task 41: M3.2z Pixelate (0.40.0)

- [x] Pixelate kind/token/parse (scale vector → block px); LayerLook pixel fields; fb_layer_look case; CPU fb_pixelate + compose loop path.
- [x] GPU ps_pixelate shader/cbuffer pass + DrawItem pixel fields + prepare/open handling.
- [x] Fixture tools/make_pixel_fixture.ps1 + tests/fixtures/we-pixel selftest -195..-198; we-scene fx-pixel for GPU-vs-CPU.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.40.0; commit+push+CI.

### Task 40: M3.2y Bloom with bright-pass (0.39.0)

- [x] Bloom kind/token/parse (threshold/scale/intensity); ColorPost bright_pass; LayerLook glow_bright_pass/threshold; fb_layer_look Bloom case; CPU blur_look bright-pass.
- [x] GPU shader cpad.w mode 2 + DrawItem bright_pass/threshold + first blur pass post; prepare/open Bloom handling; we-fx unsupported effect renamed waves.
- [x] Fixture tools/make_bloom_fixture.ps1 + tests/fixtures/we-bloom selftest -190..-194; we-scene fx-bloom for GPU-vs-CPU.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.39.0; commit+push+CI.

### Task 39: M3.2x Glow (0.38.0)

- [x] Glow kind/token/parse (scale, intensity/strength); LayerLook glow fields; fb_layer_look case; CPU compose additive blurred copy + sharp layer.
- [x] GPU prepare blur quad budget, DrawItem glow/intensity, composite quad intensity color, blur branch additive composite + sharp layer.
- [x] Fixture tools/make_glow_fixture.ps1 + tests/fixtures/we-glow selftest -186..-189; we-scene fx-glow for GPU-vs-CPU.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.38.0; commit+push+CI.

### Task 38: M3.2w Directional Blur (0.37.0)

- [x] DirectionalBlur kind/token/parse; LayerLook directional fields; fb_layer_look case; CPU fb_dir_blur + compose blur loop; open has_blur detection.
- [x] GPU prepare blur quad budget + DrawItem dir fields + single directional ps_blur pass.
- [x] Fixture tools/make_blur2_fixture.ps1 + tests/fixtures/we-blur2 selftest -181..-185; we-scene fx-dirblur for GPU-vs-CPU.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.37.0; commit+push+CI.

### Task 37: M3.2v Sepia, Temperature, Posterize, Threshold (0.36.0)

- [x] EffectKind/token/parse constants; ColorPost struct (vibrance/posterize/threshold) replacing LayerLook vibrance; fb_xf_apply_d/fb_xf_premul post stages; fb_layer_look cases.
- [x] GPU shader cpad.y/z/w posterize/threshold + DrawItem.post + set_color_cb(xf, post); CPU call sites pass look.post.
- [x] Fixture tools/make_fx3_fixture.ps1 + tests/fixtures/we-fx3 selftest -175..-180; we-scene fx-color chain extended for GPU compare.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.36.0; commit+push+CI.

### Task 36: M3.2u Invert, Vibrance, Levels (0.35.0)

- [x] EffectKind/token/parse entries with timelines/scripts; ColorXf + vibrance in fb_xf_apply_d/fb_xf_premul; LayerLook.vibrance; fb_layer_look cases.
- [x] GPU shader cpad.x vibrance + DrawItem.vib + set_color_cb(xf, vib); CPU call sites pass look.vibrance.
- [x] Fixture tools/make_fx2_fixture.ps1 + tests/fixtures/we-fx2 selftest -168..-174; we-scene fx-color chain extended for GPU compare.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.35.0; commit+push+CI.

### Task 35: M3.2t native stock color effects (0.34.0)

- [x] EffectKind/parse/token entries for hue/saturation/contrast/colorize with values, timelines and SceneScript bindings.
- [x] ColorXf affine transform composed into LayerLook; CPU raster solid/image/particles/puppet application; GPU ColorParams cbuffer (b1) + per-DrawItem transform.
- [x] Fixture tools/make_color_fixture.ps1 + tests/fixtures/we-color selftest -158..-167; we-scene fx-color chain for GPU-vs-CPU.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.34.0; commit+push+CI.

### Task 34: M3.2s state machines + blend parameters (0.33.0)

- [x] Model JSON statemachines parser/validator; scene animationlayers "statemachine" support; runtime + pose evaluation (1D blends, request/completion transitions, crossfade).
- [x] SceneScript requestTarget/getState/getTarget/getAvailableTargetRequests/set/get/resetBlendParameter(s) + array/string .length.
- [x] Fixture tools/make_sm_fixture.ps1 + tests/fixtures/we-sm selftest -150..-157; we-scene twist statemachine + script calls for GPU compare.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.33.0; commit+push+CI.

### Task 33: M3.2r channelmap submesh overlay (0.32.0)

- [x] MDLV kind-2 decoding (material, blend_channel_count, rigid/weighted skinning, UV4); channel texture loading helper; PuppetPose ch_vx/ch_vy/ch_weight from extra tracks.
- [x] CPU raster_puppet overlay compositing and GPU prepare/draw channel support.
- [x] Fixture tools/make_channel_fixture.ps1 + tests/fixtures/we-channel selftest -145..-149; we-scene twist.mdl overlay + extra track for GPU compare.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.32.0; commit+push+CI.

### Task 32: M3.2q animation-layer fades + rate/blend timelines (0.31.0)

- [x] animationlayers blendin/blendout/blendtime parsing + fade weight in fb_puppet_eval_pose; runtime fade clock for script-controlled layers; rate/blend timelines evaluated per frame.
- [x] Fixture tools/make_fade_fixture.ps1 + tests/fixtures/we-fade (fader fades, ramper rate/blend timelines) selftest -138..-144; we-scene scripted puppet blendin + blend timeline for GPU compare.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.31.0; commit+push+CI.

### Task 31: M3.2p SceneScript animation-layer control (0.30.0)

- [x] thisLayer.getAnimationLayer(i) handles + play/pause/stop/setFrame/getFrame/isPlaying + rate/blend/visible get/set + frameCount/fps/duration/name; member assignment; fixed JS if/else skipping.
- [x] FbScene anim_runtime state + fb_anim_layer_frame runtime integration in fb_puppet_eval_pose (CPU/GPU), backwards-time reset.
- [x] Fixture tools/make_anim_fixture.ps1 + tests/fixtures/we-anim selftest -129..-137; we-scene puppet color script driving animation layers for GPU-vs-CPU.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.30.0; commit+push+CI.

### Task 30: M3.2o puppet MDLA animations + MDAT attachments (0.29.0)

- [x] MDAT0001/MDLA0005 parsing in fb_mdl_parse; PuppetAnimLayer + scene animationlayers parsing (clip id, rate, blend, visible, additive, optional timelines).
- [x] fb_puppet_eval_pose (loop/mirror/single, override/additive) wired into fb_build_eval, CPU raster_puppet and GPU puppet draw; attachment child transforms at rest and per frame.
- [x] Fixtures: make_puppet_fixture (MDAT handtip + MDLA wave/kick; scene animationlayers + tip child) selftests -125..-128; make_scene_fixture twist.mdl + puppet-tip for GPU compare; loop-check exclusion.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.29.0; commit+push+CI.

### Task 29: M3.2n puppet .mdl warp meshes (0.28.0)

- [x] Clean-room MDLV/MDLS parser + rest-pose skinning (hierarchy, default pose, inv bind, 4 weights) in win_scene.cpp; corrupt files refused with diag.
- [x] LayerKind::Puppet, model JSON "puppet" wiring + material/size fallbacks, effect notes; CPU raster_puppet + GPU per-triangle quad emission and prepare texture/budget.
- [x] Fixtures: tools/make_puppet_fixture.ps1 + tests/fixtures/we-puppet selftest -121..-124; we-scene twist.mdl puppet for GPU-vs-CPU compare.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.28.0; commit+push+CI.

### Task 28: M3.2m audio reactivity (0.27.0)

- [x] FFT + band analyzer + WASAPI loopback capture thread in win_scene.cpp; public audio feed/get/start/stop API; host starts capture in win_desktop.cpp.
- [x] SceneScript audio.bass/mid/treble/level, engine.audio.*, audio["key"]; ScriptCtx.audio snapshot.
- [x] Fixture tests/fixtures/we-audio (tools/make_audio_fixture.ps1); selftests -113..-120; we-scene script-prop audio.level + GPU selftest tone feed.
- [x] Verification: probe scene rc=0/gpu rc=0; loopback start/stop live check; live smoke we-audio + we-scene; blood check/lint/test/build; docs+version 0.27.0; commit+push+CI.

### Task 27: M3.2l SceneScript context (0.26.0)

- [x] project.json general.properties -> scene user_props; ScriptCtx/fb_make_script_ctx; JsInterp builtins engine.userProperties/userProperties/thisLayer/thisScene; scriptproperties {user} binding; particle override ctx via fb_p_advance_to.
- [x] Fixtures: tools/make_props_fixture.ps1 + tests/fixtures/we-props; we-scene script-prop; selftests -106..-112; GPU-vs-CPU compare via we-scene.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test/build; live smoke; docs+version 0.26.0; commit+push+CI.

### Task 26: M3.2k particle child systems (0.25.0)

- [x] Structs/parser: ParticleChild/tie, recursive fb_p_parse(direct_file, depth) with child validation, suppress_emission for event ties, maxcount override; shapes/emitter/eventspawn/eventdeath/eventfollow.
- [x] Runtime/render: fb_p_event_burst, at_pos spawns, spawn/death/follow triggers in fb_p_step, family reset/step/script_now in advance, fb_p_child_xf, recursive CPU raster_particles and GPU emit_sys, recursive prepare textures & vertex budget.
- [x] Fixtures/selftests: tools/make_kids_fixture.ps1 + tests/fixtures/we-kids (red static, green eventspawn, blue eventdeath, yellow eventfollow, white root) checks -101..-105; we-scene swirl adds static child swirlkid.json with rotated/scaled transform for GPU-vs-CPU.
- [x] Verification: probe scene rc=0/gpu rc=0; blood check/lint/test(55)/build; live smoke; docs+version 0.25.0; commit+push+CI.

### Task 4: Verify + docs + push

- [x] Local: two-screen screenshot — secondary DISPLAY2 shows `01-horizon`, primary DISPLAY1 shows `02-peak`, icons visible; rotation confirmed with 2s interval.
- [x] Update README/spec; commit; push; CI green on ubuntu-latest + windows-latest.

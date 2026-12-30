# frame-blood UI Redesign Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Deliver a final-quality BloodHeroUI control panel that browses all media sources (Steam Workshop/Wallpaper Engine projects/Pictures/Videos/custom folders), renders real previews, and controls the active wallpaper host.

**Architecture:** Engine (`frame-blood`) keeps running wallpaper hosts detached and gains host state/command files (`%APPDATA%\frame-blood\host.json`, `host.cmd`), `status`/`stop`/`preview <path> --out x.rgba --width W --height H` CLI commands, and a C++ preview entry point (scene CPU compose, MF video frame, WIC image). UI (`frame-blood-ui`, BloodHeroUI v0.1.4 + pkg/ui) is split into pure testable Blood modules (`sources`, `hostctl`, `preview`, `settings`) and a panel using the `ui.app.Runner` loop to upload previews via `Window.upload_external` and draw them with `v.image`. Three tabs: Home (now playing + rotation), Library (filters, search, preview, actions), Settings.

**Tech Stack:** Blood 0.0.23 (`blood build/check/test --engine vm`), BloodHeroUI v0.1.4, C++20 renderer (`c/win_scene.cpp`, `c/win_desktop.cpp`, `c/win_video.cpp`) probed via `build_probe.bat`/`fb_probe.exe`, headless corpus probe (`run_corpus.js`).

**Spec:** `docs/superpowers/specs/2026-12-29-ui-redesign-design.md`

## Global Constraints

- UI text English; no i18n.
- No new dependencies; pinned `BloodHeroUI v0.1.4`, `ui` from Blood `v0.0.23`.
- No `near` identifier in C++; no duplicate JSON keys in fixtures; absolute paths in PowerShell; JS patch scripts in `C:\Users\paulo\AppData\Local\Temp\opencode`.
- No screen-capture/window automation smokes while the user is at the PC.
- Each slice: `blood build frame_blood.main -o frame-blood.exe`, `blood check`, `blood test --engine vm` (>=62/62), probe `scene selftest rc=0` / `gpu selftest rc=0` when C++ changes, corpus 309/309, docs bullets (README/m3-plan/spec), version bump in `package.blood`, `cli.blood` (4), `uiapp/package.blood`, `uiapp/panel.blood` (version chip), commit/push, CI green (windows + ubuntu).

## Review Focus

1. Host file concurrency: UI writes `host.cmd` while host reads/truncates; commands must never be lost or half-applied.
2. Stale `host.json` after crash/kill: UI must show "not running" within ~3 s, never a ghost state.
3. Preview failures (corrupt pkgs, missing textures, MP4 decode failure): placeholder + toast, no crash, no partial `.rgba` treated as valid.
4. Sources missing (no Steam, no Pictures/Videos): hidden silently, scanning errors don't abort the scan.
5. Paths with spaces/unicode on Windows and 309+ Workshop scenes: scanning/listing stays responsive and labels readable.

---

### Task 1 (M3.66): Host state, commands, volume, `status`/`stop`

**Files:**
- Create: `hostctl.blood` (root package `frame_blood.hostctl`, pure JSON/format helpers + thin wrappers)
- Modify: `main.blood` (host loops `live_host_windows`, `run_video`, `run_scene`: write state, heartbeat, poll commands), `win.blood` + `c/win_desktop.cpp`/`c/win_video.cpp` (new `fb_win_set_volume(handle, vol)`), `cli.blood` (`Status`, `Stop` commands + help/tests).

**Interfaces:**
- `frame_blood.hostctl.HostState { pid: u64, kind: str, path: str, title: str, paused: bool, shuffle: bool, every_secs: u64, volume: u64, index: u64, count: u64, monitors: u64, heartbeat_ms: u64 }`
- `hostctl.encode(s: HostState) -> str`, `hostctl.decode(text: str) -> Option<HostState>`, `hostctl.is_fresh(s: HostState, now_ms: u64) -> bool` (<=3000 ms), `hostctl.write_state(s: HostState)`, `hostctl.clear_state()`, `hostctl.read_state() -> Option<HostState>`
- `hostctl.send(cmd: str)` appends a line to `host.cmd`; `hostctl.take_commands() -> Vec<str>` reads and deletes `host.cmd`
- `frame_blood.win.set_volume(handle, volume) -> i32`

- [ ] VM tests in `hostctl.blood`: round-trip encode/decode, stale detection, command splitting.
- [ ] CLI tests in `cli.blood`: `parse(["status"]) is .Status`, `parse(["stop"]) is .Stop`.
- [ ] Host loops: write state at start and each transition, refresh heartbeat every loop; poll `take_commands()` each iteration (`toggle_pause`, `next`, `stop`, `volume N`).
- [ ] `status` prints state JSON or `not running` (exit 1); `stop` writes `stop` (exit 0/1).
- [ ] C++ probe selftest for `fb_win_set_volume` no-crash path; probe rc=0; corpus 309/309.
- [ ] Docs, bump 0.127.0 (or next), commit, CI.

### Task 2 (M3.67): `preview` CLI

**Files:**
- Modify: `c/win_scene.cpp` (new exported `fb_win_preview(path, out, width, height, time_ms)` handling scene/image/video), `c/win_desktop.cpp`/`c/win_video.cpp` helpers as needed, `win.blood` wrapper, `main.blood` dispatch, `cli.blood` parse (`Preview { path, out, width, height, time }` + help/tests).
- Fixture: `tools/make_uipreview_fixture.ps1` if a tiny scene/image fixture is needed for probe selftest.

**Interfaces:**
- `fb_win_preview(const char *path, const char *out, int w, int h, double t_sec) -> int` writes `w*h*4` BGRA bytes (top-left origin) to `out`; returns 0, or negative error code.
- CLI: `frame-blood preview <path> --out <file> --width W --height H [--time T]`.

- [ ] C++ probe selftests: scene fixture renders expected pixel at center; image fixture pixel; MP4 fixture frame; bad path returns error and does not leave file.
- [ ] CLI VM tests.
- [ ] Probe rc=0; corpus 309/309; docs, bump, commit, CI.

### Task 3 (M3.68): UI pure modules

**Files:**
- Create: `uiapp/sources.blood`, `uiapp/hostctl.blood`, `uiapp/preview.blood`, `uiapp/settings.blood` (all pure/VM-testable except thin wrappers).
- Modify: `uiapp/package.blood` if modules need registration.

**Interfaces:**
- `sources.Entry { path: str, label: str, kind: frame_blood.library.MediaKind, source: str }`
- `sources.SourceSpec { id: str, label: str, root: str, enabled: bool, auto: bool }`
- `sources.default_sources(env...) -> Vec<SourceSpec>`, `sources.scan(specs: Vec<SourceSpec>) -> Vec<Entry>`
- `preview.cache_key(path: str, w: u64, h: u64) -> str`, `preview.ensure(engine: str, path: str, w: u64, h: u64) -> Option<[u8]>`
- `settings.Settings { dark: bool, disabled_sources: Vec<str>, custom_folders: Vec<str>, volume: u64, every_secs: u64, shuffle: bool }`; `load()/save()`; `ui.json` at `%APPDATA%\frame-blood\ui.json`.

- [ ] VM tests per module (classification, source scan with synthetic dirs if Fs available; otherwise pure classification/parser tests), `blood check`, `blood test --engine vm`.

### Task 4 (M3.69): Panel redesign

**Files:**
- Modify: `uiapp/panel.blood`, `uiapp/main.blood` (Runner loop + upload_external).

**Interfaces/behaviour:**
- Use `ui.app.Runner.open` loop pattern; `r.sh.upload_external(ui.ExternalSlot { raw: 1 }, bytes, 320, 180, .Bgra8)` for Library preview and slot 2 for Home.
- Tabs: Home (now playing card + rotation card), Library (filters/search/list/preview/actions/add folder/rescan), Settings (appearance, startup, sources + custom folders, playback defaults, about + doctor summary).
- 1 s tick refresh of host state; toasts for all errors; placeholder on preview failure.
- `blood build frame_blood_ui.main -o frame-blood-ui.exe`, `blood check/test`, docs, version bump, commit, CI.

---

## Self-review notes

- Spec coverage: all sections (host files, CLI status/stop/preview, UI sources/modules/views/preview upload/error handling, tests) map to Tasks 1–4.
- Type consistency: `HostState` fields identical between engine (Task 1) and UI (Task 3) via JSON keys `pid,kind,path,title,paused,shuffle,every_secs,volume,index,count,monitors,heartbeat_ms`.
- Open detail for Task 2/4: exact UI layout verified visually by the user after build; UI live window smoke left to user.

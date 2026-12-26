# frame-blood M0 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Ship M0 of frame-blood: a Blood CLI that sets static wallpaper images on Windows and Linux, with pure unit tests and CI builds on both OSes.

**Architecture:** One Blood package `frame_blood` with pure modules (`cli.blood`, `linux.blood`), a Windows FFI module (`win.blood`), and `main.blood` wiring CLI -> platforms and executing Linux commands.

**Tech Stack:** Blood 0.0.23, Win32 `user32.SystemParametersInfoW` via `extern service` + `ffi: Ffi`, `std.sys.Process` for Linux commands, GitHub Actions on ubuntu-latest/windows-latest.

**Spec:** `docs/specs/2026-12-26-frame-blood-design.md`

## Global Constraints

- Blood `0.0.23`; code must pass `blood check`, `blood lint`, `blood test --engine vm` locally and `blood build frame_blood.main` on Linux and Windows in CI.
- License GPL-3.0-only; independent project, no frame-rust code.
- No external dependencies; only Blood std + Win32 user32 FFI.
- Unit tests never call real platform APIs or change the host desktop.

## Review Focus

- Linux `gsettings` dark/light URI both set and path is absolute.
- Unsupported Linux desktop returns non-zero with a clear message.
- Missing image returns non-zero, exit 1, without invoking any backend.
- Windows build links `SystemParametersInfoW`; Linux build prunes it.
- Unknown CLI command exits 2 and prints help.

---

### Task 1: Package skeleton, license, docs, CI

**Files:**
- Create: `package.blood`, `.gitignore`, `.gitattributes`, `AGENTS.md`, `LICENSE`, `README.md`, `docs/specs/2026-12-26-frame-blood-design.md`, `.github/workflows/ci.yml`

**Interfaces:**
- Consumes: nothing.
- Produces: package `frame_blood`, entry `frame_blood.main`, FFI allowlist `SystemParametersInfoW` with `windows: Link { libs: ["user32"] }`.

- [x] **Step 1: Write manifest, ignore files, AGENTS.md, GPL-3.0 LICENSE, README and design spec.**
- [x] **Step 2: Add CI workflow installing Blood v0.0.23 on ubuntu-latest and windows-latest, running `blood --version`, `blood check`, `blood test --engine vm`, and `blood build frame_blood.main -o frame-blood(.exe)`.**
- [x] **Step 3: Commit** `chore: bootstrap frame-blood package (GPL-3.0)`.

### Task 2: CLI parser

**Files:**
- Create: `cli.blood`

**Interfaces:**
- Produces: `frame_blood.cli.Command { Help, Version, Doctor, Apply { path: str }, Unknown { arg: str } }`, `frame_blood.cli.parse(args: Vec<str>) -> Command`, `version_text() -> str`, `help_text() -> str`.

- [x] **Step 1: Write failing tests** for: no args -> Help; `--version`/`-V` -> Version; `["apply","wall.png"]` -> Apply{path}; `["apply"]` -> Unknown{"apply"}; unknown arg -> Unknown; `doctor` -> Doctor; help contains `apply <image>`.
- [x] **Step 2: Run `blood test --engine vm`** -> fails (missing functions).
- [x] **Step 3: Implement `parse`, `version_text`, `help_text` in `cli.blood`.**
- [x] **Step 4: Run `blood check` and `blood test --engine vm`** -> PASS.
- [x] **Step 5: Commit** `feat(cli): parse help/version/doctor/apply`.

### Task 3: Linux planner

**Files:**
- Create: `linux.blood`

**Interfaces:**
- Produces: `Invocation { program: str, args: Vec<str> }`, `contains_ascii_ci(hay: str, needle: str) -> bool`, `invocations(desktop: str, session: str, path: str) -> Option<Vec<Invocation>>`, `describe(desktop: str, session: str) -> str`.

- [x] **Step 1: Write failing tests** for `contains_ascii_ci`, GNOME (2 gsettings calls: `picture-uri` and `picture-uri-dark` with `file://<path>`), KDE (`plasma-apply-wallpaperimage <path>`), Sway (`swaybg -i <path> -m fill`), X11 fallback (`feh --bg-fill <path>`), unsupported Wayland desktop (`.None`, describe `"unsupported"`).
- [x] **Step 2: Run tests** -> fail.
- [x] **Step 3: Implement planner and describe.**
- [x] **Step 4: Run tests** -> PASS.
- [x] **Step 5: Commit** `feat(linux): plan static wallpaper commands per desktop`.

### Task 4: Windows static backend

**Files:**
- Create: `win.blood`

**Interfaces:**
- Produces: `frame_blood.win.User32` extern service with `system_parameters_info_w(action: u32, param: u32, @ptr pv: [u16], win_ini: u32) -> i32` (target windows), `apply_static(path: str) -> bool needs { frame_blood.win.User32 }`.

- [x] **Step 1: Declare `SPI_SETDESKWALLPAPER=0x0014`, flags `0x01|0x02`; declare extern service and `apply_static` guarded by `if std.os.target() is .Windows`, converting with `std.sys.utf8_to_utf16_nul`.**
- [x] **Step 2: `blood check`** -> PASS.
- [x] **Step 3: Commit** `feat(win): set static wallpaper via SystemParametersInfoW`.

### Task 5: Entry point wiring

**Files:**
- Create: `main.blood`

**Interfaces:**
- Consumes: `cli.parse`, `cli.help_text`, `cli.version_text`, `linux.invocations`, `linux.describe`, `win.apply_static`.
- Produces: `frame_blood.main()`.

- [x] **Step 1: Implement `dispatch(args)` for Help/Version/Doctor/Apply/Unknown; `apply_wallpaper` checks `Fs.exists`, resolves path, dispatches Windows -> `win.apply_static`, Linux -> `apply_linux` (Process.run each invocation; report IoError/Nonzero with program stderr, exit 1), other OS unsupported.**
- [x] **Step 2: `main()` provides `{ frame_blood.win.User32 }` and calls `dispatch(std.os.args())` (exit codes 0/1/2).**
- [x] **Step 3: `blood check`, `blood lint`, `blood test --engine vm`** -> PASS (13 tests).
- [x] **Step 4: Commit** `feat: wire CLI, doctor and platform dispatch`.

### Task 6: GitHub + CI verification

- [ ] **Step 1:** Create public repo `paulo1403/frame-blood`, push `main`.
- [ ] **Step 2:** Wait for GitHub Actions on ubuntu-latest and windows-latest: check/test/build must pass.
- [ ] **Step 3:** Fix any Linux compile/prune/link issues reported by CI, then commit and push.

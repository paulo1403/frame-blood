---
version: 1
slug: "uiapp-panel-blood"
primary_target: "uiapp/panel.blood"
related_targets: []
---

# Surface brief — frame-blood control panel (uiapp/panel.blood)

Mode: Operate. Platform: native-desktop (Windows first, Blood 0.0.23 + BloodHeroUI v0.1.4 + pkg/ui Runner/upload_external). Language: English.

## Scope

Primary target: `uiapp/panel.blood`. The owner asked explicitly to move the Mission Control layout to something closer to the Wallpaper Engine desktop app: left sidebar navigation, library grid, and a detail pane for the selected wallpaper; plus a real application icon (window titlebar + taskbar). Keep the craft discipline of the earlier brief: graphite ground, Inter, ONE saturated accent (Blood Red) reserved for actionable/active things, plain labels, no jargon, no nested cards, no emoji icons, readable contrast, clear states.

Audience: power user with hundreds of Workshop scenes/videos/images. Job: browse the library as real rendered previews, see what is on the desktop and on which display, put a wallpaper on a chosen monitor in one click, manage sources rarely.

## Layout (Wallpaper Engine-like)

- Window ~1280×840, resizable. Left **sidebar** ~216 px: top brand row (app icon/hero icon + "frame-blood"), nav items with Lucide icons: **Installed**, **Sources**, **Settings** (active item = accent-tinted row), bottom: engine warning chip when `frame-blood.exe` is missing and small version text.
- **Installed** view:
  - Top bar: search field "Search wallpapers" (wide), kind capsule chips All / Scenes / Videos / Images (active = accent fill), source chips All sources + each distinct source, right side count "N wallpapers", Rescan (ghost, RefreshCw icon) and Add folder (outline, FolderPlus icon, native folder picker → add custom folder → save + rescan).
  - Main split: **left ~62%**: gallery grid 4 columns × 3 rows = 12 cards per page. Each card: 16:9 plate (rounded ~10px, 1px hairline #2A2D34) + caption strip beneath: title (white semibold, truncate long names) and meta line uppercase tracked grey "SCENE · STEAM WORKSHOP". Selected card wears a 2px accent ring around the plate. Placeholder plate (surface #1C1E23 with name in grey) while its preview loads; "Preview unavailable" if it fails. Pager below grid: Prev button (ChevronLeft) · "Page X of Y" · Next button (ChevronRight).
  - **Right ~38% detail pane**: large 16:9 preview of the selected wallpaper (image slot 13, 512×288 source, rounded, hairline border) or placeholder; heading with the wallpaper name (wrap/clip to 2 lines); meta line "SCENE · STEAM WORKSHOP"; path in small grey (clip long); **display chips** "All displays" + "Display 1" … "Display N" (from `frame_blood.win.monitor_count()`, persisted in settings.monitor, active = accent fill; chips always clickable and select the target display for Play and the status box); compact per-display status list under the chips when N >= 2 or an all-displays host runs: rows "Display N - <title> - Playing/Paused" (or "Display N - empty") and "All displays - <title> - Playing/Paused", clicking a row selects that display target; big primary **Play** button (accent, Play icon; label "Starting…" and disabled while pending) + **Apply** outline button (images only; label "Applying…" briefly is optional); status area under buttons:
    * host running on the selected target (explicit display host wins, else an all-displays host covers Display 1..N): status box (not a card-in-card; a subtle surface panel) with capsule "Playing"/"Paused" (green/amber), wallpaper name, text "On: Display N" or "On: All displays", transport buttons Pause/Resume (Pause/Play icon), Next (SkipForward), Stop (Square, danger outline), volume control (hero range slider if practical else − / + with "Vol N"); for playlist hosts show "n of m". Commands go to that host's own per-target command file.
    * no host on the selected target while other displays are playing: quiet line "Nothing on this display" (the status list above shows what the others run); idle + no static applied and no hosts: quiet line "Not running";
    * static image applied: capsule "Applied" (green) + "Desktop image · <name>" (persisted `settings.last_image_path`);
    * engine missing: warning chip/line "Engine not found".
  - State behaviour (M3.74 per-display hosts): Play targets `settings.monitor`, first sends stop to overlapping hosts (target 0: every running host; target N: all-displays hosts + any host on Display N; other displays keep playing) then spawns engine (`scene <path>` / `video <path> --volume V` / `live <path>`) plus `--monitor N` when settings.monitor > 0; pending start is tracked per target and cleared when a fresh host appears for that target on tick (1 s) or after ~5 ticks → danger toast; Apply calls `apply_static`, persists `last_image_path`, success toast "Applied to your desktop"; 1 s tick polls all fresh host states (`host.json`, `host-<N>.json`); toasts single dismissible notice.
- **Sources** view: heading "Sources"; card with auto sources: each row = switch (enabled) + label + root path in grey; card "Custom folders": rows path + Remove (ghost, small), input + Add + Browse… (native picker) to append a folder; Rescan button. Changes save `ui.json` and rescan + toast.
- **Settings** view: heading "Settings"; cards: **Appearance** (Dark appearance switch), **Startup** (Start at sign-in switch = autostart), **Playback defaults** (volume control, Every (seconds) field/stepper, Shuffle rotation switch), **Rotation** (Start a live rotation: folder input + Browse…, Every seconds uses defaults, Start rotation button → spawns `live <folder> --every N [--shuffle] [--volume V] [--monitor N]`), **About** (one plain sentence: "Native live wallpaper engine for Windows: images, videos and Wallpaper Engine scenes rendered by frame-blood." + chips BloodHeroUI 0.1.4 · Blood 0.0.23 · v0.136.0).
- **Icon**: the repo now has `assets/frame-blood.ico` (multi-size 16–256) and a copy at repo root `frame-blood.ico`. The UI must call the new FFI (`frame_blood.win.set_window_icon(icon_path)`) once after the window exists, with `icon_path` = `<dir of frame-blood-ui.exe>\frame-blood.ico` (if the file exists); the C++ side loads the icon with `LoadImageW(IMAGE_ICON, ..., LR_LOADFROMFILE)` and sends `WM_SETICON` (ICON_BIG and ICON_SMALL) to every top-level window of the current process (EnumWindows + GetWindowThreadProcessId). Title bar + taskbar should show the red drop/wave icon.

## Craft constraints

- Palette: ground #121316, sidebar #16181C with hairline right border #2A2D34, surfaces #1C1E23, hairlines #2A2D34, white #F4F5F7, grey #A4A8B2, accent = theme Blood Red (action-only: primary Play, active nav item, active chips, selection ring, focus). Success = green capsule (Playing/Applied), warning = amber (Paused/Starting), danger = red only for destructive/Stop outline.
- No eyebrow labels above headings, no nested cards, no decorative gradients/glow, no mono-as-costume, no emojis; icons only from existing Lucide set via hero.
- Every state named in text (not colour alone). Disabled buttons visibly disabled. Truncate long names gracefully.
- English copy, plain words: no "host.json", "FFI", "CPU", "tokens".

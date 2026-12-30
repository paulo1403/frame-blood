---
version: 1
slug: "uiapp-panel-blood"
primary_target: "uiapp/panel.blood"
related_targets: []
---

# Surface brief — frame-blood control panel (uiapp/panel.blood)

Mode: Operate. Platform: native-desktop (Windows first, Blood 0.0.23 + BloodHeroUI v0.1.4 + pkg/ui Runner/upload_external). Language: English.

## Scope

Primary target: `uiapp/panel.blood` (control panel window of frame-blood). Audience: power user with a large local wallpaper library (hundreds of Workshop scenes, videos, images). Job: see the library as real rendered pictures, know what is on the desktop, and put another wallpaper on in one click; adjust settings rarely.

Success: opening the panel shows a full-bleed gallery of real rendered previews with a slim Now Playing dock; one click selects a tile (accent ring reveals Play/Apply), one click on Play launches it; filters/search/pager keep hundreds of items scannable; settings stay behind one gear and stay short and jargon-free.

Must remain untouched: all engine capabilities and existing modules (`uiapp/sources.blood`, `preview.blood`, `settings.blood`, root `hostctl.blood`, CLI commands, pickers, host loops). No new dependencies. English copy. No C++ engine changes required.

What would feel wrong: an admin panel full of sliders and technical words; jargon (CPU compose, FFI, host.json, tokens); cold grey empty chrome; cramped tables of text; dozens of settings on the first screen.

## Direction contract

THESIS: The library is the whole screen: a calm graphite grid of real rendered 16:9 wallpaper plates with ruled caption strips and a single slim Now Playing dock pinned above it; it refuses the sidebar-plus-toolbar admin shell.

OWN-WORLD: Deep graphite ground (#121316) with tile surface (#1C1E23), hairline 1px borders (#2A2D34), white primary text (#F4F5F7) and soft grey secondary (#A4A8B2); ONE saturated action accent — the theme's Blood Red (#FF4B4B family) — reserved strictly for actionable or active things (Play button, active filter chip, selection ring, Playing dot); 16:9 plates with ~10px radius; every plate carries a ruled caption strip beneath it: 14px semibold name + 11px tracked uppercase meta "SCENE · STEAM WORKSHOP"; filters and statuses are flat capsule chips; Inter (BloodHeroUI default face); generous 16–20px gutters; no gradients as decoration, no glow, no nested cards, no eyebrow labels above headings.

STORY: The visitor opens the window and immediately recognises their own wallpaper collection as bright pictures on a quiet dark surface; the dock tells them what is on the desktop right now; hover/selection makes one tile answer with a red ring and a red Play button; a click puts it on the desktop; the rest of the app (sources, rotation, autostart, defaults) hides behind one gear.

FIRST VIEWPORT: A 64px Now Playing dock across the top: small 16:9 active thumbnail, status dot + "Now playing" label, wallpaper name, Playing/Paused capsule, transport buttons Pause/Resume · Next · Stop, compact volume control; right side: "Search wallpapers" field and a ghost "Settings" gear button. Directly below: one row of capsule chips — kind: Scenes (active = accent filled), All, Videos, Images; source chips: All sources + each source; right-aligned count "N wallpapers". The gallery owns the rest: 5 columns × 2 rows of 16:9 plates (10 per page) filling window width with even gutters; selected tile wears a 2px accent ring and its caption strip swaps to an accent Play button + outline Apply (images only). Bottom: page arrows, page dots, "Page 1 of 31". Window 1280×820; reflows to 4 columns when narrow (<1040px).

FORM: Launchpad / Exposé live window switcher grid (assigned direction, position 4 of 7 grounded, seed afd9c6b5), raised by: action-only accent from Warm Consumer Cards, ruled caption strip + finite whole-tile pagination from Character Goods Catalog, capsule chips from Zoo Gardens Guide Map.

FINISH: unreviewed and undocumented is unfinished; this build ends with the finish review, the verdict, DESIGN.md, and every shipping raster carrying its provenance.

## States and behaviours

- Dock when idle: muted dot + "Nothing playing" + short hint "Pick a wallpaper below to put it on your desktop."; transport controls disabled/hidden; rotation/volume stay in Settings.
- Tile preview loading: plate shows a hairline-bordered dark placeholder with the wallpaper name in secondary text until its real preview arrives; previews load progressively one per tick so the window never freezes (each page renders 10 thumbnails 320×180 from cache; first visit fills cache via `frame-blood preview`); if a preview fails, the tile keeps a quiet "Preview unavailable" caption.
- Selected tile actions: Play launches scene/video/live via the engine (same rules as today: Image → live, Video → video, Scene → scene); Apply only on images; toast confirms start or failure.
- Settings view (behind the gear, with a "Back to library" control): only grouped essentials — Appearance (dark/light + accent note), Startup (autostart), Library (source switches, custom folders with Remove, Add folder via Browse), Playback defaults (volume, every seconds, shuffle), About (version, one plain sentence about the engine, BloodHeroUI/Blood chips). No technical jargon.
- Pickers: existing `win.pick_folder`/`pick_file` wrappers; Explore buttons in Add folder and Settings.
- Engine missing: quiet warning chip in dock area, Play/Apply disabled; gallery still browses cached previews.
- Accessibility: focus rings visible, theme contrast dark/light, labels on every icon-only button, no info by colour alone (chip text names the state).

# Product

<!-- impeccable:product-schema 1 -->

## Platform

native-desktop

Windows first (Blood 0.0.23 + BloodHeroUI v0.1.4 native UI toolkit); the engine also targets Linux in later milestones.

## Users

Primary: one power user with a large local wallpaper library — hundreds of Wallpaper Engine Workshop scene projects plus personal projects, videos and image folders — who opens the control panel to browse the collection, pick something, and put it on the desktop quickly, then adjust playback (rotation, volume, pause/stop) and manage library sources. Secondary: anyone opening the panel for the first time should understand what to click without being told.

## Product Purpose

frame-blood is a native live wallpaper engine written in Blood: static images, live image/video playlists, videos and Wallpaper Engine scenes rendered natively (stock effects, particles, puppets, 3D models, SceneScript, Workshop shaders, embedded MP4 video textures). The control panel (`frame-blood-ui`) is the human face of that engine: it should make the whole library visible through real rendered previews and control the active wallpaper host.

## Positioning

A lightweight native engine that renders the Wallpaper Engine scene format itself — no Wallpaper Engine process, no web runtime — with a control panel that shows the real rendered scenes instead of generic thumbnails.

## Operating Context

Windows 11 desktop with Steam Workshop content (`steamapps\workshop\content\431960`), Wallpaper Engine projects folders, `Pictures\frame-blood`, user Pictures/Videos and custom folders. The engine runs wallpaper hosts detached behind desktop icons (tray icon) and persists state in `%APPDATA%\frame-blood\` (`host.json`/`host.cmd` for an all-displays host, `host-<N>.json`/`host-<N>.cmd` per display N, `ui.json`); the panel renders previews through `frame-blood preview` and caches them in `%LOCALAPPDATA%\frame-blood\thumbs`; online data (GitHub tree JSON, raw 512×288 thumbnails, temp downloads) is cached in `%LOCALAPPDATA%\frame-blood\online`. UI text is English.

## Capabilities and Constraints

- Library sources: Steam Workshop, Wallpaper Engine projects, `Pictures\frame-blood`, `Pictures`, `Videos`, custom folders (native Windows Explorer picker dialogs); type filtering (scenes / videos / images), source filter, search.
- Real rendered previews (320×180 BGRA from `frame-blood preview`: CPU scene compose, Media Foundation video frame, WIC image).
- Online wallpapers: Wallhaven SFW search (query, sort, size, server paging, optional API key in Settings) and curated GitHub wallpaper repositories (verified repos, tree cached on disk, name filter, client paging); progressive 512×288 thumbnails; Apply downloads into `Pictures\frame-blood` and sets the desktop image.
- Wallpaper control: apply static image; play scene/video/live rotation; monitor host state (kind, path, paused); pause/resume, next, stop, volume; rotation folder + interval + shuffle + volume.
- Settings: dark/light theme, autostart, source toggles, custom folders, playback defaults; persisted in `ui.json`.
- Technical constraints: BloodHeroUI v0.1.4 components + pkg/ui `View.image`/`Window.upload_external` (max 64 external slots), no new dependencies, English copy, no window automation during development while the user is at the PC.

## Brand Commitments

Name "frame-blood"; BloodHeroUI design system (HeroUI v3 components, Lucide icons, Blood Red skin available). Dark/light themes both supported.

## Evidence on Hand

Real corpus on the development machine: 309 Workshop scene projects render through the engine (309/309 open+compose), plus fixtures in `tests/fixtures/`. Preview rendering is verified by probe selftests. No marketing claims or testimonials exist.

## Product Principles

1. The library is the hero: previews of real rendered content lead; controls stay quiet and close to the item they affect.
2. One obvious next action per state (choose, play, or control what is playing); no jargon required.
3. Simplify the surface without dropping capability: advanced knobs move to a discreet settings area, not the main flow.
4. Fast to scan with hundreds of items: clear filters, search, counts and pagination/grid density.
5. Native behavior: Explorer pickers, tray host, keyboard-friendly, responsive resizing.

## Accessibility & Inclusion

Standard desktop accessibility: readable contrast in dark and light themes, visible focus, clear labels on controls, no information carried by color alone.

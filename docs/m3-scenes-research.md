# M3 feasibility: Wallpaper Engine **scene** compatibility

Date: 2026-12-26 · Status: research spike, no code yet · Branch: `m3/scene-research`

Scope: can frame-blood (Blood 0.0.23 + C++20 Win32 host, GPL-3.0-only) play Wallpaper Engine (WE)
*scene* wallpapers, what each step costs, and what stays out of scope. Method: secondary research
only (no WE install or real `.pkg` inspected yet). Facts come from frame-rust's clean-room format
notes, official WE docs, RePKG and linux-wallpaperengine. **[verify]** = unconfirmed or conflicting.

## 1. Wallpaper Engine project formats
### 1.1 `project.json` (item root)
A scene item is a folder with `project.json`, `preview.jpg`, and `scene.pkg` (packed) or loose
`scene.json` + subfolders (local projects). Keys relevant to `type == "scene"`:

| Key | Meaning |
|---|---|
| `type` | `"scene"` (others: `video`, `web`, `application`; compare case-insensitively **[verify]**) |
| `file` | entry document, almost always `"scene.json"` |
| `title`, `description`, `tags`, `preview` | metadata / thumbnail |
| `contentrating`, `ratingsex`, `ratingviolence`, `visibility` | publishing metadata |
| `workshopid`, `workshopurl`, `version` | written on upload |
| `general.properties` | user properties (`bool`, `color`, `slider`, `combo`, `textinput`, `text`, `scenetexture`, `usershortcut`), each with `text`, `value`, `order`, optional `condition` |
| `general.supportsaudioprocessing`, `supportsvideo`, `supportsvideoflags` | feature flags set by the editor |

For M3.0 only `type`, `file` and default values in `general.properties` matter.

### 1.2 `scene.pkg` container
Uncompressed archive, little-endian (frame-rust `docs/formats/pkg.md`, corroborated by RePKG notes):

```
u32 magic_len (8); u8 magic[8] "PKGV" + 4 digits (PKGV0001..PKGV0023 observed)
u32 entry_count
repeat entry_count: u32 path_len; u8 path[path_len]; u32 data_offset; u32 data_length
data_base = offset right after entry table; bytes at data_base + data_offset, length data_length
```

- No compression, no checksums: a `.pkg` is a flat virtual filesystem. Look up `scene.json` and
  every referenced path (`models/`, `materials/`, `particles/`, `effects/`, `shaders/`, `*.tex`)
  in it, with fallback to the user's WE `assets/` folder for stock files.
- Harden: cap `magic_len`/`path_len`, check `data_base + offset + len <= file_len`, normalize
  `\` to `/`, reject `..`/absolute paths on extraction. **[verify]** one report mentions 4 unknown
  bytes before `PKGV` in some packages; probe offset 0, then 4, if magic mismatches.

### 1.3 `.tex` texture container
Per frame-rust `docs/formats/tex.md`, RePKG and open-wallpaper-engine corpus notes:

```
"TEXV0005\0"  (0001..0005 seen; practically 0005)
"TEXI0001\0"  u32 format, u32 flags, u32 tex_w, tex_h, img_w, img_h, reserved
"TEXB0001..0004\0"
  u32 image_count (1, or N for spritesheets)
  TEXB0003+: i32 free_image_format (-1 = raw GPU pixels; else FreeImage id, 13=PNG, 2=JPG)
  TEXB0004: extra condition fields exist; layouts differ between sources **[verify]**
  per image: u32 mip_count; per mip:
    u32 w, h; TEXB>=2: u32 is_lz4, u32 decompressed_size; u32 byte_count; u8 data[byte_count]
optional "TEXS0001..0003\0": frame_count, [TEXS0003: atlas w,h], frames (image_id, frame_time, 6 rect floats)
```

- Formats: `0` RGBA8888, `4` DXT5/BC3, `6` DXT3/BC2, `7` DXT1/BC1, `8` RG88, `9` R8.
  **[verify]** linux-wallpaperengine notes also list `1`=DXT1, `2`=DXT3; accept both sets. Unknown
  ids (BC7, half-float, ETC2) exist in newer content: report unsupported, don't guess.
- Flags: `0x01` no interpolation, `0x02` clamp UVs, `0x04` sprite/GIF (expects TEXS), `0x08`
  placeholder, `0x10` video texture (MP4 in TEX), `0x20` sRGB, `0x40` 3D texture.
- `tex_w/h` may exceed `img_w/h` (power-of-two padding); crop when sampling. LZ4 is raw block
  format (no frame header), output size known from `decompressed_size`.

### 1.4 `scene.json`, materials, effects, particles
- Top level: `camera` (`center`, `eye`, `up`), `general`, `objects[]`, optional `version`,
  `globalanimations`. `general` holds orthographic setup (`orthogonalprojection {width,height}`,
  `zoom`), `clearcolor`/`clearenabled`, `ambientcolor`, `skylightcolor`, `fov`, `nearz`, `farz`,
  `cameraparallax*`, `bloom*`. 2D scenes: origin = screen center, +X right, +Y up, units =
  projection pixels, cover-fit to the monitor.
- `objects[]`: flat list of nodes drawn in array order (first = back). Common fields: `id`,
  `name`, `parent`, `origin`, `scale`, `angles`, `size`, `parallaxDepth`, `alignment`, `visible`,
  `alpha`, `color`, `colorBlendMode`, `brightness`. Layer kind is implied by fields: `image`
  (image layer), `solid`/`fullscreen`/`copybackground`, `particle`, `sound[]`, `text`, `light`,
  or nested objects (`composelayer` **[verify]**).
- Image layers are **indirect**: `image: "models/foo.json"` → model JSON (`material`, `puppet`,
  size) → `materials/foo.json` with `passes[]`: `shader` (e.g. `genericimage2`), `textures[]`
  (`.tex` or `_rt_*`), `combos` (`BLENDMODE`, `LIGHTING`…), `constantshadervalues`, `blending`,
  `cullmode`, `depthtest`/`depthwrite`. Stock shaders need helper files (`genericimage2.vert/frag`,
  `common*.h`) from the user's WE install.
- `effects[]`: each names an `effects/…/effect.json` plus per-pass `combos`,
  `constantshadervalues`, `textures` overrides. Stock effects read `g_Texture0`,
  `_rt_FullFrameBuffer`, `g_Time`, `g_PointerPosition`; some need intermediate render targets.
- Dynamic values (`alpha`, `visible`, `origin`, `scale`, `angles`, `color`) are literals,
  `{ "user": "<prop>", "value": … }` bindings, or `{ "script": "<JS>", "value": …, "animation": … }`.
- `particles/*.json`: `maxcount`, `starttime`, `material`, `emitter[]` (`boxrandom`,
  `sphererandom`), `initializer[]` (lifetime/size/alpha/color/velocity/rotation),
  `operator[]` (movement, drag, alpha/size/color over life, turbulence, vortex),
  `renderer[]` (`sprite`, `spritetrail`, `rope`), `controlpoint[]`, `children[]`.
- SceneScript: JS-subset run per bound property (`update(value)`); no DOM/network/files; input
  is mouse position/left button, time, audio spectrum, user properties. `.mdl` (puppet warp and
  3D meshes) and MP4-in-TEX textures exist; out of scope here.

## 2. Existing OSS renderers and the practical MVP subset

| Project | License | Approach |
|---|---|---|
| frame-rust | GPL-3.0-only | Rust + wgpu. Crates `pkg`, `scene`, `render`, `script` (QuickJS)… Translates WE's GLSL/HLSL-like shader dialect to Vulkan GLSL → `naga` → WGSL; audit: 94.8% (440/464) of stock shaders pass. Reads stock assets from the user's WE install, bundles no WE assets. Supports effects, particles, puppet/3D, SceneScript, audio; admits not every scene matches WE exactly. |
| linux-wallpaperengine | GPL-3.0 | C++/OpenGL 3.3; needs the user's WE `assets` folder (`--assets-dir`); loads projects, renders layers/effects/particles, converts WE shaders to GLSL; parallax, properties, audio. |
| RePKG | MIT | C# CLI: extract `.pkg`, convert `.tex` → PNG, dump info. Best inspection tool for fixtures. |
| open-wallpaper-engine, mpkg-convert | OSS notes | Independent parsers; useful cross-checks for TEXB0004 / TEXS details. |

Takeaways: every renderer needs (a) the user's stock WE `assets/` for shaders/effects, (b) a WE
shader translator, (c) a render-target/effect-graph engine. That is where the cost sits.

Feasibility ladder:

- **M3.0 (feasible, moderate)**: PKG table + TEX decode (RGBA8888, R8, RG88, BC1/2/3, LZ4 raw
  block) + parse `scene.json`/model/material JSON + render the *static* frame: image layers as
  transformed alpha-blended quads (`origin/scale/angles/size/alpha/color/parent`), `solid`
  layers, orthographic cover-fit. No WE shaders needed. Covers simple static scenes and the
  backdrop of many others.
- **M3.0.1 (small add-on)**: cursor parallax (`parallaxDepth`, `general.cameraparallax*`) needs a
  running tick + cursor polling; cheap on the CPU compositor at 15–30 fps for a few layers.
- **M3.1 (large, high risk)**: real-time animation: TEXS spritesheets, timeline keyframes, basic
  effects (blend, scroll, tint, simple blur), particle subset, blend modes. Needs a GPU quad
  pipeline on D3D11. Arbitrary WE shaders and multi-pass RT effects stay out unless we write a
  shader translator (XL — frame-rust's translator only reaches 94.8% on stock shaders).
- **M3.2 (very large / separate)**: stock WE shader/effect pipeline, full particle operators,
  text layers, audio reactivity (WASAPI loopback + FFT), puppet `.mdl` + skinning, 3D models and
  lighting, SceneScript (needs an embedded JS engine such as QuickJS), MP4 textures.
- **Not feasible soon / don't promise**: pixel parity with WE; 3D/lighting scenes; SceneScript
  wallpapers; audio-visualizer scenes; web wallpapers (WebView2 + WE JS API shim, separate
  track); Live2D (Cubism Core SDK is proprietary, with its own license **[verify]** terms).

Share of real Workshop scenes that M3.0 alone would render acceptably is unknown until we test
20–30 real scenes; any percentage before that is a guess.

## 3. Proposed architecture for frame-blood
Current host (`c/win_desktop.cpp`): Blood runs CLI/playlists/config/per-monitor rotation; C++
owns `Progman`/`WorkerW` embedding, one DComp swapchain per monitor (`B8G8R8A8_UNORM`,
`FLIP_SEQUENTIAL`, premultiplied), **CPU** bilinear cover-scale into a mapped staging texture,
`stb_image`, Media Foundation video into the same BGRA path. GDI fallback (Win10 / Win11 23H2)
consumes the same BGRA buffer. Every frame today is software-produced BGRA; shaders/blending/
animation would be CPU work unless a GPU draw path is added.

| Layer | Owns |
|---|---|
| Blood (`scene.blood` or inside existing files) | CLI (`frame-blood scene <dir\|pkg>`), locating `project.json`/`scene.json`/`scene.pkg`, reading `project.json` with `std.json` (type check, defaults), playlists, calling the host via `extern service Desktop`. No binary parsing. |
| New C++ file `c/win_scene.cpp` (via existing `ffi.windows.Link.c_sources`) | PKG parse, VFS + fallback to a WE `assets` dir, TEX parse + LZ4 + BC decode, scene/model/material JSON parse, layer tree, CPU static compositor (M3.0), later D3D11 quad pipeline (M3.1). |

Existing `c/win_desktop.cpp` keeps its present path unchanged: per-monitor scene state feeds
premultiplied BGRA into the existing upload (M3.0) or renders into the backbuffer via RTV
(M3.1); pause policy (`fb_video_should_pause`) is reused. Parsing in C++ vs Blood: Blood is
pre-alpha with no binary/compression ergonomics; a small JSON parser in C++ avoids marshalling
nested dynamic JSON over FFI. `std.json` stays useful in Blood for `project.json`. FFI surface
mirrors `win_video.cpp`: `fb_win_desktop_scene_open(handle, monitor, path)` / `..._scene_close`
and, for M3.1, `..._tick` driving animation alongside video.

M3.0 data flow: Blood resolves the path → `scene_open` per monitor → C++ reads VFS, resolves
`image → model.json → material.json → .tex`, decodes textures once per scene to premultiplied
RGBA8 (BC1/2/3 via a small clean-room block decoder, LZ4 raw block via ~100 in-repo lines or
`liblz4` BSD-2-Clause) → composite layers once into an RGBA canvas (array order, composed parent
transforms, ortho cover-fit, solid fills, `alpha`/`color`/`visible`; unsupported layer kinds
warn once and are skipped, never silently mis-rendered) → premultiplied BGRA → existing
`fb_scale_into` + `fb_dcomp_present` (or GDI blit). One composite per resolution change; no
per-frame CPU cost. M3.0.1 recomposites dirty monitors on cursor move at a 30 fps cap.

M3.1 change: keep swapchain/visual, render quads straight into the backbuffer (`RTV` + alpha
blend states per `blending`, native DXGI BC1/2/3 texture formats, sRGB per flag `0x20`), vertex
shader doing layer transform + ortho projection, tiny built-in HLSL for tint/blend, upload only
per-frame uniforms/instances. CPU compositor stays for GDI fallback. Do **not** attempt WE
shader translation in M3.1: ship a whitelist of simple material shaders (`genericimage2`
default combos) and log skipped `effects[]`.

Dependencies and licensing:

- No new runtime deps beyond the existing Windows SDK/CRT if LZ4 + BC decoders are in-repo;
  optional `liblz4` (BSD-2-Clause, GPL-compatible). JSON: vendored single-header MIT parser
  (yyjson/nlohmann) or a ~150-line subset parser — decide when coding.
- **Never bundle** WE binaries, shaders, effects, previews or scene assets. Stock shaders load
  at runtime from the user's licensed WE install (same model as frame-rust/linux-wallpaperengine).
  Workshop scenes are user-provided; we only read them, never modify.
- frame-blood is GPL-3.0-only: compatible with frame-rust (GPL-3.0; dual MIT/Apache only up to
  v2.5.0) and linux-wallpaperengine (GPL-3.0), so porting with attribution is legal — still
  prefer independent implementation from format notes, never copy MIT/Apache code while dropping
  notices, and keep a third-party notices record when deps are added.
- Test fixtures must be synthetic or self-made; no WE sample art in the repo.

## 4. Milestones, effort and risk
Effort is a rough relative guess for one developer familiar with this codebase, not a schedule.

| Step | Deliverable | Effort | Risk | Notes |
|---|---|---|---|---|
| M3.0a | PKG + TEX parser in `c/win_scene.cpp`, synthetic fixtures, extract/dump debug command | S–M | Low–Med | TEXB0001–0002 variants, TEXB0004 conditions need real fixtures **[verify]** |
| M3.0b | Static scene behind desktop icons on all monitors (`frame-blood scene <path>`) | M | Med | Coordinate system, cover-fit, alpha, transform order, hidden/bound layers |
| M3.0.1 | Cursor parallax + persistent scene per monitor | S | Low | Reuses tick loop + pause policy |
| M3.1a | D3D11 quad pipeline (swapchain RTV, blend states, DXT textures, TEXS spritesheets) | M–L | Med | First GPU rendering in the project |
| M3.1b | Particles (box/sphere emitters, lifetime/size/velocity/color/alpha, sprite renderer) | L | Med–High | Visual/structural checks; RNG determinism not required |
| M3.1c | Timeline keyframes, simple effects, whitelisted stock shaders | L | High | Tempts a shader translator — resist |
| M3.2 | SceneScript (QuickJS), puppet `.mdl`, 3D/lighting, text, audio reactivity, MP4 textures | XL each | Very high | Separate go/no-go decisions |
| Later | Web wallpapers (WebView2), Live2D | XL | High | Independent tracks |

First testable deliverable (M3.0a + M3.0b):

- A checked-in test-only fixture builder writes a tiny `scene.pkg`: synthetic `scene.json`, two
  materials `.tex` (RGBA8888, and DXT1+LZ4), one solid layer; outputs are small and deterministic.
- Parser unit tests: valid round-trip; truncated header; `path_len`/offset out of bounds; LZ4
  block decode; known 4×4 BC1/BC3 texel values; TEXS0002/0003 frame table.
- Offscreen composite check at 64×36 asserting corner/center pixels for z-order, alpha,
  transform and cover-fit; negative test: unsupported layer kind is reported, not drawn.
- Native Windows smoke test: `frame-blood scene <fixture>` renders behind icons on every
  monitor, tray Quit works, existing playlist tests still pass.
- Manual validation (owner machine, not CI): 3–5 real local scenes from
  `steamapps/workshop/content/431960/<id>/`; record skipped layers/effects in a short log.

Recommendation: green-light M3.0 + M3.0.1 as a standalone "static WE scenes" feature with an
explicit "parsed / skipped" diagnostic line, and take a separate go/no-go on M3.1+ after M3.0 has
run on real fixtures. Do not start with shaders.

## 5. Sources (accessed 2026-12-26)

- frame-rust (GPL-3.0-only): https://github.com/aliumutidiz/frame-rust — `docs/formats/{pkg,tex,scene-json,particles,mdl}.md`,
  `docs/research/{scene-roadmap,shader-translation-audit,licenses,we-content-types,reference-implementations}.md`, README (~856 commits)
- Official WE docs: https://docs.wallpaperengine.io/en/scene/overview.html (`scene/first/gettingstarted.html`,
  `scene/scenescript/introduction.html`, `scene/ai-reference.md` for project.json keys, scene.json, SceneScript limits)
- WE help (packed wallpapers / project.json example): https://help.wallpaperengine.io/en/functionality/editingwallpapers.html
- RePKG (MIT): https://github.com/notscuffed/repkg · linux-wallpaperengine (GPL-3.0): https://github.com/Almamu/linux-wallpaperengine
- open-wallpaper-engine TEX notes: https://github.com/waywallen/open-wallpaper-engine (`src/Scene/Pkg/Parse/Image/TexImageParser.cppm`)
- Format notes: https://github.com/piaomiaozhishang/mpkg-convert-desktop/blob/main/docs/FORMAT_SPEC.md ,
  https://github.com/Yueosa/lianpkg/blob/main/docs/technical_details.md
- frame-blood local: `README.md`, `docs/specs/2026-12-26-frame-blood-design.md`, `c/win_desktop.cpp`, `config.blood`

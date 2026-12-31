# M3 breakdown — Wallpaper Engine compatibility

Date: 2026-12-26 · Status: plan (M3.0, M3.0.1, M3.1a, M3.1b, M3.1c done; M3.2a/b done) · Research: `docs/m3-scenes-research.md`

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

### M3.0.1 — Scene polish (DONE, 0.12.0)
- Cached `FbScene` per monitor (`fb_win_scene_open/compose/close`); cursor normalized per monitor
  (0,0 center, clamped ±0.5) -> layer offset `dx = clamp(parallax_x * 100 * cameraScale * nx, ±200)`,
  `dy = -clamp(parallax_y * 100 * cameraScale * ny, ±200)`; `cameraScale = clamp(cameraparallaxamount * cameraparallaxmouseinfluence, 0, 4)`;
  optional `cameraparallaxdelay` smoothing. Calibration constants, not WE pixel parity.
- `tick` recomposites ≤30 fps only when cursor moved; skipped while paused (auto/user); tray Pause/Resume
  toggles parallax, Quit exits. `scene --resume` via `%APPDATA%\frame-blood\scene.json`.
- Verified with fixture parallax marker (pixels change only in marker region) + `scene --resume` smoke.

### M3.1a — D3D11 quad pipeline (Windows) — DONE (0.13.0)
- `c/win_scene.cpp`: `fb_win_scene_gpu_prepare/draw/release/selftest` behind contract in `win_scene.h`; runtime-compiled HLSL VS/PS (`D3DCompile`, d3dcompiler lib), one `R8G8B8A8_UNORM` texture+SRV per decoded `Texture` (premultiplied upload), 1x1 white texture for solids, per-layer linear/point clamp sampler, dynamic vertex buffer (NDC corners computed with the same double-precision transform/parallax/cover-fit math as CPU), premultiplied blend `ONE/INV_SRC_ALPHA`, no depth/cull; `gpu_release` called from `scene_close`.
- Host (`c/win_desktop.cpp`): `FbMonitor.scene_gpu`; `fb_gpu_present_scene` gets swapchain backbuffer, creates RTV, draws, unbinds/releases, presents; prepare/draw failures log once and fall back to CPU compositor (GDI/classic always CPU).
- Selftest: headless hardware/WARP device 256x144 (and 160x100), compares readback vs CPU compose at cursor (0,0) and (0.5,-0.5): max diff 1, 0/36864 pixels >1. GPU path verified live in `scene` smoke (no "GPU unavailable" warning, fixture rendered behind icons).
- Residual: no `cameraparallaxdelay` smoothing on GPU path (instant cursor, delay=0 semantics); 8-bit UNORM blending rounding vs CPU float canvas (≤1 LSB fixture); no mipmaps; unsupported layers still skipped at open.

### M3.1b - Spritesheets + timeline animation - DONE (0.14.0)
- `c/win_scene.cpp`: `.tex` decoder reads every TEXB image (mip 0; image 0 stays the primary
  still image, images 1..n-1 -> `Texture::extra`) and parses `TEXS0001/0002/0003` after the
  images: frames `{image_id, seconds, corner(x,y), across(wx,wy), down(hx,hy)}` in image pixels,
  normalized to UV shares. Sample UV = corner + across*u + down*v. Sprite playback when the
  material pass combo `SPRITESHEET` is 1 and frames exist: each frame lasts its own seconds,
  sequence loops (rounded 1e-6 per frame, zero-duration frames skipped, frames may be turned /
  sub-rects). Without the combo the texture shows image 0 (diagnosed).
- Timelines: property bound objects `{value, animation}` on `origin` (c0,c1), `scale` (c0,c1),
  `angles` (c0 = z, radians), `color` (c0..c2), `alpha`, `brightness` (c0). Options: `fps`
  (default 30), `length` frames (default last key), `mode` loop|single|mirror, `wraploop`,
  `startpaused` (holds frame 0), top-level `relative`. Keys sorted by frame (<=1024/channel):
  Hermite slopes from `back`/`front` handles: enabled=false -> chord to neighbour; magic=true ->
  slope through both neighbours (wrapping last<->first+length in a wraploop loop); dragged ->
  clamp(5*y/(x*span), +-1e6); missing/flat -> 0. Cubic Hermite interpolation; loop = position
  mod length, mirror = triangle, single = clamp [0,length]; channels without keys keep base;
  relative adds to base. Unsupported modes (e.g. time-of-day) and extra components are
  diagnosed; animation ignored/component skipped. Parent transforms recomputed per frame in
  topological order (children follow animated parents).
- Clock/host: `fb_win_scene_set_time/get_time` (seconds), `fb_win_scene_is_animated` (1 for
  sprites or non-paused timelines). CPU compose and GPU draw evaluate the same frame state
  (`fb_build_eval`, `fb_sprite_frame_at`). GPU prepare uploads every image of a texture (SRV
  keyed by texture+image). `win_desktop.cpp`: `scene_animated`, `scene_time_ms/clock_ms`;
  `tick` advances the clock only while playing (auto-pause/tray/lock hold the frame; paused
  ticks keep clock aligned) and presents at <=30 fps while dynamic, even without cursor move.
- Fixture (`tools/make_scene_fixture.ps1`): `mover` solid with linear origin timeline (6->22 @
  10 fps, 10 frames, loop), `fade` solid with alpha timeline (1.0->0.25), `sprite-check`
  2-image TEXS0002 texture with `SPRITESHEET: 1` (red 0.5 s -> green 0.5 s). Verified: parser
  selftests (slopes incl. wrap, modes, linear/smoothstep/relative/channels, malformed refused,
  TEXS decode, sprite timing), fixture pixel checks t=0/0.6/1.0 (mover/fade/sprite colors and
  loop reset), GPU vs CPU readbacks at 4 times x 2 cursors (max diff <=1 LSB unchanged), live
  2-monitor smoke where sprite toggled red/green and mover/fade changed across captures.
- Residual: no SceneScript playback (startpaused timelines stay at frame 0); timeline keyframe
  angles are radians (matching scene.json); only 2D z rotation/scale; animated textures do not
  apply the `.tex-json` spritesheet sequences (TEXS only).

### M3.1c — Effects whitelist + particles subset — DONE (0.15.0)
- Effects (`c/win_scene.cpp`, `LayerEffect`, `fb_parse_layer_effects`): visible `effects[]` entries
  matched by stock path/material/definition-name token: `tint` (`ui_editor_properties_color` rgb
  multiplier), `opacity` (`ui_editor_properties_opacity`/`_alpha`), `brightness`
  (`ui_editor_properties_brightness`), `scroll` (`ui_editor_properties_speed` vec2 default 0.2 0.2,
  `ui_editor_properties_repeat` vec2 default 1 1 -> `uv' = uv*repeat + speed*time` after
  sprite-frame mapping, wrap sampling: GPU wrap samplers / CPU wrapped bilinear indices; makes
  the scene dynamic), `blur` (`ui_editor_properties_scale` vec2 default 1 1 -> radius
  `round(scale*8)` px capped 64; separable running-sum box blur H+V over the single layer
  rendered into a premultiplied full-canvas float scratch, then composited). Parameters read from
  every pass's `constantshadervalues` (last pass wins; project effect-definition passes as
  fallback). Hidden effects ignored silently; unsupported effects counted once per scene with
  first names (`N unsupported effect(s) skipped (first: ...)`). GPU path: tint/opacity/brightness
  in vertex color, scroll via affine UV + wrap samplers; blur scenes make `gpu_prepare` return -9
  ("scene has blur effects; using the CPU compositor") so the host falls back once to CPU.
- Particles (`LayerKind::Particle`, `ParticleSystem`): `particles/<file>.json` + `genericparticle`
  material subset. Emitters: `boxrandom` (rate, origin, distancemin/max vec3, directions,
  instantaneous burst) and `sphererandom` (distancemin/max scalar, radial speedmin/max).
  Initializers: lifetimerandom, sizerandom, alpharandom, colorrandom (0-255 rgb), velocityrandom,
  rotationrandom, angularvelocityrandom (min/max/exponent). Operators: movement (gravity,
  exponential drag), alphafade (life shares), sizechange/alphachange/colorchange (starttime/
  endtime shares). Material: one texture, optional overbright, blending translucent/additive/
  normal, TEXS frames (sequence*multiplier or randomframe, equal frame sizes). flags 0 or 1
  (world-space = ignore layer transform); children/trails/other features refused with a
  diagnostic. Deterministic 1/60 s CPU simulation stored in the scene (seeded LCG, warmup
  `starttime`, reset on backward time, >4 s jumps resync with 2 s history, maxcount capped 2000)
  advanced identically by CPU compose and GPU draw (`fb_p_advance_to`); sprite size in scene
  units through layer world matrix + parallax. CPU rasterizes premultiplied sprites; GPU appends
  particle quads to the dynamic vertex buffer with additive (ONE/ONE) or premultiplied blend,
  uploading particle texture images at prepare.
- Fixtures: `we-scene` gains `particles/dust.json` (translucent, boxrandom, movement+alphafade),
  `particles/sparks.json` (additive, sphererandom, movement+alphafade+sizechange) and `fx-gpu`
  image layer (tint+opacity+scroll on checker); new loose `tests/fixtures/we-fx` +
  `tools/make_fx_fixture.ps1` (tint+opacity exact pixels, brightness, scroll toggle, blur halo,
  hidden effect ignored, unsupported `waves` diagnostic).
- Verified: `fb_win_scene_selftest` rc=0 (effects/blur/scroll pixel checks, dust present & moving
  -72/-73, sparks present -74, we-fx -63..-71); `fb_win_scene_gpu_selftest` rc=0 (4 times x 2
  cursors with particles + effects; compare tolerance: <=1% pixels >4 LSB, <=0.1% edge pixels
  >16 LSB); live 2-monitor GPU smoke + screenshot showed dust, additive sparks and tinted/faded
  checker, no GPU fallback warning; 55 VM tests, check/lint/build OK.
- Non-goal kept: general WE shader/GLSL translator (M3.2). Not implemented: GPU blur, particle
  trails/children/oscillate/turbulence/attract, texture masks on effects, effect timelines.

### M3.2 - Deep WE compatibility (separate go/no-go per item)

- **M3.2a text layers (DONE, 0.16.0)**: object `text` + `font` + `pointsize` (scene units,
  clamped 4..512, rasterized at 4x supersampling) + `alignment` left/center/right + object
  `color` tint + optional `size`; GDI (`fb_raster_text`): black-on-white 32-bit DIB with
  grayscale antialiasing, alpha = 255 - luminance, output white RGBA texture; system font face
  or project font file via `AddFontMemResourceEx` (face = file basename); newline-separated
  lines; measured bitmap = quad logical size when `size` is absent. Layer becomes a normal
  image layer (timelines/effects/parallax/GPU texture path). Fixture `tests/fixtures/we-text`;
  live smoke screenshot verified sharp text.
- **M3.2b animated effect values (DONE, 0.16.0)**: effect constants may be bound
  `{value, animation}` timelines (same `fb_parse_timeline`/`fb_tl_eval` engine) for tint color
  c0..c2, opacity/alpha c0, brightness c0, scroll speed/repeat c0..c1, blur scale c0..c1;
  `fb_layer_look` evaluates them at the scene clock; playing effect timelines mark the scene
  dynamic. Fixture `we-fx` brightness timeline 0.5->1.0 (pixel 64->96 at t=0.5).
- **M3.2c particle instance overrides (DONE, 0.17.0)**: `instanceoverride` on a particle object
  applies factors 0..100: count (maxcount), rate (each emitter), lifetime/size/alpha (spawn
  ranges), speed (velocity + emitter speeds), colorn/color (rgb tint: colorn 0..1 preferred,
  color 0..255); id and script/animated entries skipped; unknown/out-of-range keys or empty
  lifetime refuse the layer with a diagnostic. Fixture we-scene dust uses the full override set.
- **M3.2d GPU blur (DONE, 0.18.0)**: removed the CPU-only blur refusal from
  `fb_win_scene_gpu_prepare`; D3D11 `ps_blur` box-blur shader (cbuffer dir/radius, loop
  -64..64 filtered to ±radius, clamped linear sampling at texel centres), `blend_none`,
  `cb_blur`, lazily resized full-size RGBA8 ping-pong `blur_a`/`blur_b` (RTV+SRV), extra
  composite quad per blur layer; `gpu_draw` renders layer→A, H/V passes (src A→B→A), composite
  premultiplied over main RTV. Matches CPU running-sum box blur. `we-scene` adds `fx-blur-gpu`
  (red 4x4, scale 0.5) covered by GPU-vs-CPU selftest at 4 times x 2 cursors; live D3D11
  screenshot without fallback warnings.
- **M3.2e particle oscillators (DONE, 0.19.0)**: operators oscillatesize/oscillatealpha/
  oscillateposition parsed (frequency/scale/phase ranges, mask, blend envelope), per-particle
  splitmix64 picks (ParticleOp slot = op index*8 + which), alpha/size swing `lo+(hi-lo)*
  (0.5+0.5*sin(2pi f u+phase))` blended from 1, position displacement `mask*reach*(offs(u)-
  offs(0))` in ParticleLook.dx/dy applied in CPU and GPU particle paths. Selftest closed-form
  checks + fixtures dust (size+position) / sparks (alpha); GPU-vs-CPU selftest green.
- **M3.2f turbulence + controlpointattract (DONE, 0.20.0)**: gradient noise
  (fb_noise3/fb_noise_field, lattice hash, 12 edge gradients, quintic ease), root
  `controlpoint[]` (8 slots, offset, flag bit 0/locktopointer, unknown bits), initializer
  `turbulentvelocityrandom` (forward rotated by offset+scale*pi*noise at birth clock),
  operators `turbulence` (per-step velocity push from noise field, per-particle hash picks
  phase/speed, mask, blend) and `controlpointattract` (toward control+origin, scale/dt/dist
  inside threshold, blend). fb_p_step applies operators in order with sim_clock; systems
  without movement keep fallback integration. Fixture we-scene `swirl` (region checks -82/-83);
  unit checks noise (-84), attract (-85), turbulence (-86), turbulent spawn (-87).
- **M3.2g spritetrail renderer (DONE, 0.21.0)**: single `spritetrail` renderer
  (length/minlength/maxlength), ParticleLook.len, rot along velocity (atan2(-vx,vy)),
  stretch clamp(speed*length, min*size, max*size); CPU/GPU anisotropic particle quads
  (half_w/half_h, v over len). Fixture sparks now trail; unit checks -88/-89; GPU compare OK.
- **M3.2h SceneScript subset for bound properties (DONE, 0.22.0)**: tokenizer + update() body
  extraction; interpreter (values num/str/bool/undef/array/builtin; operators; assignments;
  ++/--; let/const/var; if/else; while; for; return/break/continue; arrays/indexing; Math,
  engine.runtime/frametime, WEMath, Number/parseFloat/parseInt/isNaN; scriptproperties vars;
  step limit). Scripts compiled per property at open (diag on failure), evaluated after
  timelines in fb_build_eval for origin/scale/angles/color/alpha/brightness/visible; visible
  false skips layer (children follow); scripts mark scene animated+dynamic. Fixture we-script
  (-90..-93) and we-scene script-dot (GPU compare).
- **M3.2i ropetrail renderer (DONE, 0.23.0)**: renderer_kind 2 (`ropetrail`, length 0..60 s
  default 1); per-particle history (32 samples, spawn + interval max(1/60, length/31) after
  each step), rendered as ribbon of stretched quads along segments within the trail window
  in both CPU raster_particles and GPU (emit_quad, 32 quads capacity per particle); fixture
  we-scene `comet` + checks -95/-96, unit history check -97; GPU-vs-CPU selftest green.
- **M3.2j SceneScript effect constants + particle overrides (DONE, 0.24.0)**: effect pass
  constants may bind scripts (tint/opacity/brightness/scroll speed/repeat/blur scale),
  evaluated in fb_layer_look after timelines; particle instanceoverride values may be
  scripted (base ov_* stored, sc_ov_* compiled, fb_p_eval_ov per spawn/step applies
  count/rate/lifetime/size/alpha/speed/colorn); fixtures we-fx fx-script (brightness 128->159)
  and we-scene comet size script; unit checks -99/-100; GPU compare green.
- **M3.2k particle child systems (DONE, 0.25.0)**: children[] static/eventspawn/eventdeath/
  eventfollow (origin/scale/angles, maxcount, recursive depth<=2); static render in transformed
  frames, event children suppress own emitters and receive bursts/follow emission from parent
  (death/spawn events, follow accumulator over alive parents); family reset/step/advance and
  recursive CPU/GPU rendering + texture/VB budget. Fixtures we-kids (-101..-105) and swirl
  static child (GPU compare). GPU-vs-CPU selftest green.
- **M3.2l SceneScript context userProperties/thisLayer/thisScene (DONE, 0.26.0)**:
  project.json general.properties defaults -> scene user_props; ScriptCtx {user, layer, scene} passed
  to layer scripts, effect scripts and particle override scripts; scriptproperties {user:key}
  binding; builtins engine.userProperties/userProperties/thisLayer/thisScene; fixtures we-props
  (-106..-112) and we-scene script-prop (GPU compare). GPU-vs-CPU selftest green.
- **M3.2m audio reactivity WASAPI loopback + FFT (DONE, 0.27.0)**: 1024-pt radix-2 FFT,
  Hann windows, bass/mid/treble/level bands with rise/decay; WASAPI loopback capture
  thread (default render endpoint, float32/PCM16); audio.foo/engine.audio.foo in scripts;
  audio_feed/audio_get for deterministic tests; host starts capture for scenes. Fixture
  we-audio (-113..-120); we-scene script-prop uses audio.level in GPU-vs-CPU selftest.
- **M3.2n puppet .mdl warp meshes (DONE, 0.28.0)**: MDLV/ MDLS parser, default-pose bone
  skinning (4 weights, hierarchy), LayerKind::Puppet, CPU triangle raster + GPU per-triangle
  quad emission, fixtures we-puppet (-121..-124) and we-scene twist.mdl (GPU compare). MDLA
  animation/attachments/channelmap submeshes not applied yet.
- **M3.2o puppet MDLA animations + MDAT attachments (DONE, 0.29.0)**: MDAT/MDLA parsing,
  animationlayers (loop/mirror/single, override/additive blending, rate/blend timelines),
  per-frame pose eval shared by CPU raster + GPU draw, attached child layers follow bone
  world transforms at rest and while animated. Fixtures we-puppet (-125..-128) and we-scene
  animated puppet + puppet-tip (GPU compare). No SceneScript animation control yet.
- **M3.2p SceneScript animation-layer control (DONE, 0.30.0)**: thisLayer.getAnimationLayer(i)
  play/pause/stop/setFrame/getFrame/isPlaying + rate/blend/visible get/set + frameCount/fps/
  duration/name; JS member assignment + fixed if/else skipping; FbScene::anim_runtime state
  used by pose eval CPU/GPU; fixtures we-anim (-129..-137) and we-scene scripted puppet
  (GPU compare). No state machines / blend parameters / callback events yet.
- **M3.2q animation-layer fades + rate/blend timelines (DONE, 0.31.0)**: blendin/blendout/
  blendtime fields, effective weight = blend * fade_in * fade_out (single-mode fadeout),
  fade clock per runtime (stateless t, controlled accumulated playback), rate/blend
  timelines evaluated per frame. Fixtures we-fade (-138..-144) and we-scene scripted
  puppet fade+timeline (GPU compare).
- **M3.2r channelmap submesh overlay (DONE, 0.32.0)**: MDLV kind-2 submeshes parsed
  (blend_channel_count, material, rigid/weighted skinning, UV4 overlay UVs), channel textures
  loaded, MDLA extra tracks drive per-channel weight (layer/fade blending), CPU/GPU overlay
  compositing; fixtures we-channel (-145..-149) and we-scene twist.mdl overlay (GPU compare).
- **M3.2s state machines + blend parameters (DONE, 0.33.0)**: clean-room model JSON
  statemachines (states/targets/transitions/blendparameters/blendanimations), 1D blend
  animations, transition crossfades, completion transitions, SceneScript requestTarget/
  getState/getTarget/getAvailableTargetRequests/set/get/resetBlendParameter, .length.
  Fixtures we-sm (-150..-157) and we-scene twist statemachine (GPU compare).
- **M3.2t native color effects (DONE, 0.34.0)**: hue/saturation/contrast/colorize whitelist
  entries, affine 3x4 color transform composed in effect order, timelines/scripts for their
  parameters, CPU (solid/image/particles/puppets) + GPU cbuffer b1 application; fixtures
  we-color (-158..-167) and we-scene fx-color chain (GPU compare).
- **M3.2u more native effects Invert/Vibrance/Levels (DONE, 0.35.0)**: invert/levels affine
  matrices, vibrance post-matrix scalar (CPU + GPU cpad.x), timelines/scripts for invert and
  vibrance; fixture we-fx2 (-168..-174); we-scene fx-color chain extended (GPU compare).
- **M3.2v Sepia/Temperature/Posterize/Threshold (DONE, 0.36.0)**: sepia/temperature affine
  matrices; ColorPost posterize/threshold stages in CPU and GPU cpad.y/z/w; fixture we-fx3
  (-175..-180); we-scene fx-color chain extended (GPU compare).
- **M3.2w Directional Blur (DONE, 0.37.0)**: angle/length params, single directional
  blur pass (CPU bilinear taps + GPU ps_blur dir vector), reuse of blur ping-pong/composite
  pipeline; fixture we-blur2 (-181..-185) and we-scene fx-dirblur (GPU compare).
- **M3.2x Glow (DONE, 0.38.0)**: blur + additive composite + sharp layer on top via existing
  ping-pong targets CPU/GPU (scale/intensity params); fixture we-glow (-186..-189) and
  we-scene fx-glow (GPU compare).
- **M3.2y Bloom with bright-pass (DONE, 0.39.0)**: bloom token/params (threshold, scale,
  intensity), ColorPost bright_pass stage (CPU + GPU cpad.w mode 2), blur + additive halo +
  sharp layer; fixture we-bloom (-190..-194) and we-scene fx-bloom (GPU compare); we-fx
  unsupported diagnostic now uses `waves`.
- **M3.2z Pixelate (DONE, 0.40.0)**: block-centre snapping pass on the blur targets
  (scale params → block px), CPU fb_pixelate + GPU ps_pixelate/cb_blur; fixture we-pixel
  (-195..-198) and we-scene fx-pixel (GPU compare).
- **M3.3a Chromatic Aberration (DONE, 0.41.0)**: radial R/B channel split pass on the blur
  targets (strength param), bilinear clamp sampling CPU fb_chroma + GPU ps_chroma; fixture
  we-chroma (-199..-202) and we-scene fx-chroma (GPU compare).
- **M3.3b SceneScript cursor input (DONE, 0.42.0)**: `input` global
  (`cursorScreenPosition`, `cursorWorldPosition`, `cursorLeftDown`), `engine.screenResolution`,
  vec-like array `value.x/.y/.z/.w` reads/writes; `fb_scene_set_view` maps screen cursor to
  world in compose + GPU draw; host feeds cursor/left button via `fb_win_scene_set_input`;
  fixture we-input (-203..-208) + GPU-vs-CPU compare on we-input.
- **M3.3c SceneScript lifecycle events + module state (DONE, 0.43.0)**: multi-function scripts
  (top-level + update/init/applyUserProperties), persistent ScriptRuntime globals, locals per
  call, event argument object with hasOwnProperty, console.log no-op; fixture we-events
  (-209..-212) and we-input events layer in GPU-vs-CPU compare.
- **M3.3d SceneScript timers + cursor events (DONE, 0.44.0)**: arrow/function-expression
  closures, engine.setTimeout/setInterval on the scene clock with cancel handles;
  cursorDown/cursorUp/cursorClick with hit-testing, topmost layer selection, press capture
  and cursorEvent worldPosition/localPosition; fixtures we-timer (-213..-219) and we-cursor
  (-220..-226); we-input cursorClick move in GPU-vs-CPU selftest.
- **M3.3e cursor hover + drag events (DONE, 0.45.0)**: cursorEnter/cursorLeave/cursorMove with
  hover tracking, drag capture (move only to pressed layer while held), enter/move ordering;
  fixture we-cursor (-227..-234) and we-input hover layer in GPU-vs-CPU compare.
- **M3.3f shared + localStorage (DONE, 0.46.0)**: scene-wide `shared` object + persisted
  `localStorage` (get/set/delete/clear, screen/global locations, 100 KB limit, per-project JSON
  file); fixture we-storage (-235..-239) incl. reopen persistence; shared write/read in we-input
  GPU-vs-CPU compare.
- **M3.3g ES module imports WEMath/WEColor/WEVector (DONE, 0.47.0)**: import * as alias
  from built-in modules, module functions/constants, export let top-level; fixture we-modules
  (-240..-244); WEMath import in we-input hover GPU-vs-CPU compare.
- **M3.4a custom shader subset (DONE, 0.48.0)**: clean-room GLSL-subset parser -> HLSL
  emitter (D3DCompile pixel shader, cbuffer uniforms, texture2D) + CPU reference evaluator
  for project-local effect `passes[].shader`; fixture we-glslfx (-245..-248) and GPU-vs-CPU
  compare (-49..-53).
- **M3.4b animated shader uniforms (DONE, 0.49.0)**: timeline + SceneScript bindings on
  custom shader uniforms (evaluated per frame in LayerLook, CPU+GPU upload, dynamic scene
  flag); fixture we-shaderanim (-249..-252) and GPU-vs-CPU animated compare (-54..-58).
- **M3.4c multi-pass + multi-texture shader chains (DONE, 0.50.0)**: passes chained
  (pass N reads pass N-1 output), up to 4 sampler2D uniforms with extra textures from
  passes[].textures; fixture we-shaderchain (-253..-255) and GPU-vs-CPU compare (-59..-63).
- **M3.3h SceneScript objects + Vec2/3/4 (DONE, 0.51.0)**: object literals, member
  read/write/compound, new Vec2/Vec3/Vec4 and call forms, object return conversion,
  Vec/object args for WEColor/WEVector; fixture we-objects (-256..-260) and hover script in
  we-input GPU compare.
- **M3.4d MP4 video textures (DONE, 0.52.0)**: `.mp4` material textures decoded via
  win_video.cpp (Media Foundation), scene-clock frame selection + loop wrap, CPU RGBA
  sampling + GPU UpdateSubresource per frame; fixture we-video (-261..-266) and GPU compare
  (-64..-68).
- **M3.3i engine.animate (DONE, 0.53.0)**: per-layer tweens for alpha/brightness/origin/
  scale/color with from/to, seconds/ms, delay, easing constants, onComplete/onCancelled
  callbacks and stop handle; fixture we-animate (-267..-272) and GPU compare (-69..-73).
- **M3.3j ES library: array/string methods + JSON (DONE, 0.54.0)**: array method calls
  (push/pop/shift/reverse/indexOf/join/slice/map/filter/forEach), string methods
  (split/case/trim/substring/substr/slice/charAt/indexOf/replace/startsWith/endsWith),
  JSON.stringify/parse with nested objects; fixture we-es (-273..-276) + GPU compare (-74..-78).
- **M3.4e shader loops + local arrays + casts (DONE, 0.55.0)**: for loops (init/cond/step),
  local float/vecN arrays with indexed read/write, float()/int() casts; HLSL emitter + CPU
  reference; fixture we-shaderloop (-277..-280) and GPU compare (-79..-83).
- **M3.4f shader control flow (DONE, 0.56.0)**: while loops, break/continue, discard
  (cleared pass targets + CPU zero output), gl_FragCoord; fixture we-shaderflow
  (-281..-284) and GPU compare (-84..-88).
- **M3.4g uniform arrays + math builtins (DONE, 0.57.0)**: constant uniform arrays from
  JSON arrays + extra math builtins (atan2/mod/normalize/distance/reflect/exp/log/...);
  fixture we-shaderlib (-285..-287) and GPU compare (-89..-93).
- **M3.4h mat2 matrix type (DONE, 0.58.0)**: mat2 constructors (column-major), mat*mat,
  mat*vec, vec*mat, unary minus, m[i] column access via fb_col; fixture we-shadermat
  (-288..-290) and GPU compare (-94..-98).
- **M3.4i mat3/mat4 + matrix uniforms (DONE, 0.59.0)**: matN constructors (1 scalar
  diagonal, N columns, N*N column-major scalars), mat*mat/mat*vec/vec*mat, m[i] columns;
  uniform mat2/3/4 loaded from column-major JSON arrays into N cbuffer row slots; fixture
  we-shaderxform (-291..-293) and GPU compare (-99..-102).
- **M3.4j user-defined shader functions (DONE, 0.60.0)**: typed helpers with parameters,
  nested calls, loops/matrices/uniforms inside; HLSL fb_fn_* at global scope; CPU call
  frames; fixture we-shaderfunc (-294..-296) and GPU compare (-103..-106).
- **M3.4k shader #define macros + file-scope const (DONE, 0.61.0)**: object-like
  #define/#undef preprocessing, const globals -> HLSL static const + CPU once-per-pass eval;
  fixture we-shaderglobal (-297..-299) and GPU compare (-107..-110).
- **M3.4l vertex-stage shaders (DONE, 0.62.0)**: pass `vertexshader` (.vert/.glsl) ->
  attribute/gl_Position/varying, vs_4_0 compile, VS cbuffer b0, CPU affine quad reference;
  fixture we-shadervert (-300..-302) and GPU compare (-111..-114).
- **M3.4m preprocessor conditionals + function-like macros (DONE, 0.63.0)**: #if/#ifdef/#ifndef/
  #elif/#else/#endif, defined()/integer const-expr evaluator, #define F(x) macros, line continuation;
  fixture we-shadercond (-303..-305) and GPU compare (-115..-117).
- **M3.4n struct declarations (DONE, 0.64.0)**: struct declarations, nested fields,
  constructors, member reads/assignments, struct-typed locals/params/returns; fixture
  we-shaderstruct (-306..-308) and GPU compare (-118..-121).
- **M3.3k SceneScript user modules + scene-global scripts (DONE, 0.65.0)**: project JS
  modules (import/export, private helpers, nested imports), named helper functions bound as
  closures, scene.json top-level "scripts" running before layers with shared state; fixture
  we-scriptmod (-309..-311) and GPU compare (-122..-125).
- **M3.5a 3D model layers (DONE, 0.66.0)**: "model" objects with OBJ mesh, texture, TRS,
  perspective projection, flat directional lighting and painter-sorted blending on CPU+GPU;
  fixture we-model3d (-312..-314) and GPU compare (-126..-129).
- **M3.5b 3D multi-part + vn smooth normals + material JSON (DONE, 0.67.0)**: part arrays with
  per-part TRS/material/texture; vn per-vertex shading, GPU per-texture-run draw items;
  fixture we-model3d2 (-315..-317) and GPU compare (-130..-133).
- **M3.6 BloodHeroUI control panel (DONE, 0.68.0)**: `frame-blood ui` spawns the separate
  `frame-blood-ui` executable (workspace member `uiapp/`, BloodHeroUI v0.1.4 on pkg/ui):
  library scan/search, path open, Apply/Play, toasts, appearance + autostart settings;
  pure helpers in library.blood (VM-tested). UI deps stay out of the root package so VM
  tests keep passing (62/62).
- **M3.7 real Workshop corpus compat (DONE, 0.69.0)**: embedded FreeImage JPEG/PNG textures
  via WIC, solid+image precedence, stock WE assets fallback (FRAME_BLOOD_WE_ASSETS override),
  project.json "file" package resolution; corpus probe 378/378 scenes open+compose; fixture
  we-embeddedtex (-318..-320) and GPU compare (-134..-137).
- **M3.8 particle flags + _rt_FullFrameBuffer snapshot (DONE, 0.70.0)**: particle root flags
  bits >=2 ignored (bit0 worldspace only); exact-texture snapshot layers capture the accumulated
  framebuffer and redraw it tinted/clipped on CPU+GPU; fixtures we-pflags (-321..-322,
  GPU -138..-141) and we-rtcompose (-323..-325, GPU -142..-145).
- **M3.9 stock `pulse` effect (DONE, 0.71.0)**: EffectKind::Pulse + parameter/combo parsing;
  per-frame factor k from sin/smoothstep(bounds)/amount/power; tintlow/tinthigh blend (modes
  5/7/9/2/10 + lerp) and optional alpha on CPU (ColorPost) and GPU (cb_color prow rows, 112 B);
  fixture we-pulse (-326..-328, GPU -146..-149).
- **M3.10 stock `waterwaves` effect (DONE, 0.72.0)**: EffectKind::WaterWaves + parsing
  (strength/speed/scale/exponent/direction, lowercase/capitalized/ui_ keys); signed sine UV
  displacement along rotate((0,1), direction) with strength^2 amplitude on CPU raster_layer
  (after scroll, before sampling) and GPU default PS (cb_color wrow0/wrow1 rows, 144 B);
  fixture we-waterwaves (-329..-331, GPU -150..-153); perspective/dualwaves/mask/timeoffset ignored.
- **M3.11 stock `shake` effect (DONE, 0.73.0)**: EffectKind::Shake + parsing (strength/speed/
  friction/bounds, DIRECTION/AUDIOPROCESSING combos, audio constants, flow-mask texture
  passes[].textures[1]); stock time/friction/bounds/direction offset * strength^2 applied along
  per-pixel flow mask RG on CPU (fb_texel_raw) and GPU (aux SRV t1/s1 + srow0 cb row, 160 B);
  audio path approximated from 4-band audio; fixture we-shake (-332..-335, GPU -154..-157);
  corpus 309/309 open+compose, unsupported-effect scenes 221 (was 247).
- **M3.12 stock `filmgrain` effect (DONE, 0.74.0)**: EffectKind::FilmGrain + parsing
  (strength/exponent(power)/scale, BLENDMODE/GREYSCALE combos, noise texture passes[].textures[1]
  default util/noise); two scrolling noise samples (.gbr second), greyscale (0.11/0.59/0.3),
  saturate(n1*n2)^exponent then ApplyBlending subset on straight RGB: CPU in fb_xf_apply_d with
  layer uv, GPU aux2 SRV t2/s2 + grow0/grow1 cb rows (192 B) + fb_ab/fb_sl helpers; fixture
  we-filmgrain (-336..-339, GPU -158..-161); corpus unsupported-effect scenes 219.
- **M3.13 stock `foliagesway` effect (DONE, 0.75.0)**: EffectKind::FoliageSway + parsing
  (strength/speeduv/power/phase/ratio/scale/scrolldirection, noise texture passes[].textures[2]);
  UV-mode sway: rotated aspect axes, noise.g phase, 4 sine + 4 cosine harmonics pow(|x|,p)*sign
  summed * strength^2*0.005: CPU raster_layer stage, GPU aux3 SRV t3/s3 + frow0..2 rows
  (240 B); fixture we-foliage (-340..-342, GPU -162..-165); corpus unsupported-effect 212.
- **M3.14 stock `waterripple` effect (DONE, 0.76.0)**: EffectKind::WaterRipple + parsing
  (ripplestrength/animationspeed/ripple_scale/scrollspeed/scrolldirection/ratio) + normal/mask
  texture resolution by name from textures[1..2]; two scrolling normal samples -> normalized
  xy offset * strength^2 * mask: CPU raster_layer stage, GPU aux4/aux5 SRV t4/t5 + rrow0..2
  rows (288 B); fixture we-ripple (-343..-346, GPU -166..-169); corpus unsupported-effect 195.
- **M3.15 stock `waterflow` effect (DONE, 0.77.0)**: EffectKind::WaterFlow + parsing
  (strength/phasescale/speed/feather; flow mask textures[1], phase map textures[2]); cycles +
  feather blend factors + phase smoothstep: five layer taps (4 flow offsets + base) on CPU
  (sample_ltex) and GPU (aux6/aux7 SRV t6/t7 + wflow0..2 rows, 336 B); fixture we-waterflow
  (-347..-350, GPU -170..-173); corpus unsupported-effect scenes 180.
- **M3.16 stock `spin` effect (DONE, 0.78.0)**: EffectKind::Spin + parsing
  (speed/center/ratio/angle/phase/size/feather; REPEAT/ELLIPTICAL combos, opacity mask
  textures[1]); rotate-about-center vertex UV with elliptical axis/ratio, smoothstep radius
  mask + mask.r blend on CPU (raster_layer) and GPU (aux8 SRV t8/s8 + spin0..2 rows, 384 B);
  fixture we-spin (-351..-354, GPU -174..-177); corpus unsupported-effect scenes 173.
- **M3.17 particle `angularmovement` operator (DONE, 0.79.0)**: ParticleOp::AngularMovement +
  parsing (force vec3 default 0 0 0, drag 0..100 default 0; id ignored); scalar 2D spin torque =
  force.z; closed-form angle in fb_p_look (omega = (w0 - a/k)e^(-kt) + a/k, angle = rot + (w0 -
  a/k)(1 - e^(-kt))/k + (a/k)t; drag 0 -> rot + w0 t + 0.5 a t^2; no-op path unchanged); particle
  layers mark scene animated/dynamic for live stepping; fixture we-angmov (-355..-357, GPU
  -178..-181); corpus 309/309, angularmovement unsupported 204 -> 0, unsupported-effect scenes 174.
- **M3.18 stock `godrays` effect (DONE, 0.80.0)**: EffectKind::GodRays + parsing
  (threshold/noiseamount/noisesmoothness/noisespeed/noisescale/raylength/rayintensity/color/
  center/direction/blurscale; NOISE, MASK, CASTER, SAMPLES, KERNEL, BLENDMODE, COPYBG combos;
  mask/noise textures only from passes[0]); half-res RGBA8 pass chain (downsample+threshold+
  noise smoothstep, cast radial/directional 30/50 taps, gaussian blur13a/7a/3a H/V, combine with
  ApplyBlending + optional COPYBG) emulated on CPU (RaysLook vector, fb_rays_eval + down/cast/
  blur/combine/chain, per-pass 8-bit clamp/round, rt_snapshot + multi-effect chains) and GPU
  (rays_a/b half targets, 4 PS shaders, cb_rays 176 B, DrawItem.rays, prepare quad count/aux,
  snapshot/chain draw path); fb_apply_blending/fb_ab add blend modes 21/22/25; fixture
  we-godrays (-358..-361, GPU -182..-185); corpus 309/309, unsupported-effect scenes 174 -> 153.
- **M3.19 stock `shine` effect (DONE, 0.81.0)**: EffectKind::Shine + shared godrays parse
  block with shine defaults (length 0.1, direction 0, speed -1..1, SAMPLES default 1 = 4/8/15/30/50
  taps, EDGES 2..5 default 4, KERNEL default 0 13x13; 2/3/4/5 edge layouts from shine_cast.vert,
  direction y scaled by halfW/halfH, base rotate((0,0.5), t*speed)); pass 0 shine multiply alpha
  mode vs godrays smoothstep; fb_rays_eval precomputes float dirs into cb_rays r6..r8 (+r1.w alpha
  mode), CPU fb_rays_cast_cpu sums per-edge gathers, GPU kFbGpuShineCastPS/ps_shine_cast dispatched
  in the shared draw path; fx_playing when |speed| > 0; fixture we-shine (-362..-365, GPU
  -186..-189); corpus 309/309, unsupported-effect scenes 153 -> 128.
- **M3.20 stock `clouds` effect (DONE, 0.82.0)**: EffectKind::Clouds (32) + parsing (alpha,
  threshold, feather, smoothness (mip LOD, ignored), colorstart/colorend, speed vec2/vec4, scale vec4,
  point0..3; SHADING default 7, BLENDMODE, WRITEALPHA, MASK, PERSPECTIVE combos; cloud noise
  textures[1] default util/clouds_256, mask textures[2]); PERSPECTIVE=0 vertex UV warp + PERSPECTIVE=1
  squareToQuad inverse homography; two wrap-linear noise taps -> smoothstep(threshold, threshold+feather,
  cloud0*cloud1) -> alpha/mask -> mix(color2, color1, blend0) (* raw when SHADING != 0) ->
  ApplyBlending(BLENDMODE) on straight RGB -> WRITEALPHA alpha=blend; shared fb_apply_blending/fb_ab
  gain modes 3/8/14/17; CPU fb_cloud_apply in fb_xf_apply_d + fb_xf_premul WRITEALPHA; GPU aux t9/t10
  (cloud noise/mask), crow0..crow9 cbuffer 544 B, same PS block; fx_playing when speed != 0; fixture
  we-clouds (-366..-369, GPU -190..-193); corpus 309/309, unsupported-effect scenes 128 -> 118.
- **M3.21 stock `vhs` effect (DONE, 0.83.0)**: EffectKind::Vhs (33) + parsing (strength, scale,
  chromatic, artifacts, distortionstrength/speed/width, tracking; BLENDMODE default 12, GREYSCALE,
  INVERTARTIFACTS default 1; noise textures[1] default util/noise, mask textures[2] enables MASK);
  vhs.vert/frag: frac-time noise UVs + VHS-noise UVs, chromatic glitch G/B taps + glint offsets,
  distortion band, artifact threshold taps, tracking line offset, xOffset; mask-scaled orig sample +
  glitch stages, noise product (optional greyscale) -> ApplyBlending(0.1) + linear-dodge opacity,
  artifact invert/add, final mix(orig, albedo, strength*mask). CPU raster_layer after spin
  (sample_ltex multi-tap); GPU aux11 noise/aux12 mask (t11/t12 s11/s12), vhs0..3 cbuffer 608 B, PS
  block after spin; fb_apply_blending3/fb_ab add 29/30 (luminosity/tint); fx_playing when strength
  or tracking > 0; old previewvhs ignored. Fixtures tools/make_vhs_fixture.ps1/we-vhs (-370..-373,
  GPU -194..-197); corpus 309/309, unsupported-effect scenes 118 -> 105.
- **M3.22 stock `iris` effect (DONE, 0.84.0)**: EffectKind::Iris (34) + parsing (scale vec2
  scalar-broadcast clamp 0.01..10, speed default 1, rough/smoothness default 0.2 clamp 0.01..1,
  noiseamount default 0.5 clamp 0.01..2, phase default 0 free, color/eye vec3 default 1 1 1;
  BACKGROUND default 0, MASK default 0 also enabled when mask texture bound at textures[1]).
  iris.vert: time=t*speed+phase, lowDt=floor(time), motion2=sin(1.9*(lowDt+(0,1))),
  motion4=sin(2.5*(lowDt+(0,0,1,1))+(1,2,1,2)), moveStart=motion2.xx+motion4.xy,
  moveEnd=motion2.yy+motion4.zw, da=mix(moveStart,moveEnd,smoothstep(1-rough,1,cos(frac(time)*pi)*-.5+.5)),
  da.x+=sin(time)*noiseamount, da.y+=cos(time)*noiseamount, da*=scale*.001. iris.frag:
  mask=MASK?mask_tex(uv).r:1, iris=layer(uv+da*mask); if MASK&&BACKGROUND irisMask=mask_tex(uv+da*mask).r,
  iris.rgb=mix(eyeColor,iris.rgb,irisMask) (premultiplied mix(eye*alpha,rgb,irisMask)); output=iris.
  CPU fb_layer_look computes da into ColorPost iris_*; raster_layer before sample_ltex shifts
  su/sv by da*mask (fb_texel_raw wrap mask at uv) and after base sample mixes eye on BACKGROUND;
  fx_playing when |speed|>0. GPU aux13_srv mask (t13/s13 wrap-linear white fallback), upload_aux,
  irow0=(on,dx,dy,mask_on), irow1=(background,eye.rgb), cbuffer 640 B, PS block before/after fbase
  sample. Mask UV resolution scaling ignored (quad uv sampled). Fixtures
  tools/make_iris_fixture.ps1/we-iris (-374..-377, GPU -198..-201); corpus 309/309,
  unsupported-effect scenes 105 -> 97.
- **M3.23 stock `perspective` effect (DONE, 0.85.0)**: EffectKind::Perspective (35) + token
  "perspective"; parse point0..3 vec2 (defaults 0 0/1 0/1 1/0 1; lowercase/PointN/ui_editor_properties_pointN)
  + combo REPEAT default 0. Legacy preview-shader MODE/Top/Bottom/Left/Right ignored (stock
  perspective.vert/frag only use point0..3 + REPEAT; identity -> no-op). perspective.vert:
  xform=inverse(squareToQuad(p0..p3)) (fb_cloud_inv_quad reuse), v=(uv,1)*xform row-vector.
  perspective.frag: texCoord=v.xy/v.z, mask=step(0,v.z); REPEAT frac(texCoord) else mask *=
  step(abs(texCoord.x-.5),.5)*step(abs(texCoord.y-.5),.5); out=layer(texCoord)*mask (premul rgb+a).
  CPU ColorPost persp_on/persp_repeat/persp_inv[9] from fb_layer_look; raster_layer before iris
  recomputes quad (u,v) homography, replaces su/sv (frame mapped, scroll affine if present), mask
  multiplies sample after sample_ltex. GPU pxrow0=(m00,m01,m02,on), pxrow1=(m10,m11,m12,repeat),
  pxrow2=(m20,m21,m22,0), cbuffer 688 B, PS block before iris replaces wwuv + fbase*=pmask after
  sample. Static (no fx_playing). Fixtures tools/make_perspective_fixture.ps1/we-perspective
  (-378..-381, GPU -202..-205); corpus 309/309, unsupported-effect scenes 97 -> 94.
- **M3.24 stock `colorkey` effect (DONE, 0.86.0)**: EffectKind::ColorKey (36) + token
  "colorkey"; parse alpha/ui_editor_properties_write_alpha/ui_editor_properties_alpha default 0 (0..1),
  fuzziness/ui_editor_properties_fuzziness default 0 (0..3), tolerance/ui_editor_properties_tolerance
  default 0.1 (0..3), color/ui_editor_properties_color vec3 default 1 1 1; combos INVERT, FLATTEN
  default 0. colorkey.frag: delta=dot(abs(keyColor-straight rgb),1), blend=smoothstep(.001,.002+fuzz,
  delta-tol), inverted when INVERT, alpha*=mix(keyAlpha,1,blend), FLATTEN rgb*=alpha. ColorPost
  ckey_on/key_color[3]/key_alpha/key_fuzz/key_tol/ckey_invert/ckey_flatten from fb_layer_look; CPU
  fb_xf_premul (alpha now by reference) after straight-RGB stages, flatten scales premult rgb by new
  alpha. GPU ckrow0=(on,keyAlpha,fuzz,tol), ckrow1=(key.rgb,invert), ckrow2=(flatten,0,0,0),
  cbuffer 736 B, PS block after clouds before final premultiply; static (no fx_playing). Fixtures
  tools/make_colorkey_fixture.ps1/we-colorkey (-382..-385, GPU -206..-209); corpus 309/309,
  unsupported-effect scenes 94 -> 93 (colorkey gone).
- **M3.25 stock `fisheye` effect (DONE, 0.87.0)**: EffectKind::Fisheye (37) + token "fisheye";
  parse size/ui_editor_properties_size default 1 (0.01..1), distortion/scale/ui_editor_properties_distortion
  default 1 (0..2.5), center/ui_editor_properties_center vec2 default 0.5 0.5; combo BACKGROUND default 1
  (0 masks outside lens circle to alpha 0). fisheye.frag: aperture 178deg, maxFactor=sin(aperture/2),
  xy=(uv-center)*2/size, d=length(xy); if d<2-maxFactor d=length(xy*maxFactor), z=sqrt(1-d*d),
  r=atan2(d,z)/pi, phi=atan2(xy.y,xy.x), lens=center+r*(cos,sin)*size else lens=uv (+alpha=0 if
  BACKGROUND==0); sample uv=mix(uv,lens,distortion), sample*=alpha. ColorPost
  fish_on/fish_bg/fish_size/fish_distortion/fish_center[2] from fb_layer_look; raster_layer after
  perspective before iris evaluates quad (u,v), maps mixed UV through sprite/scroll affine, masks
  premultiplied sample_ltex. GPU fsrow0=(on,size,distortion,background), fsrow1=(center.x,center.y,0,0),
  cbuffer 768 B, PS block before iris replaces wwuv, fbase*=pmask*fmask after sample; static (no
  fx_playing), no aux textures. Fixtures tools/make_fisheye_fixture.ps1/we-fisheye (-386..-389, GPU
  -210..-213); corpus 309/309, unsupported-effect scenes 93 -> 89 (fisheye gone).
- **M3.26 stock `reflection` effect (DONE, 0.88.0)**: EffectKind::Reflection (38) + token
  "reflection"; parse alpha/ui_editor_properties_alpha/Additive default 1 (0..1), offset/
  ui_editor_properties_offset/reflectionoffset default 0 (-1..1), direction/ui_editor_properties_direction/
  reflectiondirection radians default 0 (0..6.28), point0..3 vec2 default 0 0/1 0/1 1/0 1; combos MASK
  (also on when textures[1] is a mask texture), BLENDMODE default 9, PERSPECTIVE default 0 (homography via
  fb_cloud_inv_quad). reflection.vert/frag: PERSPECTIVE=0 delta=uv-0.5; delta.y=-(delta.y+offset);
  rotate(delta,direction); reflectedCoord=0.5+delta; PERSPECTIVE=1 p=(uv,1)*xform, rc=(p.x/p.z,
  1-p.y/p.z), mask*=step(|x-.5|,.5)*step(|y-.5|,.5); mask=MASK?mask_tex(uv).r:1; albedo=layer(uv),
  reflected=layer(rc); straight rgb ApplyBlending(BLENDMODE,a,b,mask*alpha), out_a=min(1,a.a+b.a*mask*alpha),
  premultiplied out*out_a. ColorPost refl_on/refl_mask_on/refl_perspective/refl_blend/refl_alpha/
  refl_offset/refl_direction/refl_persp_inv[9]/refl_mask from fb_layer_look; CPU raster_layer after vhs
  samples albedo and reflected via sample_ltex (sprite/scroll affine), raw wrap-linear mask fb_texel_raw
  at (u,v), straight blend fb_apply_blending3, re-premultiplied by out_a. GPU aux14_srv t14/s14
  (wrap-linear, upload_aux), cbuffer + rfrow0..rfrow4 (848 B), PS block before o=fbase*i.col. Fixtures
  tools/make_reflection_fixture.ps1/we-reflection (-390..-393, GPU -214..-217); corpus 309/309,
  unsupported-effect scenes 89 -> 85 (reflection gone).
- **M3.27 particle `vortex` operator (DONE, 0.89.0)**: ParticleOp::Vortex + fields
  vtx_axis[3] (vec3 default 0 1 0), vtx_origin[3] (offset, default 0), vtx_control
  (controlpoint 0..7 clamped), vtx_dist_inner/outer (0/1), vtx_speed_inner/outer (0/0),
  vtx_flags (0..7), vtx_spin_sign; parse reads axis/offset/controlpoint/distanceinner/
  distanceouter/speedinner/speedouter/flags/blend, ignores id; 2D approximation: axis
  projected to view normal z (z!=0 -> sign(axis.z), in-plane z=0 axes incl. default 0 1 0 ->
  dominant component sign), flags bit0 infinite-axis no-op in z=0 plane, bits 1/2 ignored;
  fb_p_step adds tangent (-dy,dx)/d * speed * spin_sign * blend * dt to velocity around
  controls[controlpoint].offset + offset, speed clamped outside [distanceinner, distanceouter]
  and linear inside; fixture we-vortex (-394..-397, GPU -218..-221); corpus 309/309, 0 fail,
  vortex diagnostics 27 -> 0 (10 scenes), unsupported-effect scenes 85 unchanged.
- **M3.28 stock nitro effect (DONE, 0.90.0)**: EffectKind::Nitro (39) + token "nitro"; parse
  multiply/ui_editor_properties_multiply (g_NitroAlpha 1, 0.01..10), colorstart/colorend vec3
  (0 0.5 1 / 1 1 1, 0..4), bounds vec2 (0.3 0.25), speed vec4 (-0.1 0.7 0.1 -0.5), scale vec2
  (1 2), smoothness (LOD ignored, single-mip); combos BLENDMODE (22), WRITEALPHA (0), MASK (also
  when textures[2] is a mask); noise textures[1] default util/clouds_256. nitro.vert/frag:
  tx=(u*sx+t*spx)*asp, ty=v*sx+t*spy, tz=(u*sy+t*spz)*asp, tw=v*sy+t*spw;
  n0=noise(tx,ty).r, n1=noise(-tw,tz).r, remap=noise(u,v).r;
  core=smoothstep(n0,n1,0.1+remap*0.8) (literal clamp formula, step guard e0==e1);
  band=smoothstep(bounds.y,bounds.x,n0*n1)*smoothstep(bounds.x,bounds.y,n0*n1);
  nitro=core*band*4; nitroColor=mix(c0,c1,nitro); blend=nitro*multiply*(MASK?mask:1);
  straight ApplyBlending(BLENDMODE, rgb, nitroColor, blend), WRITEALPHA a=blend (premult).
  ColorPost nitro_on/nitro_mask_on/nitro_writealpha/nitro_multiply/nitro_bounds[2]/
  nitro_color0[3]/nitro_color1[3]/nitro_speed[4]/nitro_scale[2]/nitro_time/nitro_aspect/
  nitro_blend/nitro_noise/nitro_mask; fb_layer_look copies; fb_nitro_apply in fb_xf_apply_d
  after clouds (fb_texel_raw wrap, fb_apply_blending3, clamp 0..1); fb_xf_premul sets alpha for
  WRITEALPHA. GPU aux15_srv (t15/s15 noise) + aux16_srv (t16, sampled with s15; ps_4_0 16-sampler
  cap), upload_aux, cbuffer + nrow0..nrow5 (944 B), PS block after clouds before colorkey; fb_ss,
  main PS fb_ab + modes 21/22/23/25 (mode 22 glow was missing), CPU blending case 23; fx_playing
  when noise bound and any speed nonzero. Fixture tools/make_nitro_fixture.ps1/we-nitro
  (-398..-401, GPU -222..-225); corpus 309/309, 0 fail, nitro diagnostics 9 -> 0, unsupported-
  effect scenes 85 -> 80.
- **M3.29 SceneScript ES parity + script acceptance robustness (DONE, 0.91.0)**: interpreter in
  c/win_scene.cpp. skip_stmt skips exactly one `if (c) stmt [else stmt]` (plus for/while/switch/
  do/try/function statements): untaken else-if chains no longer swallow the next statement.
  fb_js_extract_update no longer refuses scripts without update() (init/applyUserProperties/
  cursor-only, other event handlers, comment-only): accepted with no diag, property keeps its base
  value, lifecycle still runs; top-level params reject default/rest/destructuring with a clean diag.
  LValTrace (root/root_builtin/root_value/segments) in JsInterp: postfix records variable/member/
  index paths, binary/unary/call levels invalidate; assignment()/write_lval/write_from handle
  member, index (o['k'], o[0]), nested (o.a.b, shared.o.n, arr[i].push write-back), compound ops
  (= += -= *= /= %= **= <<= >>= >>>= &= |= ^=), prefix/postfix ++/-- on members/indices, chained
  assignment, arr.length = n, and builtin values returned from calls
  (thisLayer.getAnimationLayer(i).rate = x). Syntax: for...of (arrays/strings), do...while,
  switch/case/default (===, fallthrough, break, nested), throw + try/catch(e)/finally via
  Flow::FlThrow (same body only; across call boundaries or uncaught = script runtime error),
  typeof, & | ^ ~ << >> >>> with JS ToInt32 semantics, ** (right assoc, tighter than * / %), ??,
  template literals (Tpl token, ${expr} evaluated in the same JsInterp state, escapes, no nested
  backticks), local function declarations bind a closure, exec_block skips the rest of a block on
  non-normal flow so try/catch/finally detection stays correct. Stdlib: Math.random (xorshift64*
  state on ScriptRuntime, reseeded from the scene clock at every fb_js_run_body start ->
  deterministic per time t on CPU/GPU/selftests), Math.cbrt, variadic hypot, sign(NaN)=NaN,
  LOG2E/LOG10E/SQRT1_2; Object.keys/values/assign (sorted map order), Array.isArray,
  Number.isFinite/isInteger/isNaN, String()/Number()/Boolean()/parseInt/parseFloat/isNaN as
  values, Infinity; array unshift/reduce/find/findIndex/some/every/includes/concat/sort/splice,
  string repeat/padStart/padEnd/charCodeAt/lastIndexOf/includes. Reserved words class/delete/void/
  instanceof/with/yield/extends/super fail cleanly. Deferred: class/this/prototype/user new, ?.,
  ??=/&&=/||=, destructuring, spread/rest, nested default params, for...in, regex literals,
  delete/void, Date, closure capture by reference. Fixture tools/make_es2_fixture.ps1/we-es2
  (-402..-405, GPU -226..-229); we-script badscript now uses an `@` tokenizer error. Corpus
  309/309 open+compose, 0 fail; script-ignored diags 11 -> 9, "no update()" 2 -> 0;
  unsupported-effect scenes 80 (unchanged).
- **M3.30 stock fire effect (DONE, 0.92.0)**: EffectKind::Fire (40) + token "fire"; parse
  speed/ui_editor_properties_speed (g_FlowSpeed 1, 0.01..1), phasescale/ui_editor_properties_phase_scale
  (1, 0.01..10, unused in stock shader), alpha/ui_editor_properties_alpha (g_CloudsAlpha 2.0, 0.01..10),
  threshold (0, 0..1), feather (0.5, 0.01..1), smoothness (LOD ignored, single-mip), scale
  (2.0, 0.01..10), distortion (1.0, 0.01..10), colorstart vec3 (1 0.25 0) / colorend vec3 (1 0.8 0)
  clamped 0..4; combos BLENDMODE (0), REFRACT (1); flow textures[1] default util/noflow (missing ->
  zero flow), noise textures[2] default util/clouds_256. fire.vert/frag: flow=(flow(uv).rg-0.498)*2;
  st=t*speed; cycles=(frac(st),frac(st+0.5)); blend=2|cyc.x-0.5|; off=scale*flow*0.15*(cyc-0.5);
  bg=noise(uv*scale+st*0.1).r; c0=noise(uv*scale+off1).r; c1=noise(uv*scale+off2).r;
  sn=mix(c0,c1,blend); flen=dot(flow,flow); REFRACT baseUV=uv+mix(flow,-flow,sn)*bg*0.5*sn*flen*
  distortion; albedo=layer(baseUV); sn=frac(sn+st*0.2); cn=smoothstep(0,0.5,sn)*smoothstep(1,0.5,sn)
  literal clamp with reversed edges; cloudColor=mix(colorend,colorstart,cn); bn=smoothstep(
  threshold,threshold+feather,mix(cn*flen,1,flen^4)); sb=alpha*bn; straight ApplyBlending(BLENDMODE,
  rgb,cloudColor,sb) clamped 0..1. ColorPost fire_on/fire_refract/fire_speed/fire_alpha/
  fire_threshold/fire_feather/fire_scale/fire_distortion/fire_color1[3]/fire_color2[3]/fire_time/
  fire_blend/fire_flow/fire_noise; fb_layer_look copies; fb_fire_eval (fb_texel_raw wrap) +
  fb_fire_apply in fb_xf_apply_d after nitro; raster_layer after fisheye before iris maps baseUV
  through sprite/scroll affine to su/sv. GPU aux17_srv (t17 flow) + aux18_srv (t18 noise) with shared
  smp15, upload_aux, cbuffer + frrow0=(on,speed,alpha,threshold), frrow1=(feather,scale,distortion,
  refract), frrow2=(color1.rgb,time), frrow3=(color2.rgb,blendmode), frrow4=(has_flow,0,0,0) 1024 B;
  PS UV warp before fbase sample, colour blend after nitro before colorkey; fx_playing when flow/noise
  bound and speed > 0. Fixture tools/make_fire_fixture.ps1/we-fire (-406..-409, GPU -230..-233);
  corpus 309/309, 0 fail, fire diagnostics 6 -> 0, unsupported-effect scenes 80 -> 75.
- **M3.31 stock depthparallax effect (DONE, 0.93.0)**: EffectKind::DepthParallax (41) + token "depthparallax"; parse scale/ui_editor_properties_scale/ui_editor_properties_depth vec2 (g_Scale 1 1, 0.01..2), sens/ui_editor_properties_sens/ui_editor_properties_perspective (g_Sensitivity 1, -5..5), center (0.3, 0..1), zoom (1, 0.25..2); combos QUALITY (1: 0 basic / 1 24-layer / 2 64-layer), MASK (0); depth textures[1] default util/black (missing -> depth 0), mask textures[2]. vert: identity projection -> v_ParallaxOffset = g_ParallaxPosition ~ (cursor_nx*0.5+0.5, cursor_ny*0.5+0.5) via FbScene::cursor_nx/ny (set in compose after cam_delay smoothing and in gpu_draw after clamping) -> ColorPost dp_px/dp_py. frag: depth=tex1(uv).r wrap-linear, mask=tex2(uv).r wrap-linear or 1; QUALITY 0 pointer=(uv.x,1-uv.y), pointer=(pointer-v_ParallaxOffset)*vec2(2,-2)*scale*-0.04, offset=(depth*2-1)*pointer*mask, uv'=uv+offset; QUALITY 1/2 ctrlSign=step(0,sens), negPerspective=-sens, ctrlPerspOrtho=saturate(sens)+step(0.0001,negPerspective), prlx=mix(v_ParallaxOffset,1-v_ParallaxOffset,ctrlSign), baseZoom=mix(1,1+sens*0.2,ctrlSign), zoomDivisor=max(0.1,baseZoom*(1+(zoom-1)*0.5)), coords=(uv-0.5)/zoomDivisor+0.5, coords-=(prlx*2-1)*center*vec2(-0.05,0.05)*scale*mix(-1,negPerspective,ctrlPerspOrtho), pointer=(1-uv.x,uv.y), ctrlDir=pointer-prlx, ctrlDir=mix(vec2(1-prlx.x,prlx.y)-0.5, ctrlDir*vec2(-negPerspective,negPerspective), ctrlPerspOrtho), ParallaxMapping: numLayers 24|64, layerDepth=1/n, currentLayerDepth=1, P=viewDir*scale*0.1, delta=P/n, loop while currentLayerDepth>depth(cur) && i<n {cur-=delta; depth=tex1(cur).r; currentLayerDepth-=layerDepth}, prev=cur+delta, after=depth(cur)-currentLayerDepth, before=depth(prev)-currentLayerDepth-layerDepth, weight=after/(after-before) with NaN guard weight=0 if |den|<1e-6 (both CPU+HLSL), uv'=prev*weight+cur*(1-weight); layer sampled at uv' clamp-linear. ColorPost dp_on/dp_mask_on/dp_scale[2]/dp_sens/dp_center/dp_zoom/dp_quality/dp_px/dp_py/dp_depth/dp_mask; fb_layer_look copies; fb_dp_depth/fb_dp_eval (fb_texel_raw wrap); raster_layer after fire before iris maps uv' through sprite/scroll affine to su/sv. GPU aux19_srv (t19 depth) + aux20_srv (t20 mask) with shared smp15, upload_aux, cbuffer + dpr0=(on,scale.x,scale.y,sens), dpr1=(center,zoom,parallaxPos.x,parallaxPos.y), dpr2=(mask_on,quality,has_depth,0) 1072 B; PS block after fire before fbase sample, bounded 64-iteration loop with same condition, replaces wwuv. Not time-driven -> fx_playing unchanged (cursor-driven like parallaxDepth). Fixture tools/make_depthparallax_fixture.ps1/we-depthparallax (-410..-413, GPU -234..-237); corpus 309/309, 0 fail, depthparallax first-unsupported 11 -> 0, unsupported-effect scenes 75 -> 68.
- **M3.32 stock edgedetection effect (DONE, 0.94.0)**: EffectKind::EdgeDetection (42) + token "edgedetection"; parse alpha/ui_editor_properties_alpha (g_BlendAlpha 1, 0.01..1), brightness/ui_editor_properties_brightness (g_BlendBrightness 1, 0..2), outlinecolor/ui_editor_properties_outline_color vec3 (g_OutlineColor1 0 0 0, 0..4), outlinecolorbg/ui_editor_properties_outline_background vec3 (g_OutlineColor2 1 1 1, 0..4), detectthreshold/ui_editor_properties_detection_threshold (g_DetectionThreshold 0.5, 0..5), detectmultiply/ui_editor_properties_detection_multiply (g_DetectionMultiply 1, 0..5), size/ui_editor_properties_detection_size (g_DetectionSize 1, 0..5); combo BLENDMODE (0, 0..32). No aux textures. vert: texelSize = (1/res.x, 1/res.y)*size; engine res = (L.w*cover, L.h*cover) px -> edge_tx=size/(L.w*cover), edge_ty=size/(L.h*cover) (CPU raster_layer; GPU fb_win_scene_gpu_draw fills ColorPost edge_tx/edge_ty). frag: 9 taps centred on warped uv (su/sv, GPU wwuv) ordered (-tx,-ty),(0,-ty),(tx,-ty),(-tx,0),(0,0),(tx,0),(-tx,ty),(0,ty),(tx,ty); same clamp/wrap sampler as primary (sample_ltex has_scroll / smp0); premult layer taps decoded to straight rgb=rgb/a (0 if a=0); gx=s20-s00+2*(s21-s01)+s22-s02; gy=s00-s02+2*(s10-s12)+s20-s22; g=|dot(gx,(0.11,0.59,0.3))|+|dot(gy,(0.11,0.59,0.3))|; combinedColor=mix(outlinecolorbg,outlinecolor,clamp((g-threshold)*multiply,0,1))*brightness; out=clamp(ApplyBlending(BLENDMODE,albedo.rgb,combinedColor,alpha),0,1); alpha unchanged; re-premultiply (out*a,a). ColorPost edge_on/edge_blend/edge_alpha/edge_brightness/edge_threshold/edge_multiply/edge_size/edge_tx/edge_ty/edge_color1[3]/edge_color2[3]; fb_layer_look copies; CPU raster_layer right after primary sample_ltex before perspective/fisheye/iris masks; GPU PS right after fbase = tex0.Sample(smp0, wwuv) before fbase *= pmask*fmask with 8 explicit taps and saturate on fb_ab inputs/result; cbuffer + erow0=(on,blendmode,alpha,brightness), erow1=(outlinecolor.rgb,threshold), erow2=(outlinecolorbg.rgb,multiply), erow3=(texel.x,texel.y,0,0) 1136 B. Static -> fx_playing unchanged. Fixture tools/make_edgedetection_fixture.ps1/we-edgedetection (-414..-417, GPU -238..-241); corpus 309/309, 0 fail, edgedetection first-unsupported 4 -> 0, unsupported-effect scenes 68 -> 65.
- **M3.33 stock swing effect (DONE, 0.95.0)**: EffectKind::Swing (43) + token "swing"; parse point0/ui_editor_properties_point0 vec2 (g_Point0 0.25 0.5), point1/ui_editor_properties_point1 vec2 (g_Point1 0.75 0.5), size (g_Size 0.4, 0..1), center (g_CenterPos 0.5, 0..1), feather (0.01, 0..0.2), amount (0.2, 0..1), speed (2.0, -5..5), phase/ui_editor_properties_time_offset (0.0, unclamped), noisespeed/ui_editor_properties_noise_speed (0.15, 0..0.2), noiseamount/ui_editor_properties_noise_amount (0.2, 0..1); combos DOUBLESIDED (0), NOISE (0), MASK (0; also on when textures[1] holds a mask). Mask textures[1]; noise textures[2] default util/noise (loaded when NOISE). vert: v_TexCoord=(u,v,aspect=L.w/L.h,sin(t*speed+phase*2pi)*amount). frag (aspect-scaled texCoord=(u*aspect,v); p0.x*=aspect, p1.x*=aspect): axis=normalize(p1-p0) (len<1e-9 -> (0,0) both CPU/GPU), center=p0+(p1-p0)*center, axisOrtho=(-axis.y,axis.x), uvDelta=texCoord-center, dAlong=dot(axis,uvDelta), dOrtho=dot(axisOrtho,uvDelta), anim=sin(t*speed+phase*6.28318530718)*amount; NOISE: anim=clamp(anim+sin(noise((t*0.08333333,t*0.02777777)*noisespeed).r*2pi)*noiseamount,-1,1); uvDistort=axis*anim*dOrtho*dAlong+axisOrtho*anim*anim*dOrtho; texCoord+=uvDistort; mask=1, feather=max(feather,0.00001), mask*=smoothstep(feather,0,dot(texCoord-p1,axis))*smoothstep(-feather,0,dot(texCoord-p0,axis)); sizeMod=size*(1-|anim|*amount*0.5); mask*=smoothstep(sizeMod+feather,sizeMod-feather,dOrtho); DOUBLESIDED: mask*=smoothstep(sizeMod+feather,sizeMod-feather,-dOrtho) else mask*=step(0,dOrtho); MASK: mask*=maskTex(u,v).r (wrap-linear); texCoord.x/=aspect; finalUV=mix((u,v),texCoord,mask); layer sampled at finalUV clamp-linear (mask evaluated on distorted texCoord). ColorPost sw_on/sw_noise/sw_double/sw_mask_on/sw_aspect/sw_time/sw_amount/sw_speed/sw_phase/sw_center/sw_feather/sw_size/sw_p0[2]/sw_p1[2]/sw_noise_speed/sw_noise_amount/sw_mask_tex/sw_noise_tex; fb_layer_look copies; fb_swing_eval (fb_texel_raw wrap for mask/noise, literal clamp smoothsteps); raster_layer after depthparallax before iris maps finalUV through sprite/scroll affine to su/sv. GPU aux21_srv t21 mask, aux22_srv t22 noise (shared smp15), upload_aux, cbuffer + swrow0=(on,aspect,time,amount), swrow1=(speed,phase,center,feather), swrow2=(size,p0.x,p0.y,p1.x), swrow3=(p1.y,noiseSpeed,noiseAmount,flags bit0=noise+tex, bit1=doublesided, bit2=mask+tex) 1200 B; PS block after depthparallax before iris/edgedetection replaces wwuv. fx_playing when speed != 0 or (NOISE && noiseSpeed > 0). Fixture tools/make_swing_fixture.ps1/we-swing (-418..-421, GPU -242..-245); corpus 309/309, 0 fail, swing first-unsupported 2 -> 0, unsupported-effect scenes 65 -> 65 (other unsupported effects remain in those scenes).
- **M3.34 stock watercaustics effect (DONE, 0.96.0)**: EffectKind::WaterCaustics (44) + tokens
  "watercaustics" / "effects/caustics" (non-stock water_caustics stays unsupported); parse
  brightness/ui_editor_properties_brightness (u_brightness 1, 0.1..5), glow (0.5, 0..1),
  granularity/scale (u_scale 2, 0.1..5), speed (1, 0..5), time_offset (0, -5..5), distortion
  (1, 0..2), chromatic_aberration (1, 0..2), blur (0, 0..1), color_start vec3 (0.7 0.9 1),
  color_end vec3 (0.4 0.6 1) clamped 0..4; combos BLENDMODE (32), MODE (0 realistic, 1
  illustrative), MASK (0; also on when textures[1] holds a mask), PERSPECTIVE (0; point0..3
  homography via fb_cloud_inv_quad); aux textures [1] mask, [2] pattern default
  pattern/voronoi_local, [3] perlin default util/uniform_256, [4] offset default
  util/perlin_256, [5] glow default pattern/voronoi (missing aux -> white both CPU/GPU; defaults
  resolve via WE assets fallback, verified headless defaults == explicit refs).
  caustics.vert/frag: ratio=L.w/L.h; causticsCoords=uv (or persp xy/z with inside-[0,1]^2 mask
  steps), x*=ratio, *=scale; copies n1=c*0.02 x+=time*0.005, n2=c*0.0333 y+=time*0.004111,
  bl=c*0.01333 +=time*0.003777, sh=c*0.05 +=time*0.01, time=t*speed+time_offset;
  shiftColor=offset(sh)*2-1, noiseColor=noise(n1)*2-1, noiseColor2=noise(n2)*2-1;
  c += noiseColor.xy*0.025*dist + noiseColor2.xy*0.025*dist + shiftColor.rg*dist; left/right
  x -/+ 0.01*chromatic; caustics=(pattern(left).r, pattern(mid).r, pattern(right).r);
  glowSample=glow(c).r; blendColor=noise(bl); caustics=mix(caustics, glowSample.xxx, blur);
  MODE 0 sample=dot(caustics,0.33333), smoothstep(blendColor.x*0.8, 1-blendColor.y*0.2,
  sample+glowSample*glow), color=brightness*mix(c1,c2,blendColor.x)*caustics; MODE 1 sample=
  caustics.y, bt=max(0.3, blendColor.x-shiftColor.x), particleNoise=noise(sh).r, particleSample=
  smoothstep(bt,bt-0.001,sample)*step(0.3,particleNoise*sample), sample=smoothstep(bt,bt+0.001,
  sample)+particleSample, sample=saturate(sample+glowSample*glow), color=brightness*mix(c1,c2,
  smoothstep(0,0.5,blendColor.x)); literal GLSL smoothstep clamp (reversed edges, e0==e1 guard);
  straight ApplyBlending(BLENDMODE,rgb,color,mask*sample) clamp 0..1, alpha unchanged.
  ColorPost wc_on/wc_mode1/wc_mask_on/wc_persp/wc_blend/wc_aspect/wc_time/wc_brightness/wc_glow/
  wc_scale/wc_distortion/wc_chromatic/wc_blur/wc_color1[3]/wc_color2[3]/wc_persp_inv[9]/
  wc_*_tex; fb_layer_look copies (wc_aspect=L.w/L.h, wc_time=t*speed+time_offset); fb_wc_sample
  (fb_texel_raw wrap, missing->white) + fb_watercaustics_apply in fb_xf_apply_d after fire;
  fb_xf_premul early-out includes wc_run. GPU aux23 mask, aux24 pattern, aux25 noise, aux26
  offset, aux27 glow with shared smp15, upload_aux(tex, premultiply=false) (fb_gpu_upload_texture
  optional premultiply flag default true; stock uniform_256/perlin_256 alpha<255 read raw like
  CPU), cbuffer + wcrow0=(on,aspect,time,scale), wcrow1=(distortion,chromatic,blur,glow),
  wcrow2=(brightness,mode,blendmode,flags bit0=MASK bit1=PERSPECTIVE), wcrow3=(color1.rgb,0),
  wcrow4=(color2.rgb,0), wcp0..2 persp inverse rows (1328 B); PS block after fire before
  colorkey, rgb=saturate(fb_ab(blendmode,rgb,saturate(color),mask*sample)). fx_playing when aux
  bound and speed != 0. Fixture tools/make_watercaustics_fixture.ps1/we-watercaustics (-422..-425,
  GPU -246..-249); corpus 309/309 open+compose, 0 fail, stock watercaustics diagnostics 0
  (invisible layer in 3455121165), water_caustics non-stock still unsupported x4, unsupported-
  effect scenes 65 unchanged. Live smoke skipped (desktop in use).
- **M3.35 SceneScript runtime APIs + diagnostics (DONE, 0.97.0)**: thisLayer.getTransform() -> plain object {translation:[x,y,0], rotation:[0,0,angles.z], scale:[sx,sy,1]} from current evaluated local layer (Vec3-like arrays); thisLayer.getParent() -> read-only snapshot object (id, name, label, origin, scale, angles, size, alpha, color, brightness, visible, parallaxDepth) of resolved parent_idx or undefined; writable thisLayer.alpha/brightness/origin/scale/angles(z)/color/visible assign into ScriptCtx::dyn (evaluated layer copy) and refresh ctx->layer via fb_script_layer_props; write-only scripts without return accepted (writes apply, no error); bound-script return applied after its body wins over in-body write to same prop; writes apply in fixed order origin,scale,angles,color,alpha,brightness,visible; visible=false -> out.visible_default=false -> skip (children skip); engine.animate applies last; stale snapshot fixed (scripts seeded from timeline-evaluated out, lp refreshed after every script/tween/onComplete/onCancelled; input value + animate start values read refreshed out); engine.canvasSize = [ortho_w, ortho_h] (scene units) in layer + scene-global scripts; engine.animate adds angles (scalar or Vec3 .z); scene-global scripts: canvasSize/time/timers/shared/localStorage/input/audio/userProperties work, thisLayer reads undefined, writes fail cleanly, engine.animate(thisLayer,..) inert no-op returning tween:0; runtime diagnostics: ScriptRuntime::first_error + label, first error per script printed once to stderr "scene script error (<label>: <prop>): <msg>" (independent of FB_SCRIPT_DEBUG; repeated errors/console stay behind FB_SCRIPT_DEBUG; missing return not an error). Fixture tools/make_es3_fixture.ps1/we-es3 (transform/writes/chain/canvas/animate/parent/child/hide/noparent + top-level scene script; oracle calc_es3.js); CPU selftest -426..-429, GPU -250..-253 at 256x144 t=0 & t=1.0. Corpus 309/309 open+compose, 0 fail, unsupported-effect scenes 65 unchanged, script-ignored diagnostics 9 -> 9 (regex literals deferred). Live smoke skipped (desktop in use).
- **M3.36 stock twirl effect (DONE, 0.98.0)**: EffectKind::Twirl (45) + token "twirl"; parse center/ui_editor_properties_center vec2 (g_SpinCenter 0.5 0.5, aliases spincenter/SpinCenter, finite unclamped), size/ui_editor_properties_size (g_Size 0.5, 0..1), feather (0.002, 0..0.2), ratio/ui_editor_properties_ratio (g_Ratio 1.0, 0..10), angle/ui_editor_properties_angle (g_Axis 0.0, 0..3.141), amount/ui_editor_properties_amount (g_Amount 1.0, 0..2), speed/ui_editor_properties_speed (g_Speed 1.0, -5..5), phase/ui_editor_properties_phase/ui_editor_properties_time_offset (g_Phase 0.0, unclamped finite), noisespeed/ui_editor_properties_noise_speed (g_NoiseSpeed 0.15, 0..0.2), noiseamount/ui_editor_properties_noise_amount (g_NoiseAmount 0.5, 0..1); combos ELLIPTICAL (1), NOISE (0), REPEAT (1), INNER (0), MASK (0; also on when textures[1] holds a mask). Mask textures[1]; noise textures[2] default util/noise (loaded when NOISE on; missing noise skips noise term). vert v_TexCoord=(u,v,aspect=L.w/L.h,sin(t*speed+phase*2pi)*amount). frag: tc=(u,v)-center; tc.x*=aspect; ELLIPTICAL tc=rotateVec2(tc,angle), tc.x*=ratio; feather=smoothstep(size+feather+0.00001,size-feather,length(tc)) literal clamp semantics (reversed edges, e0==e1 guard); dist=INNER? (1/len)*size : len/size (guards: INNER len<1e-9 -> 0; non-INNER size<1e-9 -> 0); anim=sin(t*speed+phase*6.28318530718)*amount*dist; NOISE anim+=sin(noise((t*0.08333333,t*0.02777777)*noisespeed).r*3.141*2)*noiseamount*dist (raw .r wrap-linear); tc=rotateVec2(tc,anim); ELLIPTICAL tc.x/=ratio (|ratio|<1e-9 -> 1 guard), tc=rotateVec2(tc,-angle); tc.x/=aspect; tc+=center; REPEAT tc=frac(tc); finalUV=mix((u,v),tc,feather); layer sampled clamp-linear; MASK mask=maskTex(u,v).r (raw .r wrap-linear), stock samples twice mix(tex0(uv),tex0(finalUV),mask). ColorPost tw_on/tw_elliptical/tw_noise/tw_repeat/tw_inner/tw_mask_on/tw_aspect/tw_time/tw_amount/tw_speed/tw_phase/tw_center[2]/tw_size/tw_feather/tw_ratio/tw_angle/tw_noise_speed/tw_noise_amount/tw_mask_tex/tw_noise_tex from fb_layer_look; fb_twirl_eval (fb_texel_raw wrap for mask/noise); raster_layer right after primary sample_ltex before edgedetection/perspective/fisheye/iris masks: twirled quad UV through sprite/scroll affine -> sample_ltex; MASK mixes premultiplied samples pr+=(tr-pr)*mask, else replaces primary sample (exact for identity frame/scroll). GPU aux28_srv t28 mask, aux29_srv t29 noise (shared smp15), upload_aux, cbuffer + twrow0=(on,aspect,time,amount), twrow1=(speed,phase,size,feather), twrow2=(ratio,angle,center.x,center.y), twrow3=(noiseSpeed,noiseAmount,flags bit0=ELLIPTICAL bit1=noise+tex bit2=REPEAT bit3=INNER bit4=mask+tex) 1392 B; PS block after swing before iris replaces wwuv, MASK mixes after tex0.Sample: fbase=lerp(tex0.Sample(smp0,i.uv),fbase,twmask). fx_playing when speed != 0 or (NOISE && noiseSpeed > 0). All stock params/combos implemented CPU+GPU. Fixture tools/make_twirl_fixture.ps1/we-twirl, oracle calc_twirl.js, selftest -430..-433, GPU -254..-257; corpus 309/309 open+compose, 0 fail, twirl diagnostics 2 -> 0, unsupported-effect scenes 65 -> 64 (2984500160 clean, 2990989001 still Simple_Audio_Bars). Live smoke skipped (desktop in use).
- **M3.37 stock transform effect (DONE, 0.99.0)**: EffectKind::Transform (46) + token "transform"
  (appended last so earlier tokens always win); parse offset/Offset/ui_editor_properties_offset vec2
  (g_Offset 0 0, finite unclamped), scale/Scale/ui_editor_properties_scale vec2 (g_Scale 1 1, scalar
  broadcast, finite unclamped), angle/Angle/ui_editor_properties_angle (g_Direction 0, 0..6.28 rad;
  aliases direction/Direction/ui_editor_properties_direction); combos CLAMP (1: 1 => frac repeat,
  0 => sample transformed coord directly/clamp to edge), MODE (0 UV; MODE=1 vertex transform ignored
  in v1). transform.vert/frag MODE=0: applyFx(v) = (rotateVec2(v - 0.5, -angle) + offset) * scale
  + 0.5, rotateVec2(v,r) = (x cos r - y sin r, x sin r + y cos r); texCoord = applyFx(a_TexCoord);
  CLAMP frac(texCoord); out = tex0(texCoord). ColorPost tf_on/tf_clamp/tf_c/tf_s/tf_offset[2]/
  tf_scale[2] from fb_layer_look (tf_c=cos(-angle), tf_s=sin(-angle)); raster_layer before iris
  evaluates applyFx(u,v) in double, frac if CLAMP, maps quad UV through sprite/scroll affine ->
  su/sv, sample_ltex (clamp bilinear for non-scroll). GPU tfrow0=(on, cos(-angle), sin(-angle),
  clamp_frac), tfrow1=(offset.x, offset.y, scale.x, scale.y), cbuffer 1392 -> 1424 B, PS block after
  twirl before iris replaces wwuv before tex0.Sample(smp0, wwuv); no aux textures, static (no
  fx_playing). Fixture tools/make_transform_fixture.ps1/we-transform (-434..-437, GPU -258..-261);
  oracle calc_transform.js; corpus 309/309 open+compose, 0 fail, transform 2 -> 0, unsupported-effect
  scenes 64 -> 62. Live smoke skipped (desktop in use).
- **M3.38 stock xray effect (DONE, 0.100.0)**: EffectKind::Xray (47) + token "xray" (appended last);
  parse multiply/Multiply/ui_editor_properties_multiply (g_Multiply 1, 0..10), size/Size/
  ui_editor_properties_size (g_PointerScale 0.2, 0..1); combos BLENDMODE (0, 0..32), OPACITYMASK
  (0); textures[1] blend default util/white raw RGBA, textures[2] sprite default particle/halo_6
  raw .ra, textures[3] opacity mask raw .r when OPACITYMASK (missing aux -> white CPU/GPU).
  xray.vert/frag with identity g_EffectTextureProjectionMatrixInverse approximation: pointer =
  (cursor_nx+0.5, cursor_ny+0.5), pointer.y = 1-pointer.y, v_PointerUV = (pointer.x-0.5,
  pointer.y-0.5, 1), v_PointerUV.w = -layer_h/layer_w = -1/aspect, v_PointerScale = 999 if
  size < 0.001 else 1/size; per pixel texSource=(u,1-v), unp=saturate(texSource -
  v_PointerUV.xy), unp=(unp-0.5)*v_PointerScale*(1, v_PointerUV.w)+0.5, sprite=tex2(unp).ra
  (wrap-linear raw), mask=tex1(uv) raw RGBA, blend=mask.a*multiply*(OPACITYMASK?tex3(uv).r:1)*
  sprite.r*sprite.a, albedo.rgb=ApplyBlending(BLENDMODE, albedo.rgb, mask.rgb, blend) clamp
  [0,1], alpha unchanged, re-premultiplied. ColorPost xr_on/xr_opmask/xr_blend/xr_multiply/
  xr_ptrscale/xr_aspect/xr_puv[3]/xr_puvw/xr_blend_tex/xr_sprite_tex/xr_opmask_tex from
  fb_layer_look (cursor-derived puv from sc.cursor_nx/ny); raster_layer after reflection before
  tint multiply; fb_xr_sample (fb_texel_raw wrap, missing->white). GPU aux30 blend t30, aux31
  sprite t31, aux32 opmask t32 all raw smp15, upload_aux(..., premultiply=false); cbuffer 1424 ->
  1472 B, xrrow0=(on, multiply, pointerScale, opacity_mask_on), xrrow1=(puv.xyz, puv.w),
  xrrow2=(aspect, blendmode, 0, 0); PS block after reflection before o=fbase*i.col on raw fbase
  straight albedo. Static (no fx_playing). Fixture tools/make_xray_fixture.ps1/we-xray
  (-438..-441, GPU -262..-265), oracle calc_xray.js; corpus 309/309 open+compose, 0 fail, xray
  1 -> 0, unsupported-effect scenes 62 -> 61. Live smoke skipped (desktop in use).
- **M3.39 texture-less flat/solid material layers (DONE, 0.101.0)**: material `passes[0]` with no texture (`textures` missing/empty/`[null]`) and shader `flat` or `minimalalpha` renders as `LayerKind::Solid` instead of skipping; constructed like `solid: true` objects (object color default white/alpha, size from object `size` else model `width`/`height` else fullscreen ortho else existing solid-no-size skip diag), sharing the normal post-branch transform/timeline/script/parent/effects path. Stock set: util/solidlayer.json, solidlayer_depthtest.json, flatalpha.json, flatalphavertexcolor.json, flat.json, flattexture.json, gizmo.json, fonts/fontbackground*.json, editor/scriptfill*.json. Fixture tools/make_solidlayer_fixture.ps1/we-solidlayer, CPU selftest -442..-445 GPU -266..-269. Corpus 309/309 open+compose, 0 fail, `has no texture` 194 -> 0, unsupported-effect scenes 61 -> 68 (newly parsed effects on formerly skipped layers). Live smoke skipped (desktop in use).
- **M3.40 SceneScript regex literals + regex string methods (DONE, 0.102.0)**: tokenizer recognises `/pattern/flags` with JS previous-token disambiguation (comments, division and `/=` intact) and compiles patterns in `JsRegex`, a deterministic backtracking VM (literals, `.`, `\d\D\s\S\w\W`, classes/ranges/negation, `^ $` + `m`, `\b \B`, `|`, capturing and `(?:)` groups, greedy/lazy `* + ? {m} {m,} {m,n}`, escapes, `i`/`g`/`m` flags; 1e6 step / 500k backtrack caps). Invalid or unsupported regex syntax (lookaround, backreferences, named groups, unterminated) fails via the existing script-ignored diagnostic. Regex is a first-class ScriptValue (`test`/`exec`, `source`/`flags`/`global`/`ignoreCase`/`multiline`); string `replace` (regex, `$$`/`$&`/`$1`..`$99`/function replacement, `g`), `split`, `match`, `search` accept regex args; string-arg forms unchanged. Fixture tools/make_es4_fixture.ps1/we-es4 (9 solid 4x4 layers), oracle calc_es4.js, CPU selftest -446..-449 GPU -270..-273. Deferred: lastIndex/global exec loop, match `.index`/`.input`, lookaround/backrefs/named groups/unicode, RegExp ctor, replaceAll, split limit/empty-match edge parity. Corpus 309/309 open+compose, 0 fail, script-ignored 9 -> 0, unsupported-effect scenes 68 unchanged. Live smoke skipped (desktop in use).
- **M3.41 object colorBlendMode compositing (DONE, 0.103.0)**: parse `colorBlendMode` into `Layer::cmode` when it rounds to a supported ApplyBlending mode (1..25, 29..32; 26..28/unknown keep the diag and normal blending). Formula: premultiplied layer decoded straight `fg = fg.rgb/fg.a`, canvas decoded straight `bg`, `out.rgb = ApplyBlending(mode, bg, fg, fg.a)` (opacity = foreground alpha), `out.a = fg.a + bg.a*(1-fg.a)`, premultiplied for the canvas; mode 0 keeps the existing fast paths. CPU: `fb_blend_premul_pixel` in `raster_layer`'s final composite (Image/Solid/text) and `composite_layer_buffer` in every `fb_compose_scene` offscreen composite loop (blur/glow/pixelate/chroma/custom shader/rays; glow additive stays additive, sharp layer blends with the mode). GPU: regular layers with `cmode != 0` set `DrawItem::cmode` + `it.blur` (existing offscreen path incl. blur/pixelate/chroma/shader/glow), then `kFbGpuBlendPS` composites: `fb_gpu_snapshot_capture` -> `rt_snap` background, `blend_none` fullscreen quad with `tex0` layer + `tex1` snapshot + mode in `cb_blur` b0 row0, full `fb_ab` table (cb_color 1472 B and cb_rays untouched); GPU vertex capacity adds one quad per blended regular layer; mode 0 fixed-function blend unchanged. Left normal-blended and documented: particle/puppet/model layers, `_rt_FullFrameBuffer` snapshot layers, GPU godrays final combine (CPU blends there) and GPU rays+glow chains. Fixture `tools/make_colormode_fixture.ps1` -> `tests/fixtures/we-colormode` (base normal + add 9 + multiply 2 + lighten 6 + half-alpha screen 7 over clear 0.1 0.2 0.3), oracle `calc_colormode.js`, CPU `-450`..`-453`, GPU `-274`..`-277`; corpus 309/309 open+compose, 0 fail, unsupported-effect scenes 68 -> 68, colorBlendMode diag 173 -> 1 (mode 26). Live smoke skipped (desktop in use).
- **M3.42 SceneScript closure environments by reference (DONE, 0.104.0)**: `JsEnv` (`map<string,ScriptValue>` cells + `shared_ptr<JsEnv> parent`) replaces `JsInterp::vars`/`JsClosure::captured`/`ScriptRuntime::globals`; `get_var`/`slot` walk the scope chain and writes update the nearest cell, `finish_arrow`/`fb_js_bind_funcs` capture scope `shared_ptr`, `fb_js_invoke` creates a fresh call frame (params) parented to the captured scope, `fb_js_run_body` uses global scope for module top-level and a child scope (seeded value/user props) otherwise. Closure/scope cycles broken after each top-level evaluation by weak registry trace sweep rooted at live runtimes' globals/timers, scene shared/localStorage/tween callbacks and returned value (depth cap 64). M3.35 refreshed thisLayer writes unchanged. Fixture `tools/make_es5_fixture.ps1` -> `tests/fixtures/we-es5` (8 solid 4x4 layers: forEach/map local counter + captured array push, setTimeout-local counter at t=0/t=1.0, regex replace replacer mutation, nested function declaration after outer change, closure-before-later-write, animate onComplete local flag via shared getter shown by another layer), oracle `calc_es5.js`, CPU selftest `-454`..`-457`, GPU `-278`..`-281`. Corpus 309/309 open+compose, 0 fail, script-ignored 0 -> 0, unsupported-effect scenes 68 unchanged. Deferred: block-scoped let/const/per-iteration bindings, const reassignment diagnostics, this/arguments/hoisting. Live smoke skipped (desktop in use).
- **M3.43 skipped-parent transform placeholders (DONE, 0.105.0)**: Workshop scenes whose parent object exists in `scene.json` but was skipped during layer parsing (invisible, `alpha <= 0`, unsupported light/sound/copybackground objects, missing/invalid model/material/particle/texture/text layers, `solid` layers with no size, non-positive sizes, invalid transforms) previously hit `parent id N not found; local transform used`: the skipped object never reached `layers`, so the `ids` map could not link the child and its world transform lost the parent's origin/rotation/scale (67 diagnostics across 11 of the 309 corpus scenes; every referenced parent id was present in the same `scene.json`). `fb_open_scene` now pre-scans all `parent` ids referenced by any object and, after the normal object pass, appends a lightweight placeholder `Layer` (`placeholder = true`, `skip = true`, `LayerKind::Solid`, zero size, parsed `id`/`parent`/`origin`/`scale`/`angles`/`visible`/`alpha`/`color`/`brightness`/`parallaxDepth` -> local matrix, no timelines or scripts) for each referenced object that was not added as a layer (first id wins; an added layer with that id keeps ownership). Placeholders are appended after the real layers so real draw order is unchanged, are skipped by CPU/GPU drawing, hit tests, animated/dynamic detection and GPU prepare/vertex-capacity counting, emit no extra diagnostics, and contribute their static base transform only through the existing `ids` map/topological parent-chain resolution (cycles, chain-too-deep and truly missing ids behave as before; `fb_build_eval` keeps placeholder worlds computed and does not propagate placeholder `skip` to children, while non-placeholder skipped parents still hide children). New loose fixture `tests/fixtures/we-parentfix` (`tools/make_parentfix_fixture.ps1`; oracle `calc_parentfix.js`; 64x36 clear `0.1 0.2 0.3`: skipped `light` parent id 100 origin `(20,18)` scale `(2,1)` angle `pi/2`; child id 1 `parent: 100` origin `(6,0)` 4x4 color `1 0.5 0` -> world centre `(20,30)`, pixel `(20,6)` R255 G128 B0; invisible parent id 101 `parent: 100` origin `(0,4)` placeholder chain -> grandchild id 3 `parent: 101` origin `(0,2)` 2x2 color `0.5 0.5 1` -> pixel `(14,18)` R128 G128 B255; orphan id 2 `parent: 999` -> local transform pixel `(50,6)` R51 G255 B102 with `parent id 999 not found` diag retained, no `parent id 100`/`101` diag) with CPU selftest `-458`..`-461` and GPU-vs-CPU selftest `-282`..`-285` at 256x144. Workshop corpus scan (309 scene projects): 309/309 open+compose, 0 fail, unsupported-effect scenes 68 -> 68 (unchanged); `parent id ... not found` diagnostics 67 -> 0. Deferred: timelines/scripts on skipped parents are not evaluated (placeholders contribute base transform only). Live smoke was skipped because the desktop was in use.
- **M3.44 object alignment anchors (DONE, 0.106.0)**: Workshop scenes with object `alignment` values other than `center` (104 diagnostics across the 309 corpus scenes: `left` 39, `bottom` 34, `topleft` 24, `bottomleft` 4, `bottomright` 1, `top` 1, `right` 1) previously parsed the value only for text rasterization and emitted `alignment 'X' ignored (box centered)`, so every non-centre box was drawn centred on `origin`. In Wallpaper Engine `alignment` selects which point of the object box sits at `origin` (the anchor): `fb_open_scene` now maps the lowercase value (plus `centre` alias for `center`, empty = centred) to a local-space box-centre offset `Layer::ax/ay` from the final `L.w/L.h` (y-up scene: left `(+w/2,0)`, right `(-w/2,0)`, top `(0,-h/2)`, bottom `(0,+h/2)`, topleft `(+w/2,-h/2)`, topright `(-w/2,-h/2)`, bottomleft `(+w/2,+h/2)`, bottomright `(-w/2,+h/2)`). The local matrix is `T(origin) * R(angle) * S(sx,sy) * T(ax,ay)` (parse-time and per-frame `fb_build_eval`: `tx = lx + a*ax + b*ay`, `ty = ly + c*ax + d*ay`), so rotation and scale pivot around the anchor at origin, parent chains/attachments/placeholders and CPU/GPU/hit-test/parallax paths all use the same `Layer::world` untouched. Text layers keep using `alignment` as horizontal text alignment in `fb_raster_text` and stay box-centred; unknown values keep the `alignment 'X' ignored (box centered)` diagnostic. New loose fixture `tests/fixtures/we-alignment` (`tools/make_alignment_fixture.ps1`; oracle `calc_alignment.js`; 64x36 clear `0.1 0.2 0.3`: `center` red, `left` green, `topleft` blue all at origin `(16,18)`, `bottom` magenta at `(32,8)`, and `left` yellow at `(48,18)` with scale `(2,1)` + angle `pi/2` -> centre `(48,26)`, box x 46..50 y 18..34) with CPU selftest `-462`..`-465` and GPU-vs-CPU selftest `-286`..`-289` at 256x144. Workshop corpus scan (309 scene projects): 309/309 open+compose, 0 fail, unsupported-effect scenes 68 -> 68 (unchanged); `alignment '...' ignored` diagnostics 104 -> 0. Live smoke was skipped because the desktop was in use.
- **M3.45 particle instanceoverride brightness + control points (0.107.0)**: particle layers with `instanceoverride.brightness` (34 diagnostics in the 309-scene corpus), `instanceoverride.controlpoint1` (4) or `instanceoverride.controlpoint2` (7) were skipped with `unsupported override '...'`. `brightness` is a scalar (or `{value, script}` / `{user, value}`) colour multiplier clamped to the layer brightness range 0..1 and multiplied into spawned particle RGB (together with `colorn`/`color`), evaluated per spawn/step through the existing `ParticleOv`/PropScript mechanism. Corpus `controlpointN` values are NOT indices: they are 3-number scene-space (world) position strings like `"143.449 634.745 0.000"` (112/112 string values, 0 numeric) where `controlpointN` sets the position of the control point with `id` N (0..7; verified against Bird/birds.json operators referencing control points 1..4 and discharge's overridden id 1). `fb_p_parse` stores the world position (plain Vec3, `{value, script}` returning Vec3, or `{user, value}`); invalid values warn and fall back to the preset JSON offset; unset IDs stay default. Before `fb_p_advance_to`, the CPU/GPU rasterizers compute the inverse of the layer render world matrix (`fb_mat_inv`, including object origin/scale/rotation, parent transforms and parallax) into `ParticleSystem::cp_world_inv`; `fb_p_ctl_offset` maps the world override into particle-local space for `controlpointattract`/`vortex` (falls back to the JSON offset when unset/singular). Control point flag bit 1 (value 2, externally/override-positioned control point, e.g. Bird cp 2..4) is now accepted alongside bit 0 (pointer); bits >= 2 remain unsupported. New loose fixture `tests/fixtures/we-poverride` (`tools/make_poverride_fixture.ps1`; oracle `calc_poverride.js`; 64x36 clear `0.1 0.2 0.3`: burst 4x4 white particles at world y=29: `full` 255, `half` brightness `{user:"pbright",value:0.5}` -> 128, `script` brightness `value*0.25` -> 64; `attract-default` @(16,9) scale (2,1) cp1 preset (0,0) vs `attract-override` @(42,9) scale (2,1) `controlpoint1: "42 17 0"` converted to local (0,8): at t=0.5 default white at (5,26) / override white at (37,15); at t=1.0 default at (18,26) / override at (31,12); clear bg R26 G51 B77) with CPU selftest `-466`..`-469` and GPU-vs-CPU selftest `-290`..`-293` at 256x144. Existing particle fixtures stay green. Workshop corpus scan (309 scene projects): 309/309 open+compose, 0 fail, unsupported-effect scenes 68 -> 68 (unchanged); `unsupported override` diagnostics 45 -> 0 (brightness 34 -> 0, controlpoint1 4 -> 0, controlpoint2 7 -> 0); `control point flags unsupported` 16 -> 0; no other diagnostic changed. Deferred: `controlpointN` values are not remapped to an index, and `mapsequencebetweencontrolpoints`/`mapsequencearoundcontrolpoint` initializers remain unsupported. Live smoke was skipped because the desktop was in use.
- **M3.46 `light` objects + size-less `solid: true` payloads (DONE, 0.108.0)**: corpus/stock evidence shows every `light` object (42 objects; 33 diagnostics) is a 3D scene light source (`light` = point/lpoint/lspot/ldirectional with color/intensity/radius/angles, never a sprite/model path; stock WE has no light model/material, only editor sprites), so `fb_open_scene` accepts `light` objects silently with no pixels (non-visual; lights only illuminate 3D models) and keeps the M3.43 transform-only placeholder for light parents. `solid: true` + particle/sound/light payloads now route to the payload branch instead of the solid fill (size-less solid particle emitters render, solid sound reports `sound layer skipped`, solid lights are silent); payload-less size-less solids (3 group parent containers + 1 explicit `"0 0"` flat model) keep the skip + diag and placeholder. Fixture `tools/make_light_fixture.ps1` -> `tests/fixtures/we-light` (light lpoint/point non-visual bg, lspot parent -> child orange at (24,6), solid:true particle no size color/brightness -> R128 G64 B0 at (44,18)), oracle `calc_m346.js`, CPU selftest `-470`..`-473`, GPU `-294`..`-297`. Corpus 309/309 open+compose, 0 fail, unsupported-effect scenes 68 unchanged, `light layer skipped` 33 -> 0, `solid layer has no size` 33 -> 4 (3 group parents + 1 zero-size flat model), `sound layer skipped` 140 -> 144. Deferred: 3D model lighting by scene lights (3D model renderer still uses its fixed directional light). Live smoke skipped (desktop in use).
- **M3.47 particle `rope` renderer (DONE, 0.109.0)**: corpus/WE evidence shows `rope` (`subdivision` only, default 4 clamped 0..32; no `length`) is distinct from `ropetrail` (`length` history ribbon): it draws a subdivided Catmull-Rom polyline connecting consecutive alive particles in pool/emission order. `fb_p_parse` accepts `renderer_kind = 3` + `rope_subdiv` (ignores flags/axis/orientation); `fb_p_rope_build` emits subdivision+1 ribbon pieces per pair with interpolated width/colour/alpha; CPU `raster_particles` and GPU `emit_sys` reuse the existing ribbon quad emission (`fb_p_family_quads` reserves 33 quads per particle). Fixture `tools/make_rope_fixture.ps1` -> `tests/fixtures/we-rope` (parent rope arc + static child rope, subdivision 6/0), oracle `calc_rope.js`, CPU selftest `-474`..`-477`, GPU `-298`..`-301`; corpus 309/309 open+compose, 0 fail, unsupported-effect scenes 68 -> 68, rope diagnostics 28 -> 0, child load failures 14 -> 14 (newly exposed 14 emitter flags + 9 mapsequencebetweencontrolpoints diagnostics). Live smoke skipped (desktop in use).
- **M3.48 stock `blend` effect + composite references (DONE, 0.110.0)**: implemented stock `effects/blend` (`EffectKind::Blend`): BLENDMODE/TRANSFORMUV/TRANSFORMREPEAT/NUMBLENDTEXTURES (1..6)/OPACITYMASK combos, multiply..multiply6, blendoffset/blendangle/blendscale, static textures and `_rt_imageLayerComposite_<id>_a` references resolved to layer ids; stock PerformBlend WRITEALPHA=0 path via existing ApplyBlending table (WRITEALPHA=1 and unused g_AlphaMultiply ignored). CPU pre-renders referenced Image/Solid layers alone into full-res premultiplied scratch; GPU pre-pass renders their quads (emitted first into the shared VB, capacity counted in gpu_prepare) into lazily created per-id full-output RGBA8 targets, binds them/static raw textures at t33..t60 (smp15), 16 new cbuffer rows (cb_color 1728 bytes), up to 4 active stages/layer in list order, main PS bytecode cached across FbGpu instances. Approximations: composite sampled at blend layer quad uv (exact for shared/fullscreen quad), referenced layers Image/Solid only and without texture-dependent post effects, blend ignored on rt_snapshot/particle/puppet/model layers, T0 = layer screen pixel size and T1 = slot0 texture size. Fixture tools/make_blend_fixture.ps1 -> tests/fixtures/we-blend (composite ref Tint + static normal blend), oracle calc_blend.js, CPU selftest -478..-481, GPU -302..-305; corpus 309/309 open+compose, 0 fail, unsupported-effect scenes 68 -> 63, blend 13 -> 0. Live smoke skipped (desktop in use).
- **Cierre del plan acotado (0.110.0)**: todos los efectos stock de WE implementados (M3.9–M3.48,
  incl. multipase `godrays`/`shine` y `blend` con composites `_rt_imageLayerComposite_<id>_a`),
  partículas (`angularmovement`, `vortex`, overrides, `rope`), SceneScript ES (regex, closures,
  runtime APIs) y capas (`solidlayer`, `colorBlendMode`, `alignment`, padres saltados, luces 3D
  ignoradas, partículas sobre sólidos). Corpus: 309/309 abren+componen, 0 fallos; 63 escenas con
  efectos no soportados = shaders propios de Workshop empaquetados (Simple_Audio_Bars 33,
  cutout_vignette 9, crt_scan_line 9, ...), track separado (traductor GLSL de WE). Restos de capa
  que no bloquean: shader aproximado 281, sound layers 144, particle shader REFRACT 77,
  emitter flags/duration 27, model JSON invalid 25, puppet .mdl 33, mapsequence initializers 22.
- **M3.49 tolerant JSON parsing (0.111.0)**: `fb_parse_json` now tolerates a leading UTF-8 BOM, `//` and `/* */` comments outside strings and trailing commas before `}`/`]`; valid/minimal JSON and error strings unchanged. Fixture `tests/fixtures/we-badjson` + selftests CPU `-482`..`-485`, GPU `-306`..`-309`. Corpus 309/309 open+compose, 0 fail, 63 unsupported-effect scenes; `model JSON invalid` count unchanged at 25 (binary `.mdl` meshes, not JSON deviations).
- **M3.50 particle emitter duration + mapsequence initializers (0.112.0)**: emitter `duration`/`flags` parsed (duration stops continuous emission after N seconds, 0 = infinite; flags accepted/ignored); `mapsequencebetweencontrolpoints` and `mapsequencearoundcontrolpoint` initializers implemented via a deterministic per-spawn sequence index, reusing `fb_p_ctl_offset` and the shared simulation. Fixture `we-pemit`, CPU `-486`..`-489`, GPU `-310`..`-313`. Corpus emitter flags/duration 27 -> 0 and mapsequence initializers 22 -> 0.
- **M3.51 particle child transforms/chance + sprite orientation (0.113.0)**: event-following children now apply entry `scale`/`angles` in `fb_p_child_xf`; `probability` gates each child spawn via the existing PRNG (draw only when < 1.0); renderer `orientation` parsed and accepted harmlessly. Fixture `we-pchild`, CPU `-490`..`-493`, GPU `-314`..`-317`. Corpus: three diagnostics 0.
- **M3.52 texture loader tolerance + quiet sound layers (0.114.0)**: `kMaxPixels` 32M -> 100M (dimension cap stays 16384) for evidenced 8192x8192 backgrounds; embedded MP4 payloads detected by ftyp magic and routed to `embedded MP4 texture is unsupported`; sound-only objects skipped silently. Fixture `we-textoolarge`, CPU `-494`..`-497`, GPU `-318`..`-321`. Corpus: texture too large 8 -> 0, mip payload too small 4 -> 0, sound layer skipped 108 -> 0.
- **M3.53 particle shader REFRACT combo (0.115.0)**: parser accepts `REFRACT:1` in genericparticle materials plus `ui_editor_properties_refract_amount` and an optional normal-map texture. CPU refract samples the canvas beneath at a refracted UV (normal-driven offset scaled by refract amount and particle alpha, particle color multiplied by the straight background); GPU captures rt_snap per refract particle item and draws with a dedicated PS (t0 sprite, t1 normal, t2 snapshot). Fixture `we-prefract`, CPU `-498`..`-501`, GPU `-322`..`-325`. Corpus `particle shader combo 'REFRACT'` 77 -> 0.
- **M3.54 puppet `.mdl` parser tolerance for MDLA variants (0.116.0)**: corpus `puppet .mdl skipped (skeleton overruns section)` ~22 and `(bad vertex buffer size)` ~11. v16 submeshes store a `vflags` field without v17+ AABB bounds (now read when ver>=16); v13 MDLS sections have no trailing tail/has-default-pose bytes (now only consumed when present). Fixture `we-mdlvar`, CPU `-502`..`-505`, GPU `-326`..`-329`. Corpus both diagnostics drop to 0.
- **M3.55 binary MDLV 3D model layers (0.117.0)**: corpus `model ... skipped (model JSON invalid)` ~25 (binary MDLV model files: versions 0004/0013/0014/0016/0017/0019/0021/0023, 3D positions/normals/uvs, submeshes, MDLS skeletons, material/texture refs). `fb_load_model3d` now detects the `MDLV` magic and parses into `Model3D` (positions, uvs, normals when available else flat; per-part texture from material JSON; default color/light/ambient; static rest-pose skinning). Unsupported submesh kinds/variants skip cleanly with `MDLV: ...`. Fixture `we-mdlvmodel`, CPU `-506`..`-509`, GPU `-330`..`-333`. Corpus diagnostic drops to 0.
- **M3.56 effects on puppet layers (0.118.0)**: corpus diagnostic `only tint/opacity/brightness effects apply to puppet layers; other effects ignored` (38 objects). CPU raster_puppet now applies the per-texel xf/post color stages with interpolated texture UV (Pulse + ColorKey added to the allowed set); spatial effects remain unsupported and keep a narrower diagnostic. GPU path passes xf/post per triangle. Fixture `we-puppeteff`, CPU `-510`..`-513`, GPU `-334`..`-337`. Corpus 309/309 open+compose.
- **M3.57 puppet .mdl leftover variants + child particle flags (0.119.0)**: corpus `puppet .mdl skipped (invalid animation clip)` 3 -> 2 and `(unknown submesh kind)` 2 -> 0; `particle layer skipped (child particle system flags/control points unsupported)` 2 -> 0. Parser consumes variable-length zero padding (5/6/30 bytes) between MDLA clips and accepts submesh kind 4 as a renderable triangle mesh; child systems accept `flags`/`controlpointstartindex` (control points remapped into the parent, operator control IDs shifted). Fixtures `we-mdlleft`, `we-pchildflags`. Corpus 309/309 open+compose, 0 fail, 65 unsupported-effect scenes.
- **Segunda fase (0.119.0)**: M3.49 parser JSON tolerante; M3.50 emisores `duration`/`flags` e
  inicializadores `mapsequence*`; M3.51 hijos de partículas (`scale`/`angles`, `probability`)
  y `orientation`; M3.52 tope de texturas 100M px, MP4 embebidos a no soportado, `sound` en
  silencio; M3.53 partículas `REFRACT` (fondo en CPU, `ps_refract` + `rt_snap` en GPU);
  M3.54 variantes `.mdl` (v16 `vflags`, v13 `MDLS` sin cola); M3.55 modelos binarios `MDLV`
  a `Model3D` (pose de reposo); M3.56 Pulse/ColorKey sobre puppets; M3.57 restos `.mdl` y
  flags de hijos de partículas. Corpus: 309/309 abren+componen, 0 fallos; 65 escenas con
  efectos no soportados (todos shaders GLSL de Workshop, track separado). Restos no-efecto:
  shader aproximado 281, efectos espaciales en puppet 36, animaciones Z ignoradas 21,
  texturas MP4 embebidas 17, objetos sin payload 8, solidos sin tamaño 4 (grupos),
  clips de animación corruptos 2.
- **M3.58 Workshop shader effects pack 1 (0.120.0)**: primer slice del track de shaders custom de Workshop. Deteccion del layout real (material indirection, .frag/.vert auto, includes, combos, alias). Fixture we-wshader1 + selftests CPU -522..-525, GPU -346..-349. Corpus: 309/309, 0 fallos; 65 -> 0 escenas con efectos no soportados.
- **M3.59 Workshop shader effects pack 2 (0.121.0)**: varying vecN con precision; funciones helper void con out/inout; variables globales no-const; sufijos de literales; `%=` y asignacion encadenada a matrices; sampler2D en vertex; sentencias de expresion. Fixture we-wshader2 + selftests CPU -526..-529, GPU -350..-353. Corpus: 309/309, 0 fallos; escenas con `custom shader ... ignored` 43 -> 34.
- **M3.60 Workshop shader effects pack 3 (0.122.0)**: arrays de textures por slot, multi-decl, sentencias vacias, alias de arrays, macros con signo, a_TexCoord*. Fixture we-wshader3 + selftests CPU -530..-533, GPU -354..-357. Corpus: 309/309, 0 fallos; escenas con `custom shader ... ignored` 34 -> 0.
- **M3.61 spatial effects on puppet layers (0.123.0)**: puppet layers now apply the spatial UV-displacement stage (waterwaves, shake, foliage sway, waterripple, perspective, fisheye, fire, depth parallax, swing, transform, iris, twirl, spin, scroll; plus filmgrain/clouds/nitro/watercaustics colour stages) before sampling the mesh texture, with interpolated mesh UV; GPU binds the matching aux textures. Unsupported spatial/fullscreen kinds (blur, shine, godrays, reflection, edgedetection, bokeh, motionblur, vhs colour pass, custom shaders) keep a narrowed diagnostic. Fixture `we-puppetfx`, CPU -534..-536, GPU -358..-360. Corpus: 309/309, 0 fail; puppet-effect diagnostic 24 -> 5 objects.
- **Tercera fase (0.123.0)**: track de shaders GLSL de Workshop (M3.58 deteccion
  effect.json→material→shader + includes + combos; M3.59 varying vecN, helpers void,
  globales, literales, %=, samplers en vertex; M3.60 sampler arrays/indice, multi-decl,
  sentencias vacias, alias de arrays, macros con signo, a_TexCoord) y M3.61 efectos
  espaciales sobre puppets en CPU/GPU. Corpus: 309/309 abren+componen, 0 fallos,
  0 efectos no soportados, 0 shaders ignorados; restan efectos de puppet no espaciales
  (8 objetos), texturas MP4 embebidas (17), animaciones Z (19), objetos sin payload (8),
  solidos sin tamano (4 grupos), 2 clips .mdl corruptos, y los 281 shaders de material no
  stock aproximados como imagen (por diseno).
- **M3.62 non-spatial effects on puppet layers (0.124.0)**: blur (incl. bokeh/motionblur), shine, godrays, reflection, edgedetection, vhs colour pass and custom shaders now apply to puppet layers on CPU and GPU; puppet-effect diagnostic 8 -> 0. Fixture `tests/fixtures/we-puppetfx2`, CPU selftest -537..-540, GPU -361..-364.
- **M3.63 embedded MP4 video textures (0.125.0)**: TEX-wrapped MP4 textures decode via Media Foundation and render as animated textures looping by scene time; corpus 309/309, 0 fail; `embedded MP4 texture is unsupported` 17 -> 0. Fixture `tests/fixtures/we-mp4tex`, CPU -541..-544, GPU -365..-368.
- **M3.64 remaining small diagnostics cleanup (0.126.0)**: unsupported-object x8, multi-renderer particle x2, missing-clip x4, invalid ortho x1, additive blending handled; colorBlendMode 26 deferred. Fixture `we-misc64`, CPU -545..-548, GPU -369..-372. Corpus 309/309, 0 fail.
- **M3.65 material shaders (0.127.0)**: composelayer (177) + passthrough (94) silenced (identity); workshop tint/custom_tint (10) kept. Fixture we-matshader, CPU -549..-552, GPU -373..-376. Corpus 309/309, close_toimated 281 -> 10.
- **M3.66 host state/control (0.128.0)**: hostctl.blood module (HostState JSON, freshness, state/cmd paths, write/clear/read, send/take_commands/split_commands, now_ms); live/video/scene hosts write host.json, refresh heartbeat ~250ms, poll host.cmd (toggle_pause/next/stop/volume N); fb_win_set_volume C++ sets MF audio volume; CLI status/stop; blood test 69/69; probe rc=0; corpus 309/309. Live smoke skipped.
- **M3.67 preview CLI (0.129.0)**: `frame-blood preview` renders scene/image/video to raw BGRA via fb_win_preview (CPU scene compose at time T, WIC image decode, MF video frame) with center-crop cover scaling; CLI parse + VM tests; fixture we-preview; selftests -553..-556; probe rc=0; corpus 309/309. Live smoke skipped.
- **M3.68 UI pure modules (0.130.0)**: `uiapp/sources.blood` (SourceSpec, Entry, default_sources/sources_for, apply_settings, scan, filter, counts), `uiapp/preview.blood` (PREVIEW_W/H, cache_dir, cache_key FNV-1a, ensure_preview), `uiapp/settings.blood` (Settings + ui.json load/save with defaults). Reuses root `frame_blood.hostctl`. blood test 85/85. No C++ changes; probe/corpus 309/309. Live smoke skipped.
- **M3.69 redesigned BloodHeroUI panel (0.131.0)**: `uiapp/panel.blood` + `uiapp/main.blood` drive `ui.app.Runner` (external previews slots 1/2), Home/Library/Settings, host tick/controls, settings persistence. blood check/test 85/85, builds ok. Live visual smoke left to user.
- **M3.73 Wallpaper Engine-like layout + app icon (0.135.0)**: sidebar Installed/Sources/Settings, 4x3 grid + detail pane, display chips, Now Playing status box, Sources/Settings views, app icon via fb_win_set_window_icon + assets/frame-blood.ico; tests 89/89; builds green.
- **M3.72 monitor target, starting/applied states, 512px previews, project titles (0.134.0)**: titles fix, 512x288 previews, `--monitor N`, display chips, Starting…/Applied states, static-applied card, persisted settings; tests 89/89; builds green.
- **M3.71 Mission Control gallery redesign (0.133.0)**: uiapp/panel.blood redesigned as gallery world per `.impeccable/surfaces/uiapp-panel-blood.md` + PRODUCT.md: slim Now Playing dock (thumbnail slot 11, status capsule, transport, volume, search, Settings gear), capsule kind/source filters, 5x2 paginated plate grid (slots 1-10) with ruled caption strips, selected tile accent ring + Play/Apply, progressive preview loading one per tick, Settings view behind gear (appearance/startup/library/rotation+volume/about), accent discipline; Blood check/test 88/88; builds green; visual check by user.
- **M3.70 native Explorer file/folder pickers (0.132.0)**: native `fb_win_pick_folder`/`fb_win_pick_file` in `c/win_desktop.cpp` (IFileOpenDialog with SHBrowseForFolder/GetOpenFileName fallback, COM STA handling), `win.pick_folder`/`pick_file` wrappers, Browse buttons in Open anything/Add folder/Rotation/Settings, Library default tab; builds/check/tests green; GUI smoke left to user.
- **M3.76 stock pulse audio-response + opacity mask + chained stages (0.138.0)**: root cause of Workshop scene 1705122927 "Astronaut - [Audio Responsive]" cyan-washing at t>0: M3.9 pulse ignored `AUDIOPROCESSING` (always time-sin), opacity masks (`textures[2]`) and chained instances (single last-wins `ColorPost` slot). Parser now reads `AUDIOPROCESSING` combo (0..3), audio keys (`ui_editor_properties_audio_amount`/`audioamount`, `audio_bounds`/`audiobounds` default 0.5 1, `audio_exponent`/`audioexponent`/`audio_power`, `frequency_min`/`frequencymin`, `frequency_max`/`frequencymax` clamped 0..15), `noise_amount`/`noiseamount`, `noise_speed`/`noisespeed`, auto-`MASK` opacity mask from `textures[2]` (raw .r) and time-branch noise from `textures[1]` (default `util/noise`); short keys and `we-pulse` unchanged. `ColorPost` holds `PulseStage[kMaxPulseStages=8]` (list order, cap 8); CPU `fb_xf_apply_d` applies each stage (`ApplyBlending(rgb*tintlow, rgb*tinthigh, k)`, `PULSEALPHA`, mask mix `mix(previous_sample, albedo, mask)` at layer UV - WE `pulse.vert` scales mask UV by mapped/physical resolution to skip power-of-two padding and our loader crops to the mapped region, so layer UV spans the mask); `fb_layer_look` k = audio branch (`fb_audio_view` bands mapped bin/15 <0.34 bass, <0.67 mid, else treble over frequency range -> `smoothstep(audio_bounds)` -> `saturate(pow(., exponent))*amount`, no power/noise, silence -> 0) or time branch (`sin + noise texture term` then `pow(., power)`). GPU: `cb_color` replaces 3 `prow` rows with `prs[24]` after the blend rows (ByteWidth 1728 -> 2064, 516 floats = 129 float4 rows; 3 rows/stage: low.rgb+high.r, high.gb+k+mode, flags+mask UV scale), masks bound at `t61..t68` via shared wrap-linear `smp15` (resolved per `DrawItem`/`RefDraw`), HLSL loops the stages with the same mask mix. Fixture `tests/fixtures/we-pulseaudio` (`tools/make_pulseaudio_fixture.ps1`, oracle `tools/calc_pulseaudio.js`): solid 200,80,40 layer with chained time pulse (mask left -> 255,160,80) + audio pulse (`AUDIOPROCESSING 3`, freq 0..5, bounds 0..0.25, exponent 1.5, tint high 0.1 0.1 1, mask right; silence -> base 200,80,40; 100 Hz feed -> tinted right half), CPU selftests -557..-560, GPU-vs-CPU -377..-380 at 256x144. Real scene: t=0/t=1 dark astronaut (mean RGB 19.8,25.9,35.2; broken t=1 was 177,211,217), GPU vs CPU mean diff 0.02; preview matches CPU exactly. Probe scene+gpu rc=0; blood check/test 111/111; builds green; corpus 309/309, 0 fail (average mean 63.26). Live/GUI smoke skipped (desktop in use).
- **M3.75 Online section: Wallhaven + curated GitHub static wallpapers (0.137.0)**: `frame-blood fetch <url> --out <file>` (C++ `fb_win_http_get` via WinHTTP + `winhttp.lib`: user agent "frame-blood/0.137", AUTOMATIC_PROXY fallback DEFAULT_PROXY, WinHttpCrackUrl, HTTPS, WINHTTP_FLAG_REFRESH, redirects always, timeouts 10/10/15/30s, status 200 else `-100-status`, 64KB chunks to `.part`, 200MB cap, MoveFileExW replace, `.part` cleanup, null/bad URL safe; `win.http_get`; CLI `Fetch { url, out }` with tests; `run_fetch` mkdir parent via normalized `/` then `std.path.parent`; `fb_win_file_delete`/`win.file_delete` for temp cleanup); `uiapp/online.blood` pure module (provider/sort/resolution options, `url_encode`/`encode_path`, `wallhaven_url`, `parse_wallhaven` via `@derive(std.Json)` with defaults, `GhRepo`/`github_repos` verified 2026-12-30: D3Ext/aesthetic-wallpapers@main images/ 378 imgs, linuxdotexe/nordic-wallpapers@master wallpapers/ 236 imgs, AngelJumbo/gruvbox-wallpapers@main wallpapers/ 569 imgs, `github_tree_url`/`github_raw_url`/`github_cache_name`, `parse_github_tree` filter+sort, `filter_items`, `sanitize_file_name`, `apply_file_name`, `dedupe_name`); Settings `wallhaven_api_key` default "" + Online card; sidebar Online (Globe) between Installed and Sources; Online view provider chips, Wallhaven query/sort/size/Search + server paging (24 results = two 12-tile pages), GitHub repo chips + Load/Refresh + cache under `%LOCALAPPDATA%\frame-blood\online\gh-<owner>-<repo>.json` + offline-copy fallback + client filter/paging, 4×3 grid with slots 1–12 and detail slot 13 (`on:<cache_key>` slot keys), progressive thumbnail pipeline (download to `online/tmp`, `preview.preview_file` 512×288, cache `online/thumbs/<key>.rgba`, temp cleanup), Apply (`online/applying` state scheduled frame, download full image to `Pictures\frame-blood` dedupe names, `apply_static`, persist `last_image_path`, refresh library entries, toasts); states (hint, Searching…/Loading…, error line + toast keeping previous results, No wallpapers found, Preview unavailable); 111 VM tests green; builds green; visual check by user.
- **M3.74 independent wallpapers per display (0.136.0)**: per-target host files (host-<N>.json/cmd, monitor 0 = host.json/cmd), HostState.token + clear_state_for token check, read_states/status/stop across hosts, C++ single-instance mutex removed for per-display host processes, UI display chips + per-display status rows + target selection, Play stops overlapping hosts and spawns --monitor N, per-target pending state, Now Playing routes commands to the effective host via send_to; tests 96/96; builds green; visual check by user.
- **M3.77 RG88 albedo textures use WE rrrg conversion (0.139.0)**: root cause of Workshop scene 2795279071 "[Naruto]wind" pink/washed render (avg 218,154,208): its additive `Light shafts 1` particles use a stock RG88 texture (`materials/particle/light/light_shafts_6.tex`, TEXI format 8, `"format":"rg88"`, `alphachannelpriority`), but stock `genericparticle.frag` converts RG88 albedo via `ConvertTextureFormat()` -> `_sample.rrrg` (RGB = R luminance, A = G) while we decoded raw `(R,G,0,255)` (opaque red/green blocks). `Texture.src_format` records the raw TEXI format (0 for embedded decodes); decode stays raw `(R,G,0,1)` so normal-map readers (`sys.normal_tex`, particle/effect normals) are untouched; `fb_rg88_to_albedo()` + `fb_texture_albedo()`/`fb_load_texture_albedo()` return a cached converted copy `(R,R,R,G)` (raw texture kept in `TexCache::ok`, copies in `TexCache::albedo` keyed by raw Texture*) used for particle `ps->tex`, model3d part textures, puppet channel textures and image layers; GPU uploads the converted copy (SRV keyed by Texture*). Fixture `tests/fixtures/we-rg88` (`tools/make_rg88_fixture.ps1`: 8x8 RG88 TEXB0001, left R=200,G=128, right R=100,G=64; additive genericparticle sprite rate 22/maxcount 1 at world 32,18 size 16, t=0.5; oracle `tools/calc_rg88.js`: left 126,151,177 right 51,76,102 bg 26,51,77, old raw decode 226,179,77 / 126,115,77); CPU selftests -561..-564, GPU-vs-CPU -381..-384 at 256x144. Real scene 960x540: before avg 218,154,208, after 93.7,154.3,212.3 CPU / 93.5,154.3,211.9 GPU (blue-sky beach, subtle light shafts, matches preview.gif; preview byte-identical to CPU compose); probe rc=0/0; blood check/test 111/111; builds green; corpus 309/309 0 fail (avg mean 63.26 -> 62.34, 59 scenes changed); GUI smoke skipped (desktop in use).
- **Remaining (not yet implemented)**: stock WE shader/effect pipeline (user's WE `assets/`
  dir + stock genericimage2 and full WE dialect; frame-rust reaches ~94.8% of stock shaders -
  very large; current custom shader subset supports simple fragment post-effects only);
  SceneScript (embedded QuickJS; full JS/closure semantics, user/local module imports,
  scene-global scripts, engine.animate); puppet `.mdl`
  skinning; 3D models/lighting; audio reactivity (WASAPI loopback + FFT); MP4-in-TEX textures;
  real-scene validation corpus (20-30 Workshop scenes on the owner machine, log skipped
  features).

### Separate tracks (not blocking M3.1)
- **Web wallpapers**: WebView2 host + minimal WE JS API shim (separate track, Windows).
- **Live2D**: Cubism Core SDK (proprietary license) — independent decision.
- **Linux**: X11 verification/click-through, Wayland layer-shell, Linux video (mpv/GStreamer),
  mixed playlists — paused until Arch/Ryoku (`docs/linux-status.md`).
- **Packaging**: release workflow `.github/workflows/release.yml` builds Windows/Linux artifacts.

## Suggested execution order

1. M3.0.1 polish + infra polish — **done (0.12.0)**: parallax, tick/30 fps, tray pause,
   `scene --resume`, single-instance, autostart, lock-screen pause, notices, release workflow.
2. M3.1a GPU quad pipeline — **done (0.13.0)**: D3D11 renderer in `win_scene`, host RTV path,
   GPU-vs-CPU selftest (max diff 1 LSB) and live `scene` smoke.
3. M3.1b spritesheets/timeline - **done (0.14.0)**: TEXS multi-image spritesheets, timeline
   keyframes (loop/single/mirror, easing/magic/linear, relative), host clock with pause reuse.
4. M3.1c effects whitelist + particles subset - **done (0.15.0)**: tint/opacity/brightness/scroll/
   blur effects with diagnostics; particle CPU subset shared by CPU and GPU presenters.
5. M3.2 deep compatibility - **started (0.16.0)**: M3.2a text layers (GDI, 4x supersample) and M3.2b animated effect values done; stock shaders/SceneScript/puppet/3D/audio remain go/no-go.

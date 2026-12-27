/* frame-blood Wallpaper Engine scene renderer (M3.0 / M3.0.1 / M3.1a / M3.1b / M3.1c / M3.2a-b).
 *
 * Clean-room implementation from the format notes in docs/m3-scenes-research.md:
 *   - PKG container (scene.pkg) or loose files relative to the project directory
 *   - .tex textures (RGBA8888, RG88, R8, BC1/BC2/BC3, raw LZ4 block mips)
 *   - scene.json + model JSON + material JSON (minimal JSON parser)
 *   - CPU compositor: solid fills and textured quads with origin / size / scale /
 *     z-rotation / alpha / color / parent transforms, drawn in object order over the
 *     scene clear color, cover-fitted to the output.
 *   - cursor parallax: objects with `parallaxDepth` shift by depth * camera amplitude *
 *     normalized cursor; layers without parallaxDepth never move.
 *   - M3.1b playback: timeline animations on origin/scale/angles/color/alpha/brightness
 *     (channels c0..c3, cubic Hermite keys with enabled/magic/dragged handles, loop/single/
 *     mirror modes, wraploop, relative), and TEXS sprite-sheet frames (multi-image TEXB,
 *     corner + across + down frame vectors) when the material combo SPRITESHEET is 1;
 *     both sampled at the scene playback clock (fb_win_scene_set_time).
 *   - M3.1c subset: effects whitelist by stock path/material/definition name (tint, opacity,
 *     brightness, scroll, blur; parameters from passes[].constantshadervalues
 *     ui_editor_properties_*; unsupported effects are reported once and skipped) and a CPU
 *     particle system subset (boxrandom/sphererandom emitters, lifetime/size/alpha/color/
 *     velocity/rotation initializers, movement/alphafade/sizechange/alphachange/colorchange
 *     operators, genericparticle sprite renderer with additive/translucent blending and TEXS
 *     sprite sheets); deterministic 1/60 s simulation driven by the scene clock.
 *   - M3.2a text layers (Windows GDI): `text` + `font` + `pointsize` (scene units, rasterized
 *     at 4x supersampling) + `alignment` left/center/right rasterized into a white RGBA
 *     coverage-alpha texture and drawn as a regular image layer.
 *   - M3.2b animated effect values: effect constants may be bound `{value, animation}`
 *     timelines (tint color, opacity, brightness, scroll speed/repeat, blur scale).
 *   - M3.2c particle instance overrides: object `instanceoverride` factors/tints the system.
 *   - M3.2d GPU blur: D3D11 ping-pong RGBA8 targets + separable box-blur pixel shader (max
 *     radius 64, clamped edge sampling) matching the CPU running-sum blur; blur layers render
 *     offscreen, blur H then V, then composite premultiplied over the main target.
 *   - M3.2e particle oscillators: oscillatealpha/oscillatesize/oscillateposition with
 *     per-particle splitmix64 picks, fade envelopes and render-time position displacement.
 *   - M3.2f particle noise: gradient noise for turbulentvelocityrandom spawns and the
 *     turbulence operator, plus controlpointattract toward parsed control points.
 *   - M3.2g spritetrail renderer: velocity-stretched particle quads (length/minlength/
 *     maxlength, rot along velocity, anisotropic half_w/half_h in CPU and GPU paths).
 *   - M3.2h SceneScript subset: tiny JS interpreter for update(value) scripts bound to
 *     origin/scale/angles/color/alpha/brightness/visible, evaluated after timelines.
 *   - M3.2i ropetrail renderer: per-particle 32-sample position history drawn as a ribbon of
 *     stretched quads over the last `length` seconds in CPU and GPU paths.
 *   - M3.2j SceneScript for effect constants (tint/opacity/brightness/scroll/blur) and
 *     particle instanceoverride factors/colors, evaluated per frame/spawn/step.
 *   - M3.2k particle child systems: static / eventspawn / eventdeath / eventfollow children
 *     with origin/scale/angles transforms, family stepping and recursive CPU/GPU rendering.
 *   - M3.2l SceneScript context: project.json userProperties, scriptproperties user binding,
 *     thisLayer/thisScene in layer, effect and particle override scripts.
 *   - M3.2m audio reactivity: WASAPI loopback capture + 1024-pt FFT, bands bass/mid/
 *     treble/level exposed to SceneScript as audio.* / engine.audio.*.
 *   - M3.2n puppet .mdl warp meshes: MDLV/MDLS parser, default-pose bone skinning and
 *     CPU/GPU textured triangle rendering for model JSON "puppet" layers (no MDLA yet).
 *   - M3.2o puppet animations: MDLA clips + scene animationlayers (loop/mirror/single,
 *     override/additive), MDAT attachments on child layers, per-frame CPU/GPU poses.
 *   - M3.2p SceneScript animation control: thisLayer.getAnimationLayer(i) play/pause/stop/
 *     setFrame/getFrame/isPlaying + rate/blend/visible, member assignment, JS if/else fix.
 *   - M3.2q animation-layer fades: blendin/blendout/blendtime weights and rate/blend
 *     timeline bindings evaluated per frame (stateless and script-controlled layers).
 *   - M3.2r channelmap submeshes: MDLV kind-2 overlay submeshes weighted by MDLA extra
 *     tracks, composited over the primary puppet on CPU and GPU.
 *   - M3.2s state machines + blend parameters: clean-room model JSON statemachines,
 *     request/completion transitions with crossfade, 1D blend animations, SceneScript
 *     requestTarget/getState/getTarget/getAvailableTargetRequests/blend parameters.
 *   - M3.2t native color effects: hue/saturation/contrast/colorize affine 3x4 transforms
 *     (timelines/scripts, CPU solid/image/particles/puppets + GPU ColorParams cbuffer).
 *   - M3.2u more native effects: invert/vibrance/levels (affine + post-matrix vibrance in
 *     CPU and GPU cpad.x, timelines/scripts for invert/vibrance).
 *   - M3.2v more native effects: sepia/temperature affine matrices, posterize (cpad.y) and
 *     threshold (cpad.z/w) post stages in CPU and GPU.
 *   - M3.2w directional blur: single-pass spatial blur along an angle/length using the
 *     blur ping-pong targets (CPU bilinear taps + GPU ps_blur dir vector).
 *   - M3.2x glow: blurred copy added additively over the canvas followed by the sharp layer
 *     (scale/intensity constants; CPU blur+add and GPU blend_add composite).
 *   - M3.2y bloom: bright-pass threshold (ColorPost bright_pass / GPU cpad.w mode 2) before
 *     the blur, additive halo and sharp layer.
 *   - M3.2z pixelate: block-centre snapping pass (CPU fb_pixelate, GPU ps_pixelate using
 *     cb_blur block size) between the blur-target render and composite.
 *   - M3.3a chromatic aberration: radial R/B channel split pass (CPU fb_chroma bilinear
 *     sampling, GPU ps_chroma with strength in cb_blur) on the blur targets.
 *   - M3.3b SceneScript cursor input: input.cursorScreenPosition/cursorWorldPosition/
 *     cursorLeftDown + engine.screenResolution, vec-like value.x/.y/.z/.w reads/writes;
 *     fb_win_scene_set_input feeds screen pixels + left button from the host; world cursor
 *     is derived from the cover-fit view in both CPU compose and GPU draw.
 *   - M3.3c SceneScript lifecycle: top-level module variables persist per script, init()
 *     and applyUserProperties(changedUserProperties) run once before the first update(),
 *     event-argument objects support property access + hasOwnProperty(); console.log no-op.
 *   - M3.3d timers + cursor events: arrow/function-expression closures, engine.setTimeout /
 *     setInterval on the scene clock (cancel handle), cursorDown/cursorUp/cursorClick with
 *     layer hit-testing/topmost/press-capture and cursorEvent worldPosition/localPosition.
 *   - M3.3e hover/drag cursor events: cursorEnter/cursorLeave/cursorMove with hover tracking,
 *     drag capture (only the pressed layer receives cursorMove while held) and leave/enter
 *     resynchronisation on release.
 *   - M3.3f shared + localStorage: scene-wide `shared` object (reset per open) and persisted
 *     `localStorage.get/set/delete/clear` (screen/global locations, JSON file per project).
 *   - M3.3g modules: `import * as X from 'WEMath'|'WEColor'|'WEVector'` built-in modules
 *     (smoothStep/mix/deg2rad/rad2deg, rgb2hsv/hsv2rgb/normalizeColor/expandColor,
 *     angleVector2/vectorAngle2) and top-level `export let/const/var`.
 *   - M3.4a custom shader subset: project-local effect `passes[].shader` (GLSL subset:
 *     uniforms/varying/sampler2D, swizzles, vecN, texture2D, math funcs, if/else) parsed to
 *     an AST, emitted as HLSL and compiled with D3DCompile on GPU, evaluated by a CPU
 *     reference interpreter for the CPU compositor.
 *   - M3.4b animated shader uniforms: constantshadervalues entries may bind timelines or
 *     SceneScript to shader uniforms (evaluated per frame for CPU reference and GPU cbuffer).
 *   - M3.4c shader chains: effect passes chain (pass N reads pass N-1 output as its primary
 *     sampler2D) and may bind up to 3 extra textures via passes[].textures.
 *   - M3.3h SceneScript objects: object literals, member read/write (reference semantics),
 *     new Vec2/Vec3/Vec4 constructors and object return values for vec properties.
 *   - M3.4d MP4 video textures: material texture entries ending in .mp4 are decoded with
 *     win_video.cpp (Media Foundation) and stepped by the scene clock (looping).
 *   - M3.3i engine.animate: per-layer tweens for alpha/brightness/origin/scale/color with
 *     duration, delay, easing, onComplete/onCancelled and a stop handle.
 *   - M3.3j ES library: array methods (push/pop/map/filter/forEach/...), string methods
 *     (split/toUpperCase/substring/...), JSON.stringify/parse with plain objects.
 *   - M3.4e shader loops/arrays: for loops, local fixed-size arrays, indexed reads/writes
 *     and float()/int() scalar casts in the custom shader subset (HLSL + CPU reference).
 *   - M3.4f shader control flow: while loops, break/continue, discard and gl_FragCoord in
 *     the custom shader subset (cleared pass targets make discard transparent on GPU/CPU).
 *   - M3.4g uniform arrays (constantshadervalues JSON arrays) and extra math builtins
 *     (atan/atan2, mod, normalize, distance, reflect, exp/exp2/log/log2, tan/asin/acos, sign, round).
 *   - M3.4h mat2 matrix type: column-major constructors, mat*mat/mat*vec/vec*mat, m[i] columns.
 *   - M3.4i mat3/mat4 matrices + matrix uniforms (row-per-slot cbuffer, column-major JSON values).
 *   - M3.4j user-defined helper functions: typed return/params, nested calls, loops/matrices in helpers.
 *   - M3.4k shader preprocessor (#define/#undef object-like macros) + file-scope const declarations.
 *   - M3.4l vertex-stage custom shaders: attribute/gl_Position/varying, vs_4_0 compile + CPU quad reference.
 *   - M3.4m shader preprocessor conditionals (#if/#ifdef/#elif/#else/#endif) + function-like macros.
 *   - M3.4n struct declarations: nested fields, constructors, member ops, struct params/returns.
 *   - M3.3k SceneScript project modules (import/export, private helpers) + scene-global scripts.
 *   - M3.5a 3D model layers: OBJ mesh, texture, TRS, pinhole perspective camera, flat directional light.
 *   - M3.5b multi-part 3D models: per-part TRS/material/texture, vn per-vertex smooth normals.
 *   - M3.7 real corpus compat: embedded FreeImage textures (WIC), stock WE assets fallback, project file resolution.
 *   - M3.8 particle flags >=2 ignored + _rt_FullFrameBuffer snapshot layers (CPU canvas + GPU CopyResource).
 *
 * Coordinates: Wallpaper Engine ortho scene units with the origin at the bottom-left of
 * the orthogonal projection ([0, width] x [0, height], +X right, +Y up). Objects are boxes
 * centered on `origin`; `angles[2]` is a counter-clockwise rotation in radians (WE stores
 * radians). The projection is scaled uniformly to cover the output and centered; +Y is
 * flipped to screen space.
 *
 * Parallax calibration (frame-blood's own constants, not pixel parity with WE):
 *   cursor_nx, cursor_ny are normalized to [-0.5, 0.5]: (0, 0) = monitor center,
 *   (+0.5, 0) = right edge, (0, +0.5) = bottom edge (Win32 screen cursor direction).
 *   layer offset in scene units (before rotation/scale/parent transforms, i.e. added to
 *   the composed world translation):
 *     dx = clamp(parallaxDepth.x * kParallaxAmplitudeUnits * cameraScale * cursor_nx)
 *     dy = -clamp(parallaxDepth.y * kParallaxAmplitudeUnits * cameraScale * cursor_ny)
 *   (negative Y because cursor +ny is screen-down while scene +Y is up).
 *   parallaxDepth is [x, y] (third component ignored) or a single number (both axes),
 *   clamped to +/-16; default [0, 0].
 *   cameraScale = clamp(cameraparallaxamount * cameraparallaxmouseinfluence, 0, 4),
 *   defaults 1 and 1. cameraparallaxdelay (seconds, default 0, max 5) applies an
 *   exponential cursor smoothing in fb_win_scene_compose; 0 = instant/deterministic.
 *   kParallaxAmplitudeUnits = 100 scene units; per-axis offset is clamped to
 *   +/-kMaxParallaxOffsetUnits = 200 scene units.
 *
 * No Wallpaper Engine assets are bundled; missing stock assets are reported in `diag`
 * and the affected layer is skipped.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque decoded scene (layers + decoded textures); open once, compose many times. */
typedef struct FbScene FbScene;

/*
 * Opens and decodes the scene in project directory `project_dir` (UTF-8 bytes, length
 * `dir_len`, not NUL-terminated). On success stores a new handle in `*out_scene`
 * (release with fb_win_scene_close) and returns 0.
 *
 * `diag` (optional) receives the same NUL-terminated '; '-separated notes as
 * fb_win_scene_render_bgra; diagnostics never make the call fail. On failure
 * `*out_scene` is NULL and a negative error code is returned:
 *   -1 invalid arguments
 *   -2 project directory not found or unreadable
 *   -3 scene.pkg malformed, scene.json missing or unreadable
 *   -4 scene.json invalid JSON / not an object
 *   -5 out of memory / internal error
 */
int32_t fb_win_scene_open(const uint8_t *project_dir, size_t dir_len, FbScene **out_scene,
                          char *diag, size_t diag_len);

/* Frees a scene handle from fb_win_scene_open (NULL is a no-op). */
void fb_win_scene_close(FbScene *scene);

/*
 * Composites a cached scene into `out_bgra` (top-down premultiplied BGRA,
 * out_w * out_h * 4 bytes, alpha forced to 255; the scene background is opaque) for the
 * normalized cursor position (cursor_nx, cursor_ny in [-0.5, 0.5], see parallax notes
 * above; values outside are clamped). Cheap enough for ~30 fps recomposition: layer
 * transforms and textures are cached, only the canvas is redrawn. Timeline animations and
 * TEXS sprite frames are evaluated at the scene playback clock (fb_win_scene_set_time).
 *
 * Returns 0 on success, -1 invalid arguments / output too large, -5 out of memory.
 * Debug hook: if FRAME_BLOOD_SCENE_DUMP names a file, the composited frame is written
 * there as a binary PPM (P6) for automated pixel checks.
 */
int32_t fb_win_scene_compose(FbScene *scene, double cursor_nx, double cursor_ny,
                             uint8_t *out_bgra, int32_t out_w, int32_t out_h);

/*
 * Compatibility one-shot: opens the scene, composites it at cursor (0, 0) and closes it.
 * Same arguments, diagnostics, return codes and FRAME_BLOOD_SCENE_DUMP hook as before.
 */
int32_t fb_win_scene_render_bgra(const uint8_t *project_dir, size_t dir_len,
                                 uint8_t *out_bgra, int32_t out_w, int32_t out_h,
                                 char *diag, size_t diag_len);

/* Runs in-process parser checks (LZ4 block, BC1 decode, JSON, path normalization, TEXS
 * frame table, timeline keyframe evaluation). Returns 0 when all pass, negative otherwise. */
int32_t fb_win_scene_selftest(void);

/* ---- M3.1b timeline + sprite playback ------------------------------------------------
 * Scenes keep a playback clock in seconds (starts at 0). fb_win_scene_set_time sets it;
 * every fb_win_scene_compose / fb_win_scene_gpu_draw samples timeline keyframes and TEXS
 * sprite-sheet frames at that time. The host advances the clock only while playing
 * (paused scenes hold their current frame). */
void fb_win_scene_set_time(FbScene *scene, double time_secs);
double fb_win_scene_get_time(const FbScene *scene);
/* 1 when the scene plays with time (any sprite layer or non-paused timeline; the host
 * should then present every frame even without cursor movement), 0 for static scenes and
 * scenes whose only timelines are start-paused (they hold frame 0). */
int32_t fb_win_scene_is_animated(const FbScene *scene);

/* ---- M3.3b SceneScript cursor input + view size ------------------------------------
 * fb_win_scene_set_input feeds the cursor position in output pixels relative to the
 * wallpaper area's top-left (x right, y down) and whether the left mouse button is down.
 * Scripts read input.cursorScreenPosition (those pixels), input.cursorWorldPosition
 * (cover-fit scene units, x right / y up from the bottom-left of the scene, z = 0),
 * input.cursorLeftDown, and engine.screenResolution (last output size in pixels).
 * Defaults to (0,0), button up, so selftests stay deterministic without a host. */
void fb_win_scene_set_input(FbScene *scene, double screen_x, double screen_y, int32_t left_down);

/* ---- M3.3f SceneScript shared + localStorage ----------------------------------------
 * `shared` is a per-scene object shared by all scripts (fresh empty on every open).
 * `localStorage.get(key, location?) / set(key, value, location?) / delete / clear` store JSON
 * values (numbers, booleans, strings, arrays) in per-project files under
 * %LOCALAPPDATA%/frame-blood/scene-storage/<hash>.json (two locations: "screen" default and
 * "global"; localStorage.LOCATION_GLOBAL / LOCATION_SCREEN; <= 100,000 JSON bytes each).
 * fb_win_scene_set_storage_dir overrides the storage directory (tests/tools; empty resets). */
void fb_win_scene_set_storage_dir(const char *dir);

/* ---- M3.2m audio reactivity (WASAPI loopback + FFT) --------------------------------
 * Bands: bass (20-200 Hz), mid (200-2000 Hz), treble (2000-12000 Hz) and level (2*RMS),
 * each clamped to [0,1]; exposed to SceneScript as audio.bass/mid/treble/level and
 * engine.audio.* (in layer scripts, effect scripts and particle override scripts).
 * fb_win_scene_audio_feed: analyze interleaved float PCM (channels averaged to mono;
 *   one Hann-windowed 1024-sample FFT per complete window; immediate rise, 0.8 per-window
 *   decay). Deterministic; returns 0 or negative on invalid arguments.
 * fb_win_scene_audio_get: copy current smoothed bands into out4 = {bass,mid,treble,level}.
 * fb_win_scene_audio_start: start the background WASAPI loopback capture thread on the
 *   default render endpoint (shared mode, mix format float32 or PCM16). Returns 0 when
 *   the thread started (capture failures just leave bands at 0); idempotent.
 * fb_win_scene_audio_stop: stop and join the capture thread (fb_win_scene_close does too). */
int32_t fb_win_scene_audio_feed(FbScene *scene, const float *interleaved, int32_t frames, int32_t channels,
                                int32_t sample_rate);
int32_t fb_win_scene_audio_get(const FbScene *scene, double *out4);
int32_t fb_win_scene_audio_start(FbScene *scene);
void fb_win_scene_audio_stop(FbScene *scene);

/* ---- M3.1a GPU scene renderer (Direct3D 11) --------------------------------------
 * Opaque pointers keep this header independent of d3d11.h:
 *   d3d_device  = ID3D11Device*
 *   d3d_context = ID3D11DeviceContext*
 *   rtv         = ID3D11RenderTargetView* (already bound-size = out_w x out_h)
 *
 * fb_win_scene_gpu_prepare: creates shaders, input layout, blend states and one
 *   shader-resource-view / texture per layer texture used by `scene` on the given
 *   device/context. Idempotent for the same device; safe to call once after open.
 *   Returns 0 on success, negative on failure (caller falls back to the CPU path);
 *   optional `diag` gets a NUL-terminated note.
 * fb_win_scene_gpu_draw: clears `rtv` to the scene clear color and draws every
 *   supported layer as a quad in object order with the same transforms, alpha/tint/
 *   brightness and cursor parallax as fb_win_scene_compose, using premultiplied
 *   alpha blending (ONE, INV_SRC_ALPHA). It does not call Present. Returns 0 on
 *   success, negative if not prepared or on device error.
 * fb_win_scene_gpu_release: frees GPU objects created for `scene` (safe on NULL or
 *   unprepared scenes; fb_win_scene_close must call it).
 * fb_win_scene_gpu_selftest: opens the project at project_dir, prepares GPU state on
 *   a headless D3D11 device, renders a small offscreen target at cursor (0,0), reads
 *   it back and compares against fb_win_scene_compose (returns 0 when within
 *   tolerance, negative otherwise). Used by tests; not needed on the hot path.
 */
int32_t fb_win_scene_gpu_prepare(FbScene *scene, void *d3d_device, void *d3d_context,
                                 char *diag, size_t diag_len);
int32_t fb_win_scene_gpu_draw(FbScene *scene, void *d3d_context, void *rtv,
                              int32_t out_w, int32_t out_h, double cursor_nx, double cursor_ny);
void fb_win_scene_gpu_release(FbScene *scene);
int32_t fb_win_scene_gpu_selftest(const uint8_t *project_dir, size_t dir_len);

#ifdef __cplusplus
}
#endif

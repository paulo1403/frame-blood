/* frame-blood static Wallpaper Engine scene renderer (M3.0).
 *
 * Clean-room implementation from the format notes in docs/m3-scenes-research.md:
 *   - PKG container (scene.pkg) or loose files relative to the project directory
 *   - .tex textures (RGBA8888, RG88, R8, BC1/BC2/BC3, raw LZ4 block mips)
 *   - scene.json + model JSON + material JSON (minimal JSON parser)
 *   - static CPU compositor: solid fills and textured quads with origin / size / scale /
 *     z-rotation / alpha / color / parent transforms, drawn in object order over the
 *     scene clear color, cover-fitted to the output.
 *
 * Coordinates: Wallpaper Engine ortho scene units with the origin at the bottom-left of
 * the orthogonal projection ([0, width] x [0, height], +X right, +Y up). Objects are boxes
 * centered on `origin`; `angles[2]` is a counter-clockwise rotation in radians (WE stores
 * radians). The projection is scaled uniformly to cover the output and centered; +Y is
 * flipped to screen space.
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

/*
 * Renders the static scene in the project directory `project_dir` (UTF-8 bytes, length
 * `dir_len`, not NUL-terminated) into `out_bgra` (top-down premultiplied BGRA,
 * out_w * out_h * 4 bytes, alpha forced to 255; the scene background is opaque).
 *
 * `diag` (optional, `diag_len` bytes) receives a NUL-terminated '; '-separated list of
 * human-readable notes about skipped layers, unsupported features and missing assets.
 * Diagnostics never make the call fail: layers are skipped and the rest is rendered.
 *
 * Returns 0 on success (including partial renders with diagnostics), or a negative fatal
 * error code:
 *   -1 invalid arguments / output too large
 *   -2 project directory not found or unreadable
 *   -3 scene.pkg malformed, scene.json missing or unreadable
 *   -4 scene.json invalid JSON / not an object
 *   -5 out of memory / internal error
 *
 * Debug hook: if the environment variable FRAME_BLOOD_SCENE_DUMP names a file, the
 * composited frame is also written there as a binary PPM (P6) for automated pixel checks.
 */
int32_t fb_win_scene_render_bgra(const uint8_t *project_dir, size_t dir_len,
                                 uint8_t *out_bgra, int32_t out_w, int32_t out_h,
                                 char *diag, size_t diag_len);

/* Runs in-process parser checks (LZ4 block, BC1 decode, JSON, path normalization).
 * Returns 0 when all pass, negative otherwise. */
int32_t fb_win_scene_selftest(void);

#ifdef __cplusplus
}
#endif

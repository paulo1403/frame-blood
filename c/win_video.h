/* frame-blood Windows video decoder (Media Foundation -> top-down BGRA). */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FbVideo FbVideo;

/*
 * Opens the first video stream of `utf8_path` as RGB32. Returns 0 on success, negative on error.
 * `volume` is 0-100; 0 keeps the video muted and creates no audio client or audio decoder.
 */
int fb_video_open(FbVideo **out, const char *utf8_path, int volume);
/* Opens a video from an in-memory buffer (the buffer must remain valid for the
 * lifetime of the returned FbVideo). No audio. */
int fb_video_open_mem(FbVideo **out, const void *data, size_t size);
int fb_video_width(FbVideo *v);
int fb_video_height(FbVideo *v);
double fb_video_fps(FbVideo *v);
/*
 * Prefetches the next video sample and reports its presentation timestamp in milliseconds
 * relative to the start of the current loop (first frame after open/restart = 0).
 * Returns 0 on frame, 1 on end of stream, negative on error.
 */
int fb_video_next_pts_ms(FbVideo *v, double *pts_ms);
/*
 * Decodes the prefetched frame into `dst_bgra` (top-down BGRA, opaque alpha, width*height*4 bytes).
 * Returns 0 on frame, 1 on end of stream, negative on error.
 */
int fb_video_read_frame(FbVideo *v, unsigned char *dst_bgra);
/* Seeks video and audio back to 0 together and resets the loop epoch for looping. */
void fb_video_restart(FbVideo *v);
/* Seeks the reader to `seconds` (clamped to >= 0) and resets loop/epoch state. */
int fb_video_seek(FbVideo *v, double seconds);
/* Non-blocking WASAPI feed step. Stops feeding when audio hits EOF until the next restart. */
void fb_video_audio_feed(FbVideo *v);
/* Pauses/stops or resumes the audio client with the video pause policy. */
void fb_video_audio_pause(FbVideo *v, int paused);
/* Sets the master volume (0..100) on the video's audio session, if any. Returns 0 on
   success or no-op (no audio active). */
int fb_video_set_volume(FbVideo *v, int volume);
void fb_video_close(FbVideo *v);

#ifdef __cplusplus
}
#endif

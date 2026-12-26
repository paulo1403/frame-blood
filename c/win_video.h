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
int fb_video_width(FbVideo *v);
int fb_video_height(FbVideo *v);
double fb_video_fps(FbVideo *v);
/*
 * Decodes the next frame into `dst_bgra` (top-down BGRA, opaque alpha, width*height*4 bytes).
 * Returns 0 on frame, 1 on end of stream, negative on error.
 */
int fb_video_read_frame(FbVideo *v, unsigned char *dst_bgra);
/* Seeks back to the start of the stream for looping. */
void fb_video_restart(FbVideo *v);
/* Non-blocking WASAPI feed step (loops audio on EOF). No-op when muted/no audio. */
void fb_video_audio_feed(FbVideo *v);
/* Pauses/stops or resumes the audio client with the video pause policy. */
void fb_video_audio_pause(FbVideo *v, int paused);
void fb_video_close(FbVideo *v);

#ifdef __cplusplus
}
#endif

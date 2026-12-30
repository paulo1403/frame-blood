/*
 * frame-blood Windows video decoder using Media Foundation (built into Windows 10/11).
 * Decodes the first video stream to MFVideoFormat_RGB32 frames and copies them into a
 * caller-provided top-down BGRA buffer.
 */
#include "win_video.h"
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <shlwapi.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cmath>

/* WASAPI shared-mode PCM playback fed from a second Source Reader (16-bit 48k stereo). */
struct FbAudio {
    IMFSourceReader *reader;
    IAudioClient *client;
    IAudioRenderClient *render;
    ISimpleAudioVolume *volume;
    UINT32 buffer_frames;
    unsigned char *pending; /* decoded PCM not yet queued into WASAPI */
    size_t pending_len;
    size_t pending_off;
    int started;
    int failed;
    int ended; /* audio EOF reached; wait for the video loop restart */
};

struct FbVideo {
    IMFSourceReader *reader;
    int width;
    int height;
    int stride; /* signed bytes per row (negative = top-down from MF) */
    double fps;
    FbAudio *audio; /* NULL when volume == 0 or the file has no audio stream */
    /* one sample decoded ahead so the host can pace by its presentation timestamp */
    IMFSample *pending_sample;
    LONGLONG pending_ts;
    double pending_pts_ms;
    int eof;
    int have_epoch;
    LONGLONG epoch_100ns;
    double last_pts_ms;
    int have_last_pts;
};

static int fb_mf_started = 0;

static int fb_video_ensure_mf(void) {
    if (fb_mf_started) return 0;
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) {
        fprintf(stderr, "frame-blood: MFStartup failed (0x%08lx)\n", (unsigned long)hr);
        return -1;
    }
    /* Best effort: needed for MMDeviceEnumerator; MF may already have initialized COM. */
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    fb_mf_started = 1;
    return 0;
}

static wchar_t *fb_utf8_to_wide(const char *utf8_path) {
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, NULL, 0);
    if (wlen <= 0) return NULL;
    wchar_t *wpath = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wlen);
    if (!wpath) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, wpath, wlen);
    return wpath;
}

/* ---------------- optional audio (WASAPI shared mode) ---------------- */

#define FB_AUDIO_RATE 48000
#define FB_AUDIO_BLOCK 4 /* 2ch * 16-bit */

static void fb_audio_close(FbAudio *a) {
    if (!a) return;
    if (a->client) {
        if (a->started) a->client->Stop();
        a->client->Release();
    }
    if (a->render) a->render->Release();
    if (a->volume) a->volume->Release();
    if (a->reader) a->reader->Release();
    if (a->pending) free(a->pending);
    free(a);
}

static int fb_audio_fill_pending(FbAudio *a) {
    for (int tries = 0; tries < 8; tries++) {
        DWORD stream = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        HRESULT hr = a->reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0,
                                           &stream, &flags, &ts, &sample);
        if (FAILED(hr)) {
            a->failed = 1;
            return 0;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            /* Audio never loops on its own: mark ended and leave sample (if any) pending. */
            a->ended = 1;
            if (!sample) return 0;
        }
        if (!sample) continue;
        IMFMediaBuffer *buf = NULL;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) {
            sample->Release();
            return 0;
        }
        BYTE *ptr = NULL;
        DWORD len = 0;
        hr = buf->Lock(&ptr, NULL, &len);
        if (SUCCEEDED(hr)) {
            len -= len % FB_AUDIO_BLOCK;
            if (len > 0) {
                unsigned char *np = (unsigned char *)malloc(len);
                if (np) {
                    memcpy(np, ptr, len);
                    if (a->pending) free(a->pending);
                    a->pending = np;
                    a->pending_len = len;
                    a->pending_off = 0;
                }
            }
            buf->Unlock();
        }
        buf->Release();
        sample->Release();
        if (a->pending && a->pending_off < a->pending_len) return 1;
        if (a->ended) return 0;
    }
    return 0;
}

/* Queue decoded PCM into the WASAPI buffer without blocking. */
static void fb_audio_feed(FbAudio *a) {
    if (!a || a->failed || a->ended || !a->started) return;
    UINT32 padding = 0;
    if (FAILED(a->client->GetCurrentPadding(&padding))) { a->failed = 1; return; }
    if (padding >= a->buffer_frames) return;
    if (!a->pending || a->pending_off >= a->pending_len) {
        if (!fb_audio_fill_pending(a)) return;
    }
    UINT32 avail = a->buffer_frames - padding;
    UINT32 frames = (UINT32)((a->pending_len - a->pending_off) / FB_AUDIO_BLOCK);
    if (frames > avail) frames = avail;
    if (frames == 0) return;
    BYTE *data = NULL;
    HRESULT hr = a->render->GetBuffer(frames, &data);
    if (FAILED(hr)) return;
    size_t bytes = (size_t)frames * FB_AUDIO_BLOCK;
    memcpy(data, a->pending + a->pending_off, bytes);
    a->pending_off += bytes;
    hr = a->render->ReleaseBuffer(frames, 0);
    if (FAILED(hr)) a->failed = 1;
}

static void fb_audio_pause(FbAudio *a, int paused) {
    if (!a || a->failed) return;
    if (paused && a->started) {
        a->client->Stop();
        a->client->Reset(); /* drop queued audio so pause is immediate */
        a->started = 0;
    } else if (!paused && !a->started) {
        if (SUCCEEDED(a->client->Start())) a->started = 1;
    }
}

/* Loop restart: drop stale PCM and WASAPI queue, seek the audio reader to 0. */
static void fb_audio_restart(FbAudio *a) {
    if (!a || a->failed) return;
    if (a->pending) {
        free(a->pending);
        a->pending = NULL;
    }
    a->pending_len = 0;
    a->pending_off = 0;
    a->ended = 0;
    PROPVARIANT var;
    memset(&var, 0, sizeof(var));
    var.vt = VT_I8;
    var.hVal.QuadPart = 0;
    a->reader->SetCurrentPosition(GUID_NULL, var);
    if (a->started) {
        a->client->Stop();
        a->client->Reset();
        if (FAILED(a->client->Start())) a->failed = 1;
    }
}

/* Returns NULL silently if the file has no audio stream; logs a warning if WASAPI fails. */
static FbAudio *fb_audio_open(const char *utf8_path, int volume) {
    if (volume <= 0) return NULL;
    if (volume > 100) volume = 100;
    if (fb_video_ensure_mf() != 0) return NULL;
    wchar_t *wpath = fb_utf8_to_wide(utf8_path);
    if (!wpath) return NULL;

    IMFSourceReader *reader = NULL;
    HRESULT hr = MFCreateSourceReaderFromURL(wpath, NULL, &reader);
    free(wpath);
    if (FAILED(hr) || !reader) {
        fprintf(stderr, "frame-blood: audio source open failed (0x%08lx)\n", (unsigned long)hr);
        return NULL;
    }
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);

    /* No audio stream in this file -> stay silent without warnings. */
    IMFMediaType *native = NULL;
    if (FAILED(reader->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &native)) || !native) {
        reader->Release();
        return NULL;
    }
    native->Release();
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);

    IMFMediaType *out_type = NULL;
    hr = MFCreateMediaType(&out_type);
    if (SUCCEEDED(hr) && out_type) {
        out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        out_type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        out_type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        out_type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, FB_AUDIO_RATE);
        out_type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        hr = reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, out_type);
        out_type->Release();
    }
    if (FAILED(hr)) {
        fprintf(stderr, "frame-blood: audio PCM output unsupported (0x%08lx)\n", (unsigned long)hr);
        reader->Release();
        return NULL;
    }

    HRESULT hr_wasapi = E_FAIL;
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    IAudioClient *client = NULL;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), (void **)&en);
    if (SUCCEEDED(hr) && en) {
        hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        en->Release();
    }
    if (SUCCEEDED(hr) && dev) {
        hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void **)&client);
        dev->Release();
    }
    if (SUCCEEDED(hr) && client) {
        WAVEFORMATEX wf;
        memset(&wf, 0, sizeof(wf));
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.nChannels = 2;
        wf.nSamplesPerSec = FB_AUDIO_RATE;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = FB_AUDIO_BLOCK;
        wf.nAvgBytesPerSec = FB_AUDIO_RATE * FB_AUDIO_BLOCK;
        hr_wasapi = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                       AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                           AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                       2000000 /* 200 ms */, 0, &wf, NULL);
    } else {
        hr_wasapi = hr;
    }

    if (FAILED(hr_wasapi)) {
        fprintf(stderr, "frame-blood: audio output unavailable (0x%08lx)\n", (unsigned long)hr_wasapi);
        if (client) client->Release();
        reader->Release();
        return NULL;
    }

    FbAudio *a = (FbAudio *)calloc(1, sizeof(FbAudio));
    if (!a) {
        client->Release();
        reader->Release();
        return NULL;
    }
    a->reader = reader;
    a->client = client;
    if (FAILED(client->GetBufferSize(&a->buffer_frames)) ||
        FAILED(client->GetService(__uuidof(IAudioRenderClient), (void **)&a->render)) ||
        FAILED(client->GetService(__uuidof(ISimpleAudioVolume), (void **)&a->volume)) ||
        FAILED(a->volume->SetMasterVolume((float)volume / 100.0f, NULL)) ||
        FAILED(client->Start())) {
        fb_audio_close(a);
        return NULL;
    }
    a->started = 1;
    return a;
}

int fb_video_open(FbVideo **out, const char *utf8_path, int volume) {
    if (!out || !utf8_path) return -1;
    *out = NULL;
    if (fb_video_ensure_mf() != 0) return -2;

    wchar_t *wpath = fb_utf8_to_wide(utf8_path);
    if (!wpath) return -3;

    IMFAttributes *attrs = NULL;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    IMFSourceReader *reader = NULL;
    HRESULT hr = MFCreateSourceReaderFromURL(wpath, attrs, &reader);
    if (attrs) attrs->Release();
    free(wpath);
    if (FAILED(hr) || !reader) {
        fprintf(stderr, "frame-blood: MFCreateSourceReaderFromURL failed (0x%08lx)\n", (unsigned long)hr);
        return -4;
    }
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);

    IMFMediaType *out_type = NULL;
    hr = MFCreateMediaType(&out_type);
    if (FAILED(hr) || !out_type) {
        reader->Release();
        return -5;
    }
    out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    /* Source reader with MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING accepts RGB32
       directly; frame size/stride come back on the negotiated type below. */
    hr = reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, out_type);
    out_type->Release();
    if (FAILED(hr)) {
        fprintf(stderr, "frame-blood: could not set RGB32 video output (0x%08lx)\n", (unsigned long)hr);
        reader->Release();
        return -6;
    }

    IMFMediaType *cur = NULL;
    hr = reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    if (FAILED(hr) || !cur) {
        reader->Release();
        return -7;
    }
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w, &h);
    UINT32 us = 0;
    LONG stride = 0;
    if (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &us))) stride = (LONG)(int32_t)us;
    if (stride == 0) stride = (LONG)w * 4;
    UINT32 fn = 0, fd = 0;
    double fps = 30.0;
    if (SUCCEEDED(MFGetAttributeRatio(cur, MF_MT_FRAME_RATE, &fn, &fd)) && fd) {
        double f = (double)fn / (double)fd;
        if (f >= 1.0 && f <= 240.0) fps = f;
    }
    cur->Release();
    if (w == 0 || h == 0) {
        reader->Release();
        return -8;
    }

    FbVideo *v = (FbVideo *)calloc(1, sizeof(FbVideo));
    if (!v) {
        reader->Release();
        return -9;
    }
    v->reader = reader;
    v->width = (int)w;
    v->height = (int)h;
    v->stride = (int)stride;
    v->fps = fps;
    v->audio = fb_audio_open(utf8_path, volume);
    *out = v;
    return 0;
}

int fb_video_open_mem(FbVideo **out, const void *data, size_t size) {
    if (!out || !data || size == 0) return -1;
    *out = NULL;
    if (fb_video_ensure_mf() != 0) return -2;
    IStream *stream = SHCreateMemStream((const BYTE *)data, (UINT)size);
    if (!stream) return -3;
    IMFByteStream *bs = NULL;
    HRESULT hr = MFCreateMFByteStreamOnStream(stream, &bs);
    stream->Release();
    if (FAILED(hr) || !bs) return -4;
    IMFAttributes *attrs = NULL;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    IMFSourceReader *reader = NULL;
    hr = MFCreateSourceReaderFromByteStream(bs, attrs, &reader);
    bs->Release();
    if (attrs) attrs->Release();
    if (FAILED(hr) || !reader) {
        fprintf(stderr, "frame-blood: MFCreateSourceReaderFromByteStream failed (0x%08lx)\n", (unsigned long)hr);
        return -5;
    }
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    IMFMediaType *out_type = NULL;
    hr = MFCreateMediaType(&out_type);
    if (FAILED(hr) || !out_type) { reader->Release(); return -6; }
    out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    hr = reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, out_type);
    out_type->Release();
    if (FAILED(hr)) { reader->Release(); return -7; }
    IMFMediaType *cur = NULL;
    hr = reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    if (FAILED(hr) || !cur) { reader->Release(); return -8; }
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w, &h);
    UINT32 us = 0;
    LONG stride = 0;
    if (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &us))) stride = (LONG)(int32_t)us;
    if (stride == 0) stride = (LONG)w * 4;
    UINT32 fn = 0, fd = 0;
    double fps = 30.0;
    if (SUCCEEDED(MFGetAttributeRatio(cur, MF_MT_FRAME_RATE, &fn, &fd)) && fd) {
        double f = (double)fn / (double)fd;
        if (f >= 1.0 && f <= 240.0) fps = f;
    }
    cur->Release();
    if (w == 0 || h == 0) { reader->Release(); return -9; }
    FbVideo *v = (FbVideo *)calloc(1, sizeof(FbVideo));
    if (!v) { reader->Release(); return -10; }
    v->reader = reader;
    v->width = (int)w;
    v->height = (int)h;
    v->stride = (int)stride;
    v->fps = fps;
    v->audio = NULL;
    *out = v;
    return 0;
}

int fb_video_width(FbVideo *v) { return v ? v->width : 0; }
int fb_video_height(FbVideo *v) { return v ? v->height : 0; }
double fb_video_fps(FbVideo *v) { return v ? v->fps : 30.0; }

int fb_video_next_pts_ms(FbVideo *v, double *pts_ms) {
    if (!v || !pts_ms) return -1;
    if (v->eof) return 1;
    if (!v->pending_sample) {
        int got = 0;
        for (int tries = 0; tries < 16; tries++) {
            DWORD stream_index = 0;
            DWORD flags = 0;
            LONGLONG ts = 0;
            IMFSample *sample = NULL;
            HRESULT hr = v->reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                               &stream_index, &flags, &ts, &sample);
            if (FAILED(hr)) return -2;
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (sample) sample->Release();
                v->eof = 1;
                return 1;
            }
            if (!sample) continue; /* stream tick or format change without a sample */
            v->pending_sample = sample;
            v->pending_ts = ts;
            got = 1;
            break;
        }
        if (!got) return -5;
        if (!v->have_epoch) {
            v->epoch_100ns = v->pending_ts;
            v->have_epoch = 1;
        }
        double pts = (double)(v->pending_ts - v->epoch_100ns) / 10000.0;
        if (pts < 0) pts = 0;
        /* Some streams report flat/non-monotonic timestamps: fall back to nominal spacing. */
        if (v->have_last_pts && pts <= v->last_pts_ms) pts = v->last_pts_ms + 1000.0 / v->fps;
        v->last_pts_ms = pts;
        v->have_last_pts = 1;
        v->pending_pts_ms = pts;
    }
    *pts_ms = v->pending_pts_ms;
    return 0;
}

int fb_video_read_frame(FbVideo *v, unsigned char *dst_bgra) {
    if (!v || !dst_bgra) return -1;
    if (!v->pending_sample) {
        double pts = 0;
        int r = fb_video_next_pts_ms(v, &pts);
        if (r != 0) return r;
    }
    if (!v->pending_sample) return 1;
    IMFSample *sample = v->pending_sample;
    v->pending_sample = NULL;
    IMFMediaBuffer *buf = NULL;
    HRESULT hr = sample->ConvertToContiguousBuffer(&buf);
    if (FAILED(hr) || !buf) {
        sample->Release();
        return -3;
    }
    BYTE *ptr = NULL;
    DWORD len = 0;
    hr = buf->Lock(&ptr, NULL, &len);
    if (FAILED(hr)) {
        buf->Release();
        sample->Release();
        return -4;
    }
    int row_bytes = v->width * 4;
    int abs_stride = v->stride < 0 ? -v->stride : v->stride;
    if (abs_stride < row_bytes) abs_stride = row_bytes;
    if ((size_t)abs_stride * (size_t)v->height > (size_t)len) {
        /* Trust the buffer length over a bad stride. */
        abs_stride = row_bytes;
    }
    for (int y = 0; y < v->height; y++) {
        const unsigned char *src =
            v->stride < 0 ? ptr + (size_t)y * (size_t)abs_stride
                          : ptr + (size_t)(v->height - 1 - y) * (size_t)abs_stride;
        unsigned char *d = dst_bgra + (size_t)y * (size_t)row_bytes;
        memcpy(d, src, (size_t)row_bytes);
        for (int x = 0; x < v->width; x++) d[x * 4 + 3] = 255; /* opaque */
    }
    buf->Unlock();
    buf->Release();
    sample->Release();
    return 0;
}

void fb_video_audio_feed(FbVideo *v) {
    if (v && v->audio) fb_audio_feed(v->audio);
}

void fb_video_audio_pause(FbVideo *v, int paused) {
    if (v && v->audio) fb_audio_pause(v->audio, paused);
}

int fb_video_set_volume(FbVideo *v, int volume) {
    if (!v) return -1;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    if (!v->audio || !v->audio->volume) return 0;
    HRESULT hr = v->audio->volume->SetMasterVolume((float)volume / 100.0f, NULL);
    return SUCCEEDED(hr) ? 0 : -1;
}

int fb_video_seek(FbVideo *v, double seconds) {
    if (!v || !v->reader) return -1;
    if (v->pending_sample) {
        v->pending_sample->Release();
        v->pending_sample = NULL;
    }
    v->eof = 0;
    v->have_epoch = 0;
    v->epoch_100ns = 0;
    v->last_pts_ms = 0;
    v->have_last_pts = 0;
    if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
    LONGLONG pos = (LONGLONG)(seconds * 10000000.0);
    if (pos < 0) pos = 0;
    PROPVARIANT var;
    memset(&var, 0, sizeof(var));
    var.vt = VT_I8;
    var.hVal.QuadPart = pos;
    HRESULT hr = v->reader->SetCurrentPosition(GUID_NULL, var);
    return SUCCEEDED(hr) ? 0 : -1;
}

void fb_video_restart(FbVideo *v) {
    if (!v || !v->reader) return;
    if (v->pending_sample) {
        v->pending_sample->Release();
        v->pending_sample = NULL;
    }
    v->eof = 0;
    v->have_epoch = 0;
    v->epoch_100ns = 0;
    v->last_pts_ms = 0;
    v->have_last_pts = 0;
    PROPVARIANT var;
    memset(&var, 0, sizeof(var));
    var.vt = VT_I8;
    var.hVal.QuadPart = 0;
    v->reader->SetCurrentPosition(GUID_NULL, var);
    /* Video and audio loop together: audio restarts in the same step as video. */
    if (v->audio) fb_audio_restart(v->audio);
}

void fb_video_close(FbVideo *v) {
    if (!v) return;
    if (v->pending_sample) v->pending_sample->Release();
    if (v->audio) fb_audio_close(v->audio);
    if (v->reader) v->reader->Release();
    free(v);
}

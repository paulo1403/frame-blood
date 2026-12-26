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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct FbVideo {
    IMFSourceReader *reader;
    int width;
    int height;
    int stride; /* signed bytes per row (negative = top-down from MF) */
    double fps;
};

static int fb_mf_started = 0;

static int fb_video_ensure_mf(void) {
    if (fb_mf_started) return 0;
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) {
        fprintf(stderr, "frame-blood: MFStartup failed (0x%08lx)\n", (unsigned long)hr);
        return -1;
    }
    fb_mf_started = 1;
    return 0;
}

int fb_video_open(FbVideo **out, const char *utf8_path) {
    if (!out || !utf8_path) return -1;
    *out = NULL;
    if (fb_video_ensure_mf() != 0) return -2;

    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, NULL, 0);
    if (wlen <= 0) return -3;
    wchar_t *wpath = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wlen);
    if (!wpath) return -3;
    MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, wpath, wlen);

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
    *out = v;
    return 0;
}

int fb_video_width(FbVideo *v) { return v ? v->width : 0; }
int fb_video_height(FbVideo *v) { return v ? v->height : 0; }
double fb_video_fps(FbVideo *v) { return v ? v->fps : 30.0; }

int fb_video_read_frame(FbVideo *v, unsigned char *dst_bgra) {
    if (!v || !dst_bgra) return -1;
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
            return 1;
        }
        if (!sample) continue; /* stream tick or format change without a sample */

        IMFMediaBuffer *buf = NULL;
        hr = sample->ConvertToContiguousBuffer(&buf);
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
    return -5;
}

void fb_video_restart(FbVideo *v) {
    if (!v || !v->reader) return;
    PROPVARIANT var;
    memset(&var, 0, sizeof(var));
    var.vt = VT_I8;
    var.hVal.QuadPart = 0;
    v->reader->SetCurrentPosition(GUID_NULL, var);
}

void fb_video_close(FbVideo *v) {
    if (!v) return;
    if (v->reader) v->reader->Release();
    free(v);
}

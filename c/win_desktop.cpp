/*
 * frame-blood Windows desktop host (M1/M2).
 * Minimal Win32 plumbing: one child window per monitor behind the desktop icons,
 * painting a decoded image in each.
 *
 * - Classic Windows 10 / Win11 <= 23H2: GDI children of the top-level WorkerW.
 * - Windows 11 24H2+ "raised desktop" (build 26100+, WS_EX_NOREDIRECTIONBITMAP
 *   Progman): children of Progman slotted below SHELLDLL_DefView, composed through
 *   DirectComposition (per-monitor DXGI composition swapchain + D3D11 staging).
 *
 * Engine/CLI logic lives in Blood; this file is only the platform shell.
 */
#define STBI_WINDOWS_UTF8
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stb_image.h"
#include "win_video.h"
#include "win_scene.h"

#define FB_MAX_MONITORS 8

typedef struct FbDcomp {
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    IDXGISwapChain1 *swapchain;
    ID3D11Texture2D *staging;
    IDCompositionDevice *dcomp;
    IDCompositionTarget *target;
    IDCompositionVisual *visual;
    int width;
    int height;
} FbDcomp;

typedef struct FbMonitor {
    HWND hwnd;
    unsigned char *pixels; /* premultiplied BGRA, img_w x img_h */
    int img_w;
    int img_h;
    int width;
    int height;
    int mon_left;
    int mon_top;
    int has_image;
    FbDcomp *dcomp; /* non-NULL on the raised-desktop path */
    /* Wallpaper Engine scene (M3.0.1): cached handle + parallax cursor state */
    FbScene *scene;
    int scene_gpu;         /* 1 = GPU scene path active (M3.1a); 0 = CPU compositor */
    double scene_cursor_x; /* last composited normalized cursor (-0.5..0.5) */
    double scene_cursor_y;
    double scene_last_ms;  /* fb_now_ms() of last recomposite, 0 = none yet */
    int scene_animated;    /* 1 = timelines/sprite frames need periodic presents (M3.1b) */
    double scene_time_ms;  /* scene playback clock (active time only, ms) */
    double scene_clock_ms; /* wall fb_now_ms() when scene_time_ms was last advanced */
    /* video playback (Media Foundation) */
    FbVideo *video;
    unsigned char *frame; /* top-down BGRA, frame_w x frame_h */
    int frame_w;
    int frame_h;
    double frame_period_ms;
    double next_due_ms;
    double play_epoch_ms;   /* fb_now_ms() at PTS 0 of the current loop */
    double pending_pts_ms;  /* PTS of the prefetched frame */
    int have_prefetched;
    int eof_pending;
    int was_paused;
    double paused_at_ms;
} FbMonitor;

typedef struct FbDesktop {
    int raised;
    HWND parent;
    HWND insert_after;
    int count;
    FbMonitor *mon[FB_MAX_MONITORS];
    /* tray icon + user pause */
    HWND tray_hwnd;
    HICON tray_icon;
    UINT tray_taskbar_msg;
    int tray_added;
    int pending_action; /* 0 none, 1 toggle-pause, 2 next, 3 quit */
    int user_paused;
} FbDesktop;

static const wchar_t *FB_CLASS = L"FrameBloodHost";
static const wchar_t *FB_TRAY_CLASS = L"FrameBloodTray";
static int fb_registered = 0;
static int fb_tray_registered = 0;
#define FB_TRAY_CALLBACK (WM_APP + 1)
#define FB_TRAY_ID 1

static double fb_now_ms(void) {
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

/* Runtime pause policy for video wallpapers: battery or a foreground app covering a monitor. */
static int fb_on_battery(void) {
    SYSTEM_POWER_STATUS sps;
    if (!GetSystemPowerStatus(&sps)) return 0;
    return sps.ACLineStatus == 0; /* 0 = offline (battery), 1 = AC, 255 = unknown */
}

static int fb_fullscreen_app_active(void) {
    HWND fg = GetForegroundWindow();
    if (!fg) return 0;
    if (fg == GetDesktopWindow() || fg == GetShellWindow()) return 0;
    wchar_t cls[64];
    if (GetClassNameW(fg, cls, 64) <= 0) return 0;
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        wcscmp(cls, L"FrameBloodHost") == 0) {
        return 0;
    }
    if (!IsWindowVisible(fg) || IsIconic(fg)) return 0;
    RECT wr;
    if (!GetWindowRect(fg, &wr)) return 0;
    HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return 0;
    RECT mr = mi.rcMonitor;
    return wr.left <= mr.left && wr.top <= mr.top && wr.right >= mr.right && wr.bottom >= mr.bottom;
}

static int fb_video_should_pause(void) {
    /* Lock screen / secure desktop: no foreground window exists, so pause video. */
    if (!GetForegroundWindow()) return 1;
    return fb_on_battery() || fb_fullscreen_app_active();
}

static void fb_free_pixels(FbMonitor *h) {
    if (h->pixels) {
        stbi_image_free(h->pixels);
        h->pixels = NULL;
    }
    h->has_image = 0;
}

static void fb_close_scene(FbMonitor *h) {
    if (!h) return;
    if (h->scene) {
        fb_win_scene_close(h->scene); /* also calls fb_win_scene_gpu_release */
        h->scene = NULL;
    }
    h->scene_gpu = 0;
    h->scene_animated = 0;
    h->scene_time_ms = 0.0;
    h->scene_clock_ms = 0.0;
}

static void fb_cover_rect(FbMonitor *h, int *sx, int *sy, int *sw, int *sh) {
    double src_aspect = (double)h->img_w / (double)h->img_h;
    double dst_aspect = (double)h->width / (double)h->height;
    *sx = 0;
    *sy = 0;
    *sw = h->img_w;
    *sh = h->img_h;
    if (src_aspect > dst_aspect) {
        *sw = (int)(h->img_h * dst_aspect + 0.5);
        if (*sw > h->img_w) *sw = h->img_w;
        *sx = (h->img_w - *sw) / 2;
    } else {
        *sh = (int)(h->img_w / dst_aspect + 0.5);
        if (*sh > h->img_h) *sh = h->img_h;
        *sy = (h->img_h - *sh) / 2;
    }
}

/* ---------------- classic path: GDI on a WorkerW child ---------------- */

static void fb_draw_gdi(FbMonitor *h, HDC hdc) {
    if (!h || !h->has_image || !h->pixels) return;
    int vw = h->width;
    int vh = h->height;
    if (vw <= 0 || vh <= 0) return;

    int sx = 0, sy = 0, sw = h->img_w, sh = h->img_h;
    fb_cover_rect(h, &sx, &sy, &sw, &sh);

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = h->img_w;
    bmi.bmiHeader.biHeight = -h->img_h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    const unsigned char *src =
        h->pixels + ((size_t)sy * (size_t)h->img_w + (size_t)sx) * 4;

    SetStretchBltMode(hdc, HALFTONE);
    SetBrushOrgEx(hdc, 0, 0, NULL);
    StretchDIBits(hdc, 0, 0, vw, vh, 0, 0, sw, sh, src, &bmi, DIB_RGB_COLORS, SRCCOPY);
}

static LRESULT CALLBACK fb_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lparam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    FbMonitor *h = (FbMonitor *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (h) fb_draw_gdi(h, hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

static BOOL CALLBACK fb_enum_workerw(HWND hwnd, LPARAM lparam) {
    HWND defview = FindWindowExW(hwnd, NULL, L"SHELLDLL_DefView", NULL);
    if (defview) {
        HWND worker = FindWindowExW(NULL, hwnd, L"WorkerW", NULL);
        if (worker) {
            *(HWND *)lparam = worker;
            return FALSE;
        }
    }
    return TRUE;
}

static HWND fb_find_classic_parent(HWND progman) {
    HWND worker = NULL;
    EnumWindows(fb_enum_workerw, (LPARAM)&worker);
    if (worker) return worker;
    return progman;
}

/* ---------------- raised desktop: DirectComposition + D3D11 ---------------- */

static void fb_dcomp_cleanup(FbDcomp *d) {
    if (!d) return;
    if (d->visual) d->visual->Release();
    if (d->target) d->target->Release();
    if (d->dcomp) d->dcomp->Release();
    if (d->staging) d->staging->Release();
    if (d->swapchain) d->swapchain->Release();
    if (d->context) d->context->Release();
    if (d->device) d->device->Release();
    free(d);
}

static FbDcomp *fb_dcomp_init(HWND hwnd, int w, int h) {
    FbDcomp *d = (FbDcomp *)calloc(1, sizeof(FbDcomp));
    if (!d) return NULL;
    d->width = w;
    d->height = h;

    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                 D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                                 D3D11_SDK_VERSION, &d->device, NULL, &d->context))) {
        fprintf(stderr, "frame-blood: D3D11CreateDevice failed\n");
        fb_dcomp_cleanup(d);
        return NULL;
    }

    IDXGIDevice *dxgi_device = NULL;
    if (FAILED(d->device->QueryInterface(IID_IDXGIDevice, (void **)&dxgi_device))) {
        fprintf(stderr, "frame-blood: QueryInterface(IDXGIDevice) failed\n");
        fb_dcomp_cleanup(d);
        return NULL;
    }

    DXGI_SWAP_CHAIN_DESC1 desc;
    ZeroMemory(&desc, sizeof(desc));
    desc.Width = (UINT)w;
    desc.Height = (UINT)h;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *factory = NULL;
    HRESULT hr = dxgi_device->GetAdapter(&adapter);
    if (SUCCEEDED(hr) && adapter) {
        hr = adapter->GetParent(IID_IDXGIFactory2, (void **)&factory);
    }
    if (FAILED(hr) || !factory) {
        fprintf(stderr, "frame-blood: could not get IDXGIFactory2\n");
        if (adapter) adapter->Release();
        dxgi_device->Release();
        fb_dcomp_cleanup(d);
        return NULL;
    }
    hr = factory->CreateSwapChainForComposition(d->device, &desc, NULL, &d->swapchain);
    factory->Release();
    adapter->Release();
    if (FAILED(hr)) {
        fprintf(stderr, "frame-blood: CreateSwapChainForComposition failed (0x%08lx)\n", (unsigned long)hr);
        dxgi_device->Release();
        fb_dcomp_cleanup(d);
        return NULL;
    }

    D3D11_TEXTURE2D_DESC td;
    ZeroMemory(&td, sizeof(td));
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = d->device->CreateTexture2D(&td, NULL, &d->staging);
    if (FAILED(hr)) {
        fprintf(stderr, "frame-blood: CreateTexture2D(staging) failed (0x%08lx)\n", (unsigned long)hr);
        dxgi_device->Release();
        fb_dcomp_cleanup(d);
        return NULL;
    }

    hr = DCompositionCreateDevice(dxgi_device, __uuidof(IDCompositionDevice), (void **)&d->dcomp);
    dxgi_device->Release();
    if (FAILED(hr) || !d->dcomp) {
        fprintf(stderr, "frame-blood: DCompositionCreateDevice failed (0x%08lx)\n", (unsigned long)hr);
        fb_dcomp_cleanup(d);
        return NULL;
    }
    if (FAILED(d->dcomp->CreateTargetForHwnd(hwnd, TRUE, &d->target)) ||
        FAILED(d->dcomp->CreateVisual(&d->visual)) ||
        FAILED(d->visual->SetContent(d->swapchain)) ||
        FAILED(d->target->SetRoot(d->visual)) ||
        FAILED(d->dcomp->Commit())) {
        fprintf(stderr, "frame-blood: DirectComposition tree setup failed\n");
        fb_dcomp_cleanup(d);
        return NULL;
    }
    return d;
}

/* Bilinear cover-scaled copy of h->pixels (BGRA premultiplied) into mapped rows. */
static void fb_scale_into(FbMonitor *h, unsigned char *dst, int dst_pitch) {
    int sx = 0, sy = 0, sw = h->img_w, sh = h->img_h;
    fb_cover_rect(h, &sx, &sy, &sw, &sh);
    int vw = h->width;
    int vh = h->height;
    double scale_x = (double)sw / (double)vw;
    double scale_y = (double)sh / (double)vh;
    for (int y = 0; y < vh; y++) {
        double fy = (y + 0.5) * scale_y - 0.5;
        int y0 = (int)fy;
        if (fy < 0) y0 = 0;
        int y1 = y0 + 1;
        double wy = fy - y0;
        if (wy < 0) wy = 0;
        if (y1 >= sh) y1 = sh - 1;
        if (y0 >= sh) y0 = sh - 1;
        const unsigned char *row0 = h->pixels + ((size_t)(sy + y0) * (size_t)h->img_w + (size_t)sx) * 4;
        const unsigned char *row1 = h->pixels + ((size_t)(sy + y1) * (size_t)h->img_w + (size_t)sx) * 4;
        unsigned char *out = dst + (size_t)y * (size_t)dst_pitch;
        for (int x = 0; x < vw; x++) {
            double fx = (x + 0.5) * scale_x - 0.5;
            int x0 = (int)fx;
            if (fx < 0) x0 = 0;
            int x1 = x0 + 1;
            double wx = fx - x0;
            if (wx < 0) wx = 0;
            if (x1 >= sw) x1 = sw - 1;
            if (x0 >= sw) x0 = sw - 1;
            const unsigned char *p00 = row0 + (size_t)x0 * 4;
            const unsigned char *p10 = row0 + (size_t)x1 * 4;
            const unsigned char *p01 = row1 + (size_t)x0 * 4;
            const unsigned char *p11 = row1 + (size_t)x1 * 4;
            double w00 = (1 - wx) * (1 - wy);
            double w10 = wx * (1 - wy);
            double w01 = (1 - wx) * wy;
            double w11 = wx * wy;
            for (int c = 0; c < 4; c++) {
                double v = p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
                int iv = (int)(v + 0.5);
                if (iv < 0) iv = 0;
                if (iv > 255) iv = 255;
                out[(size_t)x * 4 + (size_t)c] = (unsigned char)iv;
            }
        }
    }
}

static int fb_dcomp_present(FbMonitor *h) {
    FbDcomp *d = h->dcomp;
    if (!d || !h->has_image) return -1;

    ID3D11Texture2D *backbuffer = NULL;
    HRESULT hr = d->swapchain->GetBuffer(0, IID_ID3D11Texture2D, (void **)&backbuffer);
    if (FAILED(hr) || !backbuffer) return -3;

    D3D11_MAPPED_SUBRESOURCE mapped;
    ZeroMemory(&mapped, sizeof(mapped));
    hr = d->context->Map(d->staging, 0, D3D11_MAP_WRITE, 0, &mapped);
    if (FAILED(hr)) {
        backbuffer->Release();
        return -4;
    }
    fb_scale_into(h, (unsigned char *)mapped.pData, (int)mapped.RowPitch);
    d->context->Unmap(d->staging, 0);

    d->context->CopyResource(backbuffer, d->staging);
    hr = d->swapchain->Present(0, 0);
    backbuffer->Release();
    if (FAILED(hr)) return -5;
    return 0;
}

/* ---- M3.1a GPU scene path (D3D11 straight into the DComp swapchain backbuffer) ---- */

/* Draws the monitor's GPU-prepared scene into the current backbuffer and presents.
 * Returns 0 on success, negative if any step fails (nothing is left bound/referenced). */
static int32_t fb_gpu_present_scene(FbMonitor *m, double nx, double ny) {
    FbDcomp *d = m->dcomp;
    if (!d || !m->scene || !m->scene_gpu) return -1;

    ID3D11Texture2D *backbuffer = NULL;
    HRESULT hr = d->swapchain->GetBuffer(0, IID_ID3D11Texture2D, (void **)&backbuffer);
    if (FAILED(hr) || !backbuffer) return -2;

    ID3D11RenderTargetView *rtv = NULL;
    hr = d->device->CreateRenderTargetView((ID3D11Resource *)backbuffer, NULL, &rtv);
    backbuffer->Release();
    if (FAILED(hr) || !rtv) return -3;

    d->context->OMSetRenderTargets(1, &rtv, NULL);
    D3D11_VIEWPORT vp;
    ZeroMemory(&vp, sizeof(vp));
    vp.Width = (FLOAT)m->width;
    vp.Height = (FLOAT)m->height;
    vp.MaxDepth = 1.0f;
    d->context->RSSetViewports(1, &vp);

    int32_t rc = fb_win_scene_gpu_draw(m->scene, d->context, rtv, m->width, m->height, nx, ny);
    /* Flip-model Present needs the backbuffer unbound first. */
    d->context->OMSetRenderTargets(0, NULL, NULL);
    rtv->Release();
    if (rc != 0) return -4;

    hr = d->swapchain->Present(0, 0);
    if (FAILED(hr)) return -5;
    return 0;
}

/* Turns the GPU scene path off for this monitor (logged once per scene) so callers
 * fall through to the CPU compositor. */
static void fb_scene_gpu_off(FbMonitor *m, int32_t rc) {
    if (!m->scene_gpu) return;
    fprintf(stderr, "frame-blood: scene: GPU present failed (%d); falling back to CPU\n", rc);
    m->scene_gpu = 0;
}

/* CPU path for the monitor's current scene: composes into pixels (allocating them if the
 * GPU path never did) and presents via DComp or GDI repaint. Returns 0 on success. */
static int32_t fb_present_scene_cpu(FbMonitor *m, double nx, double ny) {
    if (!m->scene) return -1;
    if (!m->pixels) {
        m->pixels = (unsigned char *)malloc((size_t)m->width * (size_t)m->height * 4);
        if (!m->pixels) return -5;
    }
    int32_t rc = fb_win_scene_compose(m->scene, nx, ny, m->pixels, m->width, m->height);
    if (rc != 0) return rc;
    m->img_w = m->width;
    m->img_h = m->height;
    m->has_image = 1;
    if (m->dcomp) return fb_dcomp_present(m);
    InvalidateRect(m->hwnd, NULL, FALSE);
    UpdateWindow(m->hwnd);
    return 0;
}

/* ---------------- monitor enumeration + window creation ---------------- */

typedef struct FbMonList {
    RECT rect[FB_MAX_MONITORS];
    int count;
} FbMonList;

static BOOL CALLBACK fb_enum_monitors(HMONITOR hm, HDC hdc, LPRECT lprc, LPARAM lparam) {
    (void)hdc;
    (void)lprc;
    FbMonList *ml = (FbMonList *)lparam;
    if (ml->count >= FB_MAX_MONITORS) return TRUE;
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hm, &mi)) {
        ml->rect[ml->count++] = mi.rcMonitor;
    }
    return TRUE;
}

static FbMonitor *fb_create_monitor(FbDesktop *d, const RECT *mr) {
    int w = mr->right - mr->left;
    int h = mr->bottom - mr->top;
    if (w <= 0 || h <= 0) return NULL;

    FbMonitor *m = (FbMonitor *)calloc(1, sizeof(FbMonitor));
    if (!m) return NULL;
    m->width = w;
    m->height = h;
    m->mon_left = mr->left;
    m->mon_top = mr->top;

    POINT pt = {mr->left, mr->top};
    ScreenToClient(d->parent, &pt);

    HWND hwnd;
    if (d->raised) {
        DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP;
        hwnd = CreateWindowExW(ex, FB_CLASS, L"frame-blood", WS_POPUP,
                               mr->left, mr->top, w, h, NULL, NULL,
                               GetModuleHandleW(NULL), m);
        if (!hwnd) {
            free(m);
            return NULL;
        }
        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        style = (style & ~(LONG_PTR)WS_POPUP) | (LONG_PTR)WS_CHILD;
        SetWindowLongPtrW(hwnd, GWL_STYLE, style);
        SetParent(hwnd, d->parent);
        m->hwnd = hwnd;
        /* Windows stay hidden until a present/show call so un-targeted monitors keep the desktop. */
        SetWindowPos(hwnd, d->insert_after, pt.x, pt.y, w, h, SWP_NOACTIVATE | SWP_HIDEWINDOW);
        m->dcomp = fb_dcomp_init(hwnd, w, h);
        if (!m->dcomp) {
            DestroyWindow(hwnd);
            free(m);
            return NULL;
        }
    } else {
        hwnd = CreateWindowExW(0, FB_CLASS, L"frame-blood",
                               WS_CHILD | WS_CLIPSIBLINGS,
                               pt.x, pt.y, w, h, d->parent, NULL,
                               GetModuleHandleW(NULL), m);
        if (!hwnd) {
            free(m);
            return NULL;
        }
        m->hwnd = hwnd;
        ShowWindow(hwnd, SW_HIDE);
    }
    return m;
}

static void fb_free_monitor(FbMonitor *m) {
    if (!m) return;
    fb_close_scene(m);
    if (m->video) {
        fb_video_close(m->video);
        m->video = NULL;
    }
    if (m->frame) {
        free(m->frame);
        m->frame = NULL;
    }
    if (m->dcomp) {
        fb_dcomp_cleanup(m->dcomp);
        m->dcomp = NULL;
    }
    if (m->hwnd && IsWindow(m->hwnd)) DestroyWindow(m->hwnd);
    fb_free_pixels(m);
    free(m);
}

/* ---------------- system tray icon + context menu ---------------- */

static void fb_tray_add(FbDesktop *d) {
    if (!d || !d->tray_hwnd) return;
    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = d->tray_hwnd;
    nid.uID = FB_TRAY_ID;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = FB_TRAY_CALLBACK;
    nid.hIcon = d->tray_icon;
    wcscpy(nid.szTip, L"frame-blood");
    if (Shell_NotifyIconW(NIM_ADD, &nid)) d->tray_added = 1;
}

static void fb_tray_show_menu(FbDesktop *d) {
    if (!d || !d->tray_hwnd) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 1, d->user_paused ? L"Resume" : L"Pause");
    AppendMenuW(menu, MF_STRING, 2, L"Next");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, 3, L"Quit");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(d->tray_hwnd);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                  pt.x, pt.y, 0, d->tray_hwnd, NULL);
    DestroyMenu(menu);
    PostMessageW(d->tray_hwnd, WM_NULL, 0, 0);
    if (cmd >= 1 && cmd <= 3) d->pending_action = cmd;
}

static LRESULT CALLBACK fb_tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lparam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    FbDesktop *d = (FbDesktop *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (d && d->tray_taskbar_msg != 0 && msg == d->tray_taskbar_msg) {
        /* Explorer restarted: re-add the icon. */
        d->tray_added = 0;
        fb_tray_add(d);
        return 0;
    }
    if (msg == FB_TRAY_CALLBACK) {
        UINT ev = (UINT)LOWORD(lparam);
        if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            fb_tray_show_menu(d);
        } else if (ev == WM_LBUTTONUP) {
            if (d) d->pending_action = 1;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void fb_tray_create(FbDesktop *d) {
    if (!fb_tray_registered) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = fb_tray_wnd_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = FB_TRAY_CLASS;
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            fb_tray_registered = 1;
        }
    }
    if (!fb_tray_registered) return;
    d->tray_icon = LoadIconW(NULL, IDI_APPLICATION);
    d->tray_taskbar_msg = RegisterWindowMessageW(L"TaskbarCreated");
    /* Hidden top-level window (not a message-only one) so it gets TaskbarCreated broadcasts. */
    d->tray_hwnd = CreateWindowExW(0, FB_TRAY_CLASS, L"frame-blood", WS_POPUP, 0, 0, 0, 0,
                                  NULL, NULL, GetModuleHandleW(NULL), d);
    if (!d->tray_hwnd) return;
    fb_tray_add(d);
}

static void fb_tray_destroy(FbDesktop *d) {
    if (!d || !d->tray_hwnd) return;
    if (d->tray_added) {
        NOTIFYICONDATAW nid;
        ZeroMemory(&nid, sizeof(nid));
        nid.cbSize = sizeof(nid);
        nid.hWnd = d->tray_hwnd;
        nid.uID = FB_TRAY_ID;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        d->tray_added = 0;
    }
    DestroyWindow(d->tray_hwnd);
    d->tray_hwnd = NULL;
}

/* ---------------- public C entry points ---------------- */

/* M3.74: one host process per display; multiple hosts coexist (each owns its hidden
 * per-monitor windows and only shows the monitors it targets). No single-instance mutex. */
extern "C" uint64_t fb_win_desktop_create(void) {
    HWND progman = FindWindowW(L"Progman", NULL);
    if (!progman) return 0;

    /* Ask Explorer to (re)build the wallpaper layer (both known parameter forms). */
    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(progman, 0x052C, 0xD, 0x1, SMTO_NORMAL, 1000, &ignored);
    SendMessageTimeoutW(progman, 0x052C, 0, 0, SMTO_NORMAL, 1000, &ignored);

    HWND defview = FindWindowExW(progman, NULL, L"SHELLDLL_DefView", NULL);
    LONG_PTR progman_ex = GetWindowLongPtrW(progman, GWL_EXSTYLE);
    int raised = defview != NULL || (progman_ex & WS_EX_NOREDIRECTIONBITMAP) != 0;

    if (!fb_registered) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = fb_wnd_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = FB_CLASS;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return 0;
        }
        fb_registered = 1;
    }

    FbDesktop *d = (FbDesktop *)calloc(1, sizeof(FbDesktop));
    if (!d) return 0;
    d->raised = raised;
    d->parent = raised ? progman : fb_find_classic_parent(progman);
    d->insert_after = defview;

    FbMonList ml;
    ZeroMemory(&ml, sizeof(ml));
    EnumDisplayMonitors(NULL, NULL, fb_enum_monitors, (LPARAM)&ml);
    if (ml.count == 0) {
        RECT full = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        ml.rect[0] = full;
        ml.count = 1;
    }
    for (int i = 0; i < ml.count; i++) {
        FbMonitor *m = fb_create_monitor(d, &ml.rect[i]);
        if (!m) {
            for (int j = 0; j < d->count; j++) fb_free_monitor(d->mon[j]);
            free(d);
            return 0;
        }
        d->mon[d->count++] = m;
    }
    fb_tray_create(d);
    return (uint64_t)(uintptr_t)d;
}

/* 0 none, 1 toggle-pause, 2 next, 3 quit; clears the pending action. */
extern "C" int32_t fb_win_desktop_poll_action(uint64_t handle) {
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    if (!d) return 0;
    int a = d->pending_action;
    d->pending_action = 0;
    return a;
}

extern "C" void fb_win_desktop_toggle_pause(uint64_t handle) {
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    if (d) d->user_paused = !d->user_paused;
}

extern "C" int32_t fb_win_desktop_count(uint64_t handle) {
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    return d ? d->count : 0;
}

extern "C" uint64_t fb_win_monitor_count(void) {
    FbMonList ml;
    ZeroMemory(&ml, sizeof(ml));
    EnumDisplayMonitors(NULL, NULL, fb_enum_monitors, (LPARAM)&ml);
    if (ml.count <= 0) return 1;
    return (uint64_t)ml.count;
}

/* Returns 0 on success, negative on failure. `path` is UTF-8 bytes (not NUL-terminated). */
extern "C" int32_t fb_win_desktop_present(uint64_t handle, uint32_t monitor_index,
                                          const uint8_t *path, size_t path_len) {
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    if (!d || !path || monitor_index >= (uint32_t)d->count) return -1;
    FbMonitor *h = d->mon[monitor_index];

    /* Switching from video/scene to an image stops the decoder/scene on this monitor. */
    if (h->video) {
        fb_video_close(h->video);
        h->video = NULL;
    }
    if (h->frame) {
        free(h->frame);
        h->frame = NULL;
    }
    fb_close_scene(h);

    char *cpath = (char *)malloc(path_len + 1);
    if (!cpath) return -1;
    memcpy(cpath, path, path_len);
    cpath[path_len] = '\0';

    int w = 0, hgt = 0, n = 0;
    unsigned char *pixels = stbi_load(cpath, &w, &hgt, &n, 4);
    free(cpath);
    if (!pixels || w <= 0 || hgt <= 0) {
        if (pixels) stbi_image_free(pixels);
        return -2;
    }
    /* stb_image returns RGBA; DIB / D3D want premultiplied BGRA. */
    size_t count = (size_t)w * (size_t)hgt;
    for (size_t i = 0; i < count; i++) {
        unsigned char *p = pixels + i * 4;
        unsigned int r = p[0], g = p[1], b = p[2], a = p[3];
        p[0] = (unsigned char)((b * a + 127) / 255);
        p[1] = (unsigned char)((g * a + 127) / 255);
        p[2] = (unsigned char)((r * a + 127) / 255);
        p[3] = (unsigned char)a;
    }
    fb_free_pixels(h);
    h->pixels = pixels;
    h->img_w = w;
    h->img_h = hgt;
    h->has_image = 1;
    if (h->hwnd) ShowWindow(h->hwnd, SW_SHOW);
    if (h->dcomp) {
        return fb_dcomp_present(h);
    }
    InvalidateRect(h->hwnd, NULL, FALSE);
    UpdateWindow(h->hwnd);
    return 0;
}

/* Opens a Wallpaper Engine scene (c/win_scene.cpp) on a monitor, caches it for cursor
 * parallax recomposition and presents the cursor-centered first frame.
 * Returns 0 on success, negative for scene errors (see win_scene.h), -1 for host errors. */
extern "C" int32_t fb_win_desktop_scene_show(uint64_t handle, uint32_t monitor_index,
                                             const uint8_t *dir, size_t dir_len) {
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    if (!d || !dir || monitor_index >= (uint32_t)d->count) return -1;
    FbMonitor *m = d->mon[monitor_index];

    int w = m->width, hgt = m->height;
    if (w <= 0 || hgt <= 0) return -1;
    FbScene *scene = NULL;
    char diag[2048];
    diag[0] = '\0';
    int32_t rc = fb_win_scene_open(dir, dir_len, &scene, diag, sizeof(diag));
    if (diag[0] != '\0') fprintf(stderr, "frame-blood: scene: %s\n", diag);
    if (rc != 0) return rc;

    /* Switching from video/image/scene to a new scene stops the previous source. */
    if (m->video) {
        fb_video_close(m->video);
        m->video = NULL;
    }
    if (m->frame) {
        free(m->frame);
        m->frame = NULL;
    }
    fb_close_scene(m);
    fb_free_pixels(m);

    m->scene_cursor_x = 0.0;
    m->scene_cursor_y = 0.0;
    m->scene_last_ms = 0.0;
    m->scene_time_ms = 0.0;
    m->scene_clock_ms = fb_now_ms();
    m->scene_animated = fb_win_scene_is_animated(scene);
    fb_win_scene_set_time(scene, 0.0);

    /* Raised-desktop monitors draw the scene on the GPU; GDI monitors and any GPU
     * failure fall back to the CPU compositor + pixels path. */
    if (m->dcomp) {
        diag[0] = '\0';
        int32_t prc = fb_win_scene_gpu_prepare(scene, m->dcomp->device, m->dcomp->context,
                                               diag, sizeof(diag));
        if (prc == 0) {
            if (diag[0] != '\0') fprintf(stderr, "frame-blood: scene: %s\n", diag);
            m->scene = scene;
            m->scene_gpu = 1;
            if (m->hwnd) ShowWindow(m->hwnd, SW_SHOW);
            fb_win_scene_audio_start(scene);
            int32_t grc = fb_gpu_present_scene(m, 0.0, 0.0);
            if (grc == 0) return 0;
            fb_scene_gpu_off(m, grc);
            grc = fb_present_scene_cpu(m, 0.0, 0.0);
            if (grc != 0) {
                fprintf(stderr, "frame-blood: scene: CPU fallback present failed (%d)\n", grc);
                fb_close_scene(m);
                return grc;
            }
            return 0;
        }
        fprintf(stderr, "frame-blood: scene: GPU renderer unavailable (%d)%s%s; using CPU\n",
                prc, diag[0] != '\0' ? ": " : "", diag[0] != '\0' ? diag : "");
    }

    unsigned char *pixels = (unsigned char *)malloc((size_t)w * (size_t)hgt * 4);
    if (!pixels) {
        fb_win_scene_close(scene);
        return -1;
    }
    rc = fb_win_scene_compose(scene, 0.0, 0.0, pixels, w, hgt);
    if (rc != 0) {
        free(pixels);
        fb_win_scene_close(scene);
        return rc;
    }
    m->scene = scene;
    m->scene_gpu = 0;
    fb_win_scene_audio_start(scene);
    m->pixels = pixels;
    m->img_w = w;
    m->img_h = hgt;
    m->has_image = 1;
    if (m->hwnd) ShowWindow(m->hwnd, SW_SHOW);
    if (m->dcomp) {
        return fb_dcomp_present(m);
    }
    InvalidateRect(m->hwnd, NULL, FALSE);
    UpdateWindow(m->hwnd);
    return 0;
}

/* M3.3b: forwards the cursor (pixels relative to the monitor) and left button to scripts. */
static void fb_scene_feed_input(FbMonitor *m, const POINT *cursor) {
    if (!m->scene) return;
    const double sx = (double)(cursor->x - m->mon_left);
    const double sy = (double)(cursor->y - m->mon_top);
    const int down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 ? 1 : 0;
    fb_win_scene_set_input(m->scene, sx, sy, down);
}

/* Recomposites the monitor's cached scene for the current cursor and presents it. */
static void fb_present_scene(FbMonitor *m, double nx, double ny) {
    if (!m->scene) return;
    if (m->scene_gpu && m->dcomp) {
        int32_t rc = fb_gpu_present_scene(m, nx, ny);
        if (rc == 0) return;
        fb_scene_gpu_off(m, rc);
    }
    fb_present_scene_cpu(m, nx, ny);
}

/* Pumps messages for up to timeout_ms. Returns 0 once the host should exit, 1 otherwise. */
extern "C" int32_t fb_win_desktop_pump(uint64_t handle, uint32_t timeout_ms) {
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    if (!d) return 0;
    MSG msg;
    for (int pass = 0; pass < 2; pass++) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return 0;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (pass == 0) {
            MsgWaitForMultipleObjects(0, NULL, FALSE, timeout_ms, QS_ALLINPUT);
        }
    }
    return 1;
}

/* ---------------- video playback (Media Foundation frames -> host) ---------------- */

static void fb_present_video_frame(FbMonitor *m, const unsigned char *frame, int fw, int fh) {
    FbMonitor tmp = *m; /* shallow copy: reuse scaling/present paths with the frame as image */
    tmp.pixels = (unsigned char *)frame;
    tmp.img_w = fw;
    tmp.img_h = fh;
    tmp.has_image = 1;
    if (m->dcomp) {
        fb_dcomp_present(&tmp);
    } else {
        HDC hdc = GetDC(m->hwnd);
        fb_draw_gdi(&tmp, hdc);
        ReleaseDC(m->hwnd, hdc);
    }
}

extern "C" int32_t fb_win_desktop_video_open(uint64_t handle, uint32_t monitor_index,
                                             const uint8_t *path, size_t path_len,
                                             uint32_t volume) {
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    if (!d || !path || monitor_index >= (uint32_t)d->count) return -1;
    FbMonitor *m = d->mon[monitor_index];
    char *cpath = (char *)malloc(path_len + 1);
    if (!cpath) return -1;
    memcpy(cpath, path, path_len);
    cpath[path_len] = '\0';
    FbVideo *v = NULL;
    int rc = fb_video_open(&v, cpath, volume > 100 ? 100 : (int)volume);
    free(cpath);
    if (rc != 0 || !v) return rc != 0 ? rc : -30;
    int w = fb_video_width(v);
    int h = fb_video_height(v);
    unsigned char *frame = (unsigned char *)malloc((size_t)w * (size_t)h * 4);
    if (!frame) {
        fb_video_close(v);
        return -31;
    }
    if (m->video) fb_video_close(m->video);
    if (m->frame) free(m->frame);
    fb_close_scene(m);
    m->video = v;
    m->frame = frame;
    m->frame_w = w;
    m->frame_h = h;
    double fps = fb_video_fps(v);
    if (fps < 1.0) fps = 30.0;
    m->frame_period_ms = 1000.0 / fps;
    m->play_epoch_ms = fb_now_ms();
    m->next_due_ms = m->play_epoch_ms;
    m->pending_pts_ms = 0;
    m->have_prefetched = 0;
    m->eof_pending = 0;
    m->was_paused = 0;
    m->paused_at_ms = 0;
    if (m->hwnd) ShowWindow(m->hwnd, SW_SHOW);
    return 0;
}

extern "C" int32_t fb_win_set_volume(uint64_t handle, int volume) {
    if (handle == 0) return 0;
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    if (!d) return 0;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    for (int i = 0; i < d->count; i++) {
        FbMonitor *m = d->mon[i];
        if (m && m->video) fb_video_set_volume(m->video, volume);
    }
    return 0;
}

static const double FB_SCENE_FRAME_MS = 33.0; /* ~30 fps cap for parallax recomposition */

/* Normalized cursor relative to a monitor: (0,0) center, +x right, +y down, [-0.5, 0.5]. */
static void fb_cursor_normalized(const FbMonitor *m, const POINT *pt, double *nx, double *ny) {
    double x = (double)(pt->x - m->mon_left) / (double)m->width - 0.5;
    double y = (double)(pt->y - m->mon_top) / (double)m->height - 0.5;
    if (x < -0.5) x = -0.5;
    if (x > 0.5) x = 0.5;
    if (y < -0.5) y = -0.5;
    if (y > 0.5) y = 0.5;
    *nx = x;
    *ny = y;
}

/* One event-loop + video/scene-present step. Returns 0 when the host should exit, 1 otherwise. */
extern "C" int32_t fb_win_desktop_tick(uint64_t handle, uint32_t timeout_ms) {
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    if (!d) return 0;
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) return 0;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    int paused = d->user_paused || fb_video_should_pause();
    double now = fb_now_ms();
    double wait = (double)timeout_ms;
    int any_video = 0;
    int any_scene = 0;
    POINT cursor;
    cursor.x = 0;
    cursor.y = 0;
    int have_cursor = 0;
    for (int i = 0; i < d->count; i++) {
        FbMonitor *m = d->mon[i];
        if (!m->video) {
            if (!m->scene) continue;
            any_scene = 1;
            if (paused) {
                m->scene_clock_ms = now; /* paused scenes hold their frame and cost no CPU */
                continue;
            }
            if (!have_cursor) {
                GetCursorPos(&cursor);
                have_cursor = 1;
            }
            double nx = 0, ny = 0;
            fb_cursor_normalized(m, &cursor, &nx, &ny);
            int moved = fabs(nx - m->scene_cursor_x) > 1e-4 || fabs(ny - m->scene_cursor_y) > 1e-4;
            if (moved || m->scene_animated) {
                double due = m->scene_last_ms > 0.0 ? m->scene_last_ms + FB_SCENE_FRAME_MS - now : 0.0;
                if (due < 0.0) due = 0.0;
                if (due < wait) wait = due;
            }
            continue;
        }
        fb_video_audio_pause(m->video, paused ? 1 : 0);
        if (paused) {
            if (!m->was_paused) {
                m->was_paused = 1;
                m->paused_at_ms = now;
            }
            continue;
        }
        if (m->was_paused) {
            /* Shift the playback epoch by the pause duration: resume where we stopped,
               never fast-forward through the paused frames. */
            double delta = now - m->paused_at_ms;
            m->was_paused = 0;
            m->play_epoch_ms += delta;
            m->next_due_ms += delta;
            if (m->next_due_ms < now) m->next_due_ms = now;
        }
        any_video = 1;
        double due = m->next_due_ms - now;
        if (due < wait) wait = due;
    }
    if (wait < 0) wait = 0;
    if (wait > (double)timeout_ms) wait = (double)timeout_ms;
    if (wait > 0) {
        MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)(wait + 0.5), QS_ALLINPUT);
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return 0;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (!any_video && !any_scene) return 1;
    if (paused) return 1;
    have_cursor = 0;
    for (int i = 0; i < d->count; i++) {
        FbMonitor *m = d->mon[i];
        if (!m->video) continue;
        int guard = 0;
        while (guard < 3) {
            double t = fb_now_ms();
            if (m->eof_pending) {
                if (t < m->next_due_ms) break;
                /* End of video stream: loop video and audio together. */
                fb_video_restart(m->video);
                m->eof_pending = 0;
                double pts = 0;
                int r = fb_video_next_pts_ms(m->video, &pts);
                if (r < 0) {
                    fprintf(stderr, "frame-blood: video decode error (%d)\n", r);
                    return 0;
                }
                if (r == 1) { /* empty stream: avoid a busy loop */
                    m->eof_pending = 1;
                    m->next_due_ms = t + m->frame_period_ms;
                    break;
                }
                m->have_prefetched = 1;
                m->pending_pts_ms = pts;
                m->play_epoch_ms = t - pts;
                m->next_due_ms = t;
                continue;
            }
            if (!m->have_prefetched) {
                double pts = 0;
                int r = fb_video_next_pts_ms(m->video, &pts);
                if (r < 0) {
                    fprintf(stderr, "frame-blood: video decode error (%d)\n", r);
                    return 0;
                }
                if (r == 1) {
                    m->eof_pending = 1;
                    m->next_due_ms = t + m->frame_period_ms;
                    break;
                }
                m->have_prefetched = 1;
                m->pending_pts_ms = pts;
                m->next_due_ms = m->play_epoch_ms + pts;
            }
            if (t < m->next_due_ms) break;
            int r = fb_video_read_frame(m->video, m->frame);
            if (r < 0) {
                fprintf(stderr, "frame-blood: video decode error (%d)\n", r);
                return 0;
            }
            if (r == 1) {
                m->have_prefetched = 0;
                m->eof_pending = 1;
                m->next_due_ms = t + m->frame_period_ms;
                break;
            }
            m->have_prefetched = 0;
            double shown_pts = m->pending_pts_ms;
            fb_present_video_frame(m, m->frame, m->frame_w, m->frame_h);
            /* Prefetch the next frame so the next deadline comes from its PTS. */
            double next_pts = 0;
            r = fb_video_next_pts_ms(m->video, &next_pts);
            if (r == 0) {
                m->have_prefetched = 1;
                m->pending_pts_ms = next_pts;
                m->next_due_ms = m->play_epoch_ms + next_pts;
            } else if (r == 1) {
                m->eof_pending = 1;
                m->next_due_ms = m->play_epoch_ms + shown_pts + m->frame_period_ms;
            } else {
                fprintf(stderr, "frame-blood: video decode error (%d)\n", r);
                return 0;
            }
            guard += 1;
        }
        /* At video EOF stop feeding audio tail too; the loop restart resets both. */
        if (!m->eof_pending) fb_video_audio_feed(m->video);
    }
    /* Scene playback: present at most ~30 fps when the cursor moved (parallax) or when the
     * scene has timelines / sprite frames (animated clock advances only while playing). */
    for (int i = 0; i < d->count; i++) {
        FbMonitor *m = d->mon[i];
        if (!m->scene) continue;
        if (!have_cursor) {
            GetCursorPos(&cursor);
            have_cursor = 1;
        }
        double nx = 0, ny = 0;
        fb_cursor_normalized(m, &cursor, &nx, &ny);
        int moved = fabs(nx - m->scene_cursor_x) > 1e-4 || fabs(ny - m->scene_cursor_y) > 1e-4;
        if (!moved && !m->scene_animated) continue;
        double t = fb_now_ms();
        if (m->scene_last_ms > 0.0 && t - m->scene_last_ms < FB_SCENE_FRAME_MS) continue;
        if (m->scene_animated) {
            double dt = t - m->scene_clock_ms;
            if (dt > 0.0 && dt < 5000.0) m->scene_time_ms += dt;
            m->scene_clock_ms = t;
            fb_win_scene_set_time(m->scene, m->scene_time_ms / 1000.0);
        }
        m->scene_cursor_x = nx;
        m->scene_cursor_y = ny;
        m->scene_last_ms = t;
        fb_scene_feed_input(m, &cursor);
        fb_present_scene(m, nx, ny);
    }
    return 1;
}

extern "C" void fb_win_desktop_destroy(uint64_t handle) {
    FbDesktop *d = (FbDesktop *)(uintptr_t)handle;
    if (!d) return;
    fb_tray_destroy(d);
    for (int i = 0; i < d->count; i++) fb_free_monitor(d->mon[i]);
    free(d);
}

/* ---------------- autostart (HKCU Run key) ---------------- */

static const wchar_t *FB_RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t *FB_RUN_VALUE = L"frame-blood";

/* 0 on success, Win32 error (or -1) otherwise. Value data is the quoted exe path. */
extern "C" int32_t fb_win_autostart_on(void) {
    wchar_t exe[1024];
    DWORD n = GetModuleFileNameW(NULL, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
    if (n == 0 || n >= (DWORD)(sizeof(exe) / sizeof(exe[0]))) return -1;
    wchar_t quoted[1032];
    if (swprintf(quoted, sizeof(quoted) / sizeof(quoted[0]), L"\"%s\"", exe) < 0) return -1;
    HKEY key;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, FB_RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL);
    if (rc != ERROR_SUCCESS) return (int32_t)rc;
    DWORD bytes = (DWORD)((wcslen(quoted) + 1) * sizeof(wchar_t));
    rc = RegSetValueExW(key, FB_RUN_VALUE, 0, REG_SZ, (const BYTE *)quoted, bytes);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS ? 0 : (int32_t)rc;
}

/* 0 on success (missing value counts as success), Win32 error otherwise. */
extern "C" int32_t fb_win_autostart_off(void) {
    HKEY key;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, FB_RUN_KEY, 0, KEY_SET_VALUE, &key);
    if (rc == ERROR_FILE_NOT_FOUND) return 0;
    if (rc != ERROR_SUCCESS) return (int32_t)rc;
    rc = RegDeleteValueW(key, FB_RUN_VALUE);
    RegCloseKey(key);
    if (rc == ERROR_FILE_NOT_FOUND) return 0;
    return rc == ERROR_SUCCESS ? 0 : (int32_t)rc;
}

/* 0 = not set, <0 = error, >0 = UTF-8 bytes written into buf (value data, quoted path). */
extern "C" int32_t fb_win_autostart_query(uint8_t *buf, size_t cap) {
    HKEY key;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, FB_RUN_KEY, 0, KEY_QUERY_VALUE, &key);
    if (rc == ERROR_FILE_NOT_FOUND) return 0;
    if (rc != ERROR_SUCCESS) return -1;
    wchar_t val[1024];
    DWORD type = 0;
    DWORD bytes = (DWORD)sizeof(val);
    rc = RegQueryValueExW(key, FB_RUN_VALUE, NULL, &type, (BYTE *)val, &bytes);
    RegCloseKey(key);
    if (rc == ERROR_FILE_NOT_FOUND) return 0;
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return -1;
    int len = (int)(bytes / sizeof(wchar_t));
    if (len > 0 && val[len - 1] == 0) len--;
    if (len <= 0) return 0;
    int need = WideCharToMultiByte(CP_UTF8, 0, val, len, (char *)buf, (int)cap, NULL, NULL);
    if (need <= 0 || (size_t)need > cap) return -1;
    return need;
}

#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <string>
#include <vector>
#include <thread>

static std::wstring fb_utf8_to_wide(const char *s) {
    if (!s || !s[0]) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return std::wstring();
    std::vector<wchar_t> buf(n);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, buf.data(), n);
    return std::wstring(buf.data());
}

static int fb_wide_to_utf8(const wchar_t *s, char *out, int cap) {
    if (!s) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return -3;
    if (n > cap) return -3;
    WideCharToMultiByte(CP_UTF8, 0, s, -1, out, cap, NULL, NULL);
    return 1;
}

static int CALLBACK fb_browse_callback(HWND hwnd, UINT uMsg, LPARAM lParam, LPARAM lpData) {
    if (uMsg == BFFM_INITIALIZED && lpData) {
        SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, lpData);
    }
    return 0;
}

static int fb_pick_folder_impl(HWND owner, const char *initial, const char *title, char *out, int cap) {
    std::wstring wtitle = fb_utf8_to_wide(title);
    std::wstring winitial = fb_utf8_to_wide(initial);

    // Modern IFileOpenDialog
    IFileOpenDialog *pfd = NULL;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void **)&pfd);
    if (SUCCEEDED(hr) && pfd) {
        DWORD opts = 0;
        pfd->GetOptions(&opts);
        pfd->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        if (!wtitle.empty()) pfd->SetTitle(wtitle.c_str());

        if (!winitial.empty()) {
            // if directory, set folder; else try parent
            DWORD attr = GetFileAttributesW(winitial.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                IShellItem *psi = NULL;
                if (SUCCEEDED(SHCreateItemFromParsingName(winitial.c_str(), NULL, IID_IShellItem, (void **)&psi)) && psi) {
                    pfd->SetFolder(psi);
                    psi->Release();
                }
            } else {
                // try parent
                std::wstring parent = winitial;
                size_t pos = parent.find_last_of(L"\\/");
                if (pos != std::wstring::npos) {
                    parent = parent.substr(0, pos);
                    IShellItem *psi = NULL;
                    if (SUCCEEDED(SHCreateItemFromParsingName(parent.c_str(), NULL, IID_IShellItem, (void **)&psi)) && psi) {
                        pfd->SetFolder(psi);
                        psi->Release();
                    }
                    std::wstring base = winitial.substr(pos + 1);
                    if (!base.empty()) pfd->SetFileName(base.c_str());
                } else {
                    pfd->SetFileName(winitial.c_str());
                }
            }
        }

        hr = pfd->Show(owner);
        if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            pfd->Release();
            return 0;
        }
        if (SUCCEEDED(hr)) {
            IShellItem *psiRes = NULL;
            hr = pfd->GetResult(&psiRes);
            if (SUCCEEDED(hr) && psiRes) {
                PWSTR psz = NULL;
                hr = psiRes->GetDisplayName(SIGDN_FILESYSPATH, &psz);
                if (SUCCEEDED(hr) && psz) {
                    int rc = fb_wide_to_utf8(psz, out, cap);
                    CoTaskMemFree(psz);
                    psiRes->Release();
                    pfd->Release();
                    return rc == 1 ? 1 : rc;
                }
                if (psiRes) psiRes->Release();
            }
        }
        pfd->Release();
        // fall through to fallback on failure
    }

    // Fallback SHBrowseForFolderW
    std::vector<wchar_t> initbuf(winitial.size() + 1);
    if (!winitial.empty()) {
        wcscpy(initbuf.data(), winitial.c_str());
    } else {
        initbuf.assign(1, 0);
    }
    BROWSEINFOW bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.hwndOwner = owner;
    bi.lpszTitle = wtitle.empty() ? L"Choose a folder" : wtitle.c_str();
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    bi.lpfn = fb_browse_callback;
    bi.lParam = (LPARAM)initbuf.data();

    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return 0;
    wchar_t wpath[MAX_PATH * 4];
    ZeroMemory(wpath, sizeof(wpath));
    if (!SHGetPathFromIDListW(pidl, wpath)) {
        CoTaskMemFree(pidl);
        return -2;
    }
    int rc = fb_wide_to_utf8(wpath, out, cap);
    CoTaskMemFree(pidl);
    return rc == 1 ? 1 : (rc < 0 ? rc : 0);
}

static int fb_pick_file_impl(HWND owner, const char *initial, const char *title, const char *filter_name, const char *filter_spec, char *out, int cap) {
    std::wstring wtitle = fb_utf8_to_wide(title);
    std::wstring winitial = fb_utf8_to_wide(initial);
    std::wstring wfname = fb_utf8_to_wide(filter_name);
    std::wstring wfspec = fb_utf8_to_wide(filter_spec);

    // Modern IFileOpenDialog
    IFileOpenDialog *pfd = NULL;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void **)&pfd);
    if (SUCCEEDED(hr) && pfd) {
        DWORD opts = 0;
        pfd->GetOptions(&opts);
        pfd->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
        if (!wtitle.empty()) pfd->SetTitle(wtitle.c_str());

        // file types
        if (wfspec.empty()) {
            std::wstring allname = wfname.empty() ? L"All files" : wfname;
            COMDLG_FILTERSPEC spec;
            spec.pszName = allname.c_str();
            spec.pszSpec = L"*.*";
            pfd->SetFileTypes(1, &spec);
        } else {
            std::wstring name = wfname.empty() ? L"Files" : wfname;
            COMDLG_FILTERSPEC spec;
            spec.pszName = name.c_str();
            spec.pszSpec = wfspec.c_str();
            pfd->SetFileTypes(1, &spec);
        }
        pfd->SetFileTypeIndex(1);

        if (!winitial.empty()) {
            DWORD attr = GetFileAttributesW(winitial.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                IShellItem *psi = NULL;
                if (SUCCEEDED(SHCreateItemFromParsingName(winitial.c_str(), NULL, IID_IShellItem, (void **)&psi)) && psi) {
                    pfd->SetFolder(psi);
                    psi->Release();
                }
            } else {
                std::wstring parent = winitial;
                size_t pos = parent.find_last_of(L"\\/");
                if (pos != std::wstring::npos) {
                    std::wstring pdir = parent.substr(0, pos);
                    IShellItem *psi = NULL;
                    if (SUCCEEDED(SHCreateItemFromParsingName(pdir.c_str(), NULL, IID_IShellItem, (void **)&psi)) && psi) {
                        pfd->SetFolder(psi);
                        psi->Release();
                    }
                    std::wstring base = winitial.substr(pos + 1);
                    if (!base.empty()) pfd->SetFileName(base.c_str());
                } else {
                    pfd->SetFileName(winitial.c_str());
                }
            }
        }

        hr = pfd->Show(owner);
        if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            pfd->Release();
            return 0;
        }
        if (SUCCEEDED(hr)) {
            IShellItem *psiRes = NULL;
            hr = pfd->GetResult(&psiRes);
            if (SUCCEEDED(hr) && psiRes) {
                PWSTR psz = NULL;
                hr = psiRes->GetDisplayName(SIGDN_FILESYSPATH, &psz);
                if (SUCCEEDED(hr) && psz) {
                    int rc = fb_wide_to_utf8(psz, out, cap);
                    CoTaskMemFree(psz);
                    psiRes->Release();
                    pfd->Release();
                    return rc == 1 ? 1 : rc;
                }
                if (psiRes) psiRes->Release();
            }
        }
        pfd->Release();
        // fall through
    }

    // Fallback GetOpenFileNameW
    std::vector<wchar_t> file(4096, 0);
    if (!winitial.empty()) {
        wcsncpy(file.data(), winitial.c_str(), file.size() - 1);
    }
    // build filter string
    std::vector<wchar_t> filter;
    if (wfspec.empty()) {
        const wchar_t *n = L"All files";
        const wchar_t *s = L"*.*";
        for (const wchar_t *p = n; *p; p++) filter.push_back(*p);
        filter.push_back(0);
        for (const wchar_t *p = s; *p; p++) filter.push_back(*p);
        filter.push_back(0);
        filter.push_back(0);
    } else {
        std::wstring name = wfname.empty() ? L"Files" : wfname;
        for (wchar_t c : name) filter.push_back(c);
        filter.push_back(0);
        for (wchar_t c : wfspec) filter.push_back(c);
        filter.push_back(0);
        filter.push_back(0);
    }

    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFile = file.data();
    ofn.nMaxFile = (DWORD)file.size();
    ofn.lpstrFilter = filter.data();
    ofn.lpstrTitle = wtitle.empty() ? L"Open a file" : wtitle.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        int rc = fb_wide_to_utf8(file.data(), out, cap);
        return rc == 1 ? 1 : (rc < 0 ? rc : 0);
    }
    if (CommDlgExtendedError() == 0) return 0;
    return -2;
}

static void fb_pick_folder_thread(const char *initial, const char *title, char *out, int cap, HWND owner, int *result) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool uninit = SUCCEEDED(hr) || hr == S_FALSE;
    *result = fb_pick_folder_impl(owner, initial, title, out, cap);
    if (uninit) CoUninitialize();
}

static void fb_pick_file_thread(const char *initial, const char *title, const char *fname, const char *fspec, char *out, int cap, HWND owner, int *result) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool uninit = SUCCEEDED(hr) || hr == S_FALSE;
    *result = fb_pick_file_impl(owner, initial, title, fname, fspec, out, cap);
    if (uninit) CoUninitialize();
}

extern "C" int32_t fb_win_pick_folder(const char *initial_utf8, const char *title_utf8, char *out_utf8, int out_cap) {
    if (!out_utf8 || out_cap <= 0) return -1;
    // ensure buffer cleared
    out_utf8[0] = '\0';
    if (initial_utf8 == NULL) initial_utf8 = "";
    if (title_utf8 == NULL) title_utf8 = "";

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (hr == RPC_E_CHANGED_MODE) {
        HWND owner = GetForegroundWindow();
        int result = 0;
        std::thread t(fb_pick_folder_thread, initial_utf8, title_utf8, out_utf8, out_cap, owner, &result);
        t.join();
        return result;
    }
    bool uninit = SUCCEEDED(hr) || hr == S_FALSE;
    int result = fb_pick_folder_impl(GetForegroundWindow(), initial_utf8, title_utf8, out_utf8, out_cap);
    if (uninit) CoUninitialize();
    return result;
}

extern "C" int32_t fb_win_pick_file(const char *initial_utf8, const char *title_utf8, const char *filter_name_utf8, const char *filter_spec_utf8, char *out_utf8, int out_cap) {
    if (!out_utf8 || out_cap <= 0) return -1;
    out_utf8[0] = '\0';
    if (initial_utf8 == NULL) initial_utf8 = "";
    if (title_utf8 == NULL) title_utf8 = "";
    if (filter_name_utf8 == NULL) filter_name_utf8 = "";
    if (filter_spec_utf8 == NULL) filter_spec_utf8 = "";

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (hr == RPC_E_CHANGED_MODE) {
        HWND owner = GetForegroundWindow();
        int result = 0;
        std::thread t(fb_pick_file_thread, initial_utf8, title_utf8, filter_name_utf8, filter_spec_utf8, out_utf8, out_cap, owner, &result);
        t.join();
        return result;
    }
    bool uninit = SUCCEEDED(hr) || hr == S_FALSE;
    int result = fb_pick_file_impl(GetForegroundWindow(), initial_utf8, title_utf8, filter_name_utf8, filter_spec_utf8, out_utf8, out_cap);
    if (uninit) CoUninitialize();
    return result;
}

static HICON g_fb_icon_big = NULL;
static HICON g_fb_icon_small = NULL;
static std::string g_fb_icon_path;

extern "C" int32_t fb_win_set_window_icon(const char *ico_path_utf8) {
    if (!ico_path_utf8 || !ico_path_utf8[0]) return -1;
    if (g_fb_icon_big == NULL || g_fb_icon_path != std::string(ico_path_utf8)) {
        if (g_fb_icon_big) { DestroyIcon(g_fb_icon_big); g_fb_icon_big = NULL; }
        if (g_fb_icon_small && g_fb_icon_small != g_fb_icon_big) { DestroyIcon(g_fb_icon_small); g_fb_icon_small = NULL; }
        std::wstring wpath = fb_utf8_to_wide(ico_path_utf8);
        int cx_big = GetSystemMetrics(SM_CXICON);
        int cy_big = GetSystemMetrics(SM_CYICON);
        HICON big = (HICON)LoadImageW(NULL, wpath.c_str(), IMAGE_ICON, cx_big, cy_big, LR_LOADFROMFILE);
        if (!big) {
            big = (HICON)LoadImageW(NULL, wpath.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
        }
        if (!big) return -2;
        int cx_small = GetSystemMetrics(SM_CXSMICON);
        int cy_small = GetSystemMetrics(SM_CYSMICON);
        HICON sm = (HICON)LoadImageW(NULL, wpath.c_str(), IMAGE_ICON, cx_small, cy_small, LR_LOADFROMFILE);
        if (!sm) sm = big;
        g_fb_icon_big = big;
        g_fb_icon_small = sm;
        g_fb_icon_path = ico_path_utf8;
    }
    struct Ctx { DWORD pid; HICON big; HICON sm; int count; } ctx;
    ctx.pid = GetCurrentProcessId();
    ctx.big = g_fb_icon_big;
    ctx.sm = g_fb_icon_small;
    ctx.count = 0;
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        Ctx *c = (Ctx *)lp;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != c->pid) return TRUE;
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)c->big);
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)c->sm);
        c->count++;
        return TRUE;
    }, (LPARAM)&ctx);
    if (ctx.count > 0) return 1;
    return 0;
}

/* M3.75: blocking HTTP GET to a file (WinHTTP). Downloads to <out>.part, then renames. */
extern "C" int32_t fb_win_http_get(const char *url_utf8, const char *out_path_utf8) {
    if (!url_utf8 || !url_utf8[0] || !out_path_utf8 || !out_path_utf8[0]) return -1;
    std::wstring wurl = fb_utf8_to_wide(url_utf8);
    std::wstring wout = fb_utf8_to_wide(out_path_utf8);
    if (wurl.empty() || wout.empty()) return -1;
    wchar_t host[1024];
    wchar_t path[8192];
    wchar_t extra[4096];
    URL_COMPONENTS uc;
    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host;
    uc.dwHostNameLength = 1024;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 8192;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) return -2;
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) return -2;
    std::wstring whost(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring wpath(uc.lpszUrlPath, uc.dwUrlPathLength);
    wpath.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (whost.empty()) return -2;

    std::wstring wpart = wout + L".part";
    HINTERNET session = NULL;
    HINTERNET connect = NULL;
    HINTERNET request = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    int rc = 0;
    const unsigned long long max_bytes = 200ull * 1024ull * 1024ull;

    session = WinHttpOpen(L"frame-blood/0.137", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(L"frame-blood/0.137", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) { rc = -3; goto done; }
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);

    connect = WinHttpConnect(session, whost.c_str(), uc.nPort, 0);
    if (!connect) { rc = -4; goto done; }

    {
        DWORD flags = WINHTTP_FLAG_REFRESH;
        if (uc.nScheme == INTERNET_SCHEME_HTTPS) flags |= WINHTTP_FLAG_SECURE;
        request = WinHttpOpenRequest(connect, L"GET", wpath.c_str(), NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    }
    if (!request) { rc = -5; goto done; }

    {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    }
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) { rc = -6; goto done; }
    if (!WinHttpReceiveResponse(request, NULL)) { rc = -7; goto done; }

    {
        DWORD status = 0;
        DWORD status_size = sizeof(status);
        if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX)) {
            rc = -8; goto done;
        }
        if (status != 200) { rc = -100 - (int)status; goto done; }
    }

    file = CreateFileW(wpart.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) { rc = -9; goto done; }

    {
        std::vector<char> buf(65536);
        unsigned long long total = 0;
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(request, &avail)) { rc = -11; goto done; }
            if (avail == 0) break;
            while (avail > 0) {
                DWORD want = avail > 65536 ? 65536 : avail;
                DWORD got = 0;
                if (!WinHttpReadData(request, buf.data(), want, &got)) { rc = -11; goto done; }
                if (got == 0) { avail = 0; break; }
                if (total + got > max_bytes) { rc = -13; goto done; }
                DWORD written = 0;
                if (!WriteFile(file, buf.data(), got, &written, NULL) || written != got) { rc = -10; goto done; }
                total += got;
                avail -= got;
            }
        }
    }

    CloseHandle(file);
    file = INVALID_HANDLE_VALUE;
    if (!MoveFileExW(wpart.c_str(), wout.c_str(), MOVEFILE_REPLACE_EXISTING)) { rc = -12; goto done; }

done:
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    if (rc != 0) DeleteFileW(wpart.c_str());
    return rc;
}

/* Small file helper for the UI temp thumbnails (no delete in Blood std Fs). */
extern "C" int32_t fb_win_file_delete(const char *path_utf8) {
    if (!path_utf8 || !path_utf8[0]) return -1;
    std::wstring wpath = fb_utf8_to_wide(path_utf8);
    if (wpath.empty()) return -1;
    return DeleteFileW(wpath.c_str()) ? 0 : -1;
}

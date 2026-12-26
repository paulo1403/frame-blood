/*
 * frame-blood Linux desktop host (M2).
 * X11 backend: one override-redirect DESKTOP-type window per monitor (XRandR),
 * painted with a cover-scaled image decoded by stb_image. Wayland sessions are
 * not supported here (XWayland desktop windows are not real background layers).
 *
 * Engine/CLI logic lives in Blood; this file is only the platform shell.
 */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/extensions/Xrandr.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include "stb_image.h"

#define FB_MAX_MONITORS 8

typedef struct FbLinuxMonitor {
    Window win;
    GC gc;
    int width;
    int height;
    Pixmap pm;
    XImage *ximg;
} FbLinuxMonitor;

typedef struct FbLinuxDesktop {
    Display *dpy;
    int screen;
    Window root;
    int count;
    FbLinuxMonitor *mon[FB_MAX_MONITORS];
} FbLinuxDesktop;

static int fb_shift(unsigned long mask) {
    int s = 0;
    if (!mask) return 0;
    while ((mask & 1) == 0) { mask >>= 1; s++; }
    return s;
}

static int fb_bits(unsigned long mask) {
    int c = 0;
    while (mask) { c += (int)(mask & 1); mask >>= 1; }
    return c;
}

static unsigned long fb_pack_pixel(Visual *v, unsigned int r, unsigned int g, unsigned int b) {
    unsigned long rmask = v->red_mask, gmask = v->green_mask, bmask = v->blue_mask;
    int rb = fb_bits(rmask), gb = fb_bits(gmask), bb = fb_bits(bmask);
    unsigned long rv = rb >= 8 ? r : (r >> (8 - rb));
    unsigned long gv = gb >= 8 ? g : (g >> (8 - gb));
    unsigned long bv = bb >= 8 ? b : (b >> (8 - bb));
    return ((rv << fb_shift(rmask)) & rmask) |
           ((gv << fb_shift(gmask)) & gmask) |
           ((bv << fb_shift(bmask)) & bmask);
}

/* Bilinear cover-scaled RGBA -> XImage pixel buffer for monitor w x h. */
static unsigned char *fb_render_scaled(const unsigned char *rgba, int iw, int ih,
                                       int vw, int vh, Visual *visual) {
    int sx = 0, sy = 0, sw = iw, sh = ih;
    double src_aspect = (double)iw / (double)ih;
    double dst_aspect = (double)vw / (double)vh;
    if (src_aspect > dst_aspect) {
        sw = (int)(ih * dst_aspect + 0.5);
        if (sw > iw) sw = iw;
        sx = (iw - sw) / 2;
    } else {
        sh = (int)(iw / dst_aspect + 0.5);
        if (sh > ih) sh = ih;
        sy = (ih - sh) / 2;
    }
    unsigned char *buf = (unsigned char *)malloc((size_t)vw * (size_t)vh * 4);
    if (!buf) return NULL;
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
        const unsigned char *row0 = rgba + ((size_t)(sy + y0) * (size_t)iw + (size_t)sx) * 4;
        const unsigned char *row1 = rgba + ((size_t)(sy + y1) * (size_t)iw + (size_t)sx) * 4;
        unsigned char *out = buf + (size_t)y * (size_t)vw * 4;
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
            unsigned int c3[3];
            for (int c = 0; c < 3; c++) {
                double v = p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
                int iv = (int)(v + 0.5);
                if (iv < 0) iv = 0;
                if (iv > 255) iv = 255;
                c3[c] = (unsigned int)iv;
            }
            unsigned long px = fb_pack_pixel(visual, c3[0], c3[1], c3[2]);
            memcpy(out + (size_t)x * 4, &px, 4);
        }
    }
    return buf;
}

extern "C" uint64_t fb_linux_desktop_create(void) {
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "frame-blood: cannot open X11 display (is DISPLAY set?)\n");
        return 0;
    }
    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    Visual *visual = DefaultVisual(dpy, screen);
    int depth = DefaultDepth(dpy, screen);

    FbLinuxDesktop *d = (FbLinuxDesktop *)calloc(1, sizeof(FbLinuxDesktop));
    if (!d) { XCloseDisplay(dpy); return 0; }
    d->dpy = dpy;
    d->screen = screen;
    d->root = root;

    Atom wm_type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
    Atom wm_desktop = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DESKTOP", False);

    int nmon = 0;
    XRRMonitorInfo *mons = XRRGetMonitors(dpy, root, True, &nmon);
    if (!mons || nmon <= 0) {
        XRRFreeMonitors(mons);
        mons = NULL;
        nmon = 1;
    }
    for (int i = 0; i < nmon && d->count < FB_MAX_MONITORS; i++) {
        int mx = 0, my = 0, mw = DisplayWidth(dpy, screen), mh = DisplayHeight(dpy, screen);
        if (mons) {
            mx = mons[i].x;
            my = mons[i].y;
            mw = mons[i].width;
            mh = mons[i].height;
        }
        if (mw <= 0 || mh <= 0) continue;
        FbLinuxMonitor *m = (FbLinuxMonitor *)calloc(1, sizeof(FbLinuxMonitor));
        if (!m) continue;
        m->width = mw;
        m->height = mh;

        XSetWindowAttributes attrs;
        memset(&attrs, 0, sizeof(attrs));
        attrs.override_redirect = True;
        attrs.background_pixmap = None;
        attrs.event_mask = ExposureMask | StructureNotifyMask;
        Window win = XCreateWindow(dpy, root, mx, my, (unsigned int)mw, (unsigned int)mh, 0,
                                   CopyFromParent, InputOutput, CopyFromParent,
                                   CWOverrideRedirect | CWBackPixmap | CWEventMask, &attrs);
        m->win = win;
        m->gc = XCreateGC(dpy, win, 0, NULL);
        XStoreName(dpy, win, "frame-blood");
        XChangeProperty(dpy, win, wm_type, XA_ATOM, 32, PropModeReplace,
                        (unsigned char *)&wm_desktop, 1);
        XMapWindow(dpy, win);
        XLowerWindow(dpy, win);
        (void)visual;
        (void)depth;
        d->mon[d->count++] = m;
    }
    if (mons) XRRFreeMonitors(mons);
    if (d->count == 0) {
        XCloseDisplay(dpy);
        free(d);
        return 0;
    }
    XFlush(dpy);
    return (uint64_t)(uintptr_t)d;
}

extern "C" int32_t fb_linux_desktop_count(uint64_t handle) {
    FbLinuxDesktop *d = (FbLinuxDesktop *)(uintptr_t)handle;
    return d ? d->count : 0;
}

extern "C" int32_t fb_linux_desktop_present(uint64_t handle, uint32_t monitor_index,
                                            const uint8_t *path, size_t path_len) {
    FbLinuxDesktop *d = (FbLinuxDesktop *)(uintptr_t)handle;
    if (!d || !path || monitor_index >= (uint32_t)d->count) return -1;
    FbLinuxMonitor *m = d->mon[monitor_index];

    char *cpath = (char *)malloc(path_len + 1);
    if (!cpath) return -1;
    memcpy(cpath, path, path_len);
    cpath[path_len] = '\0';
    int w = 0, h = 0, n = 0;
    unsigned char *rgba = stbi_load(cpath, &w, &h, &n, 4);
    free(cpath);
    if (!rgba || w <= 0 || h <= 0) {
        if (rgba) stbi_image_free(rgba);
        return -2;
    }
    Visual *visual = DefaultVisual(d->dpy, d->screen);
    int depth = DefaultDepth(d->dpy, d->screen);
    unsigned char *scaled = fb_render_scaled(rgba, w, h, m->width, m->height, visual);
    stbi_image_free(rgba);
    if (!scaled) return -3;

    XImage *img = XCreateImage(d->dpy, visual, (unsigned int)depth, ZPixmap, 0,
                               (char *)scaled, (unsigned int)m->width, (unsigned int)m->height,
                               32, m->width * 4);
    if (!img) {
        free(scaled);
        return -4;
    }
    Pixmap pm = XCreatePixmap(d->dpy, m->win, (unsigned int)m->width, (unsigned int)m->height,
                              (unsigned int)depth);
    if (!pm) {
        XDestroyImage(img);
        return -5;
    }
    XPutImage(d->dpy, pm, m->gc, img, 0, 0, 0, 0,
              (unsigned int)m->width, (unsigned int)m->height);
    XSetWindowBackgroundPixmap(d->dpy, m->win, pm);
    XClearWindow(d->dpy, m->win);
    XFlush(d->dpy);

    if (m->pm) XFreePixmap(d->dpy, m->pm);
    if (m->ximg) XDestroyImage(m->ximg);
    m->pm = pm;
    m->ximg = img;
    return 0;
}

extern "C" int32_t fb_linux_desktop_pump(uint64_t handle, uint32_t timeout_ms) {
    FbLinuxDesktop *d = (FbLinuxDesktop *)(uintptr_t)handle;
    if (!d) return 0;
    for (int pass = 0; pass < 2; pass++) {
        while (XPending(d->dpy) > 0) {
            XEvent ev;
            XNextEvent(d->dpy, &ev);
            if (ev.type == Expose) {
                for (int i = 0; i < d->count; i++) {
                    if (d->mon[i]->win == ev.xexpose.window) {
                        XClearWindow(d->dpy, d->mon[i]->win);
                    }
                }
            }
        }
        if (pass == 0) {
            struct pollfd pfd;
            pfd.fd = ConnectionNumber(d->dpy);
            pfd.events = POLLIN;
            pfd.revents = 0;
            poll(&pfd, 1, (int)timeout_ms);
        }
    }
    XFlush(d->dpy);
    return 1;
}

extern "C" void fb_linux_desktop_destroy(uint64_t handle) {
    FbLinuxDesktop *d = (FbLinuxDesktop *)(uintptr_t)handle;
    if (!d) return;
    for (int i = 0; i < d->count; i++) {
        FbLinuxMonitor *m = d->mon[i];
        if (m->ximg) XDestroyImage(m->ximg);
        if (m->pm) XFreePixmap(d->dpy, m->pm);
        if (m->gc) XFreeGC(d->dpy, m->gc);
        if (m->win) XDestroyWindow(d->dpy, m->win);
        free(m);
    }
    XCloseDisplay(d->dpy);
    free(d);
}

#define _POSIX_C_SOURCE 200809L

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#ifdef HAVE_XFT
#include <X11/Xft/Xft.h>
#endif

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "config.h"

#define HDR_H 28
#define DIV_W 2

typedef enum {
    LAYOUT_50_50 = 0,
    LAYOUT_62_38,
    LAYOUT_75_25,
    LAYOUT_35_65,
    LAYOUT_FULL_WEB,
    LAYOUT_FULL_TERM,
    LAYOUT_COUNT
} split_layout_t;

static volatile sig_atomic_t g_got_sigchld = 0;
static volatile sig_atomic_t g_got_sigterm = 0;
static int g_sig_pipe[2] = { -1, -1 };
static bool g_x11_err = false;

typedef struct {
    int x1, x2;
} btn_rect_t;

typedef struct {
    unsigned long bg_dark;
    unsigned long hdr_bg;
    unsigned long border_col;
    unsigned long text_main;
    unsigned long text_muted;
    unsigned long gem_bg;
    unsigned long gem_fg;
    unsigned long term_bg;
    unsigned long term_fg;
    unsigned long btn_bg;
    unsigned long layout_bg;
    unsigned long layout_fg;
    unsigned long close_bg;
    unsigned long close_fg;
} ui_palette_t;

typedef struct {
#ifdef HAVE_XFT
    XftFont *font_ui;
    XftDraw *draw_top;
    XftDraw *draw_left;
    XftColor xft_main;
    XftColor xft_muted;
    XftColor xft_gem;
    XftColor xft_term;
    XftColor xft_layout;
    XftColor xft_close;
    bool has_xft;
#endif
    Display *dpy;
    int screen;
} ui_text_ctx_t;

typedef struct {
    btn_rect_t r_gem;
    btn_rect_t r_term;
    btn_rect_t r_layout[LAYOUT_COUNT];
    btn_rect_t r_reload;
    btn_rect_t r_close;
} header_hitmap_t;

static int x11_error_handler(Display *dpy, XErrorEvent *ev) {
    (void)dpy;
    (void)ev;
    g_x11_err = true;
    return 0;
}

static void on_signal(int sig) {
    int saved = errno;
    char c = (sig == SIGCHLD) ? 'C' : 'T';
    if (sig == SIGCHLD) {
        g_got_sigchld = 1;
    } else {
        g_got_sigterm = 1;
    }
    if (g_sig_pipe[1] >= 0) {
        ssize_t r = write(g_sig_pipe[1], &c, 1);
        (void)r;
    }
    errno = saved;
}

static bool setup_signals(void) {
    if (pipe(g_sig_pipe) != 0) return false;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    return true;
}

static unsigned long alloc_hex_color(Display *dpy, Colormap cmap, const char *hex, unsigned long fallback) {
    XColor c;
    if (XParseColor(dpy, cmap, hex, &c) && XAllocColor(dpy, cmap, &c)) {
        return c.pixel;
    }
    return fallback;
}

#ifdef HAVE_XFT
static void alloc_xft_hex(Display *dpy, int screen, Colormap cmap, unsigned short r, unsigned short g, unsigned short b, XftColor *out) {
    XRenderColor rc = { r, g, b, 0xffff };
    XftColorAllocValue(dpy, DefaultVisual(dpy, screen), cmap, &rc, out);
}
#endif

static void init_text_ctx(ui_text_ctx_t *tc, Display *dpy, int screen, Colormap cmap, Window top_win, Window left_win) {
    memset(tc, 0, sizeof(*tc));
    tc->dpy = dpy;
    tc->screen = screen;
#ifdef HAVE_XFT
    tc->font_ui = XftFontOpenName(dpy, screen, "DejaVu Sans:pixelsize=11:antialias=true");
    if (!tc->font_ui) tc->font_ui = XftFontOpenName(dpy, screen, "sans:pixelsize=11:antialias=true");
    if (tc->font_ui) {
        Visual *vis = DefaultVisual(dpy, screen);
        tc->draw_top = XftDrawCreate(dpy, top_win, vis, cmap);
        tc->draw_left = XftDrawCreate(dpy, left_win, vis, cmap);
        if (tc->draw_top && tc->draw_left) {
            alloc_xft_hex(dpy, screen, cmap, 0xe600, 0xed00, 0xf300, &tc->xft_main);
            alloc_xft_hex(dpy, screen, cmap, 0x8b00, 0x9400, 0x9e00, &tc->xft_muted);
            alloc_xft_hex(dpy, screen, cmap, 0x0000, 0xe500, 0xb000, &tc->xft_gem);
            alloc_xft_hex(dpy, screen, cmap, 0x5c00, 0xc800, 0xff00, &tc->xft_term);
            alloc_xft_hex(dpy, screen, cmap, 0xf200, 0xcc00, 0x6000, &tc->xft_layout);
            alloc_xft_hex(dpy, screen, cmap, 0xf800, 0x5100, 0x4900, &tc->xft_close);
            tc->has_xft = true;
        }
    }
#else
    (void)cmap;
    (void)top_win;
    (void)left_win;
#endif
}

static void destroy_text_ctx(ui_text_ctx_t *tc) {
#ifdef HAVE_XFT
    if (tc->has_xft) {
        Colormap cmap = DefaultColormap(tc->dpy, tc->screen);
        Visual *vis = DefaultVisual(tc->dpy, tc->screen);
        XftColorFree(tc->dpy, vis, cmap, &tc->xft_main);
        XftColorFree(tc->dpy, vis, cmap, &tc->xft_muted);
        XftColorFree(tc->dpy, vis, cmap, &tc->xft_gem);
        XftColorFree(tc->dpy, vis, cmap, &tc->xft_term);
        XftColorFree(tc->dpy, vis, cmap, &tc->xft_layout);
        XftColorFree(tc->dpy, vis, cmap, &tc->xft_close);
    }
    if (tc->draw_top) XftDrawDestroy(tc->draw_top);
    if (tc->draw_left) XftDrawDestroy(tc->draw_left);
    if (tc->font_ui) XftFontClose(tc->dpy, tc->font_ui);
#else
    (void)tc;
#endif
}

static int measure_utf8_px(const ui_text_ctx_t *tc, const char *s) {
    if (!s || !s[0]) return 0;
#ifdef HAVE_XFT
    if (tc->has_xft && tc->font_ui) {
        XGlyphInfo ext;
        XftTextExtentsUtf8(tc->dpy, tc->font_ui, (const FcChar8 *)s, (int)strlen(s), &ext);
        return (int)ext.xOff;
    }
#else
    (void)tc;
#endif
    return (int)strlen(s) * 6;
}

typedef enum {
    TXT_MAIN = 0,
    TXT_MUTED,
    TXT_GEM,
    TXT_TERM,
    TXT_LAYOUT,
    TXT_CLOSE
} ui_txt_role_t;

static void draw_utf8(
    const ui_text_ctx_t *tc,
    bool is_left_win,
    Window win,
    GC gc,
    const ui_palette_t *pal,
    ui_txt_role_t role,
    int x,
    int y,
    const char *s
) {
    if (!s || !s[0]) return;
#ifdef HAVE_XFT
    if (tc->has_xft && tc->font_ui) {
        XftDraw *dr = is_left_win ? tc->draw_left : tc->draw_top;
        const XftColor *xc = &tc->xft_main;
        switch (role) {
        case TXT_MUTED: xc = &tc->xft_muted; break;
        case TXT_GEM:   xc = &tc->xft_gem;   break;
        case TXT_TERM:  xc = &tc->xft_term;  break;
        case TXT_LAYOUT:xc = &tc->xft_layout;break;
        case TXT_CLOSE: xc = &tc->xft_close; break;
        case TXT_MAIN:  default: xc = &tc->xft_main; break;
        }
        XftDrawStringUtf8(dr, xc, tc->font_ui, x, y, (const FcChar8 *)s, (int)strlen(s));
        return;
    }
#else
    (void)tc;
    (void)is_left_win;
#endif
    unsigned long col = pal->text_main;
    switch (role) {
    case TXT_MUTED: col = pal->text_muted; break;
    case TXT_GEM:   col = pal->gem_fg;     break;
    case TXT_TERM:  col = pal->term_fg;    break;
    case TXT_LAYOUT:col = pal->layout_fg;  break;
    case TXT_CLOSE: col = pal->close_fg;   break;
    case TXT_MAIN:  default: col = pal->text_main; break;
    }
    XSetForeground(tc->dpy, gc, col);
    XDrawString(tc->dpy, win, gc, x, y, s, (int)strlen(s));
}

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

static split_layout_t parse_layout_arg(const char *s) {
    if (!s || !s[0]) return LAYOUT_50_50;
    if (strcmp(s, "62/38") == 0 || strcmp(s, "62") == 0 || strcasecmp(s, "wide") == 0) {
        return LAYOUT_62_38;
    }
    if (strcmp(s, "75/25") == 0 || strcmp(s, "75") == 0 || strcasecmp(s, "focus") == 0) {
        return LAYOUT_75_25;
    }
    if (strcmp(s, "35/65") == 0 || strcmp(s, "35") == 0 || strcasecmp(s, "term-wide") == 0) {
        return LAYOUT_35_65;
    }
    if (strcmp(s, "100/0") == 0 || strcmp(s, "100") == 0 || strcasecmp(s, "ai") == 0 || strcasecmp(s, "gemini") == 0) {
        return LAYOUT_FULL_WEB;
    }
    if (strcmp(s, "0/100") == 0 || strcmp(s, "0") == 0 || strcasecmp(s, "term") == 0 || strcasecmp(s, "terminal") == 0) {
        return LAYOUT_FULL_TERM;
    }
    return LAYOUT_50_50;
}

static void query_workarea(Display *dpy, int screen, int *out_w, int *out_h) {
    int sw = DisplayWidth(dpy, screen);
    int sh = DisplayHeight(dpy, screen);
    int w = sw > 0 ? sw : 1024;
    int h = sh > 26 ? (sh - 26) : (sh > 0 ? sh : 574);

    Atom net_wa = XInternAtom(dpy, "_NET_WORKAREA", True);
    if (net_wa != None) {
        Atom actual_type = None;
        int actual_format = 0;
        unsigned long nitems = 0, bytes_after = 0;
        unsigned char *prop = NULL;
        if (XGetWindowProperty(dpy, RootWindow(dpy, screen), net_wa, 0, 4, False,
                               XA_CARDINAL, &actual_type, &actual_format,
                               &nitems, &bytes_after, &prop) == Success && prop) {
            if (actual_format == 32 && nitems >= 4) {
                long *vals = (long *)prop;
                if (vals[2] >= 320 && vals[3] >= 200) {
                    w = (int)vals[2];
                    h = (int)vals[3];
                }
            }
            XFree(prop);
        }
    }

    if (*out_w <= 0) *out_w = w;
    if (*out_h <= 0) *out_h = h;
}

static void snapshot_root_windows(Display *dpy, Window root, Window top_win, Window *out_wins, size_t cap, size_t *out_n) {
    *out_n = 0;
    Window qroot = None, qparent = None, *children = NULL;
    unsigned int nchildren = 0;
    if (XQueryTree(dpy, root, &qroot, &qparent, &children, &nchildren) != 0 && children) {
        for (unsigned int i = 0; i < nchildren && *out_n < cap; i++) {
            if (children[i] != top_win) {
                out_wins[(*out_n)++] = children[i];
            }
        }
        XFree(children);
    }
}

static bool window_in_list(Window w, const Window *list, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (list[i] == w) return true;
    }
    return false;
}

static pid_t get_window_pid(Display *dpy, Window w, Atom net_wm_pid) {
    if (net_wm_pid == None) return 0;
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    pid_t pid = 0;
    if (XGetWindowProperty(dpy, w, net_wm_pid, 0, 1, False, XA_CARDINAL,
                           &actual_type, &actual_format, &nitems,
                           &bytes_after, &prop) == Success && prop) {
        if (actual_format == 32 && nitems >= 1) {
            pid = (pid_t)(*(long *)prop);
        }
        XFree(prop);
    }
    return pid;
}

static bool window_matches_class(Display *dpy, Window w, const char *target_cls) {
    if (!target_cls || !target_cls[0]) return false;
    XClassHint ch = {0};
    bool ok = false;
    if (XGetClassHint(dpy, w, &ch) != 0) {
        if ((ch.res_name && str_contains_ci(ch.res_name, target_cls)) ||
            (ch.res_class && str_contains_ci(ch.res_class, target_cls))) {
            ok = true;
        }
        if (ch.res_name) XFree(ch.res_name);
        if (ch.res_class) XFree(ch.res_class);
    }
    return ok;
}

static bool is_viewable_app_window(Display *dpy, Window w) {
    XWindowAttributes attr;
    g_x11_err = false;
    if (!XGetWindowAttributes(dpy, w, &attr) || g_x11_err) return false;
    if (attr.override_redirect) return false;
    if (attr.map_state != IsViewable) return false;
    if (attr.width < 120 || attr.height < 120) return false;
    return true;
}

static Window find_new_browser_window(
    Display *dpy,
    Window root,
    Window top_win,
    const Window *initial_wins,
    size_t n_initial,
    const char *match_cls,
    pid_t web_pid,
    Atom net_client_list,
    Atom net_wm_pid
) {
    if (net_client_list != None) {
        Atom actual_type = None;
        int actual_format = 0;
        unsigned long nitems = 0, bytes_after = 0;
        unsigned char *prop = NULL;
        if (XGetWindowProperty(dpy, root, net_client_list, 0, 1024, False,
                               XA_WINDOW, &actual_type, &actual_format,
                               &nitems, &bytes_after, &prop) == Success && prop) {
            Window *clients = (Window *)prop;
            for (unsigned long i = 0; i < nitems; i++) {
                Window w = clients[i];
                if (w == top_win || window_in_list(w, initial_wins, n_initial)) continue;
                if (!is_viewable_app_window(dpy, w)) continue;
                if (window_matches_class(dpy, w, match_cls) ||
                    (web_pid > 0 && get_window_pid(dpy, w, net_wm_pid) == web_pid)) {
                    XFree(prop);
                    return w;
                }
            }
            for (unsigned long i = 0; i < nitems; i++) {
                Window w = clients[i];
                if (w == top_win || window_in_list(w, initial_wins, n_initial)) continue;
                if (is_viewable_app_window(dpy, w)) {
                    XFree(prop);
                    return w;
                }
            }
            XFree(prop);
        }
    }

    Window qroot = None, qparent = None, *children = NULL;
    unsigned int nchildren = 0;
    if (XQueryTree(dpy, root, &qroot, &qparent, &children, &nchildren) != 0 && children) {
        for (unsigned int i = 0; i < nchildren; i++) {
            Window w = children[i];
            if (w == top_win || window_in_list(w, initial_wins, n_initial)) continue;
            if (!is_viewable_app_window(dpy, w)) continue;
            if (window_matches_class(dpy, w, match_cls) ||
                (web_pid > 0 && get_window_pid(dpy, w, net_wm_pid) == web_pid)) {
                XFree(children);
                return w;
            }
        }
        for (unsigned int i = 0; i < nchildren; i++) {
            Window frame = children[i];
            if (frame == top_win) continue;
            Window r2 = None, p2 = None, *sub = NULL;
            unsigned int nsub = 0;
            if (XQueryTree(dpy, frame, &r2, &p2, &sub, &nsub) != 0 && sub) {
                for (unsigned int j = 0; j < nsub; j++) {
                    Window w = sub[j];
                    if (w == top_win || window_in_list(w, initial_wins, n_initial)) continue;
                    if (!is_viewable_app_window(dpy, w)) continue;
                    if (window_matches_class(dpy, w, match_cls) ||
                        (web_pid > 0 && get_window_pid(dpy, w, net_wm_pid) == web_pid)) {
                        XFree(sub);
                        XFree(children);
                        return w;
                    }
                }
                XFree(sub);
            }
        }
        XFree(children);
    }

    return None;
}

static void compute_pane_dims(
    int total_w,
    int total_h,
    split_layout_t layout,
    int *out_lw,
    int *out_rx,
    int *out_rw,
    int *out_ph,
    bool *out_show_left,
    bool *out_show_right
) {
    int ph = total_h > (HDR_H + 60) ? (total_h - HDR_H) : 60;
    *out_ph = ph;

    if (layout == LAYOUT_FULL_WEB) {
        *out_show_left = true;
        *out_show_right = false;
        *out_lw = total_w;
        *out_rx = total_w;
        *out_rw = 1;
        return;
    }
    if (layout == LAYOUT_FULL_TERM) {
        *out_show_left = false;
        *out_show_right = true;
        *out_lw = 1;
        *out_rx = 0;
        *out_rw = total_w;
        return;
    }

    *out_show_left = true;
    *out_show_right = true;
    int lw = total_w / 2 - (DIV_W / 2);
    switch (layout) {
    case LAYOUT_62_38: lw = (total_w * 62) / 100; break;
    case LAYOUT_75_25: lw = (total_w * 75) / 100; break;
    case LAYOUT_35_65: lw = (total_w * 35) / 100; break;
    case LAYOUT_50_50:
    default:
        lw = total_w / 2 - (DIV_W / 2);
        break;
    }
    if (lw < 120) lw = 120;
    if (lw > total_w - DIV_W - 120) lw = total_w - DIV_W - 120;
    int rx = lw + DIV_W;
    int rw = total_w - rx;
    if (rw < 80) rw = 80;
    *out_lw = lw;
    *out_rx = rx;
    *out_rw = rw;
}

static void resize_children(
    Display *dpy,
    Window left_win,
    Window right_win,
    Window web_win,
    Window term_win,
    int total_w,
    int total_h,
    split_layout_t layout
) {
    if (total_w < 240 || total_h < (HDR_H + 80)) return;
    int lw = 0, rx = 0, rw = 0, ph = 0;
    bool show_left = true, show_right = true;
    compute_pane_dims(total_w, total_h, layout, &lw, &rx, &rw, &ph, &show_left, &show_right);

    if (show_left) {
        XMoveResizeWindow(dpy, left_win, 0, HDR_H, (unsigned int)lw, (unsigned int)ph);
        XMapWindow(dpy, left_win);
        if (web_win != None) {
            XMoveResizeWindow(dpy, web_win, 0, 0, (unsigned int)lw, (unsigned int)ph);
        }
    } else {
        XUnmapWindow(dpy, left_win);
    }

    if (show_right) {
        XMoveResizeWindow(dpy, right_win, rx, HDR_H, (unsigned int)rw, (unsigned int)ph);
        XMapWindow(dpy, right_win);
        if (term_win != None) {
            XMoveResizeWindow(dpy, term_win, 0, 0, (unsigned int)rw, (unsigned int)ph);
        }
    } else {
        XUnmapWindow(dpy, right_win);
    }
}

static void focus_pane_terminal(Display *dpy, Window term_win) {
    if (term_win == None) return;
    Window r = None, p = None, *ch = NULL;
    unsigned int n = 0;
    Window target = term_win;
    if (XQueryTree(dpy, term_win, &r, &p, &ch, &n) != 0 && ch) {
        for (unsigned int i = n; i > 0; i--) {
            XWindowAttributes wa;
            if (XGetWindowAttributes(dpy, ch[i - 1], &wa) &&
                wa.map_state == IsViewable && wa.width > 16 && wa.height > 16) {
                target = ch[i - 1];
                break;
            }
        }
        XFree(ch);
    }
    XSetInputFocus(dpy, target, RevertToParent, CurrentTime);
}

static Window find_direct_child(Display *dpy, Window parent) {
    Window r = None, p = None, *ch = NULL;
    unsigned int n = 0;
    Window found = None;
    if (XQueryTree(dpy, parent, &r, &p, &ch, &n) != 0 && ch) {
        if (n > 0) found = ch[0];
        XFree(ch);
    }
    return found;
}

static int draw_pill(
    const ui_text_ctx_t *tc,
    Window win,
    GC gc,
    const ui_palette_t *pal,
    int x,
    int y,
    int pad_x,
    int h,
    unsigned long bg,
    unsigned long border,
    ui_txt_role_t role,
    const char *label,
    btn_rect_t *rect_out
) {
    int tw = measure_utf8_px(tc, label);
    int w = tw + pad_x * 2;
    if (w < 34) w = 34;
    XSetForeground(tc->dpy, gc, bg);
    XFillRectangle(tc->dpy, win, gc, x, y, (unsigned int)w, (unsigned int)h);
    XSetForeground(tc->dpy, gc, border);
    XDrawRectangle(tc->dpy, win, gc, x, y, (unsigned int)(w - 1), (unsigned int)(h - 1));
    int tx = x + (w - tw) / 2;
    draw_utf8(tc, false, win, gc, pal, role, tx, y + 14, label);
    if (rect_out) {
        rect_out->x1 = x;
        rect_out->x2 = x + w;
    }
    return x + w;
}

static void draw_header(
    const ui_text_ctx_t *tc,
    Window top_win,
    GC gc,
    const ui_palette_t *pal,
    int total_w,
    bool focus_left,
    split_layout_t layout,
    header_hitmap_t *hm
) {
    static const char *layout_labels[LAYOUT_COUNT] = {
        "50/50",
        "62/38",
        "75/25",
        "35/65",
        "ШІ / AI",
        "Т / Term"
    };

    memset(hm, 0, sizeof(*hm));
    XSetForeground(tc->dpy, gc, pal->hdr_bg);
    XFillRectangle(tc->dpy, top_win, gc, 0, 0, (unsigned int)total_w, HDR_H - 1);
    XSetForeground(tc->dpy, gc, pal->border_col);
    XDrawLine(tc->dpy, top_win, gc, 0, HDR_H - 1, total_w, HDR_H - 1);

    int x = 8;
    const char *brand = total_w >= 880 ? "N210 Джеміні / Gemini" : "Джеміні / AI";
    draw_utf8(tc, false, top_win, gc, pal, TXT_GEM, x, 18, brand);
    x += measure_utf8_px(tc, brand) + 10;

    /* Pane selector pills (Ukrainian first, then English) */
    x = draw_pill(tc, top_win, gc, pal, x, 4, 8, 20,
                  focus_left ? pal->gem_bg : pal->btn_bg,
                  focus_left ? pal->gem_fg : pal->border_col,
                  focus_left ? TXT_GEM : TXT_MUTED,
                  "Джеміні / Gemini", &hm->r_gem) + 5;

    x = draw_pill(tc, top_win, gc, pal, x, 4, 8, 20,
                  !focus_left ? pal->term_bg : pal->btn_bg,
                  !focus_left ? pal->term_fg : pal->border_col,
                  !focus_left ? TXT_TERM : TXT_MUTED,
                  "Термінал / Term", &hm->r_term) + 8;

    /* Layout presets group ("Макет / Layout:") */
    const char *lbl_layout = total_w >= 960 ? "Макет / Layout:" : "Макет:";
    draw_utf8(tc, false, top_win, gc, pal, TXT_MUTED, x, 18, lbl_layout);
    x += measure_utf8_px(tc, lbl_layout) + 6;

    for (int i = 0; i < LAYOUT_COUNT; i++) {
        bool active = ((int)layout == i);
        if (x + 42 > total_w - 130) break;
        x = draw_pill(tc, top_win, gc, pal, x, 4, 6, 20,
                      active ? pal->layout_bg : pal->btn_bg,
                      active ? pal->layout_fg : pal->border_col,
                      active ? TXT_LAYOUT : TXT_MUTED,
                      layout_labels[i], &hm->r_layout[i]) + 4;
    }

    /* Right-side controls: Close + Reload Gemini */
    const char *close_lbl = "Закр / X";
    int cw = measure_utf8_px(tc, close_lbl) + 14;
    int cx = total_w - cw - 8;
    if (cx < x + 6) cx = x + 6;
    draw_pill(tc, top_win, gc, pal, cx, 4, 7, 20,
              pal->close_bg, pal->close_fg, TXT_CLOSE, close_lbl, &hm->r_close);

    const char *reload_lbl = total_w >= 940 ? "Онов / Reload" : "Онов";
    int rw = measure_utf8_px(tc, reload_lbl) + 14;
    int rx = cx - rw - 6;
    if (rx >= x + 4) {
        draw_pill(tc, top_win, gc, pal, rx, 4, 7, 20,
                  pal->btn_bg, pal->border_col, TXT_MAIN, reload_lbl, &hm->r_reload);
    }
}

static void draw_loading_left(
    const ui_text_ctx_t *tc,
    Window left_win,
    GC gc,
    const ui_palette_t *pal,
    int lw,
    int ph
) {
    XSetForeground(tc->dpy, gc, pal->bg_dark);
    XFillRectangle(tc->dpy, left_win, gc, 0, 0, (unsigned int)lw, (unsigned int)ph);

    const char *msg1 = "Завантаження Джеміні... / Loading Gemini...";
    const char *msg2 = "Пошта Google / Google Sign-In · F11: Макет / Layout · F12: Фокус / Focus";

    int w1 = measure_utf8_px(tc, msg1);
    int tx1 = (lw - w1) / 2;
    if (tx1 < 12) tx1 = 12;
    int ty = ph / 2;
    draw_utf8(tc, true, left_win, gc, pal, TXT_GEM, tx1, ty, msg1);

    int w2 = measure_utf8_px(tc, msg2);
    if (w2 + 24 <= lw) {
        draw_utf8(tc, true, left_win, gc, pal, TXT_MUTED, (lw - w2) / 2, ty + 22, msg2);
    }
}

static void print_help(const char *prog) {
    printf("Використання / Usage: %s [ОПЦІЇ / OPTIONS] -- <браузер / browser> [args...]\n"
           "Створює єдине X11-вікно (панель керування + зліва Джеміні + справа xterm bash).\n\n"
           "Опції / Options:\n"
           "  -w <px>       Ширина вікна / Window width\n"
           "  -H <px>       Висота вікна / Window height\n"
           "  -l <layout>   Макет / Layout: 50/50, 62/38, 75/25, 35/65, 100/0 (ai), 0/100 (term)\n"
           "  -m <class>    WM_CLASS браузера / Browser WM_CLASS (N210GeminiWeb)\n"
           "  -f <font>     Шрифт терміналу / Terminal font (DejaVu Sans Mono)\n"
           "  -s <size>     Розмір шрифту / Font size (9)\n"
           "  -S <shell>    Оболонка / Shell ($SHELL або /bin/bash)\n"
           "  -v            Версія / Version\n"
           "  -h            Довідка / Help\n",
           prog);
}

static pid_t spawn_browser(char *const argv_cmd[]) {
    pid_t pid = fork();
    if (pid == 0) {
        close(g_sig_pipe[0]);
        close(g_sig_pipe[1]);
        setpgid(0, 0);
        execvp(argv_cmd[0], argv_cmd);
        _exit(127);
    }
    return pid;
}

int main(int argc, char **argv) {
    int req_w = 0;
    int req_h = 0;
    split_layout_t layout = LAYOUT_50_50;
    split_layout_t last_split = LAYOUT_50_50;
    const char *match_cls = "N210GeminiWeb";
    const char *font_name = "DejaVu Sans Mono";
    const char *font_size = "9";
    const char *user_shell = getenv("SHELL");
    if (!user_shell || !user_shell[0]) user_shell = "/bin/bash";

    int opt;
    while ((opt = getopt(argc, argv, "w:H:l:m:f:s:S:vh")) != -1) {
        switch (opt) {
        case 'w': req_w = atoi(optarg); break;
        case 'H': req_h = atoi(optarg); break;
        case 'l':
            layout = parse_layout_arg(optarg);
            if (layout != LAYOUT_FULL_WEB && layout != LAYOUT_FULL_TERM) {
                last_split = layout;
            }
            break;
        case 'm': match_cls = optarg; break;
        case 'f': font_name = optarg; break;
        case 's': font_size = optarg; break;
        case 'S': user_shell = optarg; break;
        case 'v':
            printf("n210-gemini-host %s\n", N210_VERSION);
            return 0;
        case 'h':
            print_help(argv[0]);
            return 0;
        default:
            print_help(argv[0]);
            return 1;
        }
    }

    if (optind >= argc) {
        fprintf(stderr, "Помилка / Error: відсутня команда браузера після --\n");
        return 1;
    }

    if (!setup_signals()) {
        perror("pipe");
        return 1;
    }

    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "Помилка / Error: не вдалося відкрити X11-дисплей ($DISPLAY).\n");
        return 1;
    }

    XSetErrorHandler(x11_error_handler);

    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    query_workarea(dpy, screen, &req_w, &req_h);

    Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    Atom net_wm_name = XInternAtom(dpy, "_NET_WM_NAME", False);
    Atom utf8_str = XInternAtom(dpy, "UTF8_STRING", False);
    Atom net_client_list = XInternAtom(dpy, "_NET_CLIENT_LIST", True);
    Atom net_wm_pid = XInternAtom(dpy, "_NET_WM_PID", True);

    Window initial_wins[512];
    size_t n_initial = 0;
    snapshot_root_windows(dpy, root, None, initial_wins, 512, &n_initial);

    Colormap cmap = DefaultColormap(dpy, screen);
    ui_palette_t pal = {
        .bg_dark = alloc_hex_color(dpy, cmap, "#0c0e12", BlackPixel(dpy, screen)),
        .hdr_bg = alloc_hex_color(dpy, cmap, "#161b22", BlackPixel(dpy, screen)),
        .border_col = alloc_hex_color(dpy, cmap, "#30363d", WhitePixel(dpy, screen)),
        .text_main = alloc_hex_color(dpy, cmap, "#e6edf3", WhitePixel(dpy, screen)),
        .text_muted = alloc_hex_color(dpy, cmap, "#8b949e", WhitePixel(dpy, screen)),
        .gem_bg = alloc_hex_color(dpy, cmap, "#0d2b26", BlackPixel(dpy, screen)),
        .gem_fg = alloc_hex_color(dpy, cmap, "#00e5b0", WhitePixel(dpy, screen)),
        .term_bg = alloc_hex_color(dpy, cmap, "#0d2336", BlackPixel(dpy, screen)),
        .term_fg = alloc_hex_color(dpy, cmap, "#5cc8ff", WhitePixel(dpy, screen)),
        .btn_bg = alloc_hex_color(dpy, cmap, "#21262d", BlackPixel(dpy, screen)),
        .layout_bg = alloc_hex_color(dpy, cmap, "#2a2210", BlackPixel(dpy, screen)),
        .layout_fg = alloc_hex_color(dpy, cmap, "#f2cc60", WhitePixel(dpy, screen)),
        .close_bg = alloc_hex_color(dpy, cmap, "#2d1619", BlackPixel(dpy, screen)),
        .close_fg = alloc_hex_color(dpy, cmap, "#f85149", WhitePixel(dpy, screen)),
    };

    const char *win_title = "N210 Джеміні + Термінал / N210 Gemini + Terminal";
    Window top_win = XCreateSimpleWindow(
        dpy, root, 0, 0, (unsigned int)req_w, (unsigned int)req_h, 0, pal.border_col, pal.border_col
    );

    XClassHint ch = { .res_name = "N210Gemini", .res_class = "N210Gemini" };
    XSetClassHint(dpy, top_win, &ch);
    XStoreName(dpy, top_win, win_title);
    XChangeProperty(dpy, top_win, net_wm_name, utf8_str, 8, PropModeReplace,
                    (const unsigned char *)win_title, (int)strlen(win_title));
    XSetWMProtocols(dpy, top_win, &wm_delete, 1);

    Atom net_wm_state = XInternAtom(dpy, "_NET_WM_STATE", False);
    Atom max_atoms[2] = {
        XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False),
        XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False)
    };
    XChangeProperty(dpy, top_win, net_wm_state, XA_ATOM, 32, PropModeReplace,
                    (const unsigned char *)max_atoms, 2);

    XSizeHints hints;
    memset(&hints, 0, sizeof(hints));
    hints.flags = PMinSize | PPosition | PSize;
    hints.min_width = 480;
    hints.min_height = 240;
    hints.x = 0;
    hints.y = 0;
    hints.width = req_w;
    hints.height = req_h;
    XSetWMNormalHints(dpy, top_win, &hints);

    XSelectInput(dpy, top_win, ExposureMask | StructureNotifyMask | FocusChangeMask | KeyPressMask | ButtonPressMask);

    int left_w = 0, right_x = 0, right_w = 0, pane_h = 0;
    bool show_left = true, show_right = true;
    compute_pane_dims(req_w, req_h, layout, &left_w, &right_x, &right_w, &pane_h, &show_left, &show_right);

    Window left_win = XCreateSimpleWindow(
        dpy, top_win, 0, HDR_H, (unsigned int)left_w, (unsigned int)pane_h, 0, pal.bg_dark, pal.bg_dark
    );
    Window right_win = XCreateSimpleWindow(
        dpy, top_win, right_x, HDR_H, (unsigned int)right_w, (unsigned int)pane_h, 0, pal.bg_dark, pal.bg_dark
    );

    XSelectInput(dpy, left_win, ExposureMask | SubstructureNotifyMask | SubstructureRedirectMask | ButtonPressMask);
    XSelectInput(dpy, right_win, SubstructureNotifyMask | ButtonPressMask);

    XGrabButton(dpy, AnyButton, AnyModifier, left_win, True, ButtonPressMask,
                GrabModeSync, GrabModeAsync, None, None);
    XGrabButton(dpy, AnyButton, AnyModifier, right_win, True, ButtonPressMask,
                GrabModeSync, GrabModeAsync, None, None);

    KeyCode f11_kc = XKeysymToKeycode(dpy, XK_F11);
    KeyCode f12_kc = XKeysymToKeycode(dpy, XK_F12);
    if (f11_kc != 0) XGrabKey(dpy, f11_kc, 0, top_win, True, GrabModeAsync, GrabModeAsync);
    if (f12_kc != 0) XGrabKey(dpy, f12_kc, 0, top_win, True, GrabModeAsync, GrabModeAsync);

    GC gc = XCreateGC(dpy, top_win, 0, NULL);
    GC left_gc = XCreateGC(dpy, left_win, 0, NULL);
    ui_text_ctx_t tc;
    init_text_ctx(&tc, dpy, screen, cmap, top_win, left_win);

    if (show_left) XMapWindow(dpy, left_win);
    if (show_right) XMapWindow(dpy, right_win);
    XMapWindow(dpy, top_win);
    XFlush(dpy);

    /* Spawn right terminal embedded into right_win via xterm -into (stterm fallback) */
    char wid_buf[32];
    snprintf(wid_buf, sizeof(wid_buf), "%lu", (unsigned long)right_win);

    pid_t term_pid = fork();
    if (term_pid == 0) {
        close(g_sig_pipe[0]);
        close(g_sig_pipe[1]);
        char *term_argv[] = {
            "xterm",
            "-into", wid_buf,
            "-tn", "xterm-256color",
            "-u8",
            "-xrm", "XTerm*metaSendsEscape: true",
            "-xrm", "XTerm*altSendsEscape: true",
            "-xrm", "XTerm*eightBitInput: false",
            "-xrm", "XTerm*bellIsUrgent: false",
            "-bg", "#0c0e12",
            "-fg", "#e4e7eb",
            "+sb", "-b", "0", "-bw", "0",
            "-fa", (char *)font_name,
            "-fs", (char *)font_size,
            "-e", "sh", "-c", "stty -ixon 2>/dev/null || true; exec \"$1\" -i", "sh", (char *)user_shell,
            NULL
        };
        execvp("xterm", term_argv);
        char *st_argv[] = {
            "stterm",
            "-w", wid_buf,
            "-e", "sh", "-c", "stty -ixon 2>/dev/null || true; exec \"$1\" -i", "sh", (char *)user_shell,
            NULL
        };
        execvp("stterm", st_argv);
        _exit(127);
    }

    /* Spawn left browser process in its own process group */
    pid_t web_pid = spawn_browser(&argv[optind]);

    Window web_win = None;
    Window term_win = None;
    bool focus_left = (layout != LAYOUT_FULL_TERM);
    int cur_w = req_w;
    int cur_h = req_h;
    int xfd = ConnectionNumber(dpy);
    bool running = true;
    int reparent_ticks = 0;
    int settle_ticks = 8;
    header_hitmap_t hm;
    memset(&hm, 0, sizeof(hm));

    while (running) {
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            switch (ev.type) {
            case ClientMessage:
                if ((Atom)ev.xclient.data.l[0] == wm_delete) {
                    running = false;
                }
                break;

            case Expose:
                if (ev.xexpose.window == top_win && ev.xexpose.count == 0) {
                    draw_header(&tc, top_win, gc, &pal, cur_w, focus_left, layout, &hm);
                } else if (ev.xexpose.window == left_win && web_win == None && ev.xexpose.count == 0) {
                    compute_pane_dims(cur_w, cur_h, layout, &left_w, &right_x, &right_w, &pane_h, &show_left, &show_right);
                    draw_loading_left(&tc, left_win, left_gc, &pal, left_w, pane_h);
                }
                break;

            case MapNotify:
                if (ev.xmap.window == top_win) {
                    XWindowAttributes wa;
                    if (XGetWindowAttributes(dpy, top_win, &wa) && wa.width > 100 && wa.height > 100) {
                        cur_w = wa.width;
                        cur_h = wa.height;
                        resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                        draw_header(&tc, top_win, gc, &pal, cur_w, focus_left, layout, &hm);
                    }
                } else if (term_win != None && ev.xmap.window == term_win) {
                    resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                    if (settle_ticks < 6) settle_ticks = 6;
                }
                break;

            case ConfigureNotify:
                if (ev.xconfigure.window == top_win &&
                    (ev.xconfigure.width != cur_w || ev.xconfigure.height != cur_h)) {
                    cur_w = ev.xconfigure.width;
                    cur_h = ev.xconfigure.height;
                    resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                    draw_header(&tc, top_win, gc, &pal, cur_w, focus_left, layout, &hm);
                } else if (term_win != None && ev.xconfigure.window == term_win && layout != LAYOUT_FULL_WEB) {
                    compute_pane_dims(cur_w, cur_h, layout, &left_w, &right_x, &right_w, &pane_h, &show_left, &show_right);
                    if (ev.xconfigure.x != 0 || ev.xconfigure.y != 0 ||
                        ev.xconfigure.width != right_w || ev.xconfigure.height != pane_h) {
                        XMoveResizeWindow(dpy, term_win, 0, 0, (unsigned int)right_w, (unsigned int)pane_h);
                    }
                }
                break;

            case CreateNotify:
                if (ev.xcreatewindow.parent == right_win && term_win == None) {
                    term_win = ev.xcreatewindow.window;
                    XSelectInput(dpy, term_win, StructureNotifyMask | FocusChangeMask);
                    compute_pane_dims(cur_w, cur_h, layout, &left_w, &right_x, &right_w, &pane_h, &show_left, &show_right);
                    if (show_right) {
                        XMoveResizeWindow(dpy, term_win, 0, 0, (unsigned int)right_w, (unsigned int)pane_h);
                    }
                    if (settle_ticks < 6) settle_ticks = 6;
                }
                break;

            case ReparentNotify:
                if (ev.xreparent.parent == right_win && term_win == None) {
                    term_win = ev.xreparent.window;
                    XSelectInput(dpy, term_win, StructureNotifyMask | FocusChangeMask);
                    compute_pane_dims(cur_w, cur_h, layout, &left_w, &right_x, &right_w, &pane_h, &show_left, &show_right);
                    if (show_right) {
                        XMoveResizeWindow(dpy, term_win, 0, 0, (unsigned int)right_w, (unsigned int)pane_h);
                    }
                    if (settle_ticks < 6) settle_ticks = 6;
                }
                break;

            case MapRequest:
                if (ev.xmaprequest.parent == left_win) {
                    compute_pane_dims(cur_w, cur_h, layout, &left_w, &right_x, &right_w, &pane_h, &show_left, &show_right);
                    XMoveResizeWindow(dpy, ev.xmaprequest.window, 0, 0, (unsigned int)left_w, (unsigned int)pane_h);
                    XMapWindow(dpy, ev.xmaprequest.window);
                }
                break;

            case ConfigureRequest:
                if (ev.xconfigurerequest.parent == left_win) {
                    compute_pane_dims(cur_w, cur_h, layout, &left_w, &right_x, &right_w, &pane_h, &show_left, &show_right);
                    XMoveResizeWindow(dpy, ev.xconfigurerequest.window, 0, 0, (unsigned int)left_w, (unsigned int)pane_h);
                }
                break;

            case ButtonPress:
                if (ev.xbutton.window == top_win && ev.xbutton.y < HDR_H) {
                    int bx = ev.xbutton.x;
                    if (bx >= hm.r_gem.x1 && bx <= hm.r_gem.x2) {
                        if (layout == LAYOUT_FULL_TERM) {
                            layout = last_split;
                            resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                        }
                        focus_left = true;
                        if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    } else if (bx >= hm.r_term.x1 && bx <= hm.r_term.x2) {
                        if (layout == LAYOUT_FULL_WEB) {
                            layout = last_split;
                            resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                        }
                        focus_left = false;
                        focus_pane_terminal(dpy, term_win);
                    } else if (hm.r_reload.x2 > 0 && bx >= hm.r_reload.x1 && bx <= hm.r_reload.x2) {
                        if (web_pid > 0) {
                            kill(-web_pid, SIGTERM);
                            waitpid(web_pid, NULL, 0);
                            web_pid = -1;
                        }
                        web_win = None;
                        reparent_ticks = 0;
                        if (layout == LAYOUT_FULL_TERM) {
                            layout = last_split;
                        }
                        focus_left = true;
                        resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                        compute_pane_dims(cur_w, cur_h, layout, &left_w, &right_x, &right_w, &pane_h, &show_left, &show_right);
                        draw_loading_left(&tc, left_win, left_gc, &pal, left_w, pane_h);
                        snapshot_root_windows(dpy, root, top_win, initial_wins, 512, &n_initial);
                        web_pid = spawn_browser(&argv[optind]);
                    } else if (bx >= hm.r_close.x1 && bx <= hm.r_close.x2) {
                        running = false;
                    } else {
                        for (int i = 0; i < LAYOUT_COUNT; i++) {
                            if (hm.r_layout[i].x2 > 0 && bx >= hm.r_layout[i].x1 && bx <= hm.r_layout[i].x2) {
                                layout = (split_layout_t)i;
                                if (layout != LAYOUT_FULL_WEB && layout != LAYOUT_FULL_TERM) {
                                    last_split = layout;
                                }
                                resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                                if (layout == LAYOUT_FULL_WEB) {
                                    focus_left = true;
                                    if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                                } else if (layout == LAYOUT_FULL_TERM) {
                                    focus_left = false;
                                    focus_pane_terminal(dpy, term_win);
                                }
                                break;
                            }
                        }
                    }
                    draw_header(&tc, top_win, gc, &pal, cur_w, focus_left, layout, &hm);
                } else if (ev.xbutton.window == left_win || ev.xbutton.subwindow == left_win) {
                    focus_left = true;
                    if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    draw_header(&tc, top_win, gc, &pal, cur_w, focus_left, layout, &hm);
                    XAllowEvents(dpy, ReplayPointer, ev.xbutton.time);
                } else if (ev.xbutton.window == right_win || ev.xbutton.subwindow == right_win) {
                    focus_left = false;
                    focus_pane_terminal(dpy, term_win);
                    draw_header(&tc, top_win, gc, &pal, cur_w, focus_left, layout, &hm);
                    XAllowEvents(dpy, ReplayPointer, ev.xbutton.time);
                } else {
                    XAllowEvents(dpy, ReplayPointer, ev.xbutton.time);
                }
                break;

            case KeyPress:
                if (f11_kc != 0 && ev.xkey.keycode == f11_kc) {
                    layout = (split_layout_t)(((int)layout + 1) % LAYOUT_COUNT);
                    if (layout != LAYOUT_FULL_WEB && layout != LAYOUT_FULL_TERM) {
                        last_split = layout;
                    }
                    resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                    if (layout == LAYOUT_FULL_WEB) {
                        focus_left = true;
                        if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    } else if (layout == LAYOUT_FULL_TERM) {
                        focus_left = false;
                        focus_pane_terminal(dpy, term_win);
                    }
                    draw_header(&tc, top_win, gc, &pal, cur_w, focus_left, layout, &hm);
                } else if (f12_kc != 0 && ev.xkey.keycode == f12_kc) {
                    if (layout == LAYOUT_FULL_WEB) {
                        layout = last_split;
                        resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                        focus_left = false;
                    } else if (layout == LAYOUT_FULL_TERM) {
                        layout = last_split;
                        resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
                        focus_left = true;
                    } else {
                        focus_left = !focus_left;
                    }
                    if (focus_left) {
                        if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    } else {
                        focus_pane_terminal(dpy, term_win);
                    }
                    draw_header(&tc, top_win, gc, &pal, cur_w, focus_left, layout, &hm);
                }
                break;

            case FocusIn:
                if (ev.xfocus.window == top_win && ev.xfocus.detail != NotifyInferior) {
                    if (focus_left && layout != LAYOUT_FULL_TERM) {
                        if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    } else {
                        focus_pane_terminal(dpy, term_win);
                    }
                }
                break;

            case DestroyNotify:
                if (ev.xdestroywindow.window == web_win) {
                    web_win = None;
                } else if (ev.xdestroywindow.window == term_win) {
                    term_win = None;
                    running = false;
                }
                break;

            default:
                break;
            }
        }

        if (!running) break;

        if (web_win == None && web_pid > 0 && reparent_ticks < 400) {
            Window found = find_new_browser_window(
                dpy, root, top_win, initial_wins, n_initial,
                match_cls, web_pid, net_client_list, net_wm_pid
            );
            if (found != None) {
                compute_pane_dims(cur_w, cur_h, layout, &left_w, &right_x, &right_w, &pane_h, &show_left, &show_right);
                g_x11_err = false;
                XWithdrawWindow(dpy, found, screen);
                XSync(dpy, False);
                struct timespec settle_ts = { 0, 60000000L };
                nanosleep(&settle_ts, NULL);
                XReparentWindow(dpy, found, left_win, 0, 0);
                XMoveResizeWindow(dpy, found, 0, 0, (unsigned int)left_w, (unsigned int)pane_h);
                XSelectInput(dpy, found, StructureNotifyMask | FocusChangeMask);
                XMapWindow(dpy, found);
                XSync(dpy, False);
                if (!g_x11_err) {
                    web_win = found;
                    settle_ticks = 8;
                    if (focus_left && show_left) {
                        XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    }
                    draw_header(&tc, top_win, gc, &pal, cur_w, focus_left, layout, &hm);
                }
            }
        }
        if (term_win == None) {
            Window tc_win = find_direct_child(dpy, right_win);
            if (tc_win != None) {
                term_win = tc_win;
                XSelectInput(dpy, term_win, StructureNotifyMask | FocusChangeMask);
                if (settle_ticks < 8) settle_ticks = 8;
                if (!focus_left) {
                    focus_pane_terminal(dpy, term_win);
                }
            }
        }
        if (settle_ticks > 0) {
            resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, layout);
            settle_ticks--;
        }

        XFlush(dpy);

        struct pollfd fds[2];
        fds[0].fd = xfd;
        fds[0].events = POLLIN;
        fds[1].fd = g_sig_pipe[0];
        fds[1].events = POLLIN;

        int timeout_ms = ((web_win == None && web_pid > 0) || term_win == None) && reparent_ticks < 400
            ? 75
            : (settle_ticks > 0 ? 75 : -1);
        int pr = poll(fds, 2, timeout_ms);
        if (pr == 0) {
            if ((web_win == None && web_pid > 0) || term_win == None) reparent_ticks++;
        }

        if (pr > 0 && (fds[1].revents & POLLIN)) {
            char buf[32];
            while (read(g_sig_pipe[0], buf, sizeof(buf)) > 0) {}
        }

        if (g_got_sigterm) {
            running = false;
        }
        if (g_got_sigchld) {
            g_got_sigchld = 0;
            int st = 0;
            pid_t p;
            while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
                if (p == term_pid) {
                    term_pid = -1;
                    running = false;
                } else if (p == web_pid) {
                    web_pid = -1;
                }
            }
        }
    }

    if (term_pid > 0) kill(term_pid, SIGTERM);
    if (web_pid > 0) kill(-web_pid, SIGTERM);
    destroy_text_ctx(&tc);
    XFreeGC(dpy, gc);
    XFreeGC(dpy, left_gc);
    XCloseDisplay(dpy);
    close(g_sig_pipe[0]);
    close(g_sig_pipe[1]);
    return 0;
}

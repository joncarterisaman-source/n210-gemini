#define _POSIX_C_SOURCE 200809L

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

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
    unsigned long close_bg;
    unsigned long close_fg;
} ui_palette_t;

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

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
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

static void compute_pane_dims(int total_w, int total_h, bool wide_left, int *out_lw, int *out_rx, int *out_rw, int *out_ph) {
    int ph = total_h > (HDR_H + 60) ? (total_h - HDR_H) : 60;
    int lw = wide_left ? ((total_w * 62) / 100) : (total_w / 2 - (DIV_W / 2));
    if (lw < 120) lw = 120;
    if (lw > total_w - DIV_W - 120) lw = total_w - DIV_W - 120;
    int rx = lw + DIV_W;
    int rw = total_w - rx;
    if (rw < 80) rw = 80;
    *out_lw = lw;
    *out_rx = rx;
    *out_rw = rw;
    *out_ph = ph;
}

static void resize_children(
    Display *dpy,
    Window left_win,
    Window right_win,
    Window web_win,
    Window term_win,
    int total_w,
    int total_h,
    bool wide_left
) {
    if (total_w < 240 || total_h < (HDR_H + 80)) return;
    int lw = 0, rx = 0, rw = 0, ph = 0;
    compute_pane_dims(total_w, total_h, wide_left, &lw, &rx, &rw, &ph);

    XMoveResizeWindow(dpy, left_win, 0, HDR_H, (unsigned int)lw, (unsigned int)ph);
    XMoveResizeWindow(dpy, right_win, rx, HDR_H, (unsigned int)rw, (unsigned int)ph);
    if (web_win != None) {
        XMoveResizeWindow(dpy, web_win, 0, 0, (unsigned int)lw, (unsigned int)ph);
    }
    if (term_win != None) {
        XMoveResizeWindow(dpy, term_win, 0, 0, (unsigned int)rw, (unsigned int)ph);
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

static void draw_pill(
    Display *dpy,
    Window win,
    GC gc,
    int x,
    int y,
    int w,
    int h,
    unsigned long bg,
    unsigned long border,
    unsigned long fg,
    const char *label
) {
    XSetForeground(dpy, gc, bg);
    XFillRectangle(dpy, win, gc, x, y, (unsigned int)w, (unsigned int)h);
    XSetForeground(dpy, gc, border);
    XDrawRectangle(dpy, win, gc, x, y, (unsigned int)(w - 1), (unsigned int)(h - 1));
    XSetForeground(dpy, gc, fg);
    int len = (int)strlen(label);
    int tx = x + (w - len * 6) / 2;
    if (tx < x + 6) tx = x + 6;
    XDrawString(dpy, win, gc, tx, y + 14, label, len);
}

static void draw_header(
    Display *dpy,
    Window top_win,
    GC gc,
    const ui_palette_t *pal,
    int total_w,
    bool focus_left,
    bool wide_left,
    btn_rect_t *r_gem,
    btn_rect_t *r_term,
    btn_rect_t *r_split,
    btn_rect_t *r_close
) {
    XSetForeground(dpy, gc, pal->hdr_bg);
    XFillRectangle(dpy, top_win, gc, 0, 0, (unsigned int)total_w, HDR_H - 1);
    XSetForeground(dpy, gc, pal->border_col);
    XDrawLine(dpy, top_win, gc, 0, HDR_H - 1, total_w, HDR_H - 1);

    /* App title on the left */
    XSetForeground(dpy, gc, pal->gem_fg);
    XDrawString(dpy, top_win, gc, 10, 18, "N210 Gemini", 11);
    XSetForeground(dpy, gc, pal->text_muted);
    XDrawString(dpy, top_win, gc, 82, 18, "v" N210_VERSION, 1 + (int)strlen(N210_VERSION));

    /* Centered/left-aligned unified pane tabs */
    int gx = 132;
    int gw = 104;
    r_gem->x1 = gx;
    r_gem->x2 = gx + gw;
    draw_pill(dpy, top_win, gc, gx, 4, gw, 20,
              focus_left ? pal->gem_bg : pal->btn_bg,
              focus_left ? pal->gem_fg : pal->border_col,
              focus_left ? pal->gem_fg : pal->text_muted,
              "Gemini (Left)");

    int tx = gx + gw + 8;
    int tw = 112;
    r_term->x1 = tx;
    r_term->x2 = tx + tw;
    draw_pill(dpy, top_win, gc, tx, 4, tw, 20,
              !focus_left ? pal->term_bg : pal->btn_bg,
              !focus_left ? pal->term_fg : pal->border_col,
              !focus_left ? pal->term_fg : pal->text_muted,
              "Terminal (Right)");

    int sx = tx + tw + 12;
    int sw = 74;
    r_split->x1 = sx;
    r_split->x2 = sx + sw;
    draw_pill(dpy, top_win, gc, sx, 4, sw, 20,
              pal->btn_bg, pal->border_col, pal->text_main,
              wide_left ? "62 / 38" : "50 / 50");

    /* Right side controls */
    int cw = 36;
    int cx = total_w - cw - 8;
    if (cx < sx + sw + 8) cx = sx + sw + 8;
    r_close->x1 = cx;
    r_close->x2 = cx + cw;
    draw_pill(dpy, top_win, gc, cx, 4, cw, 20,
              pal->close_bg, pal->close_fg, pal->close_fg, "X");

    if (cx - 108 > sx + sw + 12) {
        XSetForeground(dpy, gc, pal->text_muted);
        XDrawString(dpy, top_win, gc, cx - 98, 18, "F12: Switch", 11);
    }
}

static void draw_loading_left(Display *dpy, Window left_win, GC gc, const ui_palette_t *pal, int lw, int ph) {
    XSetForeground(dpy, gc, pal->bg_dark);
    XFillRectangle(dpy, left_win, gc, 0, 0, (unsigned int)lw, (unsigned int)ph);
    XSetForeground(dpy, gc, pal->text_muted);
    const char *msg = "Loading Google Gemini...";
    int len = (int)strlen(msg);
    int tx = (lw - len * 6) / 2;
    int ty = ph / 2;
    if (tx < 12) tx = 12;
    XDrawString(dpy, left_win, gc, tx, ty, msg, len);
}

static void print_help(const char *prog) {
    printf("Використання: %s [ОПЦІЇ] -- <команда-браузера> [аргументи...]\n"
           "Створює єдине X11-вікно (верхня панель + зліва браузер Gemini + справа xterm bash).\n\n"
           "Опції:\n"
           "  -w <px>       Ширина вікна (за замовч. ширина екрана)\n"
           "  -H <px>       Висота вікна (за замовч. робоча висота екрана)\n"
           "  -m <class>    WM_CLASS браузера для вбудовування (за замовч. N210GeminiWeb)\n"
           "  -f <font>     Шрифт xterm (за замовч. DejaVu Sans Mono)\n"
           "  -s <size>     Розмір шрифту xterm (за замовч. 9)\n"
           "  -S <shell>    Оболонка для правого терміналу (за замовч. $SHELL або /bin/bash)\n"
           "  -v            Показати версію\n"
           "  -h            Показати довідку\n",
           prog);
}

int main(int argc, char **argv) {
    int req_w = 0;
    int req_h = 0;
    const char *match_cls = "N210GeminiWeb";
    const char *font_name = "DejaVu Sans Mono";
    const char *font_size = "9";
    const char *user_shell = getenv("SHELL");
    if (!user_shell || !user_shell[0]) user_shell = "/bin/bash";

    int opt;
    while ((opt = getopt(argc, argv, "w:H:m:f:s:S:vh")) != -1) {
        switch (opt) {
        case 'w':
            req_w = atoi(optarg);
            break;
        case 'H':
            req_h = atoi(optarg);
            break;
        case 'm':
            match_cls = optarg;
            break;
        case 'f':
            font_name = optarg;
            break;
        case 's':
            font_size = optarg;
            break;
        case 'S':
            user_shell = optarg;
            break;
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
        fprintf(stderr, "Помилка: відсутня команда браузера після --\n");
        return 1;
    }

    if (!setup_signals()) {
        perror("pipe");
        return 1;
    }

    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "Помилка: не вдалося відкрити X11-дисплей ($DISPLAY).\n");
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
    {
        Window qroot = None, qparent = None, *children = NULL;
        unsigned int nchildren = 0;
        if (XQueryTree(dpy, root, &qroot, &qparent, &children, &nchildren) != 0 && children) {
            for (unsigned int i = 0; i < nchildren && n_initial < 512; i++) {
                initial_wins[n_initial++] = children[i];
            }
            XFree(children);
        }
        if (net_client_list != None) {
            Atom at = None;
            int af = 0;
            unsigned long ni = 0, ba = 0;
            unsigned char *prop = NULL;
            if (XGetWindowProperty(dpy, root, net_client_list, 0, 512, False, XA_WINDOW,
                                   &at, &af, &ni, &ba, &prop) == Success && prop) {
                Window *cw = (Window *)prop;
                for (unsigned long i = 0; i < ni && n_initial < 512; i++) {
                    if (!window_in_list(cw[i], initial_wins, n_initial)) {
                        initial_wins[n_initial++] = cw[i];
                    }
                }
                XFree(prop);
            }
        }
    }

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
        .close_bg = alloc_hex_color(dpy, cmap, "#2d1619", BlackPixel(dpy, screen)),
        .close_fg = alloc_hex_color(dpy, cmap, "#f85149", WhitePixel(dpy, screen)),
    };

    Window top_win = XCreateSimpleWindow(
        dpy, root, 0, 0, (unsigned int)req_w, (unsigned int)req_h, 0, pal.border_col, pal.border_col
    );

    XClassHint ch = { .res_name = "N210Gemini", .res_class = "N210Gemini" };
    XSetClassHint(dpy, top_win, &ch);
    XStoreName(dpy, top_win, "N210 Gemini");
    XChangeProperty(dpy, top_win, net_wm_name, utf8_str, 8, PropModeReplace,
                    (const unsigned char *)"N210 Gemini", 11);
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

    bool wide_left = false;
    int left_w = 0, right_x = 0, right_w = 0, pane_h = 0;
    compute_pane_dims(req_w, req_h, wide_left, &left_w, &right_x, &right_w, &pane_h);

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

    KeyCode f12_kc = XKeysymToKeycode(dpy, XK_F12);
    if (f12_kc != 0) {
        XGrabKey(dpy, f12_kc, 0, top_win, True, GrabModeAsync, GrabModeAsync);
    }

    GC gc = XCreateGC(dpy, top_win, 0, NULL);
    GC left_gc = XCreateGC(dpy, left_win, 0, NULL);

    XMapWindow(dpy, left_win);
    XMapWindow(dpy, right_win);
    XMapWindow(dpy, top_win);
    XFlush(dpy);

    /* Spawn right terminal embedded into right_win via xterm -into */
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
    pid_t web_pid = fork();
    if (web_pid == 0) {
        close(g_sig_pipe[0]);
        close(g_sig_pipe[1]);
        setpgid(0, 0);
        execvp(argv[optind], &argv[optind]);
        _exit(127);
    }

    Window web_win = None;
    Window term_win = None;
    bool focus_left = true;
    int cur_w = req_w;
    int cur_h = req_h;
    int xfd = ConnectionNumber(dpy);
    bool running = true;
    int reparent_ticks = 0;
    int settle_ticks = 0;
    btn_rect_t r_gem = {0, 0}, r_term = {0, 0}, r_split = {0, 0}, r_close = {0, 0};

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
                    draw_header(dpy, top_win, gc, &pal, cur_w, focus_left, wide_left,
                                &r_gem, &r_term, &r_split, &r_close);
                } else if (ev.xexpose.window == left_win && web_win == None && ev.xexpose.count == 0) {
                    compute_pane_dims(cur_w, cur_h, wide_left, &left_w, &right_x, &right_w, &pane_h);
                    draw_loading_left(dpy, left_win, left_gc, &pal, left_w, pane_h);
                }
                break;

            case MapNotify:
                if (ev.xmap.window == top_win) {
                    XWindowAttributes wa;
                    if (XGetWindowAttributes(dpy, top_win, &wa) && wa.width > 100 && wa.height > 100) {
                        cur_w = wa.width;
                        cur_h = wa.height;
                        resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, wide_left);
                        draw_header(dpy, top_win, gc, &pal, cur_w, focus_left, wide_left,
                                    &r_gem, &r_term, &r_split, &r_close);
                    }
                } else if (term_win != None && ev.xmap.window == term_win) {
                    resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, wide_left);
                    if (settle_ticks < 4) settle_ticks = 4;
                }
                break;

            case ConfigureNotify:
                if (ev.xconfigure.window == top_win &&
                    (ev.xconfigure.width != cur_w || ev.xconfigure.height != cur_h)) {
                    cur_w = ev.xconfigure.width;
                    cur_h = ev.xconfigure.height;
                    resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, wide_left);
                    draw_header(dpy, top_win, gc, &pal, cur_w, focus_left, wide_left,
                                &r_gem, &r_term, &r_split, &r_close);
                } else if (term_win != None && ev.xconfigure.window == term_win) {
                    compute_pane_dims(cur_w, cur_h, wide_left, &left_w, &right_x, &right_w, &pane_h);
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
                    compute_pane_dims(cur_w, cur_h, wide_left, &left_w, &right_x, &right_w, &pane_h);
                    XMoveResizeWindow(dpy, term_win, 0, 0, (unsigned int)right_w, (unsigned int)pane_h);
                    if (settle_ticks < 6) settle_ticks = 6;
                }
                break;

            case ReparentNotify:
                if (ev.xreparent.parent == right_win && term_win == None) {
                    term_win = ev.xreparent.window;
                    XSelectInput(dpy, term_win, StructureNotifyMask | FocusChangeMask);
                    compute_pane_dims(cur_w, cur_h, wide_left, &left_w, &right_x, &right_w, &pane_h);
                    XMoveResizeWindow(dpy, term_win, 0, 0, (unsigned int)right_w, (unsigned int)pane_h);
                    if (settle_ticks < 6) settle_ticks = 6;
                }
                break;

            case MapRequest:
                if (ev.xmaprequest.parent == left_win) {
                    compute_pane_dims(cur_w, cur_h, wide_left, &left_w, &right_x, &right_w, &pane_h);
                    XMoveResizeWindow(dpy, ev.xmaprequest.window, 0, 0, (unsigned int)left_w, (unsigned int)pane_h);
                    XMapWindow(dpy, ev.xmaprequest.window);
                }
                break;

            case ConfigureRequest:
                if (ev.xconfigurerequest.parent == left_win) {
                    compute_pane_dims(cur_w, cur_h, wide_left, &left_w, &right_x, &right_w, &pane_h);
                    XMoveResizeWindow(dpy, ev.xconfigurerequest.window, 0, 0, (unsigned int)left_w, (unsigned int)pane_h);
                }
                break;

            case ButtonPress:
                if (ev.xbutton.window == top_win && ev.xbutton.y < HDR_H) {
                    int bx = ev.xbutton.x;
                    if (bx >= r_gem.x1 && bx <= r_gem.x2) {
                        focus_left = true;
                        if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    } else if (bx >= r_term.x1 && bx <= r_term.x2) {
                        focus_left = false;
                        focus_pane_terminal(dpy, term_win);
                    } else if (bx >= r_split.x1 && bx <= r_split.x2) {
                        wide_left = !wide_left;
                        resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, wide_left);
                    } else if (bx >= r_close.x1 && bx <= r_close.x2) {
                        running = false;
                    }
                    draw_header(dpy, top_win, gc, &pal, cur_w, focus_left, wide_left,
                                &r_gem, &r_term, &r_split, &r_close);
                } else if (ev.xbutton.window == left_win || ev.xbutton.subwindow == left_win) {
                    focus_left = true;
                    if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    draw_header(dpy, top_win, gc, &pal, cur_w, focus_left, wide_left,
                                &r_gem, &r_term, &r_split, &r_close);
                    XAllowEvents(dpy, ReplayPointer, ev.xbutton.time);
                } else if (ev.xbutton.window == right_win || ev.xbutton.subwindow == right_win) {
                    focus_left = false;
                    focus_pane_terminal(dpy, term_win);
                    draw_header(dpy, top_win, gc, &pal, cur_w, focus_left, wide_left,
                                &r_gem, &r_term, &r_split, &r_close);
                    XAllowEvents(dpy, ReplayPointer, ev.xbutton.time);
                } else {
                    XAllowEvents(dpy, ReplayPointer, ev.xbutton.time);
                }
                break;

            case KeyPress:
                if (f12_kc != 0 && ev.xkey.keycode == f12_kc) {
                    focus_left = !focus_left;
                    if (focus_left) {
                        if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    } else {
                        focus_pane_terminal(dpy, term_win);
                    }
                    draw_header(dpy, top_win, gc, &pal, cur_w, focus_left, wide_left,
                                &r_gem, &r_term, &r_split, &r_close);
                }
                break;

            case FocusIn:
                if (ev.xfocus.window == top_win && ev.xfocus.detail != NotifyInferior) {
                    if (focus_left) {
                        if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    } else {
                        focus_pane_terminal(dpy, term_win);
                    }
                }
                break;

            case DestroyNotify:
                if (ev.xdestroywindow.window == web_win) {
                    web_win = None;
                    running = false;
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

        if (web_win == None && reparent_ticks < 400) {
            Window found = find_new_browser_window(
                dpy, root, top_win, initial_wins, n_initial,
                match_cls, web_pid, net_client_list, net_wm_pid
            );
            if (found != None) {
                compute_pane_dims(cur_w, cur_h, wide_left, &left_w, &right_x, &right_w, &pane_h);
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
                    if (focus_left) {
                        XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    }
                    draw_header(dpy, top_win, gc, &pal, cur_w, focus_left, wide_left,
                                &r_gem, &r_term, &r_split, &r_close);
                }
            }
        }
        if (term_win == None) {
            Window tc = find_direct_child(dpy, right_win);
            if (tc != None) {
                term_win = tc;
                XSelectInput(dpy, term_win, StructureNotifyMask | FocusChangeMask);
                if (settle_ticks < 8) settle_ticks = 8;
                if (!focus_left) {
                    focus_pane_terminal(dpy, term_win);
                }
            }
        }
        if (settle_ticks > 0) {
            resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h, wide_left);
            settle_ticks--;
        }

        XFlush(dpy);

        struct pollfd fds[2];
        fds[0].fd = xfd;
        fds[0].events = POLLIN;
        fds[1].fd = g_sig_pipe[0];
        fds[1].events = POLLIN;

        int timeout_ms = ((web_win == None || term_win == None) && reparent_ticks < 400) || settle_ticks > 0 ? 75 : -1;
        int pr = poll(fds, 2, timeout_ms);
        if (pr == 0) {
            if (web_win == None || term_win == None) reparent_ticks++;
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
    XFreeGC(dpy, gc);
    XFreeGC(dpy, left_gc);
    XCloseDisplay(dpy);
    close(g_sig_pipe[0]);
    close(g_sig_pipe[1]);
    return 0;
}

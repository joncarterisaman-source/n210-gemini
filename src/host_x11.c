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
#include <unistd.h>

#include "config.h"

static volatile sig_atomic_t g_got_sigchld = 0;
static volatile sig_atomic_t g_got_sigterm = 0;
static int g_sig_pipe[2] = { -1, -1 };
static bool g_x11_err = false;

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
    /* 1. Check _NET_CLIENT_LIST first (cleanest when a WM like IceWM is running) */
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
            /* Fallback: any brand-new client window if class/PID was altered by wrapper */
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

    /* 2. Check root children directly (works both with and without WM) */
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
        /* Check children one level deep (in case IceWM framed it before _NET_CLIENT_LIST updated) */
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

static void resize_children(
    Display *dpy,
    Window left_win,
    Window right_win,
    Window web_win,
    Window term_win,
    int total_w,
    int total_h
) {
    if (total_w < 100 || total_h < 100) return;
    int left_w = total_w / 2 - 1;
    if (left_w < 50) left_w = 50;
    int right_x = left_w + 1;
    int right_w = total_w - right_x;
    if (right_w < 50) right_w = 50;

    XMoveResizeWindow(dpy, left_win, 0, 0, (unsigned int)left_w, (unsigned int)total_h);
    XMoveResizeWindow(dpy, right_win, right_x, 0, (unsigned int)right_w, (unsigned int)total_h);
    if (web_win != None) {
        XMoveResizeWindow(dpy, web_win, 0, 0, (unsigned int)left_w, (unsigned int)total_h);
    }
    if (term_win != None) {
        XMoveResizeWindow(dpy, term_win, 0, 0, (unsigned int)right_w, (unsigned int)total_h);
    }
}

static void print_help(const char *prog) {
    printf("Використання: %s [ОПЦІЇ] -- <команда-браузера> [аргументи...]\n"
           "Створює єдине X11-вікно (ліворуч браузер Gemini, праворуч xterm bash).\n\n"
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

    /* Snapshot initial top-level windows before launching browser */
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

    unsigned long bg_dark = 0x0c0e12;
    unsigned long divider_col = 0x2a3441;
    Colormap cmap = DefaultColormap(dpy, screen);
    XColor c1, c2;
    if (XParseColor(dpy, cmap, "#0c0e12", &c1) && XAllocColor(dpy, cmap, &c1)) bg_dark = c1.pixel;
    if (XParseColor(dpy, cmap, "#2a3441", &c2) && XAllocColor(dpy, cmap, &c2)) divider_col = c2.pixel;

    Window top_win = XCreateSimpleWindow(
        dpy, root, 0, 0, (unsigned int)req_w, (unsigned int)req_h, 0, divider_col, divider_col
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

    XSelectInput(dpy, top_win, StructureNotifyMask | FocusChangeMask | KeyPressMask);

    int left_w = req_w / 2 - 1;
    int right_x = left_w + 1;
    int right_w = req_w - right_x;

    Window left_win = XCreateSimpleWindow(
        dpy, top_win, 0, 0, (unsigned int)left_w, (unsigned int)req_h, 0, bg_dark, bg_dark
    );
    Window right_win = XCreateSimpleWindow(
        dpy, top_win, right_x, 0, (unsigned int)right_w, (unsigned int)req_h, 0, bg_dark, bg_dark
    );

    XSelectInput(dpy, left_win, SubstructureNotifyMask | SubstructureRedirectMask | ButtonPressMask);
    XSelectInput(dpy, right_win, SubstructureNotifyMask | ButtonPressMask);

    /* Grab pointer clicks (replay) so clicking either half transfers X focus cleanly */
    XGrabButton(dpy, AnyButton, AnyModifier, left_win, True, ButtonPressMask,
                GrabModeSync, GrabModeAsync, None, None);
    XGrabButton(dpy, AnyButton, AnyModifier, right_win, True, ButtonPressMask,
                GrabModeSync, GrabModeAsync, None, None);

    KeyCode f12_kc = XKeysymToKeycode(dpy, XK_F12);
    if (f12_kc != 0) {
        XGrabKey(dpy, f12_kc, 0, top_win, True, GrabModeAsync, GrabModeAsync);
    }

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

            case MapNotify:
                if (ev.xmap.window == top_win) {
                    XWindowAttributes wa;
                    if (XGetWindowAttributes(dpy, top_win, &wa) && wa.width > 100 && wa.height > 100) {
                        cur_w = wa.width;
                        cur_h = wa.height;
                        resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h);
                    }
                }
                break;

            case ConfigureNotify:
                if (ev.xconfigure.window == top_win &&
                    (ev.xconfigure.width != cur_w || ev.xconfigure.height != cur_h)) {
                    cur_w = ev.xconfigure.width;
                    cur_h = ev.xconfigure.height;
                    resize_children(dpy, left_win, right_win, web_win, term_win, cur_w, cur_h);
                }
                break;

            case CreateNotify:
                if (ev.xcreatewindow.parent == right_win && term_win == None) {
                    term_win = ev.xcreatewindow.window;
                    int lw = cur_w / 2 - 1;
                    int rw = cur_w - (lw + 1);
                    XMoveResizeWindow(dpy, term_win, 0, 0, (unsigned int)rw, (unsigned int)cur_h);
                }
                break;

            case MapRequest:
                if (ev.xmaprequest.parent == left_win) {
                    int lw = cur_w / 2 - 1;
                    XMoveResizeWindow(dpy, ev.xmaprequest.window, 0, 0, (unsigned int)lw, (unsigned int)cur_h);
                    XMapWindow(dpy, ev.xmaprequest.window);
                }
                break;

            case ConfigureRequest:
                if (ev.xconfigurerequest.parent == left_win) {
                    int lw = cur_w / 2 - 1;
                    XMoveResizeWindow(dpy, ev.xconfigurerequest.window, 0, 0, (unsigned int)lw, (unsigned int)cur_h);
                }
                break;

            case ButtonPress:
                if (ev.xbutton.window == left_win || ev.xbutton.subwindow == left_win) {
                    focus_left = true;
                    if (web_win != None) XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                } else if (ev.xbutton.window == right_win || ev.xbutton.subwindow == right_win) {
                    focus_left = false;
                    if (term_win != None) XSetInputFocus(dpy, term_win, RevertToParent, CurrentTime);
                }
                XAllowEvents(dpy, ReplayPointer, ev.xbutton.time);
                break;

            case KeyPress:
                if (f12_kc != 0 && ev.xkey.keycode == f12_kc) {
                    focus_left = !focus_left;
                    Window target = focus_left ? web_win : term_win;
                    if (target != None) {
                        XSetInputFocus(dpy, target, RevertToParent, CurrentTime);
                    }
                }
                break;

            case FocusIn:
                if (ev.xfocus.window == top_win && ev.xfocus.detail != NotifyInferior) {
                    Window target = focus_left ? web_win : term_win;
                    if (target != None) {
                        XSetInputFocus(dpy, target, RevertToParent, CurrentTime);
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

        if (web_win == None && reparent_ticks < 200) {
            Window found = find_new_browser_window(
                dpy, root, top_win, initial_wins, n_initial,
                match_cls, web_pid, net_client_list, net_wm_pid
            );
            if (found != None) {
                int lw = cur_w / 2 - 1;
                g_x11_err = false;
                XWithdrawWindow(dpy, found, screen);
                XSync(dpy, False);
                XReparentWindow(dpy, found, left_win, 0, 0);
                XMoveResizeWindow(dpy, found, 0, 0, (unsigned int)lw, (unsigned int)cur_h);
                XSelectInput(dpy, found, StructureNotifyMask | FocusChangeMask);
                XMapWindow(dpy, found);
                XSync(dpy, False);
                if (!g_x11_err) {
                    web_win = found;
                    if (focus_left) {
                        XSetInputFocus(dpy, web_win, RevertToParent, CurrentTime);
                    }
                }
            }
        }

        XFlush(dpy);

        struct pollfd fds[2];
        fds[0].fd = xfd;
        fds[0].events = POLLIN;
        fds[1].fd = g_sig_pipe[0];
        fds[1].events = POLLIN;

        int timeout_ms = (web_win == None && reparent_ticks < 200) ? 75 : -1;
        int pr = poll(fds, 2, timeout_ms);
        if (pr == 0 && web_win == None) {
            reparent_ticks++;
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
    XCloseDisplay(dpy);
    close(g_sig_pipe[0]);
    close(g_sig_pipe[1]);
    return 0;
}

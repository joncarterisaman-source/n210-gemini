#define _POSIX_C_SOURCE 200809L

#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include <webkit2/webkit2.h>
#include <vte/vte.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config.h"

#define HDR_H 28

typedef enum {
    LAYOUT_50_50 = 0,
    LAYOUT_62_38,
    LAYOUT_75_25,
    LAYOUT_35_65,
    LAYOUT_FULL_WEB,
    LAYOUT_FULL_TERM,
    LAYOUT_COUNT
} split_layout_t;

typedef struct {
    GtkWidget *win;
    GtkWidget *header_box;
    GtkWidget *paned;
    GtkWidget *left_wrap;
    GtkWidget *right_wrap;
    WebKitWebView *webview;
    VteTerminal *vte;

    GtkWidget *btn_gem;
    GtkWidget *btn_term;
    GtkWidget *btn_layouts[LAYOUT_COUNT];
    GtkWidget *btn_back;
    GtkWidget *btn_reload;
    GtkWidget *btn_close;

    GtkWidget *status_lbl;

    split_layout_t layout;
    split_layout_t last_split;
    bool focus_left;
    double zoom_level;
    int req_w;
    int req_h;
    char home_url[1024];
    char data_dir[PATH_MAX];
    char user_shell[PATH_MAX];
    char term_font[128];
    int term_font_size;
} app_state_t;

static const char *g_layout_labels[LAYOUT_COUNT] = {
    "50/50",
    "62/38",
    "75/25",
    "35/65",
    "ШІ / AI",
    "Т / Term"
};

static const char *g_css_app =
    "window.n210-win { background-color: #0c0e12; color: #e6edf3; }\n"
    ".n210-hdr {\n"
    "  background-color: #161b22;\n"
    "  border-bottom: 1px solid #30363d;\n"
    "  padding: 2px 4px;\n"
    "  min-height: 22px;\n"
    "}\n"
    ".n210-brand {\n"
    "  color: #00e5b0;\n"
    "  font-weight: bold;\n"
    "  font-size: 10px;\n"
    "  padding: 0 3px 0 1px;\n"
    "}\n"
    ".n210-lbl {\n"
    "  color: #8b949e;\n"
    "  font-size: 10px;\n"
    "  padding: 0 2px;\n"
    "}\n"
    ".n210-btn {\n"
    "  background: #21262d;\n"
    "  color: #8b949e;\n"
    "  border: 1px solid #30363d;\n"
    "  border-radius: 3px;\n"
    "  padding: 1px 4px;\n"
    "  min-height: 16px;\n"
    "  min-width: 12px;\n"
    "  font-size: 10px;\n"
    "  box-shadow: none;\n"
    "  text-shadow: none;\n"
    "}\n"
    ".n210-btn:hover { background: #30363d; color: #e6edf3; }\n"
    ".n210-btn-gem { background: #0d2b26; color: #00e5b0; border-color: #00e5b0; }\n"
    ".n210-btn-term { background: #0d2336; color: #5cc8ff; border-color: #5cc8ff; }\n"
    ".n210-btn-layout { background: #2a2210; color: #f2cc60; border-color: #f2cc60; }\n"
    ".n210-btn-nav { color: #e6edf3; }\n"
    ".n210-btn-close { background: #2d1619; color: #f85149; border-color: #f85149; }\n"
    ".n210-btn-close:hover { background: #491e23; color: #ff7b72; }\n"
    ".n210-status { color: #8b949e; font-size: 10px; padding: 0 2px; }\n"
    "paned > separator { background-color: #30363d; min-width: 2px; min-height: 2px; }\n";

static const char *g_gemini_light_css =
    "*, *::before, *::after {\n"
    "  animation-duration: 0.001ms !important;\n"
    "  animation-iteration-count: 1 !important;\n"
    "  transition-duration: 0.001ms !important;\n"
    "  scroll-behavior: auto !important;\n"
    "  backdrop-filter: none !important;\n"
    "  -webkit-backdrop-filter: none !important;\n"
    "}\n"
    ":root, html, body {\n"
    "  scrollbar-width: thin !important;\n"
    "  scrollbar-color: #30363d #0c0e12 !important;\n"
    "}\n"
    "hallucination-disclaimer, .disclaimer-container, [data-test-id='disclaimer'] {\n"
    "  display: none !important;\n"
    "}\n";

static void mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0700);
            *p = '/';
        }
    }
    mkdir(tmp, 0700);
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

static void set_btn_class(GtkWidget *btn, const char *active_cls, bool active) {
    GtkStyleContext *sc = gtk_widget_get_style_context(btn);
    gtk_style_context_remove_class(sc, "n210-btn-gem");
    gtk_style_context_remove_class(sc, "n210-btn-term");
    gtk_style_context_remove_class(sc, "n210-btn-layout");
    if (active && active_cls && active_cls[0]) {
        gtk_style_context_add_class(sc, active_cls);
    }
}

static void update_header_styles(app_state_t *st) {
    set_btn_class(st->btn_gem, "n210-btn-gem", st->focus_left);
    set_btn_class(st->btn_term, "n210-btn-term", !st->focus_left);
    for (int i = 0; i < LAYOUT_COUNT; i++) {
        set_btn_class(st->btn_layouts[i], "n210-btn-layout", (int)st->layout == i);
    }
    if (st->btn_back && st->webview) {
        gtk_widget_set_sensitive(st->btn_back, webkit_web_view_can_go_back(st->webview));
    }
}

static void apply_layout(app_state_t *st) {
    int total_w = gtk_widget_get_allocated_width(st->paned);
    if (total_w < 200) total_w = st->req_w > 200 ? st->req_w : 1024;

    if (st->layout == LAYOUT_FULL_WEB) {
        gtk_widget_show(st->left_wrap);
        gtk_widget_hide(st->right_wrap);
        gtk_paned_set_position(GTK_PANED(st->paned), total_w);
    } else if (st->layout == LAYOUT_FULL_TERM) {
        gtk_widget_hide(st->left_wrap);
        gtk_widget_show(st->right_wrap);
        gtk_paned_set_position(GTK_PANED(st->paned), 0);
    } else {
        gtk_widget_show(st->left_wrap);
        gtk_widget_show(st->right_wrap);
        int pos = total_w / 2;
        switch (st->layout) {
        case LAYOUT_62_38: pos = (total_w * 62) / 100; break;
        case LAYOUT_75_25: pos = (total_w * 75) / 100; break;
        case LAYOUT_35_65: pos = (total_w * 35) / 100; break;
        case LAYOUT_50_50:
        default:
            pos = total_w / 2;
            break;
        }
        if (pos < 120) pos = 120;
        if (pos > total_w - 120) pos = total_w - 120;
        gtk_paned_set_position(GTK_PANED(st->paned), pos);
    }
    update_header_styles(st);
}

static gboolean on_idle_apply_layout(gpointer data) {
    app_state_t *st = (app_state_t *)data;
    apply_layout(st);
    return G_SOURCE_REMOVE;
}

static void focus_active_pane(app_state_t *st) {
    if (st->focus_left) {
        gtk_widget_grab_focus(GTK_WIDGET(st->webview));
    } else {
        gtk_widget_grab_focus(GTK_WIDGET(st->vte));
    }
    update_header_styles(st);
}

static void on_btn_gem_clicked(GtkWidget *w, gpointer data) {
    (void)w;
    app_state_t *st = (app_state_t *)data;
    if (st->layout == LAYOUT_FULL_TERM) {
        st->layout = st->last_split;
        apply_layout(st);
    }
    st->focus_left = true;
    focus_active_pane(st);
}

static void on_btn_term_clicked(GtkWidget *w, gpointer data) {
    (void)w;
    app_state_t *st = (app_state_t *)data;
    if (st->layout == LAYOUT_FULL_WEB) {
        st->layout = st->last_split;
        apply_layout(st);
    }
    st->focus_left = false;
    focus_active_pane(st);
}

static void on_btn_layout_clicked(GtkWidget *w, gpointer data) {
    app_state_t *st = (app_state_t *)data;
    for (int i = 0; i < LAYOUT_COUNT; i++) {
        if (st->btn_layouts[i] == w) {
            st->layout = (split_layout_t)i;
            if (st->layout != LAYOUT_FULL_WEB && st->layout != LAYOUT_FULL_TERM) {
                st->last_split = st->layout;
            }
            if (st->layout == LAYOUT_FULL_WEB) st->focus_left = true;
            if (st->layout == LAYOUT_FULL_TERM) st->focus_left = false;
            apply_layout(st);
            focus_active_pane(st);
            break;
        }
    }
}

static void on_btn_back_clicked(GtkWidget *w, gpointer data) {
    (void)w;
    app_state_t *st = (app_state_t *)data;
    if (webkit_web_view_can_go_back(st->webview)) {
        webkit_web_view_go_back(st->webview);
    }
    st->focus_left = true;
    focus_active_pane(st);
}

static void on_btn_reload_clicked(GtkWidget *w, gpointer data) {
    (void)w;
    app_state_t *st = (app_state_t *)data;
    if (st->layout == LAYOUT_FULL_TERM) {
        st->layout = st->last_split;
        apply_layout(st);
    }
    const char *uri = webkit_web_view_get_uri(st->webview);
    if (!uri || !uri[0] || strncmp(uri, "about:", 6) == 0) {
        webkit_web_view_load_uri(st->webview, st->home_url);
    } else {
        webkit_web_view_reload_bypass_cache(st->webview);
    }
    st->focus_left = true;
    focus_active_pane(st);
}

static void on_btn_close_clicked(GtkWidget *w, gpointer data) {
    (void)w;
    (void)data;
    gtk_main_quit();
}

static gboolean on_paned_resize_event(GtkWidget *w, GdkEventConfigure *ev, gpointer data) {
    (void)w;
    (void)ev;
    app_state_t *st = (app_state_t *)data;
    g_idle_add(on_idle_apply_layout, st);
    return FALSE;
}

static gboolean on_webview_button_press(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w;
    (void)ev;
    app_state_t *st = (app_state_t *)data;
    if (!st->focus_left) {
        st->focus_left = true;
        update_header_styles(st);
    }
    return FALSE;
}

static gboolean on_vte_button_press(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w;
    (void)ev;
    app_state_t *st = (app_state_t *)data;
    if (st->focus_left) {
        st->focus_left = false;
        update_header_styles(st);
    }
    return FALSE;
}

static void on_webview_load_changed(WebKitWebView *wv, WebKitLoadEvent ev, gpointer data) {
    app_state_t *st = (app_state_t *)data;
    if (st->status_lbl) {
        if (ev == WEBKIT_LOAD_STARTED || ev == WEBKIT_LOAD_COMMITTED) {
            gtk_label_set_markup(GTK_LABEL(st->status_lbl), "<span foreground='#f2cc60'>●</span>");
        } else if (ev == WEBKIT_LOAD_FINISHED) {
            gtk_label_set_markup(GTK_LABEL(st->status_lbl), "<span foreground='#00e5b0'>●</span>");
        }
    }
    (void)wv;
    update_header_styles(st);
}

static gboolean on_webview_load_failed(
    WebKitWebView *wv,
    WebKitLoadEvent ev,
    gchar *failing_uri,
    GError *error,
    gpointer data
) {
    (void)ev;
    app_state_t *st = (app_state_t *)data;
    gchar *html = g_markup_printf_escaped(
        "<!doctype html><html lang='uk'><head><meta charset='utf-8'></head>"
        "<body style='margin:0;background:#0c0e12;color:#e6edf3;font-family:sans-serif;"
        "display:flex;align-items:center;justify-content:center;height:100vh;text-align:center;'>"
        "<div style='max-width:420px;padding:20px;background:#161b22;border:1px solid #30363d;border-radius:10px;'>"
        "<h2 style='margin:0 0 10px;color:#00e5b0;font-size:17px;'>Немає з'єднання / Connection Error</h2>"
        "<p style='color:#8b949e;font-size:13px;word-break:break-word;'>%s<br><br>%s</p>"
        "<button onclick='location.href=\"%s\"' style='margin-top:10px;padding:8px 16px;"
        "background:#0d2b26;color:#00e5b0;border:1px solid #00e5b0;border-radius:6px;cursor:pointer;font-weight:bold;'>"
        "Повторити / Retry</button></div></body></html>",
        failing_uri ? failing_uri : st->home_url,
        (error && error->message) ? error->message : "Network error",
        st->home_url
    );
    webkit_web_view_load_html(wv, html, st->home_url);
    g_free(html);
    if (st->status_lbl) gtk_label_set_markup(GTK_LABEL(st->status_lbl), "<span foreground='#f85149'>●</span>");
    return TRUE;
}

static GtkWidget *on_webview_create(WebKitWebView *wv, WebKitNavigationAction *nav, gpointer data) {
    app_state_t *st = (app_state_t *)data;
    WebKitURIRequest *req = webkit_navigation_action_get_request(nav);
    const gchar *uri = req ? webkit_uri_request_get_uri(req) : NULL;
    if (uri && uri[0]) {
        webkit_web_view_load_uri(wv, uri);
    }
    st->focus_left = true;
    focus_active_pane(st);
    return NULL;
}

static void on_vte_child_exited(VteTerminal *vte, gint status, gpointer data) {
    (void)vte;
    (void)status;
    (void)data;
    gtk_main_quit();
}

static void on_vte_spawn_cb(VteTerminal *vte, GPid pid, GError *err, gpointer data) {
    (void)vte;
    (void)data;
    if (pid < 0 || err) {
        fprintf(stderr, "Помилка запуску оболонки / Shell spawn error: %s\n",
                err ? err->message : "unknown");
    }
}

static gboolean on_window_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    app_state_t *st = (app_state_t *)data;

    if (ev->keyval == GDK_KEY_F11) {
        st->layout = (split_layout_t)(((int)st->layout + 1) % LAYOUT_COUNT);
        if (st->layout != LAYOUT_FULL_WEB && st->layout != LAYOUT_FULL_TERM) {
            st->last_split = st->layout;
        }
        if (st->layout == LAYOUT_FULL_WEB) st->focus_left = true;
        if (st->layout == LAYOUT_FULL_TERM) st->focus_left = false;
        apply_layout(st);
        focus_active_pane(st);
        return TRUE;
    }

    if (ev->keyval == GDK_KEY_F12) {
        if (st->layout == LAYOUT_FULL_WEB) {
            st->layout = st->last_split;
            st->focus_left = false;
            apply_layout(st);
        } else if (st->layout == LAYOUT_FULL_TERM) {
            st->layout = st->last_split;
            st->focus_left = true;
            apply_layout(st);
        } else {
            st->focus_left = !st->focus_left;
        }
        focus_active_pane(st);
        return TRUE;
    }

    /* Terminal copy/paste & zoom shortcuts */
    if ((ev->state & GDK_CONTROL_MASK) && (ev->state & GDK_SHIFT_MASK) && !st->focus_left) {
        if (ev->keyval == GDK_KEY_C || ev->keyval == GDK_KEY_c) {
            vte_terminal_copy_clipboard_format(st->vte, VTE_FORMAT_TEXT);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_V || ev->keyval == GDK_KEY_v) {
            vte_terminal_paste_clipboard(st->vte);
            return TRUE;
        }
    }

    if ((ev->state & GDK_CONTROL_MASK) && !(ev->state & GDK_SHIFT_MASK) && st->focus_left) {
        if (ev->keyval == GDK_KEY_plus || ev->keyval == GDK_KEY_equal) {
            st->zoom_level += 0.08;
            if (st->zoom_level > 1.50) st->zoom_level = 1.50;
            webkit_web_view_set_zoom_level(st->webview, st->zoom_level);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_minus) {
            st->zoom_level -= 0.08;
            if (st->zoom_level < 0.65) st->zoom_level = 0.65;
            webkit_web_view_set_zoom_level(st->webview, st->zoom_level);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_0) {
            st->zoom_level = 0.90;
            webkit_web_view_set_zoom_level(st->webview, st->zoom_level);
            return TRUE;
        }
    }

    return FALSE;
}

static void print_help(const char *prog) {
    printf("Використання / Usage: %s [ОПЦІЇ / OPTIONS]\n"
           "Повноцінна одно-віконна програма (GTK3 + вбудований браузер WebKit + VTE bash).\n\n"
           "Опції / Options:\n"
           "  -w <px>       Ширина вікна / Window width (за замовч. робоча ширина екрана)\n"
           "  -H <px>       Висота вікна / Window height (за замовч. робоча висота екрана)\n"
           "  -l <layout>   Макет / Layout: 50/50, 62/38, 75/25, 35/65, 100/0 (ai), 0/100 (term)\n"
           "  -u <url>      URL Джеміні / Gemini URL (за замовч. https://gemini.google.com/app?hl=uk)\n"
           "  -d <dir>      Тека даних і cookies / Profile data dir\n"
           "  -f <font>     Шрифт терміналу / Terminal font (DejaVu Sans Mono)\n"
           "  -s <size>     Розмір шрифту / Font size (9)\n"
           "  -S <shell>    Оболонка / Shell ($SHELL або /bin/bash)\n"
           "  -z <zoom>     Масштаб сторінки / Web zoom (0.90)\n"
           "  -v            Версія / Version\n"
           "  -h            Довідка / Help\n",
           prog);
}

static void resolve_default_data_dir(char *out, size_t cap) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) {
        snprintf(out, cap, "%s/n210-gemini/webkit", xdg);
    } else if (home && home[0]) {
        snprintf(out, cap, "%s/.config/n210-gemini/webkit", home);
    } else {
        snprintf(out, cap, "/tmp/n210-gemini-webkit");
    }
}

int main(int argc, char **argv) {
    app_state_t st;
    memset(&st, 0, sizeof(st));
    st.layout = LAYOUT_50_50;
    st.last_split = LAYOUT_50_50;
    st.focus_left = true;
    st.zoom_level = 0.90;
    st.term_font_size = 9;
    snprintf(st.home_url, sizeof(st.home_url), "%s", "https://gemini.google.com/app?hl=uk");
    snprintf(st.term_font, sizeof(st.term_font), "%s", "DejaVu Sans Mono");
    const char *env_shell = getenv("SHELL");
    snprintf(st.user_shell, sizeof(st.user_shell), "%s",
             (env_shell && env_shell[0]) ? env_shell : "/bin/bash");
    resolve_default_data_dir(st.data_dir, sizeof(st.data_dir));

    int opt;
    while ((opt = getopt(argc, argv, "w:H:l:u:d:f:s:S:z:m:vh")) != -1) {
        switch (opt) {
        case 'w': st.req_w = atoi(optarg); break;
        case 'H': st.req_h = atoi(optarg); break;
        case 'l':
            st.layout = parse_layout_arg(optarg);
            if (st.layout != LAYOUT_FULL_WEB && st.layout != LAYOUT_FULL_TERM) {
                st.last_split = st.layout;
            }
            break;
        case 'u': snprintf(st.home_url, sizeof(st.home_url), "%s", optarg); break;
        case 'd': snprintf(st.data_dir, sizeof(st.data_dir), "%s", optarg); break;
        case 'f': snprintf(st.term_font, sizeof(st.term_font), "%s", optarg); break;
        case 's': st.term_font_size = atoi(optarg) > 5 ? atoi(optarg) : 9; break;
        case 'S': snprintf(st.user_shell, sizeof(st.user_shell), "%s", optarg); break;
        case 'z': {
            double z = atof(optarg);
            if (z >= 0.5 && z <= 2.0) st.zoom_level = z;
            break;
        }
        case 'm': /* compatibility ignore */ break;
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

    if (st.layout == LAYOUT_FULL_TERM) st.focus_left = false;

    /* Atom N450 / Pineview i915 software rasterizer & low-RAM defaults */
    setenv("WEBKIT_DISABLE_COMPOSITING_MODE", "1", 0);
    setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
    setenv("MALLOC_ARENA_MAX", "2", 0);

    gtk_init(&argc, &argv);

    /* Force dark theme so Gemini loads cleanly in dark mode matching VTE */
    GtkSettings *gtk_st = gtk_settings_get_default();
    if (gtk_st) {
        g_object_set(gtk_st, "gtk-application-prefer-dark-theme", TRUE, NULL);
    }

    /* Detect monitor workarea if -w / -H unspecified */
    GdkDisplay *gdpy = gdk_display_get_default();
    if (gdpy && (st.req_w <= 0 || st.req_h <= 0)) {
        GdkMonitor *mon = gdk_display_get_primary_monitor(gdpy);
        if (!mon) mon = gdk_display_get_monitor(gdpy, 0);
        if (mon) {
            GdkRectangle wa;
            gdk_monitor_get_workarea(mon, &wa);
            if (st.req_w <= 0) st.req_w = wa.width > 300 ? wa.width : 1024;
            if (st.req_h <= 0) st.req_h = wa.height > 200 ? wa.height : 574;
        }
    }
    if (st.req_w <= 0) st.req_w = 1024;
    if (st.req_h <= 0) st.req_h = 574;

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, g_css_app, -1, NULL);
    if (gdpy) {
        gtk_style_context_add_provider_for_screen(
            gdk_display_get_default_screen(gdpy),
            GTK_STYLE_PROVIDER(css),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
        );
    }
    g_object_unref(css);

    /* Single top-level window */
    st.win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_style_context_add_class(gtk_widget_get_style_context(st.win), "n210-win");
    gtk_window_set_title(GTK_WINDOW(st.win), "N210 Джеміні + Термінал / N210 Gemini + Terminal");
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gtk_window_set_wmclass(GTK_WINDOW(st.win), "N210Gemini", "N210Gemini");
    G_GNUC_END_IGNORE_DEPRECATIONS
    gtk_window_set_default_icon_name("n210-gemini");
    const char *icon_paths[] = {
        "/usr/share/pixmaps/n210-gemini.png",
        "/usr/local/share/pixmaps/n210-gemini.png",
        "/usr/share/n210-gemini/n210-gemini.png",
        "/usr/local/share/n210-gemini/n210-gemini.png",
        "packaging/n210-gemini.png",
        NULL
    };
    for (int i = 0; icon_paths[i]; i++) {
        if (access(icon_paths[i], R_OK) == 0 &&
            gtk_window_set_icon_from_file(GTK_WINDOW(st.win), icon_paths[i], NULL)) {
            break;
        }
    }
    gtk_window_set_default_size(GTK_WINDOW(st.win), st.req_w, st.req_h);
    gtk_window_move(GTK_WINDOW(st.win), 0, 0);
    gtk_window_maximize(GTK_WINDOW(st.win));

    g_signal_connect(st.win, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(st.win, "key-press-event", G_CALLBACK(on_window_key_press), &st);
    g_signal_connect(st.win, "configure-event", G_CALLBACK(on_paned_resize_event), &st);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(st.win), vbox);

    /* Top unified header bar (Ukrainian first, then English) */
    st.header_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(st.header_box), "n210-hdr");
    gtk_box_pack_start(GTK_BOX(vbox), st.header_box, FALSE, FALSE, 0);

    GtkWidget *brand = gtk_label_new("N210 ШІ / AI");
    gtk_style_context_add_class(gtk_widget_get_style_context(brand), "n210-brand");
    gtk_box_pack_start(GTK_BOX(st.header_box), brand, FALSE, FALSE, 0);

    st.btn_gem = gtk_button_new_with_label("Джеміні / Gemini");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_gem), "n210-btn");
    gtk_widget_set_can_focus(st.btn_gem, FALSE);
    g_signal_connect(st.btn_gem, "clicked", G_CALLBACK(on_btn_gem_clicked), &st);
    gtk_box_pack_start(GTK_BOX(st.header_box), st.btn_gem, FALSE, FALSE, 0);

    st.btn_term = gtk_button_new_with_label("Термінал / Term");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_term), "n210-btn");
    gtk_widget_set_can_focus(st.btn_term, FALSE);
    g_signal_connect(st.btn_term, "clicked", G_CALLBACK(on_btn_term_clicked), &st);
    gtk_box_pack_start(GTK_BOX(st.header_box), st.btn_term, FALSE, FALSE, 0);

    GtkWidget *lbl_lay = gtk_label_new("Макет / Split:");
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl_lay), "n210-lbl");
    gtk_box_pack_start(GTK_BOX(st.header_box), lbl_lay, FALSE, FALSE, 0);

    for (int i = 0; i < LAYOUT_COUNT; i++) {
        st.btn_layouts[i] = gtk_button_new_with_label(g_layout_labels[i]);
        gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_layouts[i]), "n210-btn");
        gtk_widget_set_can_focus(st.btn_layouts[i], FALSE);
        g_signal_connect(st.btn_layouts[i], "clicked", G_CALLBACK(on_btn_layout_clicked), &st);
        gtk_box_pack_start(GTK_BOX(st.header_box), st.btn_layouts[i], FALSE, FALSE, 0);
    }

    st.status_lbl = gtk_label_new("●");
    gtk_label_set_xalign(GTK_LABEL(st.status_lbl), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(st.status_lbl), "n210-status");
    gtk_box_pack_start(GTK_BOX(st.header_box), st.status_lbl, TRUE, TRUE, 0);

    st.btn_back = gtk_button_new_with_label("←");
    gtk_widget_set_tooltip_text(st.btn_back, "Назад / Back");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_back), "n210-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_back), "n210-btn-nav");
    gtk_widget_set_can_focus(st.btn_back, FALSE);
    g_signal_connect(st.btn_back, "clicked", G_CALLBACK(on_btn_back_clicked), &st);
    gtk_box_pack_start(GTK_BOX(st.header_box), st.btn_back, FALSE, FALSE, 0);

    st.btn_reload = gtk_button_new_with_label("Онов / Reload");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_reload), "n210-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_reload), "n210-btn-nav");
    gtk_widget_set_can_focus(st.btn_reload, FALSE);
    g_signal_connect(st.btn_reload, "clicked", G_CALLBACK(on_btn_reload_clicked), &st);
    gtk_box_pack_start(GTK_BOX(st.header_box), st.btn_reload, FALSE, FALSE, 0);

    st.btn_close = gtk_button_new_with_label("Закр / X");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_close), "n210-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_close), "n210-btn-close");
    gtk_widget_set_can_focus(st.btn_close, FALSE);
    g_signal_connect(st.btn_close, "clicked", G_CALLBACK(on_btn_close_clicked), &st);
    gtk_box_pack_start(GTK_BOX(st.header_box), st.btn_close, FALSE, FALSE, 0);

    /* Main split area: built-in WebKit browser (left) + built-in VTE terminal (right) */
    st.paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(vbox), st.paned, TRUE, TRUE, 0);

    /* Persistent WebKit storage for Google Sign-In */
    char data_sub[PATH_MAX], cache_sub[PATH_MAX], cookie_file[PATH_MAX];
    snprintf(data_sub, sizeof(data_sub), "%s/data", st.data_dir);
    snprintf(cache_sub, sizeof(cache_sub), "%s/cache", st.data_dir);
    snprintf(cookie_file, sizeof(cookie_file), "%s/cookies.sqlite", st.data_dir);
    mkdir_p(data_sub);
    mkdir_p(cache_sub);

    WebKitWebsiteDataManager *wdm = webkit_website_data_manager_new(
        "base-data-directory", data_sub,
        "base-cache-directory", cache_sub,
        NULL
    );
    WebKitWebContext *wctx = webkit_web_context_new_with_website_data_manager(wdm);
    webkit_web_context_set_cache_model(wctx, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);

    const char *langs[] = { "uk-UA", "uk", "en-US", "en", NULL };
    webkit_web_context_set_preferred_languages(wctx, langs);

    WebKitCookieManager *cm = webkit_website_data_manager_get_cookie_manager(wdm);
    if (cm) {
        webkit_cookie_manager_set_accept_policy(cm, WEBKIT_COOKIE_POLICY_ACCEPT_ALWAYS);
        webkit_cookie_manager_set_persistent_storage(
            cm, cookie_file, WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE
        );
    }

    const char *allow_gemini[] = { "https://gemini.google.com/*", NULL };
    WebKitUserContentManager *ucm = webkit_user_content_manager_new();
    WebKitUserStyleSheet *sheet = webkit_user_style_sheet_new(
        g_gemini_light_css,
        WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
        WEBKIT_USER_STYLE_LEVEL_USER,
        allow_gemini,
        NULL
    );
    webkit_user_content_manager_add_style_sheet(ucm, sheet);
    webkit_user_style_sheet_unref(sheet);

    WebKitSettings *wset = webkit_settings_new();
    webkit_settings_set_hardware_acceleration_policy(wset, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
    webkit_settings_set_enable_smooth_scrolling(wset, FALSE);
    webkit_settings_set_enable_developer_extras(wset, FALSE);
    webkit_settings_set_enable_page_cache(wset, FALSE);
    webkit_settings_set_media_playback_requires_user_gesture(wset, TRUE);
    webkit_settings_set_javascript_can_open_windows_automatically(wset, FALSE);

    st.webview = WEBKIT_WEB_VIEW(g_object_new(
        WEBKIT_TYPE_WEB_VIEW,
        "web-context", wctx,
        "user-content-manager", ucm,
        "settings", wset,
        NULL
    ));
    webkit_web_view_set_zoom_level(st.webview, st.zoom_level);

    g_signal_connect(st.webview, "button-press-event", G_CALLBACK(on_webview_button_press), &st);
    g_signal_connect(st.webview, "load-changed", G_CALLBACK(on_webview_load_changed), &st);
    g_signal_connect(st.webview, "load-failed", G_CALLBACK(on_webview_load_failed), &st);
    g_signal_connect(st.webview, "create", G_CALLBACK(on_webview_create), &st);

    st.left_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(st.left_wrap), GTK_WIDGET(st.webview), TRUE, TRUE, 0);

    /* Right built-in VTE terminal with interactive bash */
    st.vte = VTE_TERMINAL(vte_terminal_new());
    GdkRGBA bg_col = { 0.047, 0.055, 0.071, 1.0 };
    GdkRGBA fg_col = { 0.894, 0.906, 0.922, 1.0 };
    vte_terminal_set_colors(st.vte, &fg_col, &bg_col, NULL, 0);
    vte_terminal_set_scrollback_lines(st.vte, 4000);
    vte_terminal_set_audible_bell(st.vte, FALSE);
    vte_terminal_set_cursor_blink_mode(st.vte, VTE_CURSOR_BLINK_OFF);

    char font_desc_str[160];
    snprintf(font_desc_str, sizeof(font_desc_str), "%s %d", st.term_font, st.term_font_size);
    PangoFontDescription *pfd = pango_font_description_from_string(font_desc_str);
    if (pfd) {
        vte_terminal_set_font(st.vte, pfd);
        pango_font_description_free(pfd);
    }

    g_signal_connect(st.vte, "button-press-event", G_CALLBACK(on_vte_button_press), &st);
    g_signal_connect(st.vte, "child-exited", G_CALLBACK(on_vte_child_exited), &st);

    st.right_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(st.right_wrap), GTK_WIDGET(st.vte), TRUE, TRUE, 0);

    gtk_paned_pack1(GTK_PANED(st.paned), st.left_wrap, TRUE, FALSE);
    gtk_paned_pack2(GTK_PANED(st.paned), st.right_wrap, TRUE, FALSE);

    gtk_widget_show_all(st.win);
    apply_layout(&st);

    /* Spawn interactive shell inside built-in VTE */
    const char *vte_argv[] = { st.user_shell, "-i", NULL };
    vte_terminal_spawn_async(
        st.vte,
        VTE_PTY_DEFAULT,
        NULL,
        (char **)vte_argv,
        NULL,
        G_SPAWN_DEFAULT,
        NULL, NULL, NULL,
        -1, NULL,
        on_vte_spawn_cb, &st
    );

    webkit_web_view_load_uri(st.webview, st.home_url);
    focus_active_pane(&st);

    gtk_main();

    g_object_unref(wset);
    g_object_unref(ucm);
    g_object_unref(wctx);
    g_object_unref(wdm);
    return 0;
}

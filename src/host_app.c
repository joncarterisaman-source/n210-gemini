#define _POSIX_C_SOURCE 200809L

#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include <webkit2/webkit2.h>
#include <vte/vte.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "config.h"

#define HDR_H 28

static bool g_bench = false;
static struct timespec g_t0;
static gboolean g_filter_done = FALSE;

static bool env_flag(const char *name, bool def_val) {
    const char *v = getenv(name);
    if (!v || !v[0]) return def_val;
    if (strcmp(v, "0") == 0 || strcasecmp(v, "false") == 0 || strcasecmp(v, "no") == 0) {
        return false;
    }
    if (strcmp(v, "1") == 0 || strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0) {
        return true;
    }
    return def_val;
}

static double bench_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)(now.tv_sec - g_t0.tv_sec) * 1000.0 +
           (double)(now.tv_nsec - g_t0.tv_nsec) / 1000000.0;
}

static int count_webkit_web_processes(void) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    uid_t my_uid = getuid();
    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        bool all_digits = true;
        for (const char *p = ent->d_name; *p; p++) {
            if (*p < '0' || *p > '9') {
                all_digits = false;
                break;
            }
        }
        if (!all_digits) continue;
        char path[64];
        snprintf(path, sizeof(path), "/proc/%s/cmdline", ent->d_name);
        struct stat st_buf;
        if (stat(path, &st_buf) != 0 || st_buf.st_uid != my_uid) continue;
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char buf[256];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        if (n > 0) {
            for (size_t i = 0; i < n; i++) {
                if (buf[i] == '\0') buf[i] = ' ';
            }
            buf[n] = '\0';
            if (strstr(buf, "WebKitWebProcess") != NULL) {
                count++;
            }
        }
    }
    closedir(d);
    return count;
}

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
    GtkWidget *header_center;
    GtkWidget *header_box2;
    GtkWidget *paned;
    GtkWidget *left_wrap;
    GtkWidget *right_wrap;
    WebKitWebView *webview;
    VteTerminal *vte;

    GtkWidget *btn_gem;
    GtkWidget *btn_toggle;
    GtkWidget *btn_term;
    GtkWidget *btn_grab;
    GtkWidget *btn_layouts[LAYOUT_COUNT];
    GtkWidget *btn_help;
    GtkWidget *btn_back;
    GtkWidget *btn_reload;
    GtkWidget *btn_close;

    GtkWidget *status_lbl;
    guint status_timer_id;
    guint vte_defer_timer_id;
    bool vte_spawned;
    bool lazy_vte;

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
    "  border-bottom: 1px solid #21262d;\n"
    "  padding: 3px 6px;\n"
    "  min-height: 28px;\n"
    "}\n"
    ".n210-hdr2 {\n"
    "  background-color: #11151b;\n"
    "  border-bottom: 1px solid #30363d;\n"
    "  padding: 2px 6px 3px 6px;\n"
    "  min-height: 26px;\n"
    "}\n"
    ".n210-brand {\n"
    "  color: #00e5b0;\n"
    "  font-weight: bold;\n"
    "  font-size: 13px;\n"
    "  padding: 0 4px 0 1px;\n"
    "}\n"
    ".n210-lbl {\n"
    "  color: #9da7b3;\n"
    "  font-weight: bold;\n"
    "  font-size: 12.5px;\n"
    "  padding: 0 3px 0 1px;\n"
    "}\n"
    ".n210-hint {\n"
    "  color: #7d8590;\n"
    "  font-weight: 600;\n"
    "  font-size: 12px;\n"
    "  padding: 0 2px;\n"
    "}\n"
    ".n210-btn {\n"
    "  background: #21262d;\n"
    "  color: #e6edf3;\n"
    "  border: 1px solid #3b434b;\n"
    "  border-radius: 4px;\n"
    "  padding: 3px 8px;\n"
    "  min-height: 22px;\n"
    "  min-width: 18px;\n"
    "  font-size: 13px;\n"
    "  font-weight: bold;\n"
    "  box-shadow: none;\n"
    "  text-shadow: none;\n"
    "}\n"
    ".n210-btn:hover { background: #30363d; color: #ffffff; }\n"
    ".n210-btn-gem { background: #0d2b26; color: #00e5b0; border-color: #00e5b0; }\n"
    ".n210-btn-term { background: #0d2336; color: #5cc8ff; border-color: #5cc8ff; }\n"
    ".n210-btn-toggle { background: #1c2430; color: #f2cc60; border-color: #f2cc60; font-weight: bold; }\n"
    ".n210-btn-grab { background: #112a2e; color: #5cc8ff; border-color: #5cc8ff; font-weight: bold; }\n"
    ".n210-btn-grab:hover { background: #173a40; color: #8ee0ff; border-color: #8ee0ff; }\n"
    ".n210-btn-layout { background: #2a2210; color: #f2cc60; border-color: #f2cc60; }\n"
    ".n210-btn-nav { color: #e6edf3; }\n"
    ".n210-btn-close { background: #2d1619; color: #ff7b72; border-color: #f85149; }\n"
    ".n210-btn-close:hover { background: #491e23; color: #ffffff; }\n"
    ".n210-status { color: #8b949e; font-size: 12px; font-weight: bold; padding: 0 4px; }\n"
    "paned > separator { background-color: #30363d; min-width: 2px; min-height: 2px; }\n"
    "dialog.n210-dlg { background-color: #161b22; color: #e6edf3; }\n"
    "dialog.n210-dlg label { color: #e6edf3; }\n"
    "dialog.n210-dlg button { background: #21262d; color: #e6edf3; border: 1px solid #30363d; padding: 4px 12px; }\n";

static const char *g_gemini_light_css =
    "*, *::before, *::after {\n"
    "  scroll-behavior: auto !important;\n"
    "  backdrop-filter: none !important;\n"
    "  -webkit-backdrop-filter: none !important;\n"
    "  box-shadow: none !important;\n"
    "  text-shadow: none !important;\n"
    "}\n"
    "video, lottie-player, img[src*=\"glow_mask\"] { display: none !important; }\n"
    ":root, html, body {\n"
    "  scrollbar-width: thin !important;\n"
    "  scrollbar-color: #30363d #0c0e12 !important;\n"
    "}\n";

static const char *g_bench_user_js =
    "(function(){\n"
    "  if (window.__n210BenchInit) return;\n"
    "  window.__n210BenchInit = true;\n"
    "  function send(ev, extra) {\n"
    "    try {\n"
    "      var p = { event: ev, perf_ms: Math.round(performance.now() * 100) / 100 };\n"
    "      if (extra) { for (var k in extra) p[k] = extra[k]; }\n"
    "      window.webkit.messageHandlers.n210bench.postMessage(JSON.stringify(p));\n"
    "    } catch (e) {}\n"
    "  }\n"
    "  if (document.readyState === 'interactive' || document.readyState === 'complete') {\n"
    "    send('DCL');\n"
    "  } else {\n"
    "    document.addEventListener('DOMContentLoaded', function() { send('DCL'); }, { once: true });\n"
    "  }\n"
    "  try {\n"
    "    var fcpSent = false;\n"
    "    var po = new PerformanceObserver(function(list) {\n"
    "      var entries = list.getEntries();\n"
    "      for (var i = 0; i < entries.length; i++) {\n"
    "        if (!fcpSent && entries[i].name === 'first-contentful-paint') {\n"
    "          fcpSent = true;\n"
    "          send('FCP', { startTime: Math.round(entries[i].startTime * 100) / 100 });\n"
    "          po.disconnect();\n"
    "          break;\n"
    "        }\n"
    "      }\n"
    "    });\n"
    "    po.observe({ type: 'paint', buffered: true });\n"
    "  } catch (e) {}\n"
    "  var inputSent = false;\n"
    "  function checkInput() {\n"
    "    if (inputSent) return true;\n"
    "    var els = document.querySelectorAll('rich-textarea, [contenteditable=\"true\"]:not(.ql-clipboard), textarea');\n"
    "    for (var i = 0; i < els.length; i++) {\n"
    "      var el = els[i];\n"
    "      var cs = window.getComputedStyle(el);\n"
    "      if (cs.display === 'none' || cs.visibility === 'hidden' || cs.pointerEvents === 'none') continue;\n"
    "      var r = el.getBoundingClientRect();\n"
    "      if (r.width > 50 && r.height > 10) {\n"
    "        inputSent = true;\n"
    "        send('INPUT_READY', { tag: el.tagName, w: Math.round(r.width) });\n"
    "        return true;\n"
    "      }\n"
    "    }\n"
    "    return false;\n"
    "  }\n"
    "  function startInputWatch() {\n"
    "    if (checkInput()) return;\n"
    "    var target = document.documentElement || document.body;\n"
    "    if (!target) return;\n"
    "    var mo = new MutationObserver(function() {\n"
    "      if (checkInput()) mo.disconnect();\n"
    "    });\n"
    "    mo.observe(target, { childList: true, subtree: true, attributes: true });\n"
    "    var iv = setInterval(function() {\n"
    "      if (checkInput()) { clearInterval(iv); mo.disconnect(); }\n"
    "    }, 150);\n"
    "    setTimeout(function() { clearInterval(iv); mo.disconnect(); }, 30000);\n"
    "  }\n"
    "  if (document.documentElement) startInputWatch();\n"
    "  else document.addEventListener('DOMContentLoaded', startInputWatch, { once: true });\n"
    "})();\n";

typedef struct {
    WebKitUserContentFilterStore *store;
    WebKitUserContentManager *ucm;
    char filter_id[64];
    char *filter_json;
} filter_ctx_t;

static const char *g_fast_filter_base_rules =
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?google-analytics\\\\.com/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://analytics\\\\.google\\\\.com/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?googletagmanager\\\\.com/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?googleadservices\\\\.com/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?doubleclick\\\\.net/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://([^/]+\\\\.)?googlesyndication\\\\.com/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://play\\\\.google\\\\.com/log\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://www\\\\.google\\\\.com/measurement/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://www\\\\.google\\\\.com/ccm/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://www\\\\.google\\\\.com/pagead/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://ogads-pa\\\\.clients6\\\\.google\\\\.com/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://fundingchoicesmessages\\\\.google\\\\.com/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://csp\\\\.withgoogle\\\\.com/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://gemini\\\\.google\\\\.com/generate_204\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://fonts\\\\.googleapis\\\\.com/css2\\\\?family=Google\\\\+Sans\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://fonts\\\\.gstatic\\\\.com/s/googlesans\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://fonts\\\\.gstatic\\\\.com/s/roboto\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/og/\"},\"action\":{\"type\":\"block\"}},"
    "{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/gemini/spark/\"},\"action\":{\"type\":\"block\"}}";

static char *build_fast_filter_json(
    bool fast_v4,
    bool block_sparkle,
    bool block_bscframe,
    char *id_out,
    size_t id_cap
) {
    GString *js = g_string_new("[");
    g_string_append(js, g_fast_filter_base_rules);
    if (block_sparkle) {
        g_string_append(
            js,
            ",{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/gemini/sparkle\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/.*gemini_sparkle\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/lamda/.*sparkle\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/.*sparkle.*\\\\.json\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/.*sparkle.*\\\\.lottie\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/.*sparkle.*\\\\.svg\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/.*sparkle.*\\\\.png\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://www\\\\.gstatic\\\\.com/.*sparkle.*\\\\.webp\"},\"action\":{\"type\":\"block\"}}"
        );
    }
    if (block_bscframe) {
        g_string_append(
            js,
            ",{\"trigger\":{\"url-filter\":\"^https?://gemini\\\\.google\\\\.com/_/bscframe\"},\"action\":{\"type\":\"block\"}}"
        );
    }
    if (fast_v4) {
        g_string_append(
            js,
            ",{\"trigger\":{\"url-filter\":\"^https?://gemini\\\\.google\\\\.com/gen_204\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://www\\\\.google\\\\.com/gen_204\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://gemini\\\\.google\\\\.com/client_204\"},\"action\":{\"type\":\"block\"}}"
            ",{\"trigger\":{\"url-filter\":\"^https?://gemini\\\\.google\\\\.com/_/BardChatUi/jserror\"},\"action\":{\"type\":\"block\"}}"
        );
    }
    g_string_append_c(js, ']');

    if (fast_v4 && block_sparkle && block_bscframe) {
        snprintf(id_out, id_cap, "n210_fast_v4");
    } else if (!fast_v4 && !block_sparkle && !block_bscframe) {
        snprintf(id_out, id_cap, "n210_fast_v3");
    } else {
        snprintf(id_out, id_cap, "n210_fast_%s%s%s",
                 fast_v4 ? "v4" : "v3",
                 block_sparkle ? "_sp" : "",
                 block_bscframe ? "_bs" : "");
    }
    return g_string_free(js, FALSE);
}

static void on_filter_saved(GObject *src, GAsyncResult *res, gpointer data) {
    filter_ctx_t *ctx = (filter_ctx_t *)data;
    GError *err = NULL;
    WebKitUserContentFilter *filter = webkit_user_content_filter_store_save_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(src), res, &err
    );
    int loaded = 0;
    if (filter) {
        webkit_user_content_manager_add_filter(ctx->ucm, filter);
        webkit_user_content_filter_unref(filter);
        loaded = 1;
    } else if (err) {
        g_clear_error(&err);
    }
    g_filter_done = TRUE;
    if (g_bench) {
        fprintf(stderr, "[N210_BENCH] T_filter_ready=%.2fms cached=0 loaded=%d id=%s\n",
                bench_ms(), loaded, ctx->filter_id);
    }
    g_free(ctx->filter_json);
    g_object_unref(ctx->store);
    g_object_unref(ctx->ucm);
    g_free(ctx);
}

static void on_filter_loaded(GObject *src, GAsyncResult *res, gpointer data) {
    filter_ctx_t *ctx = (filter_ctx_t *)data;
    GError *err = NULL;
    WebKitUserContentFilter *filter = webkit_user_content_filter_store_load_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(src), res, &err
    );
    if (filter) {
        webkit_user_content_manager_add_filter(ctx->ucm, filter);
        webkit_user_content_filter_unref(filter);
        g_filter_done = TRUE;
        if (g_bench) {
            fprintf(stderr, "[N210_BENCH] T_filter_ready=%.2fms cached=1 loaded=1 id=%s\n",
                    bench_ms(), ctx->filter_id);
        }
        g_free(ctx->filter_json);
        g_object_unref(ctx->store);
        g_object_unref(ctx->ucm);
        g_free(ctx);
        return;
    }
    g_clear_error(&err);
    GBytes *bytes = g_bytes_new_take(ctx->filter_json, strlen(ctx->filter_json));
    ctx->filter_json = NULL;
    webkit_user_content_filter_store_save(ctx->store, ctx->filter_id, bytes, NULL, on_filter_saved, ctx);
    g_bytes_unref(bytes);
}

static gboolean on_filter_wait_timeout(gpointer data) {
    gboolean *timed_out = (gboolean *)data;
    *timed_out = TRUE;
    return G_SOURCE_REMOVE;
}

static void on_bench_script_message(
    WebKitUserContentManager *ucm,
    WebKitJavascriptResult *js_res,
    gpointer data
) {
    (void)ucm;
    (void)data;
    if (!g_bench || !js_res) return;
    JSCValue *val = webkit_javascript_result_get_js_value(js_res);
    if (!val) return;
    gchar *msg = jsc_value_to_string(val);
    if (msg) {
        fprintf(stderr, "[N210_BENCH] T_js=%.2fms %s\n", bench_ms(), msg);
        g_free(msg);
    }
}

static bool match_str_list(const char *id, const char *const *list) {
    for (int i = 0; list[i]; i++) {
        if (strcmp(id, list[i]) == 0) return true;
    }
    return false;
}

static void disable_heavy_webkit_features(WebKitSettings *wset, bool no_coop, bool safe_features) {
    static const char *const k_disable_base[] = {
        "GStreamer",
        "ProcessSwapOnCrossSiteNavigation",
        "PreferPageRenderingUpdatesNear60FPS",
        "CSSTextWrapPretty",
        "ViewTransitions",
        "MediaDataLoadsAutomatically",
        "WebCodecsAV1",
        "WebCodecsAudio",
        "WebCodecsHEVC",
        "WebCodecsVideo",
        "ServiceWorkers",
        "ShouldDeferAsynchronousScriptsUntilAfterDocumentLoadOrFirstPaint",
        "SpeculationRulesPrefetch",
        "SpeechSynthesisAPI",
        NULL
    };
    static const char *const k_disable_coop[] = {
        "CrossOriginOpenerPolicy",
        "CrossOriginEmbedderPolicy",
        NULL
    };
    static const char *const k_disable_safe[] = {
        "Gamepads",
        "GeolocationAPI",
        "Notifications",
        "NotificationEvent",
        "XSLT",
        "SafeBrowsing",
        "PDFJSViewer",
        "CrossDocumentViewTransitions",
        "ScreenWakeLockAPI",
        "PrivateClickMeasurement",
        "PrivateTokenUsageByThirdParty",
        "SKAttribution",
        "ServiceWorkerNavigationPreload",
        "ScrollToTextFragment",
        "ScrollToTextFragmentGeneration",
        "ScrollToTextFragmentIndicator",
        "ScrollToTextFragmentMarking",
        NULL
    };
    WebKitFeatureList *fl = webkit_settings_get_all_features();
    if (!fl) return;
    gsize n = webkit_feature_list_get_length(fl);
    for (gsize i = 0; i < n; i++) {
        WebKitFeature *f = webkit_feature_list_get(fl, i);
        const char *id = webkit_feature_get_identifier(f);
        if (!id) continue;
        if (match_str_list(id, k_disable_base) ||
            (no_coop && match_str_list(id, k_disable_coop)) ||
            (safe_features && match_str_list(id, k_disable_safe))) {
            webkit_settings_set_feature_enabled(wset, f, FALSE);
        }
    }
    webkit_feature_list_unref(fl);
}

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
    if (st->btn_gem) set_btn_class(st->btn_gem, "n210-btn-gem", st->focus_left);
    if (st->btn_term) set_btn_class(st->btn_term, "n210-btn-term", !st->focus_left);
    for (int i = 0; i < LAYOUT_COUNT; i++) {
        if (st->btn_layouts[i]) {
            set_btn_class(st->btn_layouts[i], "n210-btn-layout", (int)st->layout == i);
        }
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

static gboolean on_status_timeout(gpointer data) {
    app_state_t *st = (app_state_t *)data;
    st->status_timer_id = 0;
    if (st->status_lbl) {
        gtk_label_set_markup(GTK_LABEL(st->status_lbl), "<span foreground='#00e5b0'>●</span>");
    }
    return G_SOURCE_REMOVE;
}

static void flash_status(app_state_t *st, const char *markup) {
    if (!st->status_lbl) return;
    if (st->status_timer_id) {
        g_source_remove(st->status_timer_id);
        st->status_timer_id = 0;
    }
    gtk_label_set_markup(GTK_LABEL(st->status_lbl), markup);
    st->status_timer_id = g_timeout_add(2400, on_status_timeout, st);
}

static void ensure_vte_spawned(app_state_t *st);

static void focus_active_pane(app_state_t *st) {
    if (st->focus_left) {
        gtk_widget_grab_focus(GTK_WIDGET(st->webview));
        static const char *js_focus =
            "(function(){"
            "var ae=document.activeElement;"
            "if(!ae||ae===document.body||ae===document.documentElement){"
            "var el=document.querySelector('rich-textarea [contenteditable=\"true\"],div.ql-editor[contenteditable=\"true\"],[role=\"textbox\"]:not(.ql-clipboard),textarea,[contenteditable=\"true\"]:not(.ql-clipboard)');"
            "if(el)el.focus();"
            "}})();";
        webkit_web_view_evaluate_javascript(st->webview, js_focus, -1, NULL, NULL, NULL, NULL, NULL);
    } else {
        ensure_vte_spawned(st);
        gtk_widget_grab_focus(GTK_WIDGET(st->vte));
    }
    update_header_styles(st);
}

static void toggle_active_pane(app_state_t *st) {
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
}

static char *json_escape_str(const char *s) {
    GString *out = g_string_sized_new(strlen(s) + 64);
    g_string_append_c(out, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '"') g_string_append(out, "\\\"");
        else if (c == '\\') g_string_append(out, "\\\\");
        else if (c == '\n') g_string_append(out, "\\n");
        else if (c == '\r') g_string_append(out, "\\r");
        else if (c == '\t') g_string_append(out, "\\t");
        else if (c < 0x20) g_string_append_printf(out, "\\u%04x", c);
        else g_string_append_c(out, (char)c);
    }
    g_string_append_c(out, '"');
    return g_string_free(out, FALSE);
}

static void on_grab_js_done(GObject *src, GAsyncResult *res, gpointer data) {
    app_state_t *st = (app_state_t *)data;
    GError *err = NULL;
    JSCValue *val = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(src), res, &err);
    gboolean ok = FALSE;
    if (val) {
        if (jsc_value_is_boolean(val)) {
            ok = jsc_value_to_boolean(val);
        }
        g_object_unref(val);
    }
    if (err) g_error_free(err);
    if (ok) {
        flash_status(st, "<span foreground='#00e5b0'>✓→ШІ</span>");
    } else {
        flash_status(st, "<span foreground='#f2cc60'>✓Буфер/Clip</span>");
    }
}

static void grab_terminal_to_gemini(app_state_t *st) {
    char *raw = NULL;
    if (vte_terminal_get_has_selection(st->vte)) {
        raw = vte_terminal_get_text_selected(st->vte, VTE_FORMAT_TEXT);
    } else {
        glong cols = vte_terminal_get_column_count(st->vte);
        glong cur_col = 0, cur_row = 0;
        vte_terminal_get_cursor_position(st->vte, &cur_col, &cur_row);
        (void)cur_col;
        long start_row = cur_row > 55 ? cur_row - 55 : 0;
        long end_col = cols > 0 ? cols - 1 : 80;
        raw = vte_terminal_get_text_range_format(
            st->vte, VTE_FORMAT_TEXT, start_row, 0, cur_row, end_col, NULL
        );
    }

    if (!raw || !raw[0]) {
        g_free(raw);
        flash_status(st, "<span foreground='#8b949e'>Порожньо/Empty</span>");
        return;
    }

    /* Trim trailing whitespace/blank lines */
    size_t len = strlen(raw);
    while (len > 0 && (raw[len - 1] == '\n' || raw[len - 1] == '\r' ||
                       raw[len - 1] == ' ' || raw[len - 1] == '\t')) {
        raw[--len] = '\0';
    }
    /* Skip leading blank lines */
    char *body = raw;
    while (*body == '\n' || *body == '\r') body++;
    len = strlen(body);
    if (len == 0) {
        g_free(raw);
        flash_status(st, "<span foreground='#8b949e'>Порожньо/Empty</span>");
        return;
    }

    /* Limit size cleanly without cutting a UTF-8 sequence */
    const size_t max_chars = 3200;
    if (len > max_chars) {
        body += (len - max_chars);
        while (*body && (((unsigned char)*body & 0xC0) == 0x80)) body++;
        char *nl = strchr(body, '\n');
        if (nl && nl[1]) body = nl + 1;
    }

    GString *payload = g_string_new("Вивід терміналу / Terminal output:\n```bash\n");
    g_string_append(payload, body);
    g_string_append(payload, "\n```\n");

    GtkClipboard *clip = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    if (clip) {
        gtk_clipboard_set_text(clip, payload->str, (gint)payload->len);
    }

    if (st->layout == LAYOUT_FULL_TERM) {
        st->layout = st->last_split;
        apply_layout(st);
    }
    st->focus_left = true;
    focus_active_pane(st);

    char *escaped = json_escape_str(payload->str);
    GString *js = g_string_new(
        "(function(txt){"
        "var el=document.querySelector('rich-textarea [contenteditable=\"true\"],div.ql-editor[contenteditable=\"true\"],[role=\"textbox\"]:not(.ql-clipboard),textarea,[contenteditable=\"true\"]:not(.ql-clipboard)');"
        "if(!el)return false;"
        "el.focus();"
        "if(el.tagName==='TEXTAREA'||el.tagName==='INPUT'){"
        "var cur=el.value||'';"
        "el.value=cur?(cur+'\\n'+txt):txt;"
        "el.dispatchEvent(new Event('input',{bubbles:true}));"
        "return true;"
        "}"
        "var ex=(el.innerText||'').trim();"
        "var add=ex?('\\n'+txt):txt;"
        "var sel=window.getSelection();"
        "if(sel){var r=document.createRange();r.selectNodeContents(el);r.collapse(false);sel.removeAllRanges();sel.addRange(r);}"
        "var ok=false;"
        "try{ok=document.execCommand&&document.execCommand('insertText',false,add);}catch(e){ok=false;}"
        "if(!ok){el.textContent=(el.textContent||'')+add;el.dispatchEvent(new InputEvent('input',{bubbles:true,data:add,inputType:'insertText'}));}"
        "el.scrollTop=el.scrollHeight;"
        "return true;"
        "})("
    );
    g_string_append(js, escaped);
    g_string_append(js, ");");

    webkit_web_view_evaluate_javascript(
        st->webview, js->str, (gssize)js->len, NULL, NULL, NULL, on_grab_js_done, st
    );

    g_free(escaped);
    g_string_free(js, TRUE);
    g_string_free(payload, TRUE);
    g_free(raw);
}

static void show_help_dialog(app_state_t *st) {
    GtkWidget *dlg = gtk_dialog_new_with_buttons(
        "Довідка / Hotkeys — N210",
        GTK_WINDOW(st->win),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Закрити / Close (Esc)", GTK_RESPONSE_CLOSE,
        NULL
    );
    gtk_style_context_add_class(gtk_widget_get_style_context(dlg), "n210-dlg");
    gtk_window_set_resizable(GTK_WINDOW(dlg), FALSE);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);

    GtkWidget *lbl = gtk_label_new(NULL);
    gtk_label_set_markup(
        GTK_LABEL(lbl),
        "<span size='large' weight='bold' foreground='#00e5b0'>Гарячі клавіші / Keyboard Shortcuts</span>\n\n"
        "<tt><b>F12</b></tt>            Перемкнути фокус <b>Джеміні ⇄ Термінал</b> / Switch Pane\n"
        "<tt><b>F3</b></tt>             Перенести вивід терміналу в поле Джеміні / Term → Gemini\n"
        "<tt><b>F11</b></tt>            Змінити макет (50/50 · 62/38 · 75/25 · 35/65 · ШІ · Терм)\n"
        "<tt><b>Ctrl+C</b></tt>         Копіювати (у Джеміні й терміналі з виділенням; без виділення — зупинити команду <tt>^C</tt>)\n"
        "<tt><b>Ctrl+V</b></tt>         Вставити з буфера (і в Джеміні, і в терміналі! Також <tt>Ctrl+Shift+C/V</tt>)\n"
        "<tt><b>Ctrl + / - / 0</b></tt> Масштаб сторінки Джеміні / Zoom\n"
        "<tt><b>F1</b></tt>             Ця довідка / This help\n\n"
        "<span foreground='#8b949e'>Працює однаково в українській і англійській розкладці!</span>"
    );
    gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_box_pack_start(GTK_BOX(content), lbl, TRUE, TRUE, 0);
    gtk_widget_show_all(dlg);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    focus_active_pane(st);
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

static void on_btn_toggle_clicked(GtkWidget *w, gpointer data) {
    (void)w;
    toggle_active_pane((app_state_t *)data);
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

static void on_btn_grab_clicked(GtkWidget *w, gpointer data) {
    (void)w;
    grab_terminal_to_gemini((app_state_t *)data);
}

static void on_btn_help_clicked(GtkWidget *w, gpointer data) {
    (void)w;
    show_help_dialog((app_state_t *)data);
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

static void on_vte_menu_copy(GtkMenuItem *mi, gpointer data) {
    (void)mi;
    app_state_t *st = (app_state_t *)data;
    vte_terminal_copy_clipboard_format(st->vte, VTE_FORMAT_TEXT);
    flash_status(st, "<span foreground='#00e5b0'>✓Коп</span>");
}

static void on_vte_menu_paste(GtkMenuItem *mi, gpointer data) {
    (void)mi;
    app_state_t *st = (app_state_t *)data;
    vte_terminal_paste_clipboard(st->vte);
    flash_status(st, "<span foreground='#5cc8ff'>✓Вст</span>");
}

static void on_vte_menu_grab(GtkMenuItem *mi, gpointer data) {
    (void)mi;
    grab_terminal_to_gemini((app_state_t *)data);
}

static void on_vte_menu_clear(GtkMenuItem *mi, gpointer data) {
    (void)mi;
    app_state_t *st = (app_state_t *)data;
    vte_terminal_reset(st->vte, TRUE, TRUE);
}

static gboolean on_vte_button_press(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w;
    app_state_t *st = (app_state_t *)data;
    ensure_vte_spawned(st);
    if (st->focus_left) {
        st->focus_left = false;
        update_header_styles(st);
    }
    if (ev->type == GDK_BUTTON_PRESS && ev->button == 3) {
        GtkWidget *menu = gtk_menu_new();
        GtkWidget *m_copy = gtk_menu_item_new_with_label("Копіювати / Copy (Ctrl+C)");
        GtkWidget *m_paste = gtk_menu_item_new_with_label("Вставити / Paste (Ctrl+V)");
        GtkWidget *m_grab = gtk_menu_item_new_with_label("Вивід → у Джеміні / Send to AI (F3)");
        GtkWidget *m_clear = gtk_menu_item_new_with_label("Очистити термінал / Clear");
        gtk_widget_set_sensitive(m_copy, vte_terminal_get_has_selection(st->vte));
        g_signal_connect(m_copy, "activate", G_CALLBACK(on_vte_menu_copy), st);
        g_signal_connect(m_paste, "activate", G_CALLBACK(on_vte_menu_paste), st);
        g_signal_connect(m_grab, "activate", G_CALLBACK(on_vte_menu_grab), st);
        g_signal_connect(m_clear, "activate", G_CALLBACK(on_vte_menu_clear), st);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), m_copy);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), m_paste);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), m_grab);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), m_clear);
        gtk_widget_show_all(menu);
        gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)ev);
        return TRUE;
    }
    return FALSE;
}

static void on_webview_load_changed(WebKitWebView *wv, WebKitLoadEvent ev, gpointer data) {
    app_state_t *st = (app_state_t *)data;
    if (g_bench) {
        if (ev == WEBKIT_LOAD_STARTED) {
            fprintf(stderr, "[N210_BENCH] T_load_started=%.2fms web_procs=%d\n",
                    bench_ms(), count_webkit_web_processes());
        } else if (ev == WEBKIT_LOAD_COMMITTED) {
            fprintf(stderr, "[N210_BENCH] T_load_committed=%.2fms web_procs=%d\n",
                    bench_ms(), count_webkit_web_processes());
        } else if (ev == WEBKIT_LOAD_FINISHED) {
            fprintf(stderr, "[N210_BENCH] T_load_finished=%.2fms web_procs=%d\n",
                    bench_ms(), count_webkit_web_processes());
        }
    }
    if (!st->lazy_vte && ev == WEBKIT_LOAD_COMMITTED) {
        ensure_vte_spawned(st);
    } else if (st->lazy_vte && ev == WEBKIT_LOAD_FINISHED) {
        ensure_vte_spawned(st);
    }
    if (st->status_lbl && !st->status_timer_id) {
        if (ev == WEBKIT_LOAD_STARTED || ev == WEBKIT_LOAD_COMMITTED) {
            gtk_label_set_markup(GTK_LABEL(st->status_lbl), "<span foreground='#f2cc60'>⏳ Завант...</span>");
        } else if (ev == WEBKIT_LOAD_FINISHED) {
            gtk_label_set_markup(GTK_LABEL(st->status_lbl), "<span foreground='#00e5b0'>●</span>");
        }
    }
    if (ev == WEBKIT_LOAD_FINISHED && st->focus_left) {
        focus_active_pane(st);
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
    flash_status(st, "<span foreground='#f85149'>●</span>");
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

static void ensure_vte_spawned(app_state_t *st) {
    if (!st || st->vte_spawned || !st->vte) return;
    st->vte_spawned = true;
    if (st->vte_defer_timer_id) {
        g_source_remove(st->vte_defer_timer_id);
        st->vte_defer_timer_id = 0;
    }
    const char *vte_argv[] = { st->user_shell, "-i", NULL };
    vte_terminal_spawn_async(
        st->vte,
        VTE_PTY_DEFAULT,
        NULL,
        (char **)vte_argv,
        NULL,
        G_SPAWN_DEFAULT,
        NULL, NULL, NULL,
        -1, NULL,
        on_vte_spawn_cb, st
    );
}

static gboolean on_deferred_vte_timeout(gpointer data) {
    app_state_t *st = (app_state_t *)data;
    st->vte_defer_timer_id = 0;
    ensure_vte_spawned(st);
    return G_SOURCE_REMOVE;
}

static bool match_key_c(const GdkEventKey *ev) {
    return ev->keyval == GDK_KEY_c || ev->keyval == GDK_KEY_C ||
           ev->keyval == GDK_KEY_Cyrillic_es || ev->keyval == GDK_KEY_Cyrillic_ES ||
           ev->hardware_keycode == 54;
}

static bool match_key_v(const GdkEventKey *ev) {
    return ev->keyval == GDK_KEY_v || ev->keyval == GDK_KEY_V ||
           ev->keyval == GDK_KEY_Cyrillic_em || ev->keyval == GDK_KEY_Cyrillic_EM ||
           ev->hardware_keycode == 55;
}

static bool match_key_x(const GdkEventKey *ev) {
    return ev->keyval == GDK_KEY_x || ev->keyval == GDK_KEY_X ||
           ev->keyval == GDK_KEY_Cyrillic_che || ev->keyval == GDK_KEY_Cyrillic_CHE ||
           ev->hardware_keycode == 53;
}

static bool match_key_a(const GdkEventKey *ev) {
    return ev->keyval == GDK_KEY_a || ev->keyval == GDK_KEY_A ||
           ev->keyval == GDK_KEY_Cyrillic_ef || ev->keyval == GDK_KEY_Cyrillic_EF ||
           ev->hardware_keycode == 38;
}

static gboolean on_window_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    app_state_t *st = (app_state_t *)data;

    if (ev->keyval == GDK_KEY_F1) {
        show_help_dialog(st);
        return TRUE;
    }

    if (ev->keyval == GDK_KEY_F3) {
        grab_terminal_to_gemini(st);
        return TRUE;
    }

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
        toggle_active_pane(st);
        return TRUE;
    }

    /* Layout-agnostic clipboard & editing shortcuts (English + Ukrainian layouts) */
    if ((ev->state & GDK_CONTROL_MASK) && !(ev->state & GDK_MOD1_MASK)) {
        bool shift = (ev->state & GDK_SHIFT_MASK) != 0;

        if (st->focus_left) {
            if (match_key_c(ev)) {
                webkit_web_view_execute_editing_command(st->webview, WEBKIT_EDITING_COMMAND_COPY);
                flash_status(st, "<span foreground='#00e5b0'>✓Коп</span>");
                return TRUE;
            }
            if (match_key_v(ev)) {
                webkit_web_view_execute_editing_command(st->webview, WEBKIT_EDITING_COMMAND_PASTE);
                flash_status(st, "<span foreground='#5cc8ff'>✓Вст</span>");
                return TRUE;
            }
            if (!shift && match_key_x(ev)) {
                webkit_web_view_execute_editing_command(st->webview, WEBKIT_EDITING_COMMAND_CUT);
                return TRUE;
            }
            if (!shift && match_key_a(ev)) {
                webkit_web_view_execute_editing_command(st->webview, WEBKIT_EDITING_COMMAND_SELECT_ALL);
                return TRUE;
            }
            if (!shift) {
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
        } else {
            if (match_key_c(ev)) {
                if (shift || vte_terminal_get_has_selection(st->vte)) {
                    vte_terminal_copy_clipboard_format(st->vte, VTE_FORMAT_TEXT);
                    if (!shift) vte_terminal_unselect_all(st->vte);
                    flash_status(st, "<span foreground='#00e5b0'>✓Коп</span>");
                    return TRUE;
                }
                /* No selection: send SIGINT even on Ukrainian layout */
                vte_terminal_feed_child(st->vte, "\x03", 1);
                return TRUE;
            }
            if (match_key_v(ev)) {
                vte_terminal_paste_clipboard(st->vte);
                flash_status(st, "<span foreground='#5cc8ff'>✓Вст</span>");
                return TRUE;
            }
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
    clock_gettime(CLOCK_MONOTONIC, &g_t0);
    g_bench = env_flag("N210_BENCH", false);
    if (g_bench) {
        fprintf(stderr, "[N210_BENCH] T_main_enter=0.00ms\n");
    }

    app_state_t st;
    memset(&st, 0, sizeof(st));
    st.layout = LAYOUT_50_50;
    st.last_split = LAYOUT_50_50;
    st.focus_left = true;
    st.lazy_vte = env_flag("N210_LAZY_VTE", true);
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
    setenv("GDK_BACKEND", "x11", 0);
    setenv("GIO_USE_VFS", "local", 0);
    setenv("GSETTINGS_BACKEND", "memory", 0);
    setenv("WEBKIT_SKIA_CPU_PAINTING_THREADS", "1", 0);
    setenv("JSC_useFTLJIT", "false", 0);
    setenv("JSC_useConcurrentJIT", "false", 0);
    setenv("JSC_useConcurrentGC", "false", 0);
    setenv("WEBKIT_DISABLE_COMPOSITING_MODE", "1", 0);
    setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
    setenv("MALLOC_ARENA_MAX", "2", 0);
    setenv("NO_AT_BRIDGE", "1", 0);
    setenv("GTK_A11Y", "none", 0);
    setenv("G_ENABLE_DIAGNOSTIC", "0", 0);

    gtk_init(&argc, &argv);
    if (g_bench) {
        fprintf(stderr, "[N210_BENCH] T_gtk_init=%.2fms\n", bench_ms());
    }

    bool opt_no_coop = env_flag("N210_NO_COOP", true);
    bool opt_filter_fix = env_flag("N210_FILTER_FIX", true);
    bool opt_wk_safe = env_flag("N210_WK_FEATURES_SAFE", true);
    bool opt_fast_v4 = env_flag("N210_FAST_V4", true);
    bool opt_block_sparkle = env_flag("N210_BLOCK_SPARKLE", opt_fast_v4);
    bool opt_block_bscframe = env_flag("N210_BLOCK_BSCFRAME", opt_fast_v4);

    /* Force dark theme so Gemini loads cleanly in dark mode matching VTE */
    GtkSettings *gtk_st = gtk_settings_get_default();
    if (gtk_st) {
        g_object_set(gtk_st, "gtk-application-prefer-dark-theme", TRUE, NULL);
    }

    /* Pre-initialize WebKit & start loading Gemini IMMEDIATELY before building GTK UI & VTE */
    char data_sub[PATH_MAX], cache_sub[PATH_MAX], filters_sub[PATH_MAX], cookie_file[PATH_MAX];
    snprintf(data_sub, sizeof(data_sub), "%s/data", st.data_dir);
    snprintf(cache_sub, sizeof(cache_sub), "%s/cache", st.data_dir);
    snprintf(filters_sub, sizeof(filters_sub), "%s/filters", st.data_dir);
    snprintf(cookie_file, sizeof(cookie_file), "%s/cookies.sqlite", st.data_dir);
    mkdir_p(data_sub);
    mkdir_p(cache_sub);
    mkdir_p(filters_sub);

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

    if (g_bench) {
        g_signal_connect(ucm, "script-message-received::n210bench",
                         G_CALLBACK(on_bench_script_message), &st);
        webkit_user_content_manager_register_script_message_handler(ucm, "n210bench");
        WebKitUserScript *bscript = webkit_user_script_new(
            g_bench_user_js,
            WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
            NULL,
            NULL
        );
        webkit_user_content_manager_add_script(ucm, bscript);
        webkit_user_script_unref(bscript);
    }

    WebKitUserContentFilterStore *fstore = webkit_user_content_filter_store_new(filters_sub);
    filter_ctx_t *fctx = g_new0(filter_ctx_t, 1);
    fctx->store = fstore;
    fctx->ucm = g_object_ref(ucm);
    fctx->filter_json = build_fast_filter_json(
        opt_fast_v4, opt_block_sparkle, opt_block_bscframe, fctx->filter_id, sizeof(fctx->filter_id)
    );
    if (opt_filter_fix) {
        webkit_user_content_filter_store_load(fstore, fctx->filter_id, NULL, on_filter_loaded, fctx);
    }

    /* Keep WebKitWebProcess within 2 GiB Atom N450 RAM budget */
    WebKitMemoryPressureSettings *mps = webkit_memory_pressure_settings_new();
    webkit_memory_pressure_settings_set_memory_limit(mps, 384);
    webkit_memory_pressure_settings_set_kill_threshold(mps, 0.98);
    webkit_memory_pressure_settings_set_strict_threshold(mps, 0.78);
    webkit_memory_pressure_settings_set_conservative_threshold(mps, 0.55);
    webkit_website_data_manager_set_memory_pressure_settings(mps);
    webkit_memory_pressure_settings_free(mps);

    WebKitWebsiteDataManager *wdm = webkit_website_data_manager_new(
        "base-data-directory", data_sub,
        "base-cache-directory", cache_sub,
        NULL
    );
    /* Disable ITP so cross-site Google auth & clients6.google.com Gemini streams never stall */
    webkit_website_data_manager_set_itp_enabled(wdm, FALSE);
    webkit_website_data_manager_set_persistent_credential_storage_enabled(wdm, TRUE);

    WebKitWebContext *wctx = webkit_web_context_new_with_website_data_manager(wdm);
    webkit_web_context_set_cache_model(wctx, WEBKIT_CACHE_MODEL_WEB_BROWSER);
    webkit_web_context_set_spell_checking_enabled(wctx, FALSE);

    const char *langs[] = { "uk-UA", "uk", "en-US", "en", NULL };
    webkit_web_context_set_preferred_languages(wctx, langs);

    /* Pre-warm DNS for core Gemini & Google Sign-In endpoints */
    webkit_web_context_prefetch_dns(wctx, "gemini.google.com");
    webkit_web_context_prefetch_dns(wctx, "www.gstatic.com");
    webkit_web_context_prefetch_dns(wctx, "gemini.gstatic.com");
    webkit_web_context_prefetch_dns(wctx, "fonts.gstatic.com");
    webkit_web_context_prefetch_dns(wctx, "waa-pa.clients6.google.com");
    webkit_web_context_prefetch_dns(wctx, "geminiweb-pa.clients6.google.com");
    webkit_web_context_prefetch_dns(wctx, "accounts.google.com");

    WebKitCookieManager *cm = webkit_website_data_manager_get_cookie_manager(wdm);
    if (cm) {
        webkit_cookie_manager_set_accept_policy(cm, WEBKIT_COOKIE_POLICY_ACCEPT_ALWAYS);
        webkit_cookie_manager_set_persistent_storage(
            cm, cookie_file, WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE
        );
    }

    if (!opt_filter_fix) {
        webkit_user_content_filter_store_load(fstore, fctx->filter_id, NULL, on_filter_loaded, fctx);
    }

    WebKitSettings *wset = webkit_settings_new();
    webkit_settings_set_hardware_acceleration_policy(wset, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
    webkit_settings_set_enable_smooth_scrolling(wset, FALSE);
    webkit_settings_set_enable_webgl(wset, FALSE);
    webkit_settings_set_enable_media(wset, FALSE);
    webkit_settings_set_enable_mediasource(wset, FALSE);
    webkit_settings_set_enable_webaudio(wset, FALSE);
    webkit_settings_set_enable_webrtc(wset, FALSE);
    webkit_settings_set_enable_encrypted_media(wset, FALSE);
    webkit_settings_set_enable_2d_canvas_acceleration(wset, FALSE);
    webkit_settings_set_enable_media_stream(wset, FALSE);
    webkit_settings_set_enable_media_capabilities(wset, FALSE);
    webkit_settings_set_enable_back_forward_navigation_gestures(wset, FALSE);
    webkit_settings_set_enable_tabs_to_links(wset, FALSE);
    webkit_settings_set_enable_resizable_text_areas(wset, FALSE);
    webkit_settings_set_enable_developer_extras(wset, FALSE);
    webkit_settings_set_enable_page_cache(wset, FALSE);
    webkit_settings_set_enable_html5_local_storage(wset, TRUE);
    webkit_settings_set_enable_html5_database(wset, TRUE);
    webkit_settings_set_javascript_can_access_clipboard(wset, TRUE);
    webkit_settings_set_media_playback_requires_user_gesture(wset, TRUE);
    webkit_settings_set_javascript_can_open_windows_automatically(wset, FALSE);
    webkit_settings_set_user_agent(
        wset, "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.0 Safari/605.1.15"
    );
    disable_heavy_webkit_features(wset, opt_no_coop, opt_wk_safe);

    st.webview = WEBKIT_WEB_VIEW(g_object_new(
        WEBKIT_TYPE_WEB_VIEW,
        "web-context", wctx,
        "user-content-manager", ucm,
        "settings", wset,
        NULL
    ));
    GdkRGBA wv_bg = { 0.047, 0.055, 0.071, 1.0 };
    webkit_web_view_set_background_color(st.webview, &wv_bg);
    webkit_web_view_set_zoom_level(st.webview, st.zoom_level);

    g_signal_connect(st.webview, "button-press-event", G_CALLBACK(on_webview_button_press), &st);
    g_signal_connect(st.webview, "load-changed", G_CALLBACK(on_webview_load_changed), &st);
    g_signal_connect(st.webview, "load-failed", G_CALLBACK(on_webview_load_failed), &st);
    g_signal_connect(st.webview, "create", G_CALLBACK(on_webview_create), &st);

    if (opt_filter_fix && !g_filter_done) {
        gboolean timed_out = FALSE;
        guint wait_tid = g_timeout_add(500, on_filter_wait_timeout, &timed_out);
        while (!g_filter_done && !timed_out) {
            g_main_context_iteration(NULL, TRUE);
        }
        if (!timed_out) {
            g_source_remove(wait_tid);
        }
    }

    if (g_bench) {
        fprintf(stderr, "[N210_BENCH] T_load_uri=%.2fms filter_done=%d\n",
                bench_ms(), g_filter_done ? 1 : 0);
    }

    /* Kick off WebKit process spawn & TLS/HTML fetch while GTK UI & VTE build */
    webkit_web_view_load_uri(st.webview, st.home_url);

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
    const char *icon_paths[] = {
        "/usr/share/pixmaps/n210-gemini.png",
        "/usr/local/share/pixmaps/n210-gemini.png",
        "/usr/share/n210-gemini/n210-gemini.png",
        "/usr/local/share/n210-gemini/n210-gemini.png",
        "packaging/n210-gemini.png",
        NULL
    };
    bool icon_loaded = false;
    for (int i = 0; icon_paths[i]; i++) {
        if (access(icon_paths[i], R_OK) == 0 &&
            gtk_window_set_icon_from_file(GTK_WINDOW(st.win), icon_paths[i], NULL)) {
            icon_loaded = true;
            break;
        }
    }
    if (!icon_loaded) {
        gtk_window_set_default_icon_name("n210-gemini");
    }
    gtk_window_set_default_size(GTK_WINDOW(st.win), st.req_w, st.req_h);
    gtk_window_move(GTK_WINDOW(st.win), 0, 0);
    gtk_window_maximize(GTK_WINDOW(st.win));

    g_signal_connect(st.win, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(st.win, "key-press-event", G_CALLBACK(on_window_key_press), &st);
    g_signal_connect(st.win, "configure-event", G_CALLBACK(on_paned_resize_event), &st);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(st.win), vbox);

    /* Top unified 2-row header bar: Row 1 centers [Джеміні / AI] [F12 ⇄] [Термінал / Term] */
    st.header_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(st.header_box), "n210-hdr");
    gtk_box_pack_start(GTK_BOX(vbox), st.header_box, FALSE, FALSE, 0);

    st.btn_grab = gtk_button_new_with_label("F3 Терм→ШІ / Grab");
    gtk_widget_set_tooltip_text(st.btn_grab, "F3: Перенести вивід терміналу в поле Джеміні / Send output to Gemini");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_grab), "n210-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_grab), "n210-btn-grab");
    gtk_widget_set_can_focus(st.btn_grab, FALSE);
    g_signal_connect(st.btn_grab, "clicked", G_CALLBACK(on_btn_grab_clicked), &st);
    gtk_box_pack_start(GTK_BOX(st.header_box), st.btn_grab, FALSE, FALSE, 0);

    st.status_lbl = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(st.status_lbl), "<span foreground='#f2cc60'>⏳ Завант...</span>");
    gtk_label_set_xalign(GTK_LABEL(st.status_lbl), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(st.status_lbl), "n210-status");
    gtk_box_pack_start(GTK_BOX(st.header_box), st.status_lbl, FALSE, FALSE, 2);

    /* Centered primary pane switcher buttons */
    st.header_center = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_set_center_widget(GTK_BOX(st.header_box), st.header_center);

    st.btn_gem = gtk_button_new_with_label("Джеміні / AI");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_gem), "n210-btn");
    gtk_widget_set_can_focus(st.btn_gem, FALSE);
    g_signal_connect(st.btn_gem, "clicked", G_CALLBACK(on_btn_gem_clicked), &st);
    gtk_box_pack_start(GTK_BOX(st.header_center), st.btn_gem, FALSE, FALSE, 0);

    st.btn_toggle = gtk_button_new_with_label("F12 ⇄");
    gtk_widget_set_tooltip_text(st.btn_toggle, "F12: Перемкнути фокус Джеміні ⇄ Термінал / Switch Pane");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_toggle), "n210-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_toggle), "n210-btn-toggle");
    gtk_widget_set_can_focus(st.btn_toggle, FALSE);
    g_signal_connect(st.btn_toggle, "clicked", G_CALLBACK(on_btn_toggle_clicked), &st);
    gtk_box_pack_start(GTK_BOX(st.header_center), st.btn_toggle, FALSE, FALSE, 0);

    st.btn_term = gtk_button_new_with_label("Термінал / Term");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_term), "n210-btn");
    gtk_widget_set_can_focus(st.btn_term, FALSE);
    g_signal_connect(st.btn_term, "clicked", G_CALLBACK(on_btn_term_clicked), &st);
    gtk_box_pack_start(GTK_BOX(st.header_center), st.btn_term, FALSE, FALSE, 0);

    /* Right navigation & exit controls */
    st.btn_close = gtk_button_new_with_label("Закр / X");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_close), "n210-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_close), "n210-btn-close");
    gtk_widget_set_can_focus(st.btn_close, FALSE);
    g_signal_connect(st.btn_close, "clicked", G_CALLBACK(on_btn_close_clicked), &st);
    gtk_box_pack_end(GTK_BOX(st.header_box), st.btn_close, FALSE, FALSE, 0);

    st.btn_reload = gtk_button_new_with_label("Онов / Reload");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_reload), "n210-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_reload), "n210-btn-nav");
    gtk_widget_set_can_focus(st.btn_reload, FALSE);
    g_signal_connect(st.btn_reload, "clicked", G_CALLBACK(on_btn_reload_clicked), &st);
    gtk_box_pack_end(GTK_BOX(st.header_box), st.btn_reload, FALSE, FALSE, 0);

    st.btn_back = gtk_button_new_with_label("←");
    gtk_widget_set_tooltip_text(st.btn_back, "Назад / Back");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_back), "n210-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_back), "n210-btn-nav");
    gtk_widget_set_can_focus(st.btn_back, FALSE);
    g_signal_connect(st.btn_back, "clicked", G_CALLBACK(on_btn_back_clicked), &st);
    gtk_box_pack_end(GTK_BOX(st.header_box), st.btn_back, FALSE, FALSE, 0);

    st.btn_help = gtk_button_new_with_label("F1 Дов / ?");
    gtk_widget_set_tooltip_text(st.btn_help, "F1: Усі гарячі клавіші / Shortcuts Help");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_help), "n210-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_help), "n210-btn-nav");
    gtk_widget_set_can_focus(st.btn_help, FALSE);
    g_signal_connect(st.btn_help, "clicked", G_CALLBACK(on_btn_help_clicked), &st);
    gtk_box_pack_end(GTK_BOX(st.header_box), st.btn_help, FALSE, FALSE, 0);

    /* Row 2: Layout presets with spacious gaps */
    st.header_box2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(st.header_box2), "n210-hdr2");
    gtk_box_pack_start(GTK_BOX(vbox), st.header_box2, FALSE, FALSE, 0);

    GtkWidget *lbl_lay = gtk_label_new("Макет (F11) / Split:");
    gtk_widget_set_tooltip_text(lbl_lay, "F11: Змінити макет / Switch Split Layout");
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl_lay), "n210-lbl");
    gtk_box_pack_start(GTK_BOX(st.header_box2), lbl_lay, FALSE, FALSE, 0);

    for (int i = 0; i < LAYOUT_COUNT; i++) {
        st.btn_layouts[i] = gtk_button_new_with_label(g_layout_labels[i]);
        gtk_style_context_add_class(gtk_widget_get_style_context(st.btn_layouts[i]), "n210-btn");
        gtk_widget_set_can_focus(st.btn_layouts[i], FALSE);
        g_signal_connect(st.btn_layouts[i], "clicked", G_CALLBACK(on_btn_layout_clicked), &st);
        gtk_box_pack_start(GTK_BOX(st.header_box2), st.btn_layouts[i], FALSE, FALSE, 0);
    }

    GtkWidget *lbl_hint = gtk_label_new("Ctrl+C / Ctrl+V · F12 ⇄ · F3 ШІ");
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl_hint), "n210-hint");
    gtk_box_pack_end(GTK_BOX(st.header_box2), lbl_hint, FALSE, FALSE, 2);

    /* Main split area: built-in WebKit browser (left) + built-in VTE terminal (right) */
    st.paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(vbox), st.paned, TRUE, TRUE, 0);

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

    while (g_main_context_pending(NULL)) {
        g_main_context_iteration(NULL, FALSE);
    }
    gtk_widget_show_all(st.win);
    apply_layout(&st);

    /* Let WebKit use 100% of single-core Atom N450 + HDD until page finishes (max 4500 ms) */
    if (st.layout == LAYOUT_FULL_TERM) {
        ensure_vte_spawned(&st);
    } else {
        guint defer_ms = st.lazy_vte ? 4500 : 900;
        st.vte_defer_timer_id = g_timeout_add(defer_ms, on_deferred_vte_timeout, &st);
    }

    focus_active_pane(&st);

    gtk_main();

    if (st.vte_defer_timer_id) {
        g_source_remove(st.vte_defer_timer_id);
        st.vte_defer_timer_id = 0;
    }

    g_object_unref(wset);
    g_object_unref(ucm);
    g_object_unref(wctx);
    g_object_unref(wdm);
    return 0;
}

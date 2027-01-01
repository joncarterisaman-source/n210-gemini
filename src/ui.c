#include "ui.h"

#include <ctype.h>
#include <errno.h>
#include <ncursesw/ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#define UI_FRAME_COALESCE_MS 40

#define N210_KEY_ALT_UP    (KEY_MAX + 10)
#define N210_KEY_ALT_DOWN  (KEY_MAX + 11)
#define N210_KEY_ALT_ENTER (KEY_MAX + 12)

enum {
    CP_HEADER = 1,
    CP_DOT_IDLE,
    CP_DOT_WORK,
    CP_DOT_ERR,
    CP_MODEL,
    CP_USER_BAR,
    CP_TEXT,
    CP_THOUGHT,
    CP_CODE_HDR,
    CP_CODE_BODY,
    CP_HINT,
    CP_DIVIDER,
    CP_OVERLAY,
    CP_ERROR
};

typedef enum {
    OVERLAY_NONE = 0,
    OVERLAY_HELP,
    OVERLAY_KEY
} ui_overlay_t;

struct ui_ctx {
    n210_config_t *cfg;
    chat_store_t *store;
    gemini_client_t *client;
    bridge_t *bridge;

    WINDOW *win_hdr;
    WINDOW *win_chat;
    WINDOW *win_in;
    WINDOW *win_modal;

    int term_rows;
    int term_cols;
    int chat_rows;
    int in_rows; /* 2..4 text rows + 1 divider row */

    ui_status_t status;
    char flash_msg[256];
    int64_t flash_expire_ms;

    /* Transcript scrolling: 0 = pinned to bottom */
    size_t scroll_from_bottom;
    size_t last_total_lines;
    bool auto_scroll;
    chat_msg_t *active_asst_msg;

    /* UTF-8 input buffer */
    char *in_buf;
    size_t in_len;
    size_t in_cap;
    size_t cursor_byte;

    /* Attached /grab context for next prompt */
    char *grab_ctx;
    size_t grab_len;

    /* Inline /run confirmation state */
    bool run_confirm;
    char *run_preview;
    int run_block_id;

    /* Overlays */
    ui_overlay_t overlay;
    char key_input[512];
    size_t key_len;
    char key_err[192];

    /* 40ms frame coalescing */
    bool dirty;
    int64_t last_render_ms;
    bool curses_active;
    bool has_colors;
};

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void init_palette(ui_ctx_t *ui) {
    if (!has_colors()) {
        ui->has_colors = false;
        return;
    }
    start_color();
    use_default_colors();
    ui->has_colors = true;

    if (COLORS >= 256) {
        /* Tuned for Samsung N210 TN-LCD: crisp high-contrast pairs */
        init_pair(CP_HEADER,    255, 236);
        init_pair(CP_DOT_IDLE,   78, 236);
        init_pair(CP_DOT_WORK,  220, 236);
        init_pair(CP_DOT_ERR,   203, 236);
        init_pair(CP_MODEL,      81, 236);
        init_pair(CP_USER_BAR,   81, -1);
        init_pair(CP_TEXT,      252, -1);
        init_pair(CP_THOUGHT,   245, -1);
        init_pair(CP_CODE_HDR,  117, -1);
        init_pair(CP_CODE_BODY, 159, -1);
        init_pair(CP_HINT,      246, -1);
        init_pair(CP_DIVIDER,   240, -1);
        init_pair(CP_OVERLAY,   255, 235);
        init_pair(CP_ERROR,     203, -1);
    } else {
        /* 16-color fallback */
        init_pair(CP_HEADER,    COLOR_WHITE,  COLOR_BLACK);
        init_pair(CP_DOT_IDLE,  COLOR_GREEN,  COLOR_BLACK);
        init_pair(CP_DOT_WORK,  COLOR_YELLOW, COLOR_BLACK);
        init_pair(CP_DOT_ERR,   COLOR_RED,    COLOR_BLACK);
        init_pair(CP_MODEL,     COLOR_CYAN,   COLOR_BLACK);
        init_pair(CP_USER_BAR,  COLOR_CYAN,   -1);
        init_pair(CP_TEXT,      COLOR_WHITE,  -1);
        init_pair(CP_THOUGHT,   COLOR_YELLOW, -1);
        init_pair(CP_CODE_HDR,  COLOR_CYAN,   -1);
        init_pair(CP_CODE_BODY, COLOR_GREEN,  -1);
        init_pair(CP_HINT,      COLOR_WHITE,  -1);
        init_pair(CP_DIVIDER,   COLOR_CYAN,   -1);
        init_pair(CP_OVERLAY,   COLOR_WHITE,  COLOR_BLUE);
        init_pair(CP_ERROR,     COLOR_RED,    -1);
    }
}

static size_t utf8_prev_char(const char *s, size_t pos) {
    if (pos == 0) return 0;
    size_t p = pos - 1;
    while (p > 0 && ((unsigned char)s[p] & 0xC0) == 0x80) {
        p--;
    }
    return p;
}

static size_t utf8_next_char(const char *s, size_t len, size_t pos) {
    if (pos >= len) return len;
    size_t p = pos + 1;
    while (p < len && ((unsigned char)s[p] & 0xC0) == 0x80) {
        p++;
    }
    return p;
}

static int wchar_display_width(uint32_t cp) {
    if (cp == '\t') return 4;
    if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F)) return 0;
    int w = wcwidth((wchar_t)cp);
    return (w < 0) ? 0 : w;
}

static size_t decode_utf8_at(const char *s, size_t len, uint32_t *cp) {
    if (len == 0) return 0;
    const unsigned char *p = (const unsigned char *)s;
    unsigned char b0 = p[0];
    if (b0 < 0x80) {
        *cp = b0;
        return 1;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF && len >= 2 && (p[1] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
        return 2;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF && len >= 3 &&
        (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        uint32_t v = ((uint32_t)(b0 & 0x0F) << 12) |
                     ((uint32_t)(p[1] & 0x3F) << 6) | (uint32_t)(p[2] & 0x3F);
        if (v >= 0x800 && !(v >= 0xD800 && v <= 0xDFFF)) {
            *cp = v;
            return 3;
        }
    }
    if (b0 >= 0xF0 && b0 <= 0xF4 && len >= 4 &&
        (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
        (p[3] & 0xC0) == 0x80) {
        uint32_t v = ((uint32_t)(b0 & 0x07) << 18) |
                     ((uint32_t)(p[1] & 0x3F) << 12) |
                     ((uint32_t)(p[2] & 0x3F) << 6) | (uint32_t)(p[3] & 0x3F);
        if (v >= 0x10000 && v <= 0x10FFFF) {
            *cp = v;
            return 4;
        }
    }
    *cp = 0xFFFD;
    return 1;
}

static int ui_utf8_cols(const char *s, size_t len) {
    if (!s) return 0;
    if (len == (size_t)-1) len = strlen(s);
    int cols = 0;
    size_t pos = 0;
    while (pos < len) {
        uint32_t cp = 0;
        size_t cl = decode_utf8_at(s + pos, len - pos, &cp);
        if (cl == 0) break;
        cols += wchar_display_width(cp);
        pos += cl;
    }
    return cols;
}

static int ui_add_utf8_cols(WINDOW *w, const char *s, size_t len, int max_cols) {
    if (!w || !s || max_cols <= 0) return 0;
    if (len == (size_t)-1) len = strlen(s);
    int cols = 0;
    size_t pos = 0;
    while (pos < len) {
        uint32_t cp = 0;
        size_t cl = decode_utf8_at(s + pos, len - pos, &cp);
        if (cl == 0) break;
        if (cp == '\t') {
            int take = max_cols - cols;
            if (take <= 0) break;
            if (take > 4) take = 4;
            waddnstr(w, "    ", take);
            cols += take;
            pos += cl;
            if (cols >= max_cols) break;
            continue;
        }
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F)) {
            pos += cl;
            continue;
        }
        int cw = wchar_display_width(cp);
        if (cols + cw > max_cols) {
            break;
        }
        if (cp == 0xFFFD && !(cl == 3 && (unsigned char)s[pos] == 0xEF &&
                                (unsigned char)s[pos + 1] == 0xBF &&
                                (unsigned char)s[pos + 2] == 0xBD)) {
            waddstr(w, "\xEF\xBF\xBD");
        } else {
            waddnstr(w, s + pos, (int)cl);
        }
        cols += cw;
        pos += cl;
    }
    return cols;
}

static int ui_mvadd_utf8_cols(WINDOW *w, int y, int x, const char *s,
                              size_t len, int max_cols) {
    if (wmove(w, y, x) == ERR) return 0;
    return ui_add_utf8_cols(w, s, len, max_cols);
}

static size_t encode_utf8(uint32_t cp, char out[4]) {
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp <= 0xFFFF) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp <= 0x10FFFF) {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}

static bool input_insert(ui_ctx_t *ui, const char *bytes, size_t n) {
    if (n == 0) return true;
    size_t need = ui->in_len + n + 1;
    if (need > ui->in_cap) {
        size_t nc = ui->in_cap ? ui->in_cap * 2 : 512;
        while (nc < need) nc *= 2;
        char *nb = realloc(ui->in_buf, nc);
        if (!nb) return false;
        ui->in_buf = nb;
        ui->in_cap = nc;
    }
    memmove(ui->in_buf + ui->cursor_byte + n,
            ui->in_buf + ui->cursor_byte,
            ui->in_len - ui->cursor_byte + 1);
    memcpy(ui->in_buf + ui->cursor_byte, bytes, n);
    ui->in_len += n;
    ui->cursor_byte += n;
    return true;
}

static void input_clear(ui_ctx_t *ui) {
    ui->in_len = 0;
    ui->cursor_byte = 0;
    if (ui->in_buf) ui->in_buf[0] = '\0';
}

static void layout_windows(ui_ctx_t *ui) {
    if (!ui->curses_active) return;

    getmaxyx(stdscr, ui->term_rows, ui->term_cols);
    if (ui->term_rows < 8) ui->term_rows = 8;
    if (ui->term_cols < 20) ui->term_cols = 20;

    /* Count visual lines in input box to size 2..4 rows dynamically */
    int text_w = ui->term_cols - 2;
    if (text_w < 8) text_w = 8;
    int vis_lines = 1;
    int col = 0;
    size_t p = 0;
    while (p < ui->in_len) {
        if (ui->in_buf[p] == '\n') {
            vis_lines++;
            col = 0;
            p++;
            continue;
        }
        uint32_t cp = 0;
        size_t cl = decode_utf8_at(ui->in_buf + p, ui->in_len - p, &cp);
        int cw = wchar_display_width(cp);
        if (col + cw > text_w) {
            vis_lines++;
            col = 0;
        }
        col += cw;
        p += cl;
    }
    if (ui->cursor_byte == ui->in_len && col >= text_w) {
        vis_lines++;
    }
    int desired_in_text = vis_lines;
    if (desired_in_text < 2) desired_in_text = 2;
    if (desired_in_text > 4) desired_in_text = 4;

    int new_in_rows = desired_in_text + 1; /* +1 for divider/hint line */
    int new_chat_rows = ui->term_rows - 1 - new_in_rows;
    if (new_chat_rows < 3) {
        new_chat_rows = 3;
        new_in_rows = ui->term_rows - 1 - new_chat_rows;
        if (new_in_rows < 2) new_in_rows = 2;
    }

    ui->in_rows = new_in_rows;
    ui->chat_rows = new_chat_rows;

    if (ui->win_hdr) delwin(ui->win_hdr);
    if (ui->win_chat) delwin(ui->win_chat);
    if (ui->win_in) delwin(ui->win_in);

    ui->win_hdr = newwin(1, ui->term_cols, 0, 0);
    ui->win_chat = newwin(ui->chat_rows, ui->term_cols, 1, 0);
    ui->win_in = newwin(ui->in_rows, ui->term_cols, 1 + ui->chat_rows, 0);

    keypad(ui->win_in, TRUE);
    wtimeout(ui->win_in, -1);
}

ui_ctx_t *ui_create(n210_config_t *cfg, chat_store_t *store,
                    gemini_client_t *client, bridge_t *bridge) {
    ui_ctx_t *ui = calloc(1, sizeof(ui_ctx_t));
    if (!ui) return NULL;
    ui->cfg = cfg;
    ui->store = store;
    ui->client = client;
    ui->bridge = bridge;
    ui->auto_scroll = true;
    ui->in_cap = 512;
    ui->in_buf = calloc(1, ui->in_cap);
    if (!cfg->key_loaded) {
        ui->overlay = OVERLAY_KEY;
    }
    return ui;
}

void ui_destroy(ui_ctx_t *ui) {
    if (!ui) return;
    ui_shutdown_curses(ui);
    n210_memzero(ui->key_input, sizeof(ui->key_input));
    free(ui->in_buf);
    free(ui->grab_ctx);
    free(ui->run_preview);
    free(ui);
}

bool ui_init_curses(ui_ctx_t *ui) {
    if (!initscr()) return false;
    cbreak();
    noecho();
    nonl();
    set_escdelay(25);
    curs_set(1);

    define_key("\033[1;3A", N210_KEY_ALT_UP);
    define_key("\033[1;3B", N210_KEY_ALT_DOWN);
    define_key("\033\033[A", N210_KEY_ALT_UP);
    define_key("\033\033[B", N210_KEY_ALT_DOWN);
    define_key("\033\033OA", N210_KEY_ALT_UP);
    define_key("\033\033OB", N210_KEY_ALT_DOWN);
    define_key("\033\r",    N210_KEY_ALT_ENTER);
    define_key("\033\n",    N210_KEY_ALT_ENTER);

    init_palette(ui);
    ui->curses_active = true;
    layout_windows(ui);
    ui_mark_dirty(ui, true);
    return true;
}

void ui_shutdown_curses(ui_ctx_t *ui) {
    if (!ui || !ui->curses_active) return;
    if (ui->win_modal) { delwin(ui->win_modal); ui->win_modal = NULL; }
    if (ui->win_hdr)   { delwin(ui->win_hdr);   ui->win_hdr = NULL; }
    if (ui->win_chat)  { delwin(ui->win_chat);  ui->win_chat = NULL; }
    if (ui->win_in)    { delwin(ui->win_in);    ui->win_in = NULL; }
    endwin();
    ui->curses_active = false;
}

void ui_handle_resize(ui_ctx_t *ui) {
    if (!ui || !ui->curses_active) return;
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 &&
        ws.ws_row > 0 && ws.ws_col > 0) {
        resizeterm(ws.ws_row, ws.ws_col);
    } else {
        resize_term(0, 0);
    }
    clearok(curscr, TRUE);
    layout_windows(ui);
    ui_mark_dirty(ui, true);
}

void ui_set_status(ui_ctx_t *ui, ui_status_t st, const char *flash_msg) {
    if (!ui) return;
    ui->status = st;
    if (flash_msg && *flash_msg) {
        snprintf(ui->flash_msg, sizeof(ui->flash_msg), "%s", flash_msg);
        ui->flash_expire_ms = now_ms() + 6000;
    } else if (flash_msg) {
        ui->flash_msg[0] = '\0';
        ui->flash_expire_ms = 0;
    }
    ui_mark_dirty(ui, true);
}

void ui_mark_dirty(ui_ctx_t *ui, bool immediate) {
    if (!ui) return;
    ui->dirty = true;
    if (immediate) {
        ui_maybe_render(ui, true);
    }
}

/* ---------------- Rendering ---------------- */

static void format_tokens(int64_t tok, char *out, size_t cap) {
    if (tok <= 0) {
        snprintf(out, cap, "0 tok");
    } else if (tok < 1000) {
        snprintf(out, cap, "%lld tok", (long long)tok);
    } else {
        snprintf(out, cap, "%.1fk tok", (double)tok / 1000.0);
    }
}

static void render_header(ui_ctx_t *ui) {
    WINDOW *w = ui->win_hdr;
    werase(w);
    if (ui->has_colors) wbkgd(w, COLOR_PAIR(CP_HEADER));

    const n210_model_info_t *m = config_get_model(ui->cfg->model_idx);
    char tok_buf[32];
    format_tokens(ui->client->last_total_tokens, tok_buf, sizeof(tok_buf));

    const char *st_str = "IDLE";
    int dot_cp = CP_DOT_IDLE;
    if (ui->status == UI_STATE_WAIT) {
        st_str = "WAIT";
        dot_cp = CP_DOT_WORK;
    } else if (ui->status == UI_STATE_THINKING) {
        st_str = "THINKING";
        dot_cp = CP_DOT_WORK;
    } else if (ui->status == UI_STATE_STREAMING) {
        st_str = "STREAMING";
        dot_cp = CP_DOT_WORK;
    } else if (ui->status == UI_STATE_ERROR) {
        st_str = "ERROR";
        dot_cp = CP_DOT_ERR;
    }

    const char *dot = ui->cfg->ascii_mode ? "*" : "●";
    wmove(w, 0, 1);
    if (ui->has_colors) wattron(w, COLOR_PAIR(dot_cp) | A_BOLD);
    waddstr(w, dot);
    if (ui->has_colors) wattroff(w, COLOR_PAIR(dot_cp) | A_BOLD);

    waddstr(w, " ");
    if (ui->has_colors) wattron(w, COLOR_PAIR(CP_MODEL) | A_BOLD);
    wprintw(w, "[%s]", m->short_name);
    if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_MODEL) | A_BOLD);

    const char *sep = ui->cfg->ascii_mode ? " | " : " · ";
    wprintw(w, " %s%s%s", tok_buf, sep, st_str);

    if (ui->cfg->show_thoughts) waddstr(w, " [T]");
    if (ui->grab_ctx && ui->grab_len > 0) waddstr(w, " [G]");

    /* Right-aligned compact scroll indicator if scrolled up */
    if (ui->scroll_from_bottom > 0 && ui->term_cols > 38) {
        char sc[24];
        snprintf(sc, sizeof(sc), "↑%zu", ui->scroll_from_bottom);
        int scol = ui_utf8_cols(sc, (size_t)-1);
        if (ui->term_cols - scol - 1 > 30) {
            ui_mvadd_utf8_cols(w, 0, ui->term_cols - scol - 1,
                               sc, (size_t)-1, scol);
        }
    }

    wnoutrefresh(w);
}

static void render_chat(ui_ctx_t *ui) {
    WINDOW *w = ui->win_chat;
    werase(w);

    size_t total = chat_store_total_lines(ui->store, ui->term_cols,
                                          ui->cfg->show_thoughts,
                                          ui->cfg->ascii_mode);
    if (total == 0) {
        ui->last_total_lines = 0;
        /* Empty welcome splash */
        int row = ui->chat_rows / 3;
        if (row < 1) row = 1;
        if (ui->has_colors) wattron(w, COLOR_PAIR(CP_HINT));
        ui_mvadd_utf8_cols(w, row, 2, "N210 Gemini · v1 Interactions API",
                           (size_t)-1, ui->term_cols - 4);
        ui_mvadd_utf8_cols(w, row + 1, 2,
                           "F1:Довідка  F2:Модель  F3:/grab  F6:/send  F12:Термінал",
                           (size_t)-1, ui->term_cols - 4);
        if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_HINT));
        wnoutrefresh(w);
        return;
    }

    if (ui->auto_scroll) {
        ui->scroll_from_bottom = 0;
    } else if (total > ui->last_total_lines) {
        /* Anchor scrolled-up viewport from top while new lines stream in */
        ui->scroll_from_bottom += (total - ui->last_total_lines);
    }
    ui->last_total_lines = total;

    size_t max_scroll = (total > (size_t)ui->chat_rows)
                            ? total - (size_t)ui->chat_rows
                            : 0;
    if (ui->scroll_from_bottom > max_scroll) {
        ui->scroll_from_bottom = max_scroll;
    }

    size_t end_idx = total - ui->scroll_from_bottom;
    size_t start_idx = (end_idx > (size_t)ui->chat_rows)
                           ? end_idx - (size_t)ui->chat_rows
                           : 0;

    const char *bar = ui->cfg->ascii_mode ? "| " : "▎ ";
    const char *wrap_mark = ui->cfg->ascii_mode ? ">" : "↪";

    for (int r = 0; r < ui->chat_rows; r++) {
        size_t gi = start_idx + (size_t)r;
        if (gi >= end_idx) break;

        const chat_msg_t *m = NULL;
        const wrapped_line_t *wl = NULL;
        if (!chat_store_get_line(ui->store, gi, &m, &wl)) continue;

        wmove(w, r, 0);
        if (wl->kind == LINE_BLANK) continue;

        if (wl->kind == LINE_ROLE_HDR) {
            int cp = CP_TEXT;
            const char *label = "Gemini:";
            if (m->role == MSG_USER) { cp = CP_USER_BAR; label = "Ви:"; }
            else if (m->role == MSG_SYSTEM) { cp = CP_HINT; label = "Система:"; }
            else if (m->role == MSG_ERROR) { cp = CP_ERROR; label = "Помилка:"; }
            else if (m->role == MSG_GRAB) { cp = CP_CODE_HDR; label = "Термінал (/grab):"; }
            else { cp = CP_MODEL; label = "Gemini:"; }

            if (ui->has_colors) wattron(w, COLOR_PAIR(cp) | A_BOLD);
            ui_add_utf8_cols(w, label, (size_t)-1, ui->term_cols);
            if (ui->has_colors) wattroff(w, COLOR_PAIR(cp) | A_BOLD);
            continue;
        }

        if (wl->kind == LINE_CODE_HDR) {
            char chdr[64];
            snprintf(chdr, sizeof(chdr), "%s #%u %s [F6]",
                     ui->cfg->ascii_mode ? "+-" : "┌─",
                     wl->code_id, wl->lang[0] ? wl->lang : "code");
            if (ui->has_colors) wattron(w, COLOR_PAIR(CP_CODE_HDR));
            ui_add_utf8_cols(w, chdr, (size_t)-1, ui->term_cols);
            if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_CODE_HDR));
            continue;
        }

        if (wl->kind == LINE_CODE_FTR) {
            if (ui->has_colors) wattron(w, COLOR_PAIR(CP_CODE_HDR));
            waddstr(w, ui->cfg->ascii_mode ? "+-" : "└─");
            if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_CODE_HDR));
            continue;
        }

        const char *src_buf = (wl->src == SRC_THOUGHT) ? m->thought : m->text;
        const char *slice = (src_buf && wl->len > 0) ? (src_buf + wl->off) : "";
        int line_cols = ui->term_cols - 2 -
                        ((wl->soft_wrap && ui->term_cols >= 6) ? 1 : 0);

        if (wl->kind == LINE_CODE) {
            if (ui->has_colors) wattron(w, COLOR_PAIR(CP_CODE_HDR));
            waddstr(w, ui->cfg->ascii_mode ? "| " : "│ ");
            if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_CODE_HDR));

            if (ui->has_colors) wattron(w, COLOR_PAIR(CP_CODE_BODY));
            if (wl->len > 0) ui_add_utf8_cols(w, slice, wl->len, line_cols);
            if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_CODE_BODY));
        } else if (wl->kind == LINE_THOUGHT) {
            if (ui->has_colors) wattron(w, COLOR_PAIR(CP_THOUGHT) | A_DIM);
            waddstr(w, bar);
            if (wl->len > 0) ui_add_utf8_cols(w, slice, wl->len, line_cols);
            if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_THOUGHT) | A_DIM);
        } else {
            /* LINE_TEXT */
            if (m->role == MSG_ASSISTANT) {
                waddstr(w, "  ");
                if (ui->has_colors) wattron(w, COLOR_PAIR(CP_TEXT));
                if (wl->len > 0) ui_add_utf8_cols(w, slice, wl->len, line_cols);
                if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_TEXT));
            } else {
                int cp = CP_USER_BAR;
                if (m->role == MSG_ERROR) cp = CP_ERROR;
                else if (m->role == MSG_SYSTEM) cp = CP_HINT;
                else if (m->role == MSG_GRAB) cp = CP_CODE_HDR;

                if (ui->has_colors) wattron(w, COLOR_PAIR(cp));
                waddstr(w, bar);
                if (wl->len > 0) ui_add_utf8_cols(w, slice, wl->len, line_cols);
                if (ui->has_colors) wattroff(w, COLOR_PAIR(cp));
            }
        }

        if (wl->soft_wrap && ui->term_cols >= 6) {
            if (ui->has_colors) wattron(w, COLOR_PAIR(CP_HINT) | A_DIM);
            mvwaddstr(w, r, ui->term_cols - 1, wrap_mark);
            if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_HINT) | A_DIM);
        }
    }

    wnoutrefresh(w);
}

static void render_input(ui_ctx_t *ui) {
    WINDOW *w = ui->win_in;
    werase(w);

    /* Row 0: divider / flash / /run confirm bar */
    wmove(w, 0, 0);
    if (ui->run_confirm) {
        if (ui->has_colors) wattron(w, COLOR_PAIR(CP_DOT_WORK) | A_BOLD);
        char line[256];
        snprintf(line, sizeof(line), "[Enter: Виконати #%d / Esc: Ні] %s",
                 ui->run_block_id, ui->run_preview ? ui->run_preview : "");
        ui_add_utf8_cols(w, line, (size_t)-1, ui->term_cols - 1);
        if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_DOT_WORK) | A_BOLD);
    } else if (ui->flash_msg[0] != '\0' && now_ms() < ui->flash_expire_ms) {
        int cp = (ui->status == UI_STATE_ERROR) ? CP_ERROR : CP_CODE_HDR;
        if (ui->has_colors) wattron(w, COLOR_PAIR(cp));
        ui_add_utf8_cols(w, ui->flash_msg, (size_t)-1, ui->term_cols - 1);
        if (ui->has_colors) wattroff(w, COLOR_PAIR(cp));
    } else {
        if (ui->has_colors) wattron(w, COLOR_PAIR(CP_DIVIDER));
        for (int x = 0; x < ui->term_cols; x++) {
            waddstr(w, ui->cfg->ascii_mode ? "-" : "─");
        }
        if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_DIVIDER));

        const char *hint = " F1:Дов F2:Мод F3:Grab F6:Send F12:Терм ";
        if (ui->grab_ctx && ui->grab_len > 0) {
            hint = " [Grab+ · Enter:Надіслати · Esc:Скинути] ";
        }
        if (ui->term_cols > 24) {
            if (ui->has_colors) wattron(w, COLOR_PAIR(CP_HINT));
            ui_mvadd_utf8_cols(w, 0, 1, hint, (size_t)-1, ui->term_cols - 2);
            if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_HINT));
        }
    }

    /* Input rows 1 .. ui->in_rows - 1 */
    int vis_rows = ui->in_rows - 1;
    int text_w = ui->term_cols - 2;
    if (text_w < 8) text_w = 8;

    /* Compute cursor visual (row, col) and line starts */
    int cur_vrow = 0;
    int cur_vcol = 0;
    int total_vrows = 1;

    {
        int vr = 0, vc = 0;
        size_t p = 0;
        while (p <= ui->in_len) {
            if (p == ui->cursor_byte) {
                if (vc >= text_w) {
                    cur_vrow = vr + 1;
                    cur_vcol = 0;
                } else {
                    cur_vrow = vr;
                    cur_vcol = vc;
                }
            }
            if (p == ui->in_len) break;
            if (ui->in_buf[p] == '\n') {
                vr++;
                vc = 0;
                p++;
                continue;
            }
            uint32_t cp = 0;
            size_t cl = decode_utf8_at(ui->in_buf + p, ui->in_len - p, &cp);
            int cw = wchar_display_width(cp);
            if (vc + cw > text_w) {
                vr++;
                vc = 0;
            }
            vc += cw;
            p += cl;
        }
        total_vrows = vr + 1;
        if (cur_vrow + 1 > total_vrows) {
            total_vrows = cur_vrow + 1;
        }
    }

    int top_vrow = 0;
    if (cur_vrow >= vis_rows) {
        top_vrow = cur_vrow - vis_rows + 1;
    }
    if (top_vrow + vis_rows > total_vrows && total_vrows > vis_rows) {
        top_vrow = total_vrows - vis_rows;
    }

    /* Draw visible input rows */
    for (int r = 0; r < vis_rows; r++) {
        mvwaddstr(w, 1 + r, 0, (top_vrow + r == 0) ? "> " : "  ");
    }

    int vr = 0, vc = 0;
    size_t p = 0;
    while (p < ui->in_len) {
        if (ui->in_buf[p] == '\n') {
            vr++;
            vc = 0;
            p++;
            continue;
        }
        uint32_t cp = 0;
        size_t cl = decode_utf8_at(ui->in_buf + p, ui->in_len - p, &cp);
        int cw = wchar_display_width(cp);
        if (vc + cw > text_w) {
            vr++;
            vc = 0;
        }
        if (vr >= top_vrow && vr < top_vrow + vis_rows) {
            int scr_r = 1 + (vr - top_vrow);
            int scr_c = 2 + vc;
            if (scr_c < ui->term_cols) {
                if (cp == '\t') {
                    int take = ui->term_cols - scr_c;
                    if (take > 4) take = 4;
                    if (take > 0) mvwaddnstr(w, scr_r, scr_c, "    ", take);
                } else if (cw > 0) {
                    mvwaddnstr(w, scr_r, scr_c, ui->in_buf + p, (int)cl);
                }
            }
        }
        vc += cw;
        p += cl;
    }

    if (ui->overlay == OVERLAY_NONE && !ui->run_confirm) {
        int scr_cr = 1 + (cur_vrow - top_vrow);
        int scr_cc = 2 + cur_vcol;
        if (scr_cr >= 1 && scr_cr < ui->in_rows && scr_cc < ui->term_cols) {
            wmove(w, scr_cr, scr_cc);
        }
        curs_set(1);
    }

    wnoutrefresh(w);
}

static void render_overlay(ui_ctx_t *ui) {
    if (ui->overlay == OVERLAY_NONE) {
        if (ui->win_modal) {
            delwin(ui->win_modal);
            ui->win_modal = NULL;
        }
        return;
    }

    int mh = (ui->overlay == OVERLAY_HELP) ? 20 : 11;
    int mw = 58;
    if (mw > ui->term_cols - 2) mw = ui->term_cols - 2;
    if (mh > ui->term_rows - 2) mh = ui->term_rows - 2;
    if (mw < 24 || mh < 8) return;

    int sy = (ui->term_rows - mh) / 2;
    int sx = (ui->term_cols - mw) / 2;

    if (ui->win_modal) delwin(ui->win_modal);
    ui->win_modal = newwin(mh, mw, sy, sx);
    WINDOW *w = ui->win_modal;
    if (ui->has_colors) wbkgd(w, COLOR_PAIR(CP_OVERLAY));
    werase(w);
    box(w, 0, 0);

    if (ui->overlay == OVERLAY_HELP) {
        curs_set(0);
        ui_mvadd_utf8_cols(w, 1, 2, "Довідка N210 Gemini (Esc/F1 - закрити)",
                           (size_t)-1, mw - 4);
        const char *lines[] = {
            "F1       Довідка",
            "F2       Змінити модель (/model)",
            "F3       Захопити термінал (/grab)",
            "F4       Показати/сховати думки (/thoughts)",
            "F5       Новий діалог (/new)",
            "F6       Надіслати код у термінал (/send)",
            "F7       Ввести API-ключ (/key)",
            "F10      Вихід (/quit)",
            "F12/C-\\  Перемкнути фокус Чат <-> Термінал",
            "Alt+Up/Dn / PgUp/PgDn   Прокрутка чату",
            "Enter    Надіслати | Alt+Enter/C-J: Новий рядок",
            "Esc      Зупинити генерацію / Скасувати",
            "Команди: /model /grab [N] /explain [N] /thoughts",
            "         /new /send [N] /run [N] /key /quit"
        };
        int n = (int)(sizeof(lines) / sizeof(lines[0]));
        for (int i = 0; i < n && i + 3 < mh - 1; i++) {
            ui_mvadd_utf8_cols(w, 3 + i, 2, lines[i], (size_t)-1, mw - 4);
        }
    } else if (ui->overlay == OVERLAY_KEY) {
        ui_mvadd_utf8_cols(w, 1, 2, "Режим API-ключа (GEMINI_API_KEY)",
                           (size_t)-1, mw - 4);
        ui_mvadd_utf8_cols(w, 3, 2,
                           "Введіть ключ API (зберігається в chmod 0600):",
                           (size_t)-1, mw - 4);

        /* Masked key field */
        int field_w = mw - 6;
        if (field_w < 10) field_w = 10;
        mvwaddnstr(w, 5, 2, "[", 1);
        size_t show_n = ui->key_len;
        if (show_n > (size_t)field_w) show_n = (size_t)field_w;
        for (size_t i = 0; i < (size_t)field_w; i++) {
            waddch(w, (i < show_n) ? '*' : ' ');
        }
        waddch(w, ']');

        if (ui->key_err[0] != '\0') {
            if (ui->has_colors) wattron(w, COLOR_PAIR(CP_ERROR) | A_BOLD);
            ui_mvadd_utf8_cols(w, 7, 2, ui->key_err, (size_t)-1, mw - 4);
            if (ui->has_colors) wattroff(w, COLOR_PAIR(CP_ERROR) | A_BOLD);
        } else {
            ui_mvadd_utf8_cols(w, 7, 2, "Enter: Зберегти  |  Esc: Скасувати",
                               (size_t)-1, mw - 4);
        }
        if (mh >= 11) {
            ui_mvadd_utf8_cols(w, 9, 2,
                               "Без ключа (через Google): n210-gemini-launch",
                               (size_t)-1, mw - 4);
        }
        wmove(w, 5, 3 + (int)show_n);
        curs_set(1);
    }

    wnoutrefresh(w);
}

int ui_maybe_render(ui_ctx_t *ui, bool force) {
    if (!ui || !ui->curses_active || !ui->dirty) return -1;

    int64_t now = now_ms();
    int64_t elapsed = now - ui->last_render_ms;
    if (!force && elapsed < UI_FRAME_COALESCE_MS) {
        return (int)(UI_FRAME_COALESCE_MS - elapsed);
    }

    render_header(ui);
    render_chat(ui);
    render_input(ui);
    render_overlay(ui);
    doupdate();

    ui->dirty = false;
    ui->last_render_ms = now;
    return -1;
}

/* ---------------- Actions & Slash Commands ---------------- */

static void start_prompt(ui_ctx_t *ui, const char *prompt_text) {
    if (!ui->cfg->key_loaded) {
        n210_memzero(ui->key_input, sizeof(ui->key_input));
        ui->key_len = 0;
        ui->overlay = OVERLAY_KEY;
        snprintf(ui->key_err, sizeof(ui->key_err), "Спочатку задайте GEMINI_API_KEY");
        ui_mark_dirty(ui, true);
        return;
    }
    if (ui->client->active) {
        if (ui->client->completed_emitted) {
            gemini_client_cancel(ui->client);
        } else {
            ui_set_status(ui, ui->status, "Зачекайте завершення або натисніть Esc");
            return;
        }
    }

    /* Combine optional /grab context with user prompt */
    char *full_prompt = NULL;
    if (ui->grab_ctx && ui->grab_len > 0) {
        size_t plen = strlen(prompt_text);
        size_t cap = ui->grab_len + plen + 128;
        full_prompt = malloc(cap);
        if (full_prompt) {
            snprintf(full_prompt, cap,
                     "Контекст терміналу:\n```text\n%s\n```\n\nЗапит: %s",
                     ui->grab_ctx, prompt_text);
        }
        free(ui->grab_ctx);
        ui->grab_ctx = NULL;
        ui->grab_len = 0;
    }

    chat_store_add_msg(ui->store, MSG_USER, prompt_text, false);
    ui->active_asst_msg = chat_store_add_msg(ui->store, MSG_ASSISTANT, "", true);
    ui->auto_scroll = true;
    ui->scroll_from_bottom = 0;

    const char *send_str = full_prompt ? full_prompt : prompt_text;
    bool ok = gemini_client_start_request(ui->client, ui->cfg, send_str,
                                          config_system_instruction());
    free(full_prompt);

    if (!ok) {
        if (ui->active_asst_msg) {
            chat_store_finish_streaming(ui->store, ui->active_asst_msg);
            ui->active_asst_msg = NULL;
        }
        chat_store_add_msg(ui->store, MSG_ERROR,
                           "Не вдалося запустити HTTP-запит Gemini", false);
        ui_set_status(ui, UI_STATE_ERROR, "Помилка запуску запиту");
        return;
    }

    ui_set_status(ui, UI_STATE_WAIT, "");
}

static void action_cycle_model(ui_ctx_t *ui, const char *arg) {
    if (ui->client->active && !ui->client->completed_emitted) {
        ui_set_status(ui, ui->status,
                      "Зачекайте завершення відповіді перед зміною моделі");
        return;
    }
    if (arg && *arg) {
        int idx = config_find_model(arg);
        if (idx < 0) {
            chat_store_add_msg(ui->store, MSG_SYSTEM,
                               "Доступні моделі: helium, neon, carbon, 3.5-lite",
                               false);
            ui_mark_dirty(ui, true);
            return;
        }
        ui->cfg->model_idx = idx;
    } else {
        ui->cfg->model_idx = (ui->cfg->model_idx + 1) % config_model_count();
    }
    const n210_model_info_t *m = config_get_model(ui->cfg->model_idx);
    char msg[128];
    snprintf(msg, sizeof(msg), "Модель: %s (%s)", m->id, m->desc);
    ui_set_status(ui, ui->status, msg);
}

static void action_grab(ui_ctx_t *ui, int lines, bool auto_explain) {
    char *txt = NULL;
    size_t len = 0;
    char err[256];
    if (!bridge_grab(ui->bridge, lines, &txt, &len, err, sizeof(err))) {
        ui_set_status(ui, UI_STATE_ERROR, err);
        return;
    }
    if (len == 0) {
        free(txt);
        ui_set_status(ui, ui->status, "Панель терміналу порожня");
        return;
    }

    if (auto_explain) {
        free(ui->grab_ctx);
        ui->grab_ctx = txt;
        ui->grab_len = len;
        chat_store_add_msg(ui->store, MSG_GRAB, txt, false);
        start_prompt(ui, "Поясни вивід терміналу вище. Якщо є помилка — запропонуй точне виправлення.");
    } else {
        free(ui->grab_ctx);
        ui->grab_ctx = txt;
        ui->grab_len = len;
        chat_store_add_msg(ui->store, MSG_GRAB, txt, false);
        ui->auto_scroll = true;
        ui_set_status(ui, ui->status, "Контекст терміналу додано до наступного запиту");
    }
}

static void action_toggle_thoughts(ui_ctx_t *ui) {
    ui->cfg->show_thoughts = !ui->cfg->show_thoughts;
    ui_set_status(ui, ui->status,
                  ui->cfg->show_thoughts ? "Думки моделі: УВІМК" : "Думки моделі: ВИМК");
}

static void action_new_chat(ui_ctx_t *ui) {
    if (ui->client->active) {
        gemini_client_cancel(ui->client);
    }
    ui->active_asst_msg = NULL;
    gemini_client_reset_session(ui->client);
    chat_store_clear(ui->store);
    free(ui->grab_ctx);
    ui->grab_ctx = NULL;
    ui->grab_len = 0;
    ui->scroll_from_bottom = 0;
    ui->last_total_lines = 0;
    ui->auto_scroll = true;
    ui_set_status(ui, UI_STATE_IDLE, "Новий діалог розпочато");
}

static void action_send_or_run(ui_ctx_t *ui, int block_id, bool with_run) {
    chat_code_block_t cb;
    if (!chat_store_get_code_block(ui->store, block_id, &cb)) {
        ui_set_status(ui, ui->status, "Немає блоків коду для надсилання");
        return;
    }

    char err[256];
    if (!with_run) {
        if (bridge_send(ui->bridge, cb.code, cb.code_len, err, sizeof(err))) {
            char okm[96];
            snprintf(okm, sizeof(okm), "Блок #%d вставлено у термінал (без Enter)", cb.id);
            ui_set_status(ui, ui->status, okm);
        } else {
            ui_set_status(ui, ui->status, err);
        }
        chat_code_block_free(&cb);
        return;
    }

    /* /run: validate shell foreground first, then ask inline confirmation */
    if (!bridge_check_pane_shell(ui->bridge, NULL, 0, err, sizeof(err))) {
        chat_code_block_free(&cb);
        ui_set_status(ui, ui->status, err);
        return;
    }

    size_t pcap = cb.code_len + 1;
    char *san = malloc(pcap);
    if (!san) {
        chat_code_block_free(&cb);
        return;
    }
    size_t slen = bridge_sanitize_send(cb.code, cb.code_len, san, pcap);
    chat_code_block_free(&cb);

    if (slen == 0) {
        free(san);
        ui_set_status(ui, ui->status, "Після очищення команда порожня");
        return;
    }

    free(ui->run_preview);
    ui->run_preview = san;
    ui->run_block_id = cb.id;
    ui->run_confirm = true;
    ui_mark_dirty(ui, true);
}

static void handle_submit(ui_ctx_t *ui, bool *out_should_quit) {
    if (!ui->in_buf || ui->in_len == 0) return;

    char *text = strdup(ui->in_buf);
    input_clear(ui);
    layout_windows(ui);
    if (!text) return;

    /* Trim leading/trailing spaces for slash-command check */
    char *s = text;
    while (*s && isspace((unsigned char)*s)) s++;
    size_t slen = strlen(s);
    while (slen > 0 && isspace((unsigned char)s[slen - 1])) s[--slen] = '\0';

    if (slen == 0) {
        free(text);
        ui_mark_dirty(ui, true);
        return;
    }

    if (s[0] == '/') {
        if (strcmp(s, "/quit") == 0 || strcmp(s, "/q") == 0) {
            *out_should_quit = true;
        } else if (strcmp(s, "/new") == 0) {
            action_new_chat(ui);
        } else if (strcmp(s, "/thoughts") == 0) {
            action_toggle_thoughts(ui);
        } else if (strcmp(s, "/key") == 0) {
            n210_memzero(ui->key_input, sizeof(ui->key_input));
            ui->key_len = 0;
            ui->key_err[0] = '\0';
            ui->overlay = OVERLAY_KEY;
            ui_mark_dirty(ui, true);
        } else if (strcmp(s, "/help") == 0) {
            ui->overlay = OVERLAY_HELP;
            ui_mark_dirty(ui, true);
        } else if (strncmp(s, "/model", 6) == 0 &&
                   (s[6] == '\0' || isspace((unsigned char)s[6]))) {
            const char *arg = s + 6;
            while (*arg && isspace((unsigned char)*arg)) arg++;
            action_cycle_model(ui, arg);
        } else if (strncmp(s, "/grab", 5) == 0 &&
                   (s[5] == '\0' || isspace((unsigned char)s[5]))) {
            int n = 60;
            const char *arg = s + 5;
            while (*arg && isspace((unsigned char)*arg)) arg++;
            if (*arg) n = atoi(arg);
            action_grab(ui, n, false);
        } else if (strncmp(s, "/explain", 8) == 0 &&
                   (s[8] == '\0' || isspace((unsigned char)s[8]))) {
            int n = 60;
            const char *arg = s + 8;
            while (*arg && isspace((unsigned char)*arg)) arg++;
            if (*arg) n = atoi(arg);
            action_grab(ui, n, true);
        } else if (strncmp(s, "/send", 5) == 0 &&
                   (s[5] == '\0' || isspace((unsigned char)s[5]))) {
            int id = 0;
            const char *arg = s + 5;
            while (*arg && isspace((unsigned char)*arg)) arg++;
            if (*arg) id = atoi(arg);
            action_send_or_run(ui, id, false);
        } else if (strncmp(s, "/run", 4) == 0 &&
                   (s[4] == '\0' || isspace((unsigned char)s[4]))) {
            int id = 0;
            const char *arg = s + 4;
            while (*arg && isspace((unsigned char)*arg)) arg++;
            if (*arg) id = atoi(arg);
            action_send_or_run(ui, id, true);
        } else {
            char msg[128];
            snprintf(msg, sizeof(msg), "Невідома команда (F1 — довідка)");
            ui_set_status(ui, ui->status, msg);
        }
        free(text);
        return;
    }

    start_prompt(ui, s);
    free(text);
}

static void handle_key_overlay_input(ui_ctx_t *ui, int rc, wint_t wch) {
    if (rc == OK && wch == 27) {
        /* Peek to avoid swallowing Alt sequence */
        wtimeout(ui->win_in, 5);
        wint_t next = 0;
        int nrc = wget_wch(ui->win_in, &next);
        wtimeout(ui->win_in, -1);
        if (nrc == ERR) {
            n210_memzero(ui->key_input, sizeof(ui->key_input));
            ui->key_len = 0;
            ui->key_err[0] = '\0';
            ui->overlay = OVERLAY_NONE;
            ui_mark_dirty(ui, true);
        }
        return;
    }

    if ((rc == OK && (wch == '\r' || wch == '\n')) ||
        (rc == KEY_CODE_YES && wch == KEY_ENTER)) {
        char err[192];
        if (config_save_api_key(ui->cfg, ui->key_input, err, sizeof(err))) {
            n210_memzero(ui->key_input, sizeof(ui->key_input));
            ui->key_len = 0;
            ui->key_err[0] = '\0';
            ui->overlay = OVERLAY_NONE;
            char masked[64];
            config_mask_key(ui->cfg, masked, sizeof(masked));
            char msg[128];
            snprintf(msg, sizeof(msg), "API-ключ збережено (%s)", masked);
            ui_set_status(ui, UI_STATE_IDLE, msg);
        } else {
            snprintf(ui->key_err, sizeof(ui->key_err), "%s", err);
            ui_mark_dirty(ui, true);
        }
        return;
    }

    if ((rc == KEY_CODE_YES && (wch == KEY_BACKSPACE || wch == KEY_DC)) ||
        (rc == OK && (wch == 127 || wch == 8))) {
        if (ui->key_len > 0) {
            ui->key_input[--ui->key_len] = '\0';
            ui_mark_dirty(ui, true);
        }
        return;
    }

    if (rc == OK && wch >= 0x20 && wch < 0x7F) {
        if (ui->key_len + 1 < sizeof(ui->key_input)) {
            ui->key_input[ui->key_len++] = (char)wch;
            ui->key_input[ui->key_len] = '\0';
            ui->key_err[0] = '\0';
            ui_mark_dirty(ui, true);
        }
    }
}

static void scroll_chat(ui_ctx_t *ui, int delta_lines) {
    if (delta_lines > 0) {
        size_t total = chat_store_total_lines(ui->store, ui->term_cols,
                                              ui->cfg->show_thoughts,
                                              ui->cfg->ascii_mode);
        size_t max_scroll = (total > (size_t)ui->chat_rows)
                                ? total - (size_t)ui->chat_rows
                                : 0;
        if (max_scroll == 0) {
            ui->scroll_from_bottom = 0;
            ui->auto_scroll = true;
        } else {
            ui->scroll_from_bottom += (size_t)delta_lines;
            if (ui->scroll_from_bottom > max_scroll) {
                ui->scroll_from_bottom = max_scroll;
            }
            ui->auto_scroll = (ui->scroll_from_bottom == 0);
        }
    } else if (delta_lines < 0) {
        size_t sub = (size_t)(-delta_lines);
        if (sub >= ui->scroll_from_bottom) {
            ui->scroll_from_bottom = 0;
            ui->auto_scroll = true;
        } else {
            ui->scroll_from_bottom -= sub;
        }
    }
    ui_mark_dirty(ui, true);
}

void ui_handle_stdin(ui_ctx_t *ui, bool *out_should_quit) {
    if (!ui || !ui->curses_active) return;

    for (;;) {
        if (*out_should_quit) break;
        wtimeout(ui->win_in, 0);
        wint_t wch = 0;
        int rc = wget_wch(ui->win_in, &wch);
        wtimeout(ui->win_in, -1);
        if (rc == ERR) break;

        /* Overlay modal input routing */
        if (ui->overlay == OVERLAY_KEY) {
            handle_key_overlay_input(ui, rc, wch);
            continue;
        }
        if (ui->overlay == OVERLAY_HELP) {
            if ((rc == OK && wch == 27) ||
                (rc == KEY_CODE_YES && wch == KEY_F(1)) ||
                (rc == OK && (wch == 'q' || wch == '\r' || wch == '\n'))) {
                ui->overlay = OVERLAY_NONE;
                ui_mark_dirty(ui, true);
            }
            continue;
        }

        /* Inline /run confirmation */
        if (ui->run_confirm) {
            if ((rc == OK && (wch == '\r' || wch == '\n')) ||
                (rc == KEY_CODE_YES && wch == KEY_ENTER)) {
                char err[256];
                bool ok = false;
                if (ui->run_preview &&
                    bridge_send(ui->bridge, ui->run_preview,
                                strlen(ui->run_preview), err, sizeof(err))) {
                    ok = bridge_send_enter(ui->bridge, err, sizeof(err));
                }
                free(ui->run_preview);
                ui->run_preview = NULL;
                ui->run_confirm = false;
                if (ok) {
                    char msg[96];
                    snprintf(msg, sizeof(msg), "Блок #%d запущено у терміналі",
                             ui->run_block_id);
                    ui_set_status(ui, ui->status, msg);
                } else {
                    ui_set_status(ui, UI_STATE_ERROR, err);
                }
            } else {
                free(ui->run_preview);
                ui->run_preview = NULL;
                ui->run_confirm = false;
                ui_set_status(ui, ui->status, "Запуск скасовано");
            }
            continue;
        }

        /* Handle standalone Esc vs Alt+... sequences */
        if (rc == OK && wch == 27) {
            wtimeout(ui->win_in, 10);
            wint_t next = 0;
            int nrc = wget_wch(ui->win_in, &next);
            wtimeout(ui->win_in, -1);

            if (nrc == ERR) {
                /* Standalone Esc */
                if (ui->client->active) {
                    gemini_client_cancel(ui->client);
                    if (ui->active_asst_msg) {
                        const char *stopped = "\n[Зупинено]";
                        chat_store_append_text(ui->store, ui->active_asst_msg,
                                               stopped, strlen(stopped));
                        chat_store_finish_streaming(ui->store, ui->active_asst_msg);
                        ui->active_asst_msg = NULL;
                    }
                    ui_set_status(ui, UI_STATE_IDLE, "Генерацію зупинено");
                } else if (ui->grab_ctx) {
                    free(ui->grab_ctx);
                    ui->grab_ctx = NULL;
                    ui->grab_len = 0;
                    ui_set_status(ui, ui->status, "Контекст /grab прибрано");
                }
                continue;
            }
            if ((nrc == OK && (next == '\r' || next == '\n')) ||
                (nrc == KEY_CODE_YES && next == KEY_ENTER)) {
                wch = N210_KEY_ALT_ENTER;
                rc = KEY_CODE_YES;
            } else if (nrc == KEY_CODE_YES && next == KEY_UP) {
                wch = N210_KEY_ALT_UP;
                rc = KEY_CODE_YES;
            } else if (nrc == KEY_CODE_YES && next == KEY_DOWN) {
                wch = N210_KEY_ALT_DOWN;
                rc = KEY_CODE_YES;
            } else {
                continue;
            }
        }

        if (rc == KEY_CODE_YES) {
            switch (wch) {
            case KEY_F(1):
                ui->overlay = OVERLAY_HELP;
                ui_mark_dirty(ui, true);
                break;
            case KEY_F(2):
                action_cycle_model(ui, NULL);
                break;
            case KEY_F(3):
                action_grab(ui, 60, false);
                break;
            case KEY_F(4):
                action_toggle_thoughts(ui);
                break;
            case KEY_F(5):
                action_new_chat(ui);
                break;
            case KEY_F(6):
                action_send_or_run(ui, 0, false);
                break;
            case KEY_F(7):
                n210_memzero(ui->key_input, sizeof(ui->key_input));
                ui->key_len = 0;
                ui->key_err[0] = '\0';
                ui->overlay = OVERLAY_KEY;
                ui_mark_dirty(ui, true);
                break;
            case KEY_F(10):
                *out_should_quit = true;
                break;
            case N210_KEY_ALT_UP:
                scroll_chat(ui, 3);
                break;
            case N210_KEY_ALT_DOWN:
                scroll_chat(ui, -3);
                break;
            case KEY_PPAGE:
                scroll_chat(ui, ui->chat_rows > 2 ? ui->chat_rows / 2 : 2);
                break;
            case KEY_NPAGE:
                scroll_chat(ui, -(ui->chat_rows > 2 ? ui->chat_rows / 2 : 2));
                break;
            case N210_KEY_ALT_ENTER:
                input_insert(ui, "\n", 1);
                layout_windows(ui);
                ui_mark_dirty(ui, true);
                break;
            case KEY_ENTER:
                handle_submit(ui, out_should_quit);
                break;
            case KEY_LEFT:
                ui->cursor_byte = utf8_prev_char(ui->in_buf, ui->cursor_byte);
                ui_mark_dirty(ui, true);
                break;
            case KEY_RIGHT:
                ui->cursor_byte = utf8_next_char(ui->in_buf, ui->in_len, ui->cursor_byte);
                ui_mark_dirty(ui, true);
                break;
            case KEY_HOME:
                ui->cursor_byte = 0;
                ui_mark_dirty(ui, true);
                break;
            case KEY_END:
                ui->cursor_byte = ui->in_len;
                ui_mark_dirty(ui, true);
                break;
            case KEY_BACKSPACE:
                if (ui->cursor_byte > 0) {
                    size_t prev = utf8_prev_char(ui->in_buf, ui->cursor_byte);
                    size_t diff = ui->cursor_byte - prev;
                    memmove(ui->in_buf + prev, ui->in_buf + ui->cursor_byte,
                            ui->in_len - ui->cursor_byte + 1);
                    ui->in_len -= diff;
                    ui->cursor_byte = prev;
                    layout_windows(ui);
                    ui_mark_dirty(ui, true);
                }
                break;
            case KEY_DC:
                if (ui->cursor_byte < ui->in_len) {
                    size_t next = utf8_next_char(ui->in_buf, ui->in_len, ui->cursor_byte);
                    size_t diff = next - ui->cursor_byte;
                    memmove(ui->in_buf + ui->cursor_byte, ui->in_buf + next,
                            ui->in_len - next + 1);
                    ui->in_len -= diff;
                    layout_windows(ui);
                    ui_mark_dirty(ui, true);
                }
                break;
            case KEY_UP:
                scroll_chat(ui, 1);
                break;
            case KEY_DOWN:
                scroll_chat(ui, -1);
                break;
            default:
                break;
            }
            continue;
        }

        /* OK: regular wide character or control byte */
        if (wch == '\r') {
            handle_submit(ui, out_should_quit);
        } else if (wch == '\n') {
            /* Ctrl+J inserts newline (with nonl()) */
            input_insert(ui, "\n", 1);
            layout_windows(ui);
            ui_mark_dirty(ui, true);
        } else if (wch == 127 || wch == 8) {
            if (ui->cursor_byte > 0) {
                size_t prev = utf8_prev_char(ui->in_buf, ui->cursor_byte);
                size_t diff = ui->cursor_byte - prev;
                memmove(ui->in_buf + prev, ui->in_buf + ui->cursor_byte,
                        ui->in_len - ui->cursor_byte + 1);
                ui->in_len -= diff;
                ui->cursor_byte = prev;
                layout_windows(ui);
                ui_mark_dirty(ui, true);
            }
        } else if (wch == 1) {
            /* Ctrl+A */
            ui->cursor_byte = 0;
            ui_mark_dirty(ui, true);
        } else if (wch == 5) {
            /* Ctrl+E */
            ui->cursor_byte = ui->in_len;
            ui_mark_dirty(ui, true);
        } else if (wch == 21) {
            /* Ctrl+U */
            input_clear(ui);
            layout_windows(ui);
            ui_mark_dirty(ui, true);
        } else if (wch == 23) {
            /* Ctrl+W: delete previous word */
            if (ui->cursor_byte > 0) {
                size_t p = ui->cursor_byte;
                while (p > 0 && isspace((unsigned char)ui->in_buf[p - 1])) {
                    p = utf8_prev_char(ui->in_buf, p);
                }
                while (p > 0 && !isspace((unsigned char)ui->in_buf[p - 1])) {
                    p = utf8_prev_char(ui->in_buf, p);
                }
                size_t diff = ui->cursor_byte - p;
                memmove(ui->in_buf + p, ui->in_buf + ui->cursor_byte,
                        ui->in_len - ui->cursor_byte + 1);
                ui->in_len -= diff;
                ui->cursor_byte = p;
                layout_windows(ui);
                ui_mark_dirty(ui, true);
            }
        } else if (wch >= 0x20 && !(wch >= 0x7F && wch <= 0x9F)) {
            char utf8[4];
            size_t ulen = encode_utf8((uint32_t)wch, utf8);
            if (ulen > 0) {
                input_insert(ui, utf8, ulen);
                layout_windows(ui);
                ui_mark_dirty(ui, true);
            }
        }
    }
}

void ui_handle_gemini_event(ui_ctx_t *ui, const gemini_event_t *ev) {
    if (!ui || !ev) return;

    switch (ev->type) {
    case GEMINI_EV_THOUGHT_DELTA:
        if (ui->active_asst_msg && ev->text && ev->text_len > 0) {
            chat_store_append_thought(ui->store, ui->active_asst_msg,
                                      ev->text, ev->text_len);
        }
        ui->status = UI_STATE_THINKING;
        ui_mark_dirty(ui, false); /* 40ms frame coalesced */
        break;

    case GEMINI_EV_TEXT_DELTA:
        if (ui->active_asst_msg && ev->text && ev->text_len > 0) {
            chat_store_append_text(ui->store, ui->active_asst_msg,
                                   ev->text, ev->text_len);
        }
        ui->status = UI_STATE_STREAMING;
        ui_mark_dirty(ui, false); /* 40ms frame coalesced */
        break;

    case GEMINI_EV_STEP_STOP:
        ui_mark_dirty(ui, false);
        break;

    case GEMINI_EV_COMPLETED:
        if (ui->active_asst_msg) {
            chat_store_finish_streaming(ui->store, ui->active_asst_msg);
            ui->active_asst_msg = NULL;
        }
        /* Optional turn-end history save (never per-token) */
        chat_store_save_history(ui->store, ui->cfg->history_path);
        ui_set_status(ui, UI_STATE_IDLE, "");
        break;

    case GEMINI_EV_ERROR:
        if (ui->active_asst_msg) {
            if (ui->active_asst_msg->text_len == 0 &&
                ui->active_asst_msg->thought_len == 0) {
                const char *aborted = "[Перервано]";
                chat_store_append_text(ui->store, ui->active_asst_msg,
                                       aborted, strlen(aborted));
            }
            chat_store_finish_streaming(ui->store, ui->active_asst_msg);
            ui->active_asst_msg = NULL;
        }
        chat_store_add_msg(ui->store, MSG_ERROR,
                           ev->text ? ev->text : "Помилка API", false);
        if (ev->err_kind == GEMINI_ERR_AUTH) {
            n210_memzero(ui->key_input, sizeof(ui->key_input));
            ui->key_len = 0;
            ui->overlay = OVERLAY_KEY;
            snprintf(ui->key_err, sizeof(ui->key_err),
                     "Ключ відхилено (HTTP %d)", ev->http_code);
        }
        ui_set_status(ui, UI_STATE_ERROR, ev->text ? ev->text : "Помилка API");
        break;

    default:
        break;
    }
}

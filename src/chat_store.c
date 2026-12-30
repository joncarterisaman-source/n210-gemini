#include "chat_store.h"
#include "json.h"

#include <ctype.h>
#include <errno.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wchar.h>

/* Decode one UTF-8 codepoint from s[0..len-1]. Returns byte length (1..4). */
static size_t decode_utf8_cp(const char *s, size_t len, uint32_t *out_cp) {
    if (len == 0) {
        *out_cp = 0;
        return 0;
    }
    const unsigned char *p = (const unsigned char *)s;
    unsigned char b0 = p[0];

    if (b0 < 0x80) {
        *out_cp = b0;
        return 1;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF && len >= 2 && (p[1] & 0xC0) == 0x80) {
        *out_cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
        return 2;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF && len >= 3 &&
        (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        uint32_t cp = ((uint32_t)(b0 & 0x0F) << 12) |
                      ((uint32_t)(p[1] & 0x3F) << 6) |
                      (uint32_t)(p[2] & 0x3F);
        if (cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
            *out_cp = cp;
            return 3;
        }
    }
    if (b0 >= 0xF0 && b0 <= 0xF4 && len >= 4 &&
        (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
        (p[3] & 0xC0) == 0x80) {
        uint32_t cp = ((uint32_t)(b0 & 0x07) << 18) |
                      ((uint32_t)(p[1] & 0x3F) << 12) |
                      ((uint32_t)(p[2] & 0x3F) << 6) |
                      (uint32_t)(p[3] & 0x3F);
        if (cp >= 0x10000 && cp <= 0x10FFFF) {
            *out_cp = cp;
            return 4;
        }
    }

    *out_cp = 0xFFFD;
    return 1;
}

static int cp_width(uint32_t cp) {
    if (cp == '\t') return 4;
    if (cp < 0x20 || cp == 0x7F) return 0;
    if (cp >= 0x80 && cp < 0xA0) return 0;
    int w = wcwidth((wchar_t)cp);
    if (w < 0) return 1; /* Safe fallback if locale is C */
    return w;
}

size_t utf8_next_wrap(const char *s, size_t len, int max_cols,
                      int *out_cols, bool *out_wrapped) {
    if (out_cols) *out_cols = 0;
    if (out_wrapped) *out_wrapped = false;
    if (!s || len == 0 || max_cols <= 0) return 0;

    size_t pos = 0;
    int cols = 0;
    size_t last_space_end = 0;
    int last_space_cols = 0;
    bool hit_limit = false;

    while (pos < len) {
        uint32_t cp = 0;
        size_t clen = decode_utf8_cp(s + pos, len - pos, &cp);
        if (clen == 0) break;

        if (cp == '\n') {
            break;
        }

        int cw = cp_width(cp);
        if (cols + cw > max_cols) {
            if (pos == 0) {
                /* Always consume at least 1 codepoint so wrapper makes progress */
                pos += clen;
                cols += cw;
            }
            hit_limit = true;
            break;
        }

        pos += clen;
        cols += cw;
        if (cp == ' ' && pos < len && s[pos] != '\n') {
            last_space_end = pos;
            last_space_cols = cols;
        }
    }

    if (hit_limit && last_space_end > 0 && last_space_cols >= max_cols / 3) {
        pos = last_space_end;
        cols = last_space_cols;
    }

    if (out_cols) *out_cols = cols;
    if (out_wrapped) *out_wrapped = hit_limit;
    return pos;
}

static bool append_buf(char **buf, size_t *len, size_t *cap,
                       const char *data, size_t dlen) {
    if (dlen == 0) return true;
    size_t need = *len + dlen + 1;
    if (need > *cap) {
        size_t nc = *cap ? *cap : 128;
        while (nc < need) {
            if (nc > SIZE_MAX / 2) {
                nc = need;
                break;
            }
            nc *= 2;
        }
        char *nb = realloc(*buf, nc);
        if (!nb) return false;
        *buf = nb;
        *cap = nc;
    }
    memcpy(*buf + *len, data, dlen);
    *len += dlen;
    (*buf)[*len] = '\0';
    return true;
}

static bool msg_push_line(chat_msg_t *m, const wrapped_line_t *wl) {
    if (m->line_count == m->line_cap) {
        size_t nc = m->line_cap ? m->line_cap * 2 : 16;
        wrapped_line_t *nl = realloc(m->lines, nc * sizeof(wrapped_line_t));
        if (!nl) return false;
        m->lines = nl;
        m->line_cap = nc;
    }
    m->lines[m->line_count++] = *wl;
    return true;
}

static void msg_free(chat_msg_t *m) {
    if (!m) return;
    free(m->text);
    free(m->thought);
    free(m->lines);
    free(m);
}

void chat_store_init(chat_store_t *s) {
    memset(s, 0, sizeof(*s));
}

void chat_store_clear(chat_store_t *s) {
    if (!s) return;
    for (size_t i = 0; i < s->count; i++) {
        msg_free(s->msgs[i]);
        s->msgs[i] = NULL;
    }
    s->count = 0;
    s->total_code_blocks = 0;
}

void chat_store_free(chat_store_t *s) {
    chat_store_clear(s);
}

static void invalidate_all_after(chat_store_t *s) {
    for (size_t i = 0; i < s->count; i++) {
        s->msgs[i]->cached_width = 0;
    }
}

chat_msg_t *chat_store_add_msg(chat_store_t *s, msg_role_t role,
                               const char *text, bool streaming) {
    if (!s) return NULL;
    chat_msg_t *m = calloc(1, sizeof(chat_msg_t));
    if (!m) return NULL;
    m->role = role;
    m->streaming = streaming;

    if (text && *text) {
        if (!append_buf(&m->text, &m->text_len, &m->text_cap,
                        text, strlen(text))) {
            msg_free(m);
            return NULL;
        }
    }

    if (s->count == CHAT_MAX_MESSAGES) {
        msg_free(s->msgs[0]);
        memmove(&s->msgs[0], &s->msgs[1],
                (CHAT_MAX_MESSAGES - 1) * sizeof(chat_msg_t *));
        s->count--;
        invalidate_all_after(s);
    }

    s->msgs[s->count++] = m;
    return m;
}

static bool is_fence_line(const char *line, size_t len, bool *out_has_lang,
                          char *out_lang, size_t lang_cap) {
    size_t i = 0;
    while (i < len && i < 3 && line[i] == ' ') i++;
    if (i + 3 > len) return false;
    if (line[i] != '`' || line[i + 1] != '`' || line[i + 2] != '`') {
        return false;
    }
    i += 3;
    while (i < len && line[i] == ' ') i++;
    if (out_has_lang) *out_has_lang = false;
    if (out_lang && lang_cap > 0) out_lang[0] = '\0';

    if (i < len && line[i] != '\r' && line[i] != '\n') {
        size_t lstart = i;
        while (i < len && !isspace((unsigned char)line[i]) && line[i] != '`') {
            i++;
        }
        size_t llen = i - lstart;
        if (llen > 0 && out_lang && lang_cap > 1) {
            if (llen >= lang_cap) llen = lang_cap - 1;
            memcpy(out_lang, line + lstart, llen);
            out_lang[llen] = '\0';
            if (out_has_lang) *out_has_lang = true;
        }
    }
    return true;
}

static int wrap_plain_range(chat_msg_t *m, line_kind_t kind, line_src_t src,
                            const char *buf, size_t start_off, size_t line_len,
                            int avail_cols, uint16_t code_id, const char *lang) {
    if (avail_cols < 8) avail_cols = 8;
    if (line_len == 0) {
        wrapped_line_t wl;
        memset(&wl, 0, sizeof(wl));
        wl.kind = kind;
        wl.src = src;
        wl.off = (uint32_t)start_off;
        wl.len = 0;
        wl.code_id = code_id;
        if (lang) snprintf(wl.lang, sizeof(wl.lang), "%s", lang);
        msg_push_line(m, &wl);
        return 1;
    }

    int count = 0;
    size_t pos = 0;
    while (pos < line_len) {
        int cols = 0;
        bool wrapped = false;
        /* Reserve 1 col for soft-wrap indicator when wrapping */
        size_t take = utf8_next_wrap(buf + start_off + pos, line_len - pos,
                                     avail_cols > 12 ? avail_cols - 1 : avail_cols,
                                     &cols, &wrapped);
        if (take == 0) break;

        wrapped_line_t wl;
        memset(&wl, 0, sizeof(wl));
        wl.kind = kind;
        wl.src = src;
        wl.off = (uint32_t)(start_off + pos);
        wl.len = (uint16_t)(take > UINT16_MAX ? UINT16_MAX : take);
        wl.code_id = code_id;
        wl.soft_wrap = wrapped && (pos + take < line_len);
        if (lang) snprintf(wl.lang, sizeof(wl.lang), "%s", lang);
        msg_push_line(m, &wl);
        pos += take;
        count++;
    }
    return count;
}

static void wrap_text_tail(chat_msg_t *m, int width, int *io_code_counter) {
    int body_cols = width - 2; /* 2-space or "▎ " indent */
    int code_cols = width - 3; /* "│ " indent + border */
    if (body_cols < 10) body_cols = 10;
    if (code_cols < 10) code_cols = 10;

    m->line_count = m->text_last_hdr_line;
    size_t pos = m->text_parsed_off;
    bool in_code = m->tail_in_code;
    int cur_code_id = m->tail_code_id;
    char cur_lang[16];
    snprintf(cur_lang, sizeof(cur_lang), "%s", m->tail_lang);

    while (pos < m->text_len) {
        const char *nl = memchr(m->text + pos, '\n', m->text_len - pos);
        size_t line_end = nl ? (size_t)(nl - m->text) : m->text_len;
        size_t raw_len = line_end - pos;
        bool has_nl = (nl != NULL);

        /* Strip trailing \r if present */
        size_t vis_len = raw_len;
        if (vis_len > 0 && m->text[pos + vis_len - 1] == '\r') {
            vis_len--;
        }

        /* Save incremental checkpoint BEFORE processing a partial (non-nl) line */
        if (!has_nl) {
            m->text_parsed_off = pos;
            m->text_last_hdr_line = m->line_count;
            m->tail_in_code = in_code;
            m->tail_code_id = cur_code_id;
            snprintf(m->tail_lang, sizeof(m->tail_lang), "%s", cur_lang);
        }

        bool has_lang = false;
        char lang_tmp[16];
        if (is_fence_line(m->text + pos, vis_len, &has_lang, lang_tmp, sizeof(lang_tmp))) {
            if (!in_code) {
                in_code = true;
                (*io_code_counter)++;
                cur_code_id = *io_code_counter;
                snprintf(cur_lang, sizeof(cur_lang), "%s",
                         has_lang ? lang_tmp : "");

                wrapped_line_t hdr;
                memset(&hdr, 0, sizeof(hdr));
                hdr.kind = LINE_CODE_HDR;
                hdr.src = SRC_NONE;
                hdr.code_id = (uint16_t)cur_code_id;
                snprintf(hdr.lang, sizeof(hdr.lang), "%s", cur_lang);
                msg_push_line(m, &hdr);
            } else {
                in_code = false;
                wrapped_line_t ftr;
                memset(&ftr, 0, sizeof(ftr));
                ftr.kind = LINE_CODE_FTR;
                ftr.src = SRC_NONE;
                ftr.code_id = (uint16_t)cur_code_id;
                msg_push_line(m, &ftr);
                cur_lang[0] = '\0';
            }
        } else if (in_code) {
            wrap_plain_range(m, LINE_CODE, SRC_TEXT, m->text, pos, vis_len,
                             code_cols, (uint16_t)cur_code_id, cur_lang);
        } else {
            wrap_plain_range(m, LINE_TEXT, SRC_TEXT, m->text, pos, vis_len,
                             body_cols, 0, NULL);
        }

        if (has_nl) {
            pos = line_end + 1;
            m->text_parsed_off = pos;
            m->text_last_hdr_line = m->line_count;
            m->tail_in_code = in_code;
            m->tail_code_id = cur_code_id;
            snprintf(m->tail_lang, sizeof(m->tail_lang), "%s", cur_lang);
        } else {
            pos = line_end;
        }
    }

    if (m->text_len == 0) {
        m->text_parsed_off = 0;
        m->text_last_hdr_line = m->line_count;
        m->tail_in_code = in_code;
        m->tail_code_id = cur_code_id;
        snprintf(m->tail_lang, sizeof(m->tail_lang), "%s", cur_lang);
    }

    /* If message finished streaming with an unclosed fence, close visually */
    if (!m->streaming && in_code) {
        wrapped_line_t ftr;
        memset(&ftr, 0, sizeof(ftr));
        ftr.kind = LINE_CODE_FTR;
        ftr.src = SRC_NONE;
        ftr.code_id = (uint16_t)cur_code_id;
        msg_push_line(m, &ftr);
    }
}

static void rewrap_full_message(chat_msg_t *m, int width, bool show_thoughts,
                                bool ascii_mode, int *io_code_counter) {
    m->line_count = 0;
    m->cached_width = width;
    m->cached_show_thoughts = show_thoughts;
    m->cached_ascii = ascii_mode;
    m->cached_code_base = *io_code_counter;

    wrapped_line_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.kind = LINE_ROLE_HDR;
    hdr.src = SRC_NONE;
    msg_push_line(m, &hdr);

    if (show_thoughts && m->thought && m->thought_len > 0) {
        int tcols = width - 2;
        if (tcols < 10) tcols = 10;
        size_t pos = 0;
        while (pos < m->thought_len) {
            const char *nl = memchr(m->thought + pos, '\n', m->thought_len - pos);
            size_t line_end = nl ? (size_t)(nl - m->thought) : m->thought_len;
            size_t vis_len = line_end - pos;
            if (vis_len > 0 && m->thought[pos + vis_len - 1] == '\r') vis_len--;
            wrap_plain_range(m, LINE_THOUGHT, SRC_THOUGHT, m->thought, pos,
                             vis_len, tcols, 0, NULL);
            pos = nl ? line_end + 1 : line_end;
        }
    }

    m->text_parsed_off = 0;
    m->text_last_hdr_line = m->line_count;
    m->tail_in_code = false;
    m->tail_code_id = *io_code_counter;
    m->tail_lang[0] = '\0';

    wrap_text_tail(m, width, io_code_counter);

    if (!m->streaming) {
        wrapped_line_t blank;
        memset(&blank, 0, sizeof(blank));
        blank.kind = LINE_BLANK;
        msg_push_line(m, &blank);
    }
}

bool chat_store_append_text(chat_store_t *s, chat_msg_t *m,
                            const char *delta, size_t len) {
    if (!s || !m || !delta || len == 0) return true;
    if (!append_buf(&m->text, &m->text_len, &m->text_cap, delta, len)) {
        return false;
    }

    /* O(1) incremental wrap if this is the tail message and cache is warm */
    if (m->cached_width > 0 && s->count > 0 && s->msgs[s->count - 1] == m) {
        int counter = m->tail_code_id;
        wrap_text_tail(m, m->cached_width, &counter);
        s->total_code_blocks = counter;
    } else {
        m->cached_width = 0;
    }
    return true;
}

bool chat_store_append_thought(chat_store_t *s, chat_msg_t *m,
                               const char *delta, size_t len) {
    if (!s || !m || !delta || len == 0) return true;
    if (!append_buf(&m->thought, &m->thought_len, &m->thought_cap, delta, len)) {
        return false;
    }
    if (m->cached_show_thoughts) {
        m->cached_width = 0;
    }
    return true;
}

void chat_store_finish_streaming(chat_store_t *s, chat_msg_t *m) {
    (void)s;
    if (!m) return;
    m->streaming = false;
    m->cached_width = 0;
}

void chat_store_ensure_wrapped(chat_store_t *s, int width,
                               bool show_thoughts, bool ascii_mode) {
    if (!s || width <= 0) return;
    int code_counter = 0;
    bool force_downstream = false;

    for (size_t i = 0; i < s->count; i++) {
        chat_msg_t *m = s->msgs[i];
        if (!force_downstream &&
            m->cached_width == width &&
            m->cached_show_thoughts == show_thoughts &&
            m->cached_ascii == ascii_mode &&
            m->cached_code_base == code_counter) {
            /* Already cached: advance code_counter using tail_code_id */
            if (m->tail_code_id > code_counter) {
                code_counter = m->tail_code_id;
            }
        } else {
            force_downstream = true;
            rewrap_full_message(m, width, show_thoughts, ascii_mode,
                                &code_counter);
        }
    }
    s->total_code_blocks = code_counter;
}

size_t chat_store_total_lines(chat_store_t *s, int width,
                              bool show_thoughts, bool ascii_mode) {
    chat_store_ensure_wrapped(s, width, show_thoughts, ascii_mode);
    size_t total = 0;
    for (size_t i = 0; i < s->count; i++) {
        total += s->msgs[i]->line_count;
    }
    return total;
}

bool chat_store_get_line(const chat_store_t *s, size_t global_idx,
                         const chat_msg_t **out_msg,
                         const wrapped_line_t **out_line) {
    if (!s) return false;
    size_t off = global_idx;
    for (size_t i = 0; i < s->count; i++) {
        const chat_msg_t *m = s->msgs[i];
        if (off < m->line_count) {
            if (out_msg) *out_msg = m;
            if (out_line) *out_line = &m->lines[off];
            return true;
        }
        off -= m->line_count;
    }
    return false;
}

typedef struct {
    int target_id; /* <= 0 means count only / take last */
    int count;
    bool found;
    char lang[16];
    json_buf_t code;
} code_scan_t;

static void scan_msg_code_blocks(const chat_msg_t *m, code_scan_t *sc) {
    if (!m || !m->text || m->text_len == 0) return;

    size_t pos = 0;
    bool in_code = false;
    int cur_id = 0;
    char cur_lang[16] = "";
    json_buf_t cur_buf;
    json_buf_init(&cur_buf);

    while (pos < m->text_len) {
        const char *nl = memchr(m->text + pos, '\n', m->text_len - pos);
        size_t line_end = nl ? (size_t)(nl - m->text) : m->text_len;
        size_t vis_len = line_end - pos;
        if (vis_len > 0 && m->text[pos + vis_len - 1] == '\r') vis_len--;

        bool has_lang = false;
        char lang_tmp[16];
        if (is_fence_line(m->text + pos, vis_len, &has_lang,
                          lang_tmp, sizeof(lang_tmp))) {
            if (!in_code) {
                in_code = true;
                sc->count++;
                cur_id = sc->count;
                snprintf(cur_lang, sizeof(cur_lang), "%s",
                         has_lang ? lang_tmp : "");
                cur_buf.len = 0;
                if (cur_buf.data) cur_buf.data[0] = '\0';
            } else {
                in_code = false;
                if (sc->target_id <= 0 || sc->target_id == cur_id) {
                    sc->found = true;
                    snprintf(sc->lang, sizeof(sc->lang), "%s", cur_lang);
                    sc->code.len = 0;
                    if (sc->code.data) sc->code.data[0] = '\0';
                    json_buf_append_raw(&sc->code, cur_buf.data, cur_buf.len);
                    if (sc->target_id == cur_id) {
                        json_buf_free(&cur_buf);
                        return;
                    }
                }
            }
        } else if (in_code) {
            if (cur_buf.len > 0) json_buf_append_char(&cur_buf, '\n');
            json_buf_append_raw(&cur_buf, m->text + pos, vis_len);
        }

        pos = nl ? line_end + 1 : line_end;
    }

    if (in_code) {
        if (sc->target_id <= 0 || sc->target_id == cur_id) {
            sc->found = true;
            snprintf(sc->lang, sizeof(sc->lang), "%s", cur_lang);
            sc->code.len = 0;
            if (sc->code.data) sc->code.data[0] = '\0';
            json_buf_append_raw(&sc->code, cur_buf.data, cur_buf.len);
        }
    }
    json_buf_free(&cur_buf);
}

int chat_store_count_code_blocks(const chat_store_t *s) {
    if (!s) return 0;
    code_scan_t sc;
    memset(&sc, 0, sizeof(sc));
    sc.target_id = 0;
    json_buf_init(&sc.code);
    for (size_t i = 0; i < s->count; i++) {
        scan_msg_code_blocks(s->msgs[i], &sc);
    }
    json_buf_free(&sc.code);
    return sc.count;
}

bool chat_store_get_code_block(const chat_store_t *s, int idx_1_based,
                               chat_code_block_t *out) {
    if (!s || !out) return false;
    memset(out, 0, sizeof(*out));

    code_scan_t sc;
    memset(&sc, 0, sizeof(sc));
    sc.target_id = idx_1_based;
    json_buf_init(&sc.code);

    for (size_t i = 0; i < s->count; i++) {
        scan_msg_code_blocks(s->msgs[i], &sc);
        if (idx_1_based > 0 && sc.found) break;
    }

    if (!sc.found) {
        json_buf_free(&sc.code);
        return false;
    }

    out->id = (idx_1_based > 0) ? idx_1_based : sc.count;
    snprintf(out->lang, sizeof(out->lang), "%s", sc.lang);
    out->code = sc.code.data;
    out->code_len = sc.code.len;
    return true;
}

void chat_code_block_free(chat_code_block_t *cb) {
    if (!cb) return;
    free(cb->code);
    cb->code = NULL;
    cb->code_len = 0;
}

static bool mkdir_p_0700(const char *dir) {
    struct stat st;
    if (stat(dir, &st) == 0) return S_ISDIR(st.st_mode);
    if (errno != ENOENT) return false;

    char parent[4096];
    snprintf(parent, sizeof(parent), "%s", dir);
    char *slash = strrchr(parent, '/');
    if (slash && slash != parent) {
        *slash = '\0';
        mkdir_p_0700(parent);
    }
    return mkdir(dir, 0700) == 0 || errno == EEXIST;
}

bool chat_store_save_history(const chat_store_t *s, const char *path) {
    if (!s || !path || !*path) return false;

    char dir_copy[4096];
    snprintf(dir_copy, sizeof(dir_copy), "%s", path);
    char *dir = dirname(dir_copy);
    if (!mkdir_p_0700(dir)) return false;

    char tmp[4096];
    snprintf(tmp, sizeof(tmp), "%.3900s/.history.tmp.XXXXXX", dir);
    mode_t old = umask(0077);
    int fd = mkstemp(tmp);
    umask(old);
    if (fd < 0) return false;

    json_buf_t jb;
    json_buf_init(&jb);
    for (size_t i = 0; i < s->count; i++) {
        const chat_msg_t *m = s->msgs[i];
        const char *rname = "system";
        if (m->role == MSG_USER) rname = "user";
        else if (m->role == MSG_ASSISTANT) rname = "assistant";
        else if (m->role == MSG_ERROR) rname = "error";
        else if (m->role == MSG_GRAB) rname = "grab";

        json_buf_append_cstr(&jb, "{\"role\":");
        json_buf_append_str(&jb, rname);
        json_buf_append_cstr(&jb, ",\"text\":");
        json_buf_append_strn(&jb, m->text ? m->text : "", m->text_len);
        json_buf_append_cstr(&jb, "}\n");
    }

    bool ok = !jb.oom;
    if (ok && jb.len > 0) {
        size_t off = 0;
        while (off < jb.len) {
            ssize_t w = write(fd, jb.data + off, jb.len - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            off += (size_t)w;
        }
    }
    json_buf_free(&jb);
    close(fd);

    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

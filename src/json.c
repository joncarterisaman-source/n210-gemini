#include "json.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JSON_MAX_DEPTH 64

/* ---------------- JSON Builder ---------------- */

static bool json_buf_reserve(json_buf_t *b, size_t extra) {
    if (b->oom) return false;
    if (extra > SIZE_MAX - b->len - 1) {
        b->oom = true;
        return false;
    }
    size_t need = b->len + extra + 1;
    if (need <= b->cap) return true;
    size_t new_cap = b->cap ? b->cap : 128;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = need;
            break;
        }
        new_cap *= 2;
    }
    char *p = realloc(b->data, new_cap);
    if (!p) {
        b->oom = true;
        return false;
    }
    b->data = p;
    b->cap = new_cap;
    return true;
}

void json_buf_init(json_buf_t *b) {
    memset(b, 0, sizeof(*b));
    if (json_buf_reserve(b, 128)) {
        b->data[0] = '\0';
    }
}

void json_buf_free(json_buf_t *b) {
    if (!b) return;
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    b->oom = false;
}

bool json_buf_append_raw(json_buf_t *b, const char *s, size_t len) {
    if (len == 0) return !b->oom;
    if (!json_buf_reserve(b, len)) return false;
    memcpy(b->data + b->len, s, len);
    b->len += len;
    b->data[b->len] = '\0';
    return true;
}

bool json_buf_append_cstr(json_buf_t *b, const char *s) {
    if (!s) return true;
    return json_buf_append_raw(b, s, strlen(s));
}

bool json_buf_append_char(json_buf_t *b, char c) {
    return json_buf_append_raw(b, &c, 1);
}

static bool is_cont(unsigned char c) {
    return (c & 0xC0) == 0x80;
}

/* Validate one UTF-8 sequence starting at s[0..rem-1].
 * Returns sequence byte length (1..4) if valid, or 0 if invalid. */
static size_t valid_utf8_seq(const unsigned char *s, size_t rem) {
    if (rem == 0) return 0;
    unsigned char b0 = s[0];
    if (b0 < 0x80) return 1;

    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (rem >= 2 && is_cont(s[1])) return 2;
        return 0;
    }
    if (b0 == 0xE0) {
        if (rem >= 3 && s[1] >= 0xA0 && s[1] <= 0xBF && is_cont(s[2])) return 3;
        return 0;
    }
    if ((b0 >= 0xE1 && b0 <= 0xEC) || (b0 >= 0xEE && b0 <= 0xEF)) {
        if (rem >= 3 && is_cont(s[1]) && is_cont(s[2])) return 3;
        return 0;
    }
    if (b0 == 0xED) {
        /* Reject U+D800..U+DFFF surrogates */
        if (rem >= 3 && s[1] >= 0x80 && s[1] <= 0x9F && is_cont(s[2])) return 3;
        return 0;
    }
    if (b0 == 0xF0) {
        if (rem >= 4 && s[1] >= 0x90 && s[1] <= 0xBF &&
            is_cont(s[2]) && is_cont(s[3])) return 4;
        return 0;
    }
    if (b0 >= 0xF1 && b0 <= 0xF3) {
        if (rem >= 4 && is_cont(s[1]) && is_cont(s[2]) && is_cont(s[3])) return 4;
        return 0;
    }
    if (b0 == 0xF4) {
        if (rem >= 4 && s[1] >= 0x80 && s[1] <= 0x8F &&
            is_cont(s[2]) && is_cont(s[3])) return 4;
        return 0;
    }
    return 0;
}

bool json_buf_append_strn(json_buf_t *b, const char *s, size_t len) {
    static const char hex[] = "0123456789abcdef";
    static const char fffd[3] = { '\xEF', '\xBF', '\xBD' };

    if (!json_buf_append_char(b, '"')) return false;
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;

    while (i < len) {
        unsigned char c = p[i];
        if (c == '"') {
            if (!json_buf_append_raw(b, "\\\"", 2)) return false;
            i++;
        } else if (c == '\\') {
            if (!json_buf_append_raw(b, "\\\\", 2)) return false;
            i++;
        } else if (c == '\b') {
            if (!json_buf_append_raw(b, "\\b", 2)) return false;
            i++;
        } else if (c == '\f') {
            if (!json_buf_append_raw(b, "\\f", 2)) return false;
            i++;
        } else if (c == '\n') {
            if (!json_buf_append_raw(b, "\\n", 2)) return false;
            i++;
        } else if (c == '\r') {
            if (!json_buf_append_raw(b, "\\r", 2)) return false;
            i++;
        } else if (c == '\t') {
            if (!json_buf_append_raw(b, "\\t", 2)) return false;
            i++;
        } else if (c < 0x20) {
            char esc[6] = { '\\', 'u', '0', '0', hex[(c >> 4) & 0xF], hex[c & 0xF] };
            if (!json_buf_append_raw(b, esc, 6)) return false;
            i++;
        } else if (c < 0x80) {
            if (!json_buf_append_char(b, (char)c)) return false;
            i++;
        } else {
            size_t seq = valid_utf8_seq(p + i, len - i);
            if (seq > 0) {
                if (!json_buf_append_raw(b, (const char *)(p + i), seq)) return false;
                i += seq;
            } else {
                if (!json_buf_append_raw(b, fffd, 3)) return false;
                i++;
            }
        }
    }

    return json_buf_append_char(b, '"');
}

bool json_buf_append_str(json_buf_t *b, const char *s) {
    if (!s) return json_buf_append_cstr(b, "\"\"");
    return json_buf_append_strn(b, s, strlen(s));
}

/* ---------------- JSON Parser ---------------- */

typedef struct {
    const char *src;
    size_t len;
    size_t pos;
    int depth;
} jparse_t;

static void skip_ws(jparse_t *p) {
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            p->pos++;
        } else {
            break;
        }
    }
}

static json_val_t *alloc_val(json_type_t t) {
    json_val_t *v = calloc(1, sizeof(json_val_t));
    if (v) v->type = t;
    return v;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool parse_hex4(jparse_t *p, uint32_t *out) {
    if (p->pos + 4 > p->len) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int d = hex_val(p->src[p->pos + (size_t)i]);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    p->pos += 4;
    *out = v;
    return true;
}

static bool append_utf8_cp(json_buf_t *b, uint32_t cp) {
    char out[4];
    size_t n = 0;
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        n = 1;
    } else if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp <= 0xFFFF) {
        if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else if (cp <= 0x10FFFF) {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    } else {
        return append_utf8_cp(b, 0xFFFD);
    }
    return json_buf_append_raw(b, out, n);
}

static bool parse_string_raw(jparse_t *p, char **out_str, size_t *out_len) {
    if (p->pos >= p->len || p->src[p->pos] != '"') return false;
    p->pos++;

    json_buf_t buf;
    json_buf_init(&buf);
    if (buf.oom) return false;

    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos];
        if (c == '"') {
            p->pos++;
            *out_str = buf.data;
            if (out_len) *out_len = buf.len;
            return true;
        }
        if (c < 0x20) {
            /* Unescaped control char in JSON string */
            json_buf_free(&buf);
            return false;
        }
        if (c == '\\') {
            p->pos++;
            if (p->pos >= p->len) {
                json_buf_free(&buf);
                return false;
            }
            char esc = p->src[p->pos++];
            switch (esc) {
            case '"':  json_buf_append_char(&buf, '"'); break;
            case '\\': json_buf_append_char(&buf, '\\'); break;
            case '/':  json_buf_append_char(&buf, '/'); break;
            case 'b':  json_buf_append_char(&buf, '\b'); break;
            case 'f':  json_buf_append_char(&buf, '\f'); break;
            case 'n':  json_buf_append_char(&buf, '\n'); break;
            case 'r':  json_buf_append_char(&buf, '\r'); break;
            case 't':  json_buf_append_char(&buf, '\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (!parse_hex4(p, &cp)) {
                    json_buf_free(&buf);
                    return false;
                }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    /* High surrogate: check for \uDC00..\uDFFF */
                    if (p->pos + 6 <= p->len &&
                        p->src[p->pos] == '\\' && p->src[p->pos + 1] == 'u') {
                        size_t saved = p->pos;
                        p->pos += 2;
                        uint32_t low = 0;
                        if (parse_hex4(p, &low) && low >= 0xDC00 && low <= 0xDFFF) {
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        } else {
                            p->pos = saved;
                            cp = 0xFFFD;
                        }
                    } else {
                        cp = 0xFFFD;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    /* Unpaired low surrogate */
                    cp = 0xFFFD;
                }
                append_utf8_cp(&buf, cp);
                break;
            }
            default:
                json_buf_free(&buf);
                return false;
            }
        } else if (c < 0x80) {
            json_buf_append_char(&buf, (char)c);
            p->pos++;
        } else {
            size_t seq = valid_utf8_seq((const unsigned char *)(p->src + p->pos),
                                        p->len - p->pos);
            if (seq > 0) {
                json_buf_append_raw(&buf, p->src + p->pos, seq);
                p->pos += seq;
            } else {
                append_utf8_cp(&buf, 0xFFFD);
                p->pos++;
            }
        }
        if (buf.oom) {
            json_buf_free(&buf);
            return false;
        }
    }

    json_buf_free(&buf);
    return false;
}

static json_val_t *parse_value(jparse_t *p);

static json_val_t *parse_number(jparse_t *p) {
    size_t start = p->pos;
    if (p->pos < p->len && p->src[p->pos] == '-') p->pos++;
    if (p->pos >= p->len || !isdigit((unsigned char)p->src[p->pos])) return NULL;

    if (p->src[p->pos] == '0') {
        p->pos++;
    } else {
        while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) p->pos++;
    }

    bool is_float = false;
    if (p->pos < p->len && p->src[p->pos] == '.') {
        is_float = true;
        p->pos++;
        if (p->pos >= p->len || !isdigit((unsigned char)p->src[p->pos])) return NULL;
        while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) p->pos++;
    }
    if (p->pos < p->len && (p->src[p->pos] == 'e' || p->src[p->pos] == 'E')) {
        is_float = true;
        p->pos++;
        if (p->pos < p->len && (p->src[p->pos] == '+' || p->src[p->pos] == '-')) p->pos++;
        if (p->pos >= p->len || !isdigit((unsigned char)p->src[p->pos])) return NULL;
        while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) p->pos++;
    }

    size_t nlen = p->pos - start;
    char stack_buf[64];
    char *tmp = stack_buf;
    if (nlen >= sizeof(stack_buf)) {
        tmp = malloc(nlen + 1);
        if (!tmp) return NULL;
    }
    memcpy(tmp, p->src + start, nlen);
    tmp[nlen] = '\0';

    errno = 0;
    char *endp = NULL;
    double d = strtod(tmp, &endp);
    bool ok = (endp == tmp + nlen) && !isnan(d);

    bool has_int = false;
    int64_t iv = 0;
    if (ok && !is_float) {
        errno = 0;
        char *iend = NULL;
        long long ll = strtoll(tmp, &iend, 10);
        if (errno == 0 && iend == tmp + nlen) {
            has_int = true;
            iv = (int64_t)ll;
        }
    }

    if (tmp != stack_buf) free(tmp);
    if (!ok) return NULL;

    json_val_t *v = alloc_val(JSON_NUMBER);
    if (!v) return NULL;
    v->u.num.num_val = d;
    v->u.num.has_int = has_int;
    if (has_int) {
        v->u.num.int_val = iv;
    } else if (isfinite(d) &&
               d >= -9223372036854775808.0 &&
               d < 9223372036854775808.0) {
        v->u.num.int_val = (int64_t)d;
    } else {
        v->u.num.int_val = 0;
    }
    return v;
}

static json_val_t *parse_array(jparse_t *p) {
    if (p->depth >= JSON_MAX_DEPTH) return NULL;
    p->depth++;
    p->pos++; /* '[' */
    skip_ws(p);

    json_val_t *arr = alloc_val(JSON_ARRAY);
    if (!arr) {
        p->depth--;
        return NULL;
    }

    if (p->pos < p->len && p->src[p->pos] == ']') {
        p->pos++;
        p->depth--;
        return arr;
    }

    for (;;) {
        skip_ws(p);
        json_val_t *item = parse_value(p);
        if (!item) {
            json_free(arr);
            p->depth--;
            return NULL;
        }
        if (arr->u.arr.len == arr->u.arr.cap) {
            size_t nc = arr->u.arr.cap ? arr->u.arr.cap * 2 : 8;
            json_val_t **ni = realloc(arr->u.arr.items, nc * sizeof(json_val_t *));
            if (!ni) {
                json_free(item);
                json_free(arr);
                p->depth--;
                return NULL;
            }
            arr->u.arr.items = ni;
            arr->u.arr.cap = nc;
        }
        arr->u.arr.items[arr->u.arr.len++] = item;

        skip_ws(p);
        if (p->pos >= p->len) {
            json_free(arr);
            p->depth--;
            return NULL;
        }
        if (p->src[p->pos] == ']') {
            p->pos++;
            p->depth--;
            return arr;
        }
        if (p->src[p->pos] != ',') {
            json_free(arr);
            p->depth--;
            return NULL;
        }
        p->pos++;
    }
}

static json_val_t *parse_object(jparse_t *p) {
    if (p->depth >= JSON_MAX_DEPTH) return NULL;
    p->depth++;
    p->pos++; /* '{' */
    skip_ws(p);

    json_val_t *obj = alloc_val(JSON_OBJECT);
    if (!obj) {
        p->depth--;
        return NULL;
    }

    if (p->pos < p->len && p->src[p->pos] == '}') {
        p->pos++;
        p->depth--;
        return obj;
    }

    for (;;) {
        skip_ws(p);
        char *key = NULL;
        if (!parse_string_raw(p, &key, NULL)) {
            json_free(obj);
            p->depth--;
            return NULL;
        }
        skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') {
            free(key);
            json_free(obj);
            p->depth--;
            return NULL;
        }
        p->pos++;
        skip_ws(p);

        json_val_t *val = parse_value(p);
        if (!val) {
            free(key);
            json_free(obj);
            p->depth--;
            return NULL;
        }

        if (obj->u.obj.len == obj->u.obj.cap) {
            size_t nc = obj->u.obj.cap ? obj->u.obj.cap * 2 : 8;
            json_kv_t *ne = realloc(obj->u.obj.entries, nc * sizeof(json_kv_t));
            if (!ne) {
                free(key);
                json_free(val);
                json_free(obj);
                p->depth--;
                return NULL;
            }
            obj->u.obj.entries = ne;
            obj->u.obj.cap = nc;
        }
        obj->u.obj.entries[obj->u.obj.len].key = key;
        obj->u.obj.entries[obj->u.obj.len].val = val;
        obj->u.obj.len++;

        skip_ws(p);
        if (p->pos >= p->len) {
            json_free(obj);
            p->depth--;
            return NULL;
        }
        if (p->src[p->pos] == '}') {
            p->pos++;
            p->depth--;
            return obj;
        }
        if (p->src[p->pos] != ',') {
            json_free(obj);
            p->depth--;
            return NULL;
        }
        p->pos++;
    }
}

static json_val_t *parse_value(jparse_t *p) {
    skip_ws(p);
    if (p->pos >= p->len) return NULL;
    char c = p->src[p->pos];

    if (c == '"') {
        char *s = NULL;
        size_t slen = 0;
        if (!parse_string_raw(p, &s, &slen)) return NULL;
        json_val_t *v = alloc_val(JSON_STRING);
        if (!v) {
            free(s);
            return NULL;
        }
        v->u.str.ptr = s;
        v->u.str.len = slen;
        return v;
    }
    if (c == '{') return parse_object(p);
    if (c == '[') return parse_array(p);
    if (c == 't') {
        if (p->pos + 4 <= p->len && memcmp(p->src + p->pos, "true", 4) == 0) {
            p->pos += 4;
            json_val_t *v = alloc_val(JSON_BOOL);
            if (v) v->u.bool_val = true;
            return v;
        }
        return NULL;
    }
    if (c == 'f') {
        if (p->pos + 5 <= p->len && memcmp(p->src + p->pos, "false", 5) == 0) {
            p->pos += 5;
            json_val_t *v = alloc_val(JSON_BOOL);
            if (v) v->u.bool_val = false;
            return v;
        }
        return NULL;
    }
    if (c == 'n') {
        if (p->pos + 4 <= p->len && memcmp(p->src + p->pos, "null", 4) == 0) {
            p->pos += 4;
            return alloc_val(JSON_NULL);
        }
        return NULL;
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        return parse_number(p);
    }
    return NULL;
}

bool json_parse(const char *src, size_t len, json_val_t **out) {
    if (!src || !out) return false;
    *out = NULL;
    jparse_t p = { .src = src, .len = len, .pos = 0, .depth = 0 };
    json_val_t *v = parse_value(&p);
    if (!v) return false;
    skip_ws(&p);
    if (p.pos != p.len) {
        json_free(v);
        return false;
    }
    *out = v;
    return true;
}

void json_free(json_val_t *v) {
    if (!v) return;
    switch (v->type) {
    case JSON_STRING:
        free(v->u.str.ptr);
        break;
    case JSON_ARRAY:
        for (size_t i = 0; i < v->u.arr.len; i++) {
            json_free(v->u.arr.items[i]);
        }
        free(v->u.arr.items);
        break;
    case JSON_OBJECT:
        for (size_t i = 0; i < v->u.obj.len; i++) {
            free(v->u.obj.entries[i].key);
            json_free(v->u.obj.entries[i].val);
        }
        free(v->u.obj.entries);
        break;
    default:
        break;
    }
    free(v);
}

const json_val_t *json_obj_get(const json_val_t *obj, const char *key) {
    if (!obj || obj->type != JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->u.obj.len; i++) {
        if (strcmp(obj->u.obj.entries[i].key, key) == 0) {
            return obj->u.obj.entries[i].val;
        }
    }
    return NULL;
}

const char *json_obj_get_str(const json_val_t *obj, const char *key) {
    const json_val_t *v = json_obj_get(obj, key);
    if (v && v->type == JSON_STRING) return v->u.str.ptr;
    return NULL;
}

int64_t json_obj_get_int(const json_val_t *obj, const char *key, int64_t def) {
    const json_val_t *v = json_obj_get(obj, key);
    if (v && v->type == JSON_NUMBER) return v->u.num.int_val;
    return def;
}

bool json_obj_get_bool(const json_val_t *obj, const char *key, bool def) {
    const json_val_t *v = json_obj_get(obj, key);
    if (v && v->type == JSON_BOOL) return v->u.bool_val;
    return def;
}

size_t json_arr_len(const json_val_t *arr) {
    if (!arr || arr->type != JSON_ARRAY) return 0;
    return arr->u.arr.len;
}

const json_val_t *json_arr_get(const json_val_t *arr, size_t idx) {
    if (!arr || arr->type != JSON_ARRAY || idx >= arr->u.arr.len) return NULL;
    return arr->u.arr.items[idx];
}

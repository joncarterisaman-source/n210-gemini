#include "gemini_api.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>

#define GEMINI_ERR_BODY_CAP (32 * 1024)
#define GEMINI_SSE_BUF_CAP  (8 * 1024 * 1024)

static bool ci_contains(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return false;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

bool gemini_global_init(void) {
    return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
}

void gemini_global_cleanup(void) {
    curl_global_cleanup();
}

/* ---------------- SSE Parser ---------------- */

void gemini_sse_init(gemini_sse_t *sse) {
    memset(sse, 0, sizeof(*sse));
    json_buf_init(&sse->line_buf);
    json_buf_init(&sse->event_type);
    json_buf_init(&sse->data_buf);
}

void gemini_sse_reset(gemini_sse_t *sse) {
    if (!sse) return;
    sse->line_buf.len = 0;
    if (sse->line_buf.data) sse->line_buf.data[0] = '\0';
    sse->event_type.len = 0;
    if (sse->event_type.data) sse->event_type.data[0] = '\0';
    sse->data_buf.len = 0;
    if (sse->data_buf.data) sse->data_buf.data[0] = '\0';
    sse->pending_cr = false;
    sse->has_data = false;
}

void gemini_sse_free(gemini_sse_t *sse) {
    if (!sse) return;
    json_buf_free(&sse->line_buf);
    json_buf_free(&sse->event_type);
    json_buf_free(&sse->data_buf);
    sse->pending_cr = false;
    sse->has_data = false;
}

static void sse_dispatch_event(gemini_sse_t *sse, gemini_sse_raw_cb raw_cb,
                               void *userdata) {
    if (sse->has_data && raw_cb) {
        const char *ev = (sse->event_type.len > 0 && sse->event_type.data)
                             ? sse->event_type.data
                             : "";
        const char *dt = sse->data_buf.data ? sse->data_buf.data : "";
        raw_cb(ev, dt, sse->data_buf.len, userdata);
    }
    sse->event_type.len = 0;
    if (sse->event_type.data) sse->event_type.data[0] = '\0';
    sse->data_buf.len = 0;
    if (sse->data_buf.data) sse->data_buf.data[0] = '\0';
    sse->has_data = false;
}

static void sse_process_line(gemini_sse_t *sse, gemini_sse_raw_cb raw_cb,
                             void *userdata) {
    const char *line = sse->line_buf.data ? sse->line_buf.data : "";
    size_t len = sse->line_buf.len;

    if (len == 0) {
        sse_dispatch_event(sse, raw_cb, userdata);
        return;
    }

    if (line[0] == ':') {
        /* SSE comment / :keepalive */
        sse->line_buf.len = 0;
        if (sse->line_buf.data) sse->line_buf.data[0] = '\0';
        return;
    }

    const char *colon = memchr(line, ':', len);
    const char *field = line;
    size_t field_len = len;
    const char *val = "";
    size_t val_len = 0;

    if (colon) {
        field_len = (size_t)(colon - line);
        val = colon + 1;
        val_len = len - field_len - 1;
        if (val_len > 0 && val[0] == ' ') {
            val++;
            val_len--;
        }
    }

    if (field_len == 5 && memcmp(field, "event", 5) == 0) {
        sse->event_type.len = 0;
        if (sse->event_type.data) sse->event_type.data[0] = '\0';
        if (val_len <= 1024) {
            json_buf_append_raw(&sse->event_type, val, val_len);
        }
    } else if (field_len == 4 && memcmp(field, "data", 4) == 0) {
        size_t extra = sse->has_data ? (val_len + 1) : val_len;
        if (sse->data_buf.len + extra <= GEMINI_SSE_BUF_CAP) {
            if (sse->has_data) {
                json_buf_append_char(&sse->data_buf, '\n');
            }
            json_buf_append_raw(&sse->data_buf, val, val_len);
            sse->has_data = true;
        }
    }

    sse->line_buf.len = 0;
    if (sse->line_buf.data) sse->line_buf.data[0] = '\0';
}

void gemini_sse_feed(gemini_sse_t *sse, const char *chunk, size_t len,
                     gemini_sse_raw_cb raw_cb, void *userdata) {
    if (!sse || !chunk || len == 0) return;

    for (size_t i = 0; i < len; i++) {
        char ch = chunk[i];
        if (sse->pending_cr) {
            sse->pending_cr = false;
            if (ch == '\n') {
                sse_process_line(sse, raw_cb, userdata);
                continue;
            }
            /* Bare \r followed by non-\n: treat \r as line end */
            sse_process_line(sse, raw_cb, userdata);
        }

        if (ch == '\r') {
            sse->pending_cr = true;
        } else if (ch == '\n') {
            sse_process_line(sse, raw_cb, userdata);
        } else if (sse->line_buf.len < GEMINI_SSE_BUF_CAP) {
            json_buf_append_char(&sse->line_buf, ch);
        }
    }
}

void gemini_sse_flush(gemini_sse_t *sse, gemini_sse_raw_cb raw_cb,
                      void *userdata) {
    if (!sse) return;
    if (sse->pending_cr || sse->line_buf.len > 0) {
        sse->pending_cr = false;
        if (sse->line_buf.len > 0) {
            sse_process_line(sse, raw_cb, userdata);
        }
    }
    if (sse->has_data) {
        sse_dispatch_event(sse, raw_cb, userdata);
    }
}

/* ---------------- Interactions API Event Mapping ---------------- */

static void emit_ev(gemini_client_t *c, const gemini_event_t *ev) {
    if (c && c->cb) {
        c->cb(ev, c->userdata);
    }
}

static void emit_text(gemini_client_t *c, gemini_ev_type_t type, const char *txt) {
    if (!txt || !*txt) return;
    gemini_event_t ev = {
        .type = type,
        .text = txt,
        .text_len = strlen(txt),
        .total_tokens = 0,
        .err_kind = GEMINI_ERR_NONE,
        .http_code = 0
    };
    emit_ev(c, &ev);
}

static void emit_thought_val(gemini_client_t *c, const json_val_t *v) {
    if (!v) return;
    if (v->type == JSON_STRING) {
        emit_text(c, GEMINI_EV_THOUGHT_DELTA, v->u.str.ptr);
    } else if (v->type == JSON_OBJECT) {
        const json_val_t *th = json_obj_get(v, "thought");
        if (th) {
            emit_thought_val(c, th);
            return;
        }
        const json_val_t *ts = json_obj_get(v, "thought_summary");
        if (ts) {
            emit_thought_val(c, ts);
            return;
        }
        const json_val_t *sum = json_obj_get(v, "summary");
        if (sum) {
            emit_thought_val(c, sum);
            return;
        }
        const char *t = json_obj_get_str(v, "text");
        if (t) {
            emit_text(c, GEMINI_EV_THOUGHT_DELTA, t);
            return;
        }
        const json_val_t *content = json_obj_get(v, "content");
        if (content) emit_thought_val(c, content);
    } else if (v->type == JSON_ARRAY) {
        size_t n = json_arr_len(v);
        for (size_t i = 0; i < n; i++) {
            emit_thought_val(c, json_arr_get(v, i));
        }
    }
}

static bool is_thought_type(const char *t) {
    return t && (strcmp(t, "thought") == 0 || strcmp(t, "thought_summary") == 0);
}

static void handle_content_item(gemini_client_t *c, const json_val_t *item,
                                bool is_thought_step) {
    if (!item) return;
    if (item->type == JSON_STRING) {
        emit_text(c, is_thought_step ? GEMINI_EV_THOUGHT_DELTA : GEMINI_EV_TEXT_DELTA,
                  item->u.str.ptr);
        return;
    }
    if (item->type != JSON_OBJECT) return;

    const char *ctype = json_obj_get_str(item, "type");
    if (is_thought_step || is_thought_type(ctype)) {
        emit_thought_val(c, item);
    } else {
        const char *t = json_obj_get_str(item, "text");
        if (t) emit_text(c, GEMINI_EV_TEXT_DELTA, t);
        const json_val_t *th = json_obj_get(item, "thought");
        if (th) emit_thought_val(c, th);
        const json_val_t *ts = json_obj_get(item, "thought_summary");
        if (ts) emit_thought_val(c, ts);
    }
}

static void handle_content_array(gemini_client_t *c, const json_val_t *arr,
                                 bool is_thought_step) {
    if (!arr || arr->type != JSON_ARRAY) return;
    size_t n = json_arr_len(arr);
    for (size_t i = 0; i < n; i++) {
        handle_content_item(c, json_arr_get(arr, i), is_thought_step);
    }
}

void gemini_handle_sse_json(gemini_client_t *c, const char *event_type,
                            const char *data, size_t data_len) {
    if (!c || !data || data_len == 0) return;

    /* Ignore SSE [DONE] sentinel if any */
    if (data_len == 6 && memcmp(data, "[DONE]", 6) == 0) return;

    json_val_t *root = NULL;
    if (!json_parse(data, data_len, &root) || !root) {
        return;
    }
    if (root->type != JSON_OBJECT) {
        json_free(root);
        return;
    }

    const char *ev_name = event_type && *event_type ? event_type : NULL;
    if (!ev_name) ev_name = json_obj_get_str(root, "event_type");
    if (!ev_name) ev_name = json_obj_get_str(root, "type");
    if (!ev_name) ev_name = "";

    if (strcmp(ev_name, "interaction.created") == 0) {
        const json_val_t *inter = json_obj_get(root, "interaction");
        const char *id = inter ? json_obj_get_str(inter, "id") : NULL;
        if (!id) id = json_obj_get_str(root, "id");
        if (id && *id) {
            snprintf(c->pending_id, sizeof(c->pending_id), "%s", id);
        }
    } else if (strcmp(ev_name, "step.start") == 0) {
        const json_val_t *step = json_obj_get(root, "step");
        if (!step) step = root;
        const char *stype = json_obj_get_str(step, "type");
        bool thought_step = is_thought_type(stype);

        const json_val_t *content = json_obj_get(step, "content");
        if (content) {
            if (content->type == JSON_ARRAY) {
                handle_content_array(c, content, thought_step);
            } else if (content->type == JSON_OBJECT) {
                handle_content_item(c, content, thought_step);
            } else if (content->type == JSON_STRING) {
                emit_text(c, thought_step ? GEMINI_EV_THOUGHT_DELTA : GEMINI_EV_TEXT_DELTA,
                          content->u.str.ptr);
            }
        }
        const char *txt = json_obj_get_str(step, "text");
        if (txt) {
            emit_text(c, thought_step ? GEMINI_EV_THOUGHT_DELTA : GEMINI_EV_TEXT_DELTA,
                      txt);
        }
        const json_val_t *th = json_obj_get(step, "thought");
        if (th) emit_thought_val(c, th);
        const json_val_t *ts = json_obj_get(step, "thought_summary");
        if (ts) emit_thought_val(c, ts);
        if (thought_step) {
            const json_val_t *sum = json_obj_get(step, "summary");
            if (sum) emit_thought_val(c, sum);
        }
    } else if (strcmp(ev_name, "step.delta") == 0) {
        const json_val_t *delta = json_obj_get(root, "delta");
        if (!delta) {
            const json_val_t *step = json_obj_get(root, "step");
            delta = step ? json_obj_get(step, "delta") : NULL;
        }
        if (!delta) delta = root;

        const char *dtype = json_obj_get_str(delta, "type");
        bool thought_delta = is_thought_type(dtype);

        const char *txt = json_obj_get_str(delta, "text");
        if (txt) {
            emit_text(c, thought_delta ? GEMINI_EV_THOUGHT_DELTA : GEMINI_EV_TEXT_DELTA,
                      txt);
        }

        const json_val_t *dcontent = json_obj_get(delta, "content");
        if (dcontent) {
            if (dcontent->type == JSON_ARRAY) {
                handle_content_array(c, dcontent, thought_delta);
            } else if (dcontent->type == JSON_OBJECT) {
                handle_content_item(c, dcontent, thought_delta);
            } else if (dcontent->type == JSON_STRING) {
                emit_text(c, thought_delta ? GEMINI_EV_THOUGHT_DELTA : GEMINI_EV_TEXT_DELTA,
                          dcontent->u.str.ptr);
            }
        }

        const json_val_t *ts = json_obj_get(delta, "thought_summary");
        if (ts) emit_thought_val(c, ts);
        const json_val_t *th = json_obj_get(delta, "thought");
        if (th) emit_thought_val(c, th);
        if (thought_delta) {
            const json_val_t *sum = json_obj_get(delta, "summary");
            if (sum) emit_thought_val(c, sum);
        }
    } else if (strcmp(ev_name, "step.stop") == 0) {
        gemini_event_t ev = { .type = GEMINI_EV_STEP_STOP };
        emit_ev(c, &ev);
    } else if (strcmp(ev_name, "interaction.completed") == 0) {
        const json_val_t *inter = json_obj_get(root, "interaction");
        if (!inter) inter = root;

        const char *status = json_obj_get_str(inter, "status");
        if (!status) status = json_obj_get_str(root, "status");

        const char *cid = json_obj_get_str(inter, "id");
        if (!cid) cid = json_obj_get_str(root, "id");

        const json_val_t *usage = json_obj_get(inter, "usage");
        if (!usage) usage = json_obj_get(root, "usage");
        int64_t total_tok = 0;
        if (usage) {
            total_tok = json_obj_get_int(usage, "total_tokens", 0);
            if (total_tok <= 0) {
                int64_t in_t = json_obj_get_int(usage, "input_tokens", 0);
                int64_t out_t = json_obj_get_int(usage, "output_tokens", 0);
                total_tok = in_t + out_t;
            }
        }
        if (total_tok > 0) {
            c->last_total_tokens = total_tok;
        }

        if (!status || strcmp(status, "completed") == 0) {
            if (c->pending_id[0] != '\0') {
                snprintf(c->previous_interaction_id,
                         sizeof(c->previous_interaction_id), "%s", c->pending_id);
            } else if (cid && *cid) {
                snprintf(c->previous_interaction_id,
                         sizeof(c->previous_interaction_id), "%s", cid);
            }
            c->pending_id[0] = '\0';

            c->completed_emitted = true;
            gemini_event_t ev = {
                .type = GEMINI_EV_COMPLETED,
                .total_tokens = c->last_total_tokens
            };
            emit_ev(c, &ev);
        } else {
            /* Do NOT commit pending_id if status != "completed" */
            c->pending_id[0] = '\0';
            c->completed_emitted = true;
            const json_val_t *err = json_obj_get(inter, "error");
            if (!err) err = json_obj_get(root, "error");
            const char *emsg = err ? json_obj_get_str(err, "message") : NULL;
            if (!emsg && status) emsg = status;
            if (!emsg) emsg = "Взаємодія не завершилась";

            gemini_event_t ev = {
                .type = GEMINI_EV_ERROR,
                .text = emsg,
                .text_len = strlen(emsg),
                .err_kind = GEMINI_ERR_HTTP
            };
            emit_ev(c, &ev);
        }
    } else if (strcmp(ev_name, "interaction.failed") == 0 ||
               strcmp(ev_name, "error") == 0) {
        c->pending_id[0] = '\0';
        c->completed_emitted = true;
        const json_val_t *err = json_obj_get(root, "error");
        const char *emsg = err ? json_obj_get_str(err, "message") : NULL;
        if (!emsg) emsg = json_obj_get_str(root, "message");
        if (!emsg) emsg = "Помилка потоку Gemini";

        gemini_event_t ev = {
            .type = GEMINI_EV_ERROR,
            .text = emsg,
            .text_len = strlen(emsg),
            .err_kind = GEMINI_ERR_HTTP
        };
        emit_ev(c, &ev);
    }

    json_free(root);
}

static void sse_raw_dispatch(const char *event_type, const char *data,
                             size_t data_len, void *userdata) {
    gemini_client_t *c = (gemini_client_t *)userdata;
    gemini_handle_sse_json(c, event_type, data, data_len);
}

/* ---------------- HTTP Error Extraction ---------------- */

gemini_err_kind_t gemini_parse_http_error(long http_code, const char *body,
                                          size_t body_len, char *out_msg,
                                          size_t out_cap) {
    gemini_err_kind_t kind = GEMINI_ERR_HTTP;
    if (http_code == 401 || http_code == 403) {
        kind = GEMINI_ERR_AUTH;
    } else if (http_code == 429) {
        kind = GEMINI_ERR_RATE_LIMIT;
    }

    char parsed_msg[384];
    parsed_msg[0] = '\0';

    if (body && body_len > 0) {
        json_val_t *root = NULL;
        if (json_parse(body, body_len, &root) && root) {
            const json_val_t *obj = root;
            if (root->type == JSON_ARRAY && json_arr_len(root) > 0) {
                obj = json_arr_get(root, 0);
            }
            const json_val_t *err = json_obj_get(obj, "error");
            if (!err) err = obj;
            const char *msg = json_obj_get_str(err, "message");
            const char *st = json_obj_get_str(err, "status");
            if (msg && *msg) {
                snprintf(parsed_msg, sizeof(parsed_msg), "%s", msg);
            } else if (st && *st) {
                snprintf(parsed_msg, sizeof(parsed_msg), "%s", st);
            }
            json_free(root);
        }
    }

    if ((http_code == 400 || http_code == 404 || http_code == 410) &&
        parsed_msg[0] != '\0') {
        if (ci_contains(parsed_msg, "previous_interaction_id") ||
            ci_contains(parsed_msg, "interaction") ||
            ci_contains(parsed_msg, "not found") ||
            ci_contains(parsed_msg, "expired")) {
            kind = GEMINI_ERR_EXPIRED_ID;
        }
    }

    if (out_msg && out_cap > 0) {
        if (kind == GEMINI_ERR_AUTH) {
            snprintf(out_msg, out_cap,
                     "HTTP %ld: невірний або заблокований API-ключ (F7 /key). %s",
                     http_code, parsed_msg);
        } else if (kind == GEMINI_ERR_RATE_LIMIT) {
            snprintf(out_msg, out_cap,
                     "HTTP 429: перевищено ліміт запитів. %s", parsed_msg);
        } else if (kind == GEMINI_ERR_EXPIRED_ID) {
            snprintf(out_msg, out_cap,
                     "Сесія діалогу застаріла (previous_interaction_id скинуто). Повторіть запит.");
        } else if (parsed_msg[0] != '\0') {
            snprintf(out_msg, out_cap, "HTTP %ld: %s", http_code, parsed_msg);
        } else {
            snprintf(out_msg, out_cap, "Помилка HTTP %ld", http_code);
        }
    }
    return kind;
}

/* ---------------- libcurl Integration ---------------- */

static size_t curl_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    size_t total = size * nmemb;
    gemini_client_t *c = (gemini_client_t *)userdata;
    if (!c || total == 0) return total;

    if (!c->status_checked) {
        curl_easy_getinfo(c->easy, CURLINFO_RESPONSE_CODE, &c->http_status);
        if (c->http_status > 0) {
            c->status_checked = true;
        }
    }

    if (c->http_status >= 400) {
        if (c->err_body.len < GEMINI_ERR_BODY_CAP) {
            size_t avail = GEMINI_ERR_BODY_CAP - c->err_body.len;
            size_t take = total < avail ? total : avail;
            json_buf_append_raw(&c->err_body, ptr, take);
        }
    } else {
        gemini_sse_feed(&c->sse, ptr, total, sse_raw_dispatch, c);
    }
    return total;
}

bool gemini_client_init(gemini_client_t *c, gemini_event_cb cb, void *userdata) {
    memset(c, 0, sizeof(*c));
    c->cb = cb;
    c->userdata = userdata;
    c->multi = curl_multi_init();
    c->easy = curl_easy_init();
    if (!c->multi || !c->easy) {
        gemini_client_cleanup(c);
        return false;
    }
    json_buf_init(&c->err_body);
    gemini_sse_init(&c->sse);
    return true;
}

static void cleanup_active_transfer(gemini_client_t *c) {
    if (!c) return;
    if (c->active && c->multi && c->easy) {
        curl_multi_remove_handle(c->multi, c->easy);
    }
    c->active = false;
    if (c->headers) {
        curl_slist_free_all(c->headers);
        c->headers = NULL;
    }
    if (c->req_body) {
        n210_memzero(c->req_body, strlen(c->req_body));
        free(c->req_body);
        c->req_body = NULL;
    }
}

void gemini_client_cleanup(gemini_client_t *c) {
    if (!c) return;
    cleanup_active_transfer(c);
    if (c->easy) {
        curl_easy_cleanup(c->easy);
        c->easy = NULL;
    }
    if (c->multi) {
        curl_multi_cleanup(c->multi);
        c->multi = NULL;
    }
    json_buf_free(&c->err_body);
    gemini_sse_free(&c->sse);
}

void gemini_client_reset_session(gemini_client_t *c) {
    if (!c) return;
    c->previous_interaction_id[0] = '\0';
    c->pending_id[0] = '\0';
    c->last_total_tokens = 0;
}

void gemini_client_cancel(gemini_client_t *c) {
    if (!c || !c->active) return;
    cleanup_active_transfer(c);
    c->pending_id[0] = '\0';
    gemini_sse_reset(&c->sse);
}

bool gemini_client_start_request(gemini_client_t *c, const n210_config_t *cfg,
                                 const char *prompt, const char *system_inst) {
    if (!c || !cfg || !prompt || !*prompt || !cfg->key_loaded) return false;
    if (c->active) return false;

    const n210_model_info_t *model = config_get_model(cfg->model_idx);

    json_buf_t body;
    json_buf_init(&body);
    json_buf_append_cstr(&body, "{\"model\":");
    json_buf_append_str(&body, model->id);
    json_buf_append_cstr(&body, ",\"input\":");
    json_buf_append_str(&body, prompt);
    json_buf_append_cstr(&body, ",\"stream\":true");
    if (system_inst && *system_inst) {
        json_buf_append_cstr(&body, ",\"system_instruction\":");
        json_buf_append_str(&body, system_inst);
    }
    if (c->previous_interaction_id[0] != '\0') {
        json_buf_append_cstr(&body, ",\"previous_interaction_id\":");
        json_buf_append_str(&body, c->previous_interaction_id);
    }
    json_buf_append_char(&body, '}');

    if (body.oom || !body.data) {
        json_buf_free(&body);
        return false;
    }

    c->req_body = body.data;
    c->http_status = 0;
    c->status_checked = false;
    c->completed_emitted = false;
    c->pending_id[0] = '\0';
    c->err_body.len = 0;
    if (c->err_body.data) c->err_body.data[0] = '\0';
    gemini_sse_reset(&c->sse);

    /* Reset easy handle options while keeping connection pool alive */
    curl_easy_reset(c->easy);

    char key_hdr[600];
    snprintf(key_hdr, sizeof(key_hdr), "x-goog-api-key: %s", cfg->api_key);
    struct curl_slist *hdrs = NULL;
    struct curl_slist *tmp = curl_slist_append(hdrs, "Content-Type: application/json");
    if (tmp) {
        hdrs = tmp;
        tmp = curl_slist_append(hdrs, "Accept: text/event-stream");
    }
    if (tmp) {
        hdrs = tmp;
        tmp = curl_slist_append(hdrs, key_hdr);
    }
    n210_memzero(key_hdr, sizeof(key_hdr));
    if (!tmp) {
        curl_slist_free_all(hdrs);
        cleanup_active_transfer(c);
        return false;
    }
    c->headers = tmp;

    curl_easy_setopt(c->easy, CURLOPT_URL, cfg->api_url);
    curl_easy_setopt(c->easy, CURLOPT_HTTPHEADER, c->headers);
    curl_easy_setopt(c->easy, CURLOPT_POST, 1L);
    curl_easy_setopt(c->easy, CURLOPT_POSTFIELDS, c->req_body);
    curl_easy_setopt(c->easy, CURLOPT_POSTFIELDSIZE, (long)body.len);
    curl_easy_setopt(c->easy, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(c->easy, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c->easy, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c->easy, CURLOPT_LOW_SPEED_TIME, 90L);
    curl_easy_setopt(c->easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c->easy, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(c->easy, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(c->easy, CURLOPT_WRITEDATA, c);

    if (curl_multi_add_handle(c->multi, c->easy) != CURLM_OK) {
        cleanup_active_transfer(c);
        return false;
    }

    c->active = true;
    int still_running = 0;
    curl_multi_perform(c->multi, &still_running);
    return true;
}

int gemini_client_get_pollfds(gemini_client_t *c, struct pollfd *fds,
                              int max_fds, int *out_timeout_ms) {
    if (out_timeout_ms) *out_timeout_ms = -1;
    if (!c || !c->active || !c->multi) return 0;

    fd_set fdread, fdwrite, fdexcep;
    FD_ZERO(&fdread);
    FD_ZERO(&fdwrite);
    FD_ZERO(&fdexcep);
    int maxfd = -1;

    if (curl_multi_fdset(c->multi, &fdread, &fdwrite, &fdexcep, &maxfd) != CURLM_OK) {
        return 0;
    }

    long curl_timeout = -1;
    curl_multi_timeout(c->multi, &curl_timeout);
    if (out_timeout_ms) {
        if (curl_timeout >= 0) {
            *out_timeout_ms = (curl_timeout > 1000) ? 1000 : (int)curl_timeout;
        } else {
            *out_timeout_ms = 250;
        }
    }

    int count = 0;
    if (maxfd >= 0) {
        for (int fd = 0; fd <= maxfd && count < max_fds; fd++) {
            short events = 0;
            if (FD_ISSET(fd, &fdread)) events |= POLLIN;
            if (FD_ISSET(fd, &fdwrite)) events |= POLLOUT;
            if (FD_ISSET(fd, &fdexcep)) events |= POLLERR | POLLPRI;
            if (events != 0) {
                fds[count].fd = fd;
                fds[count].events = events;
                fds[count].revents = 0;
                count++;
            }
        }
    }
    return count;
}

void gemini_client_process_io(gemini_client_t *c) {
    if (!c || !c->active || !c->multi) return;

    int still_running = 0;
    curl_multi_perform(c->multi, &still_running);

    int msgs_left = 0;
    CURLMsg *msg = NULL;
    while ((msg = curl_multi_info_read(c->multi, &msgs_left)) != NULL) {
        if (msg->msg == CURLMSG_DONE) {
            CURLcode result = msg->data.result;
            long code = 0;
            curl_easy_getinfo(c->easy, CURLINFO_RESPONSE_CODE, &code);
            if (code > 0) c->http_status = code;

            cleanup_active_transfer(c);

            if (result != CURLE_OK) {
                c->pending_id[0] = '\0';
                c->completed_emitted = true;
                char err_txt[384];
                snprintf(err_txt, sizeof(err_txt), "Мережева помилка: %s",
                         curl_easy_strerror(result));
                gemini_event_t ev = {
                    .type = GEMINI_EV_ERROR,
                    .text = err_txt,
                    .text_len = strlen(err_txt),
                    .err_kind = GEMINI_ERR_NETWORK
                };
                emit_ev(c, &ev);
            } else if (c->http_status >= 400) {
                c->pending_id[0] = '\0';
                c->completed_emitted = true;
                char err_txt[512];
                gemini_err_kind_t ek = gemini_parse_http_error(
                    c->http_status, c->err_body.data, c->err_body.len,
                    err_txt, sizeof(err_txt));
                if (ek == GEMINI_ERR_EXPIRED_ID) {
                    c->previous_interaction_id[0] = '\0';
                }
                gemini_event_t ev = {
                    .type = GEMINI_EV_ERROR,
                    .text = err_txt,
                    .text_len = strlen(err_txt),
                    .err_kind = ek,
                    .http_code = (int)c->http_status
                };
                emit_ev(c, &ev);
            } else {
                /* Flush trailing buffered SSE line/data if stream closed cleanly */
                gemini_sse_flush(&c->sse, sse_raw_dispatch, c);
                c->pending_id[0] = '\0';
                if (!c->completed_emitted) {
                    c->completed_emitted = true;
                    gemini_event_t ev = {
                        .type = GEMINI_EV_COMPLETED,
                        .total_tokens = c->last_total_tokens
                    };
                    emit_ev(c, &ev);
                }
            }
        }
    }
}

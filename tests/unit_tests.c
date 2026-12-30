#include "bridge.h"
#include "chat_store.h"
#include "config.h"
#include "gemini_api.h"
#include "json.h"

#include <assert.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_run = 0;

#define RUN_TEST(fn) do { \
    printf("  [RUN] %s...\n", #fn); \
    fn(); \
    g_tests_run++; \
} while (0)

/* ---------------- 1. JSON Tests ---------------- */

static void test_json_unicode_and_surrogates(void) {
    const char *raw =
        "{\"cyr\":\"\\u041F\\u0440\\u0438\\u0432\\u0456\\u0442\","
        "\"emoji\":\"\\uD83D\\uDE80\","
        "\"lone\":\"\\uD800x\\uDC00\","
        "\"esc\":\"a\\nb\\tc\\\"d\\\\e\"}";

    json_val_t *v = NULL;
    assert(json_parse(raw, strlen(raw), &v));
    assert(v && v->type == JSON_OBJECT);

    const char *cyr = json_obj_get_str(v, "cyr");
    assert(cyr && strcmp(cyr, "Привіт") == 0);

    const char *emoji = json_obj_get_str(v, "emoji");
    assert(emoji && strcmp(emoji, "\xF0\x9F\x9A\x80") == 0);

    const char *lone = json_obj_get_str(v, "lone");
    assert(lone && strcmp(lone, "\xEF\xBF\xBDx\xEF\xBF\xBD") == 0);

    const char *esc = json_obj_get_str(v, "esc");
    assert(esc && strcmp(esc, "a\nb\tc\"d\\e") == 0);

    json_free(v);
}

static void test_json_builder_escaping_and_utf8(void) {
    json_buf_t b;
    json_buf_init(&b);

    /* Include control chars < 0x20 (0x01, 0x07, 0x1B, \n, \t) and invalid UTF-8 (0xFF, 0xC0 0xAF) */
    const char input[] = {
        'O', 'K', 0x01, 0x07, 0x1B, '\n', '\t',
        (char)0xFF, (char)0xC0, (char)0xAF,
        '!', '\0'
    };
    assert(json_buf_append_strn(&b, input, sizeof(input) - 1));
    assert(!b.oom);

    /* Must parse back cleanly as valid JSON & valid UTF-8 with U+FFFD replacements */
    json_val_t *v = NULL;
    assert(json_parse(b.data, b.len, &v));
    assert(v && v->type == JSON_STRING);
    assert(strstr(b.data, "\\u0001") != NULL);
    assert(strstr(b.data, "\\u0007") != NULL);
    assert(strstr(b.data, "\\u001b") != NULL);
    assert(strstr(v->u.str.ptr, "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD!") != NULL);

    json_free(v);
    json_buf_free(&b);
}

static void test_json_locale_and_number_overflow(void) {
    /* Verify LC_NUMERIC="C" parses JSON floats with '.' reliably */
    const char *old_loc = setlocale(LC_NUMERIC, NULL);
    char saved_loc[128] = "";
    if (old_loc) snprintf(saved_loc, sizeof(saved_loc), "%s", old_loc);

    /* Even if system had a comma locale, setting LC_NUMERIC="C" must work */
    setlocale(LC_NUMERIC, "C");

    const char *raw =
        "{\"f\":1.25,\"big\":1e30,\"inf\":1e500,"
        "\"u64\":9223372036854775808,\"imin\":-9223372036854775808}";
    json_val_t *v = NULL;
    assert(json_parse(raw, strlen(raw), &v));
    assert(v && v->type == JSON_OBJECT);

    const json_val_t *f = json_obj_get(v, "f");
    assert(f && f->type == JSON_NUMBER);
    assert(fabs(f->u.num.num_val - 1.25) < 1e-9);
    assert(!f->u.num.has_int);

    const json_val_t *big = json_obj_get(v, "big");
    assert(big && big->type == JSON_NUMBER);
    assert(!big->u.num.has_int);
    assert(big->u.num.int_val == 0);

    const json_val_t *infv = json_obj_get(v, "inf");
    assert(infv && infv->type == JSON_NUMBER);
    assert(!infv->u.num.has_int);
    assert(infv->u.num.int_val == 0);

    const json_val_t *u64 = json_obj_get(v, "u64");
    assert(u64 && u64->type == JSON_NUMBER);
    assert(!u64->u.num.has_int);
    assert(u64->u.num.int_val == 0);

    const json_val_t *imin = json_obj_get(v, "imin");
    assert(imin && imin->type == JSON_NUMBER);
    assert(imin->u.num.has_int);
    assert(imin->u.num.int_val == INT64_MIN);

    json_free(v);
    if (saved_loc[0] != '\0') setlocale(LC_NUMERIC, saved_loc);
}

/* ---------------- 2. SSE & Interactions API Tests ---------------- */

typedef struct {
    char text_acc[2048];
    char thought_acc[2048];
    int step_stops;
    int completions;
    int errors;
    int64_t tokens;
    gemini_err_kind_t last_err_kind;
    char last_err_msg[512];
} test_ev_sink_t;

static void test_ev_cb(const gemini_event_t *ev, void *ud) {
    test_ev_sink_t *s = (test_ev_sink_t *)ud;
    switch (ev->type) {
    case GEMINI_EV_TEXT_DELTA:
        strncat(s->text_acc, ev->text,
                sizeof(s->text_acc) - strlen(s->text_acc) - 1);
        break;
    case GEMINI_EV_THOUGHT_DELTA:
        strncat(s->thought_acc, ev->text,
                sizeof(s->thought_acc) - strlen(s->thought_acc) - 1);
        break;
    case GEMINI_EV_STEP_STOP:
        s->step_stops++;
        break;
    case GEMINI_EV_COMPLETED:
        s->completions++;
        s->tokens = ev->total_tokens;
        break;
    case GEMINI_EV_ERROR:
        s->errors++;
        s->last_err_kind = ev->err_kind;
        if (ev->text) {
            snprintf(s->last_err_msg, sizeof(s->last_err_msg), "%s", ev->text);
        }
        break;
    default:
        break;
    }
}

static void sse_dispatch_test(const char *ev_type, const char *data,
                              size_t data_len, void *ud) {
    gemini_client_t *c = (gemini_client_t *)ud;
    gemini_handle_sse_json(c, ev_type, data, data_len);
}

static void test_sse_chunked_and_interactions(void) {
    test_ev_sink_t sink;
    memset(&sink, 0, sizeof(sink));

    gemini_client_t client;
    assert(gemini_client_init(&client, test_ev_cb, &sink));

    /* Split CRLF across chunks, include :keepalive, multi-line data:, step.start, step.delta, completed */
    const char *chunks[] = {
        ":keepalive\r",
        "\nevent: interaction.created\r\ndata: {\"interaction\":{\"id\":\"int_123\"}}\r\n\r\n",
        "event: step.start\r\ndata: {\"step\":{\"content\":[{\"type\":\"thought\",\"thought\":\"Думаю...\"},{\"type\":\"text\",\"text\":\"Початок \"}]}}\r\n\r\n",
        "event: step.delta\r\ndata: {\"delta\":{\"thought_summary\":\"ще думка\"}}\r\n\r\n",
        "event: step.delta\r\ndata: {\"delta\":\n",
        "data: {\"text\":\"відповіді!\"}}\r\n\r\n",
        "event: step.stop\r\ndata: {}\r\n\r\n",
        "event: interaction.completed\r\ndata: {\"interaction\":{\"id\":\"int_123\",\"status\":\"completed\",\"usage\":{\"total_tokens\":1240}}}\r\n\r\n"
    };

    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++) {
        gemini_sse_feed(&client.sse, chunks[i], strlen(chunks[i]),
                        sse_dispatch_test, &client);
    }

    assert(strcmp(sink.thought_acc, "Думаю...ще думка") == 0);
    assert(strcmp(sink.text_acc, "Початок відповіді!") == 0);
    assert(sink.step_stops == 1);
    assert(sink.completions == 1);
    assert(sink.tokens == 1240);
    assert(strcmp(client.previous_interaction_id, "int_123") == 0);

    /* Now test failed interaction.completed: must NOT overwrite previous_interaction_id */
    const char *fail_sse =
        "event: interaction.created\n"
        "data: {\"interaction\":{\"id\":\"int_bad\"}}\n\n"
        "event: interaction.completed\n"
        "data: {\"interaction\":{\"id\":\"int_bad\",\"status\":\"failed\",\"error\":{\"message\":\"boom\"}}}\n\n";
    gemini_sse_feed(&client.sse, fail_sse, strlen(fail_sse),
                    sse_dispatch_test, &client);
    assert(strcmp(client.previous_interaction_id, "int_123") == 0);
    assert(sink.errors == 1);

    gemini_client_cleanup(&client);
}

static void test_http_error_json(void) {
    char msg[256];

    const char *e401 = "{\"error\":{\"code\":401,\"message\":\"API key not valid\",\"status\":\"UNAUTHENTICATED\"}}";
    assert(gemini_parse_http_error(401, e401, strlen(e401), msg, sizeof(msg)) == GEMINI_ERR_AUTH);

    const char *e429 = "{\"error\":{\"code\":429,\"message\":\"Quota exceeded\"}}";
    assert(gemini_parse_http_error(429, e429, strlen(e429), msg, sizeof(msg)) == GEMINI_ERR_RATE_LIMIT);

    const char *e400 = "{\"error\":{\"code\":400,\"message\":\"previous_interaction_id is expired or not found\"}}";
    assert(gemini_parse_http_error(400, e400, strlen(e400), msg, sizeof(msg)) == GEMINI_ERR_EXPIRED_ID);

    const char *e404 = "{\"error\":{\"code\":404,\"message\":\"Interaction not found\"}}";
    assert(gemini_parse_http_error(404, e404, strlen(e404), msg, sizeof(msg)) == GEMINI_ERR_EXPIRED_ID);

    const char *e410 = "{\"error\":{\"code\":410,\"message\":\"Interaction expired\"}}";
    assert(gemini_parse_http_error(410, e410, strlen(e410), msg, sizeof(msg)) == GEMINI_ERR_EXPIRED_ID);
}

static void test_sse_thought_object_and_eof_flush(void) {
    test_ev_sink_t sink;
    memset(&sink, 0, sizeof(sink));

    gemini_client_t client;
    assert(gemini_client_init(&client, test_ev_cb, &sink));

    /* step.start with type:"thought" & JSON_OBJECT content,
     * step.delta with type:"thought_summary" & JSON_OBJECT content + summary,
     * and interaction.completed without "status" terminated only by EOF (no trailing \n\n). */
    const char *sse =
        "event: step.start\n"
        "data: {\"step\":{\"type\":\"thought\",\"content\":{\"text\":\"Старт думки;\"}}}\n\n"
        "event: step.delta\n"
        "data: {\"delta\":{\"type\":\"thought_summary\",\"content\":{\"text\":\"Деталь;\"},\"summary\":\"Підсумок\"}}\n\n"
        "event: step.delta\n"
        "data: {\"delta\":{\"type\":\"text\",\"content\":{\"text\":\"Відповідь\"}}}\n\n"
        "event: interaction.completed\n"
        "data: {\"interaction\":{\"id\":\"int_eof\",\"usage\":{\"total_tokens\":77}}}\r";

    gemini_sse_feed(&client.sse, sse, strlen(sse), sse_dispatch_test, &client);
    /* Before flush, final line with pending_cr hasn't dispatched yet */
    assert(sink.completions == 0);
    gemini_sse_flush(&client.sse, sse_dispatch_test, &client);

    assert(strcmp(sink.thought_acc, "Старт думки;Деталь;Підсумок") == 0);
    assert(strcmp(sink.text_acc, "Відповідь") == 0);
    assert(sink.completions == 1);
    assert(sink.tokens == 77);
    assert(strcmp(client.previous_interaction_id, "int_eof") == 0);

    gemini_client_cleanup(&client);
}

/* ---------------- 3. UTF-8 Wrapping & Chat Store Tests ---------------- */

static void test_utf8_wrap_60_cols(void) {
    /* 35 Cyrillic chars + space + 35 Cyrillic chars (~71 cols) */
    const char *cyr =
        "Це довгий український текст для перевірки перенесення рядків на шістдесят колонок";
    size_t len = strlen(cyr);
    int cols = 0;
    bool wrapped = false;

    size_t take = utf8_next_wrap(cyr, len, 60, &cols, &wrapped);
    assert(wrapped == true);
    assert(cols <= 60);
    assert(take > 0 && take < len);
    /* Must end cleanly on UTF-8 boundary (next byte is not 10xxxxxx) */
    assert(((unsigned char)cyr[take] & 0xC0) != 0x80);

    /* Ensure remainder fits */
    int cols2 = 0;
    bool wrapped2 = false;
    size_t take2 = utf8_next_wrap(cyr + take, len - take, 60, &cols2, &wrapped2);
    assert(take + take2 == len);
    assert(wrapped2 == false);
    assert(cols2 <= 60);
}

static void test_chat_store_streaming_and_code_blocks(void) {
    chat_store_t s;
    chat_store_init(&s);

    chat_msg_t *m = chat_store_add_msg(&s, MSG_ASSISTANT, "", true);
    assert(m != NULL);

    /* Warm cache at 60 cols first */
    size_t lines_before = chat_store_total_lines(&s, 60, true, false);
    assert(lines_before >= 1);

    /* Stream chunks token-by-token (O(1) incremental path) */
    const char *tokens[] = {
        "Ось команда:\n",
        "```bash\n",
        "uname -a\n",
        "free -h\n",
        "```\n",
        "І ще одна:\n",
        "```sh\n",
        "df -h /\n",
        "```"
    };
    for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
        assert(chat_store_append_text(&s, m, tokens[i], strlen(tokens[i])));
    }
    chat_store_finish_streaming(&s, m);

    size_t inc_lines = chat_store_total_lines(&s, 60, true, false);
    assert(inc_lines > 8);
    assert(chat_store_count_code_blocks(&s) == 2);

    chat_code_block_t cb1;
    assert(chat_store_get_code_block(&s, 1, &cb1));
    assert(cb1.id == 1);
    assert(strcmp(cb1.lang, "bash") == 0);
    assert(strcmp(cb1.code, "uname -a\nfree -h") == 0);
    chat_code_block_free(&cb1);

    chat_code_block_t cb_last;
    assert(chat_store_get_code_block(&s, 0, &cb_last));
    assert(cb_last.id == 2);
    assert(strcmp(cb_last.lang, "sh") == 0);
    assert(strcmp(cb_last.code, "df -h /") == 0);
    chat_code_block_free(&cb_last);

    chat_store_free(&s);
}

/* ---------------- 4. Bridge Sanitization & Shell Guard Tests ---------------- */

static void test_bridge_sanitizers_and_shell_guard(void) {
    /* /send sanitizer: strips ANSI, C0, ESC, DEL, newlines */
    const char dirty_send[] =
        "\x1b[31mrm\x1b[0m \x03-rf \x7f/tmp/test\r\necho \x1b]0;title\x07ok\n";
    char clean_send[256];
    size_t slen = bridge_sanitize_send(dirty_send, sizeof(dirty_send) - 1,
                                       clean_send, sizeof(clean_send));
    assert(slen > 0);
    assert(strcmp(clean_send, "rm -rf /tmp/test echo ok") == 0);
    for (size_t i = 0; i < slen; i++) {
        unsigned char c = (unsigned char)clean_send[i];
        assert(c >= 0x20 && c != 0x7F);
    }

    /* /grab sanitizer: strips ANSI/C0, keeps newlines, caps at 12KB tail */
    size_t big_sz = 16 * 1024;
    char *big = malloc(big_sz);
    assert(big != NULL);
    memset(big, 'A', big_sz);
    memcpy(big + big_sz - 12, "\x1b[32mTAIL\x1b[m", 12);

    char *grab_out = malloc(BRIDGE_GRAB_MAX_BYTES + 1);
    assert(grab_out != NULL);
    size_t glen = bridge_sanitize_grab(big, big_sz, grab_out, BRIDGE_GRAB_MAX_BYTES + 1);
    assert(glen == BRIDGE_GRAB_MAX_BYTES);
    assert(strcmp(grab_out + glen - 4, "TAIL") == 0);
    free(big);
    free(grab_out);

    /* Shell foreground validator */
    assert(bridge_is_shell_name("bash"));
    assert(bridge_is_shell_name("-bash"));
    assert(bridge_is_shell_name("/bin/zsh"));
    assert(bridge_is_shell_name("dash"));
    assert(!bridge_is_shell_name("vim"));
    assert(!bridge_is_shell_name("htop"));
    assert(!bridge_is_shell_name("mc"));
    assert(!bridge_is_shell_name("ssh"));
    assert(!bridge_is_shell_name(""));
}

static void test_bridge_raw_c1_stripping(void) {
    /* Mix raw 8-bit C1 (0x80, 0x9B, 0x9D), UTF-8 C1 (0xC2 0x9B), and valid Ukrainian UTF-8 */
    const char raw_send[] =
        "\x9b" "31m" "Привіт" "\x80\x9f" "\xC2\x9B" " світ" "\x9d";
    char out_send[128];
    size_t slen = bridge_sanitize_send(raw_send, sizeof(raw_send) - 1,
                                       out_send, sizeof(out_send));
    assert(slen > 0);
    assert(strcmp(out_send, "31mПривіт світ") == 0);

    const char raw_grab[] = "Рядок1\x9b\nРядок2\xC2\x85\x80\n";
    char out_grab[128];
    size_t glen = bridge_sanitize_grab(raw_grab, sizeof(raw_grab) - 1,
                                       out_grab, sizeof(out_grab));
    assert(glen > 0);
    assert(strcmp(out_grab, "Рядок1\nРядок2") == 0);
}

int main(void) {
    if (!setlocale(LC_ALL, "")) {
        setlocale(LC_ALL, "C.UTF-8");
    }
    setlocale(LC_NUMERIC, "C");

    printf("Running n210-gemini unit tests...\n");
    RUN_TEST(test_json_unicode_and_surrogates);
    RUN_TEST(test_json_builder_escaping_and_utf8);
    RUN_TEST(test_json_locale_and_number_overflow);
    RUN_TEST(test_sse_chunked_and_interactions);
    RUN_TEST(test_http_error_json);
    RUN_TEST(test_sse_thought_object_and_eof_flush);
    RUN_TEST(test_utf8_wrap_60_cols);
    RUN_TEST(test_chat_store_streaming_and_code_blocks);
    RUN_TEST(test_bridge_sanitizers_and_shell_guard);
    RUN_TEST(test_bridge_raw_c1_stripping);
    printf("All %d unit tests passed!\n", g_tests_run);
    return 0;
}

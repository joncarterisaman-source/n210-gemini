#ifndef N210_GEMINI_API_H
#define N210_GEMINI_API_H

#include "config.h"
#include "json.h"

#include <curl/curl.h>
#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    GEMINI_ERR_NONE = 0,
    GEMINI_ERR_AUTH,          /* 401 / 403 */
    GEMINI_ERR_RATE_LIMIT,    /* 429 */
    GEMINI_ERR_EXPIRED_ID,    /* 400/404/410 previous_interaction_id expired/invalid */
    GEMINI_ERR_HTTP,          /* other >= 400 */
    GEMINI_ERR_NETWORK,       /* libcurl transport error */
    GEMINI_ERR_PARSE          /* malformed response */
} gemini_err_kind_t;

typedef enum {
    GEMINI_EV_NONE = 0,
    GEMINI_EV_TEXT_DELTA,
    GEMINI_EV_THOUGHT_DELTA,
    GEMINI_EV_STEP_STOP,
    GEMINI_EV_COMPLETED,
    GEMINI_EV_ERROR
} gemini_ev_type_t;

typedef struct {
    gemini_ev_type_t type;
    const char *text;
    size_t text_len;
    int64_t total_tokens;
    gemini_err_kind_t err_kind;
    int http_code;
} gemini_event_t;

typedef void (*gemini_event_cb)(const gemini_event_t *ev, void *userdata);

typedef struct {
    json_buf_t line_buf;
    json_buf_t event_type;
    json_buf_t data_buf;
    bool pending_cr;
    bool has_data;
} gemini_sse_t;

typedef struct {
    CURLM *multi;
    CURL *easy;
    struct curl_slist *headers;
    char *req_body;
    bool active;
    bool completed_emitted;
    long http_status;
    bool status_checked;
    json_buf_t err_body;
    gemini_sse_t sse;

    char previous_interaction_id[256];
    char pending_id[256];
    int64_t last_total_tokens;

    gemini_event_cb cb;
    void *userdata;
} gemini_client_t;

bool gemini_global_init(void);
void gemini_global_cleanup(void);

bool gemini_client_init(gemini_client_t *c, gemini_event_cb cb, void *userdata);
void gemini_client_cleanup(gemini_client_t *c);

void gemini_client_reset_session(gemini_client_t *c);
bool gemini_client_start_request(gemini_client_t *c, const n210_config_t *cfg,
                                 const char *prompt, const char *system_inst);
void gemini_client_cancel(gemini_client_t *c);

/* Poll integration: fills fds[0..max_fds-1], returns count used.
 * Sets *out_timeout_ms from curl_multi_timeout (or -1 if idle). */
int gemini_client_get_pollfds(gemini_client_t *c, struct pollfd *fds,
                              int max_fds, int *out_timeout_ms);
void gemini_client_process_io(gemini_client_t *c);

/* Pure functions exposed for unit testing */
void gemini_sse_init(gemini_sse_t *sse);
void gemini_sse_reset(gemini_sse_t *sse);
void gemini_sse_free(gemini_sse_t *sse);

typedef void (*gemini_sse_raw_cb)(const char *event_type, const char *data,
                                  size_t data_len, void *userdata);
void gemini_sse_feed(gemini_sse_t *sse, const char *chunk, size_t len,
                     gemini_sse_raw_cb raw_cb, void *userdata);
void gemini_sse_flush(gemini_sse_t *sse, gemini_sse_raw_cb raw_cb,
                      void *userdata);

void gemini_handle_sse_json(gemini_client_t *c, const char *event_type,
                            const char *data, size_t data_len);

gemini_err_kind_t gemini_parse_http_error(long http_code, const char *body,
                                          size_t body_len, char *out_msg,
                                          size_t out_cap);

#endif /* N210_GEMINI_API_H */

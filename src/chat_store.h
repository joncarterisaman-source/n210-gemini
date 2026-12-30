#ifndef N210_CHAT_STORE_H
#define N210_CHAT_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CHAT_MAX_MESSAGES 64

typedef enum {
    MSG_USER = 0,
    MSG_ASSISTANT,
    MSG_SYSTEM,
    MSG_ERROR,
    MSG_GRAB
} msg_role_t;

typedef enum {
    LINE_ROLE_HDR = 0,
    LINE_THOUGHT,
    LINE_TEXT,
    LINE_CODE_HDR,
    LINE_CODE,
    LINE_CODE_FTR,
    LINE_BLANK
} line_kind_t;

typedef enum {
    SRC_NONE = 0,
    SRC_TEXT,
    SRC_THOUGHT
} line_src_t;

typedef struct {
    line_kind_t kind;
    line_src_t src;
    uint32_t off;
    uint16_t len;
    uint16_t code_id;
    bool soft_wrap;
    char lang[16];
} wrapped_line_t;

typedef struct {
    msg_role_t role;
    char *text;
    size_t text_len;
    size_t text_cap;
    char *thought;
    size_t thought_len;
    size_t thought_cap;
    bool streaming;

    /* Wrapped-line cache */
    wrapped_line_t *lines;
    size_t line_count;
    size_t line_cap;
    int cached_width;
    bool cached_show_thoughts;
    bool cached_ascii;
    int cached_code_base;

    /* O(1) incremental streaming wrap state */
    size_t text_parsed_off;
    size_t text_last_hdr_line;
    bool tail_in_code;
    int tail_code_id;
    char tail_lang[16];
} chat_msg_t;

typedef struct {
    chat_msg_t *msgs[CHAT_MAX_MESSAGES];
    size_t count;
    int total_code_blocks;
} chat_store_t;

typedef struct {
    int id;          /* 1-based index #1..#N */
    char lang[16];
    char *code;      /* heap allocated, caller frees */
    size_t code_len;
} chat_code_block_t;

void chat_store_init(chat_store_t *s);
void chat_store_clear(chat_store_t *s);
void chat_store_free(chat_store_t *s);

chat_msg_t *chat_store_add_msg(chat_store_t *s, msg_role_t role,
                               const char *text, bool streaming);
bool chat_store_append_text(chat_store_t *s, chat_msg_t *m,
                            const char *delta, size_t len);
bool chat_store_append_thought(chat_store_t *s, chat_msg_t *m,
                               const char *delta, size_t len);
void chat_store_finish_streaming(chat_store_t *s, chat_msg_t *m);

/* Ensures wrapped-line cache is up to date for given width/options */
void chat_store_ensure_wrapped(chat_store_t *s, int width,
                               bool show_thoughts, bool ascii_mode);
size_t chat_store_total_lines(chat_store_t *s, int width,
                              bool show_thoughts, bool ascii_mode);

/* Fetch the global line at index `global_idx` */
bool chat_store_get_line(const chat_store_t *s, size_t global_idx,
                         const chat_msg_t **out_msg,
                         const wrapped_line_t **out_line);

/* Code block extraction (#1..#N; idx_1_based <= 0 returns latest) */
int chat_store_count_code_blocks(const chat_store_t *s);
bool chat_store_get_code_block(const chat_store_t *s, int idx_1_based,
                               chat_code_block_t *out);
void chat_code_block_free(chat_code_block_t *cb);

/* UTF-8 wcwidth wrapping helper (exposed for unit tests) */
size_t utf8_next_wrap(const char *s, size_t len, int max_cols,
                      int *out_cols, bool *out_wrapped);

/* Turn-end history persistence */
bool chat_store_save_history(const chat_store_t *s, const char *path);

#endif /* N210_CHAT_STORE_H */

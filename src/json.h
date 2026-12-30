#ifndef N210_JSON_H
#define N210_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    bool oom;
} json_buf_t;

void json_buf_init(json_buf_t *b);
void json_buf_free(json_buf_t *b);
bool json_buf_append_raw(json_buf_t *b, const char *s, size_t len);
bool json_buf_append_cstr(json_buf_t *b, const char *s);
bool json_buf_append_char(json_buf_t *b, char c);
bool json_buf_append_str(json_buf_t *b, const char *s);
bool json_buf_append_strn(json_buf_t *b, const char *s, size_t len);

typedef enum {
    JSON_NULL = 0,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT
} json_type_t;

typedef struct json_val json_val_t;

typedef struct {
    char *key;
    json_val_t *val;
} json_kv_t;

struct json_val {
    json_type_t type;
    union {
        bool bool_val;
        struct {
            double num_val;
            int64_t int_val;
            bool has_int;
        } num;
        struct {
            char *ptr;
            size_t len;
        } str;
        struct {
            json_val_t **items;
            size_t len;
            size_t cap;
        } arr;
        struct {
            json_kv_t *entries;
            size_t len;
            size_t cap;
        } obj;
    } u;
};

bool json_parse(const char *src, size_t len, json_val_t **out);
void json_free(json_val_t *v);

const json_val_t *json_obj_get(const json_val_t *obj, const char *key);
const char *json_obj_get_str(const json_val_t *obj, const char *key);
int64_t json_obj_get_int(const json_val_t *obj, const char *key, int64_t def);
bool json_obj_get_bool(const json_val_t *obj, const char *key, bool def);
size_t json_arr_len(const json_val_t *arr);
const json_val_t *json_arr_get(const json_val_t *arr, size_t idx);

#endif /* N210_JSON_H */

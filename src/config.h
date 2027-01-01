#ifndef N210_CONFIG_H
#define N210_CONFIG_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

#define N210_VERSION "1.7.0"
#define N210_DEFAULT_API_URL "https://generativelanguage.googleapis.com/v1/interactions"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct {
    const char *id;
    const char *short_name;
    const char *desc;
} n210_model_info_t;

typedef struct {
    char api_key[512];
    char key_file_path[PATH_MAX];
    char api_url[512];
    char history_path[PATH_MAX];
    int model_idx;
    bool ascii_mode;
    bool show_thoughts;
    bool key_from_env;
    bool key_loaded;
    bool key_file_custom;
    bool perm_warning;
    char perm_msg[192];
} n210_config_t;

void n210_memzero(void *ptr, size_t len);

int config_model_count(void);
const n210_model_info_t *config_get_model(int idx);
int config_find_model(const char *name);
const char *config_system_instruction(void);

void config_init(n210_config_t *cfg, const char *key_file_override,
                 const char *model_override, bool ascii_mode);
void config_cleanup(n210_config_t *cfg);

bool config_load_api_key(n210_config_t *cfg, char *err_buf, size_t err_cap);
bool config_save_api_key(n210_config_t *cfg, const char *key,
                         char *err_buf, size_t err_cap);
void config_mask_key(const n210_config_t *cfg, char *out, size_t out_cap);

#endif /* N210_CONFIG_H */

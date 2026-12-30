#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const n210_model_info_t g_models[] = {
    { "gemini-helium",         "helium",   "Швидка основна модель (за замовч.)" },
    { "gemini-4-neon",         "neon",     "Потужна модель для коду та аналізу" },
    { "gemini-4-carbon",       "carbon",   "Глибоке мислення та складні задачі" },
    { "gemini-3.5-flash-lite", "3.5-lite", "Ультралегка економна модель" }
};

static const char *g_system_instruction =
    "Ти компактний Linux/C/Shell-помічник на ноутбуці Samsung N210 "
    "(antiX-26.1 / Debian 13, панель ~63 символи завширшки). "
    "Відповідай українською мовою (якщо користувач не попросив іншу), "
    "стисло, по суті та без води. "
    "Команди для терміналу оформлюй у окремі блоки ```bash ... ``` "
    "так, щоб їх можна було безпечно передати в сусідню панель tmux.";

void n210_memzero(void *ptr, size_t len) {
    if (!ptr || len == 0) return;
    volatile unsigned char *p = (volatile unsigned char *)ptr;
    while (len--) {
        *p++ = 0;
    }
}

int config_model_count(void) {
    return (int)(sizeof(g_models) / sizeof(g_models[0]));
}

const n210_model_info_t *config_get_model(int idx) {
    int count = config_model_count();
    if (idx < 0 || idx >= count) {
        return &g_models[0];
    }
    return &g_models[idx];
}

int config_find_model(const char *name) {
    if (!name || !*name) return -1;
    int count = config_model_count();
    for (int i = 0; i < count; i++) {
        if (strcasecmp(name, g_models[i].id) == 0 ||
            strcasecmp(name, g_models[i].short_name) == 0) {
            return i;
        }
    }
    for (int i = 0; i < count; i++) {
        if (strstr(g_models[i].id, name) != NULL) {
            return i;
        }
    }
    return -1;
}

const char *config_system_instruction(void) {
    return g_system_instruction;
}

static bool ensure_dir_0700(const char *dir, bool chmod_existing,
                            char *err_buf, size_t err_cap) {
    struct stat st;
    if (lstat(dir, &st) == 0) {
        if (!S_ISDIR(st.st_mode)) {
            if (err_buf) {
                snprintf(err_buf, err_cap, "Шлях не є каталогом: %s", dir);
            }
            return false;
        }
        if (st.st_uid != getuid()) {
            if (err_buf) {
                snprintf(err_buf, err_cap, "Невірний власник каталогу: %s", dir);
            }
            return false;
        }
        if (chmod_existing && (st.st_mode & 0077) != 0) {
            if (chmod(dir, 0700) != 0) {
                if (err_buf) {
                    snprintf(err_buf, err_cap,
                             "Не вдалося встановити 0700 на %s: %s",
                             dir, strerror(errno));
                }
                return false;
            }
        }
        return true;
    }

    if (errno != ENOENT) {
        if (err_buf) {
            snprintf(err_buf, err_cap, "Помилка stat(%s): %s", dir, strerror(errno));
        }
        return false;
    }

    /* Recursively ensure parent directory exists */
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", dir);
    char *slash = strrchr(parent, '/');
    if (slash && slash != parent) {
        *slash = '\0';
        struct stat pst;
        if (stat(parent, &pst) != 0 && errno == ENOENT) {
            if (!ensure_dir_0700(parent, false, err_buf, err_cap)) {
                return false;
            }
        }
    }

    if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
        if (err_buf) {
            snprintf(err_buf, err_cap, "Не вдалося створити %s: %s",
                     dir, strerror(errno));
        }
        return false;
    }
    if (chmod_existing) {
        chmod(dir, 0700);
    }
    return true;
}

static void trim_key_inplace(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (unsigned char)s[len - 1] <= ' ') {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] && (unsigned char)s[start] <= ' ') {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, len - start + 1);
    }
}

void config_init(n210_config_t *cfg, const char *key_file_override,
                 const char *model_override, bool ascii_mode) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->model_idx = 0;
    cfg->ascii_mode = ascii_mode;
    cfg->show_thoughts = false;

    if (model_override && *model_override) {
        int found = config_find_model(model_override);
        if (found >= 0) {
            cfg->model_idx = found;
        }
    }

    const char *url_env = getenv("N210_GEMINI_URL");
    if (url_env && *url_env) {
        snprintf(cfg->api_url, sizeof(cfg->api_url), "%s", url_env);
    } else {
        snprintf(cfg->api_url, sizeof(cfg->api_url), "%s", N210_DEFAULT_API_URL);
    }

    const char *home = getenv("HOME");
    if (!home || !*home) home = "/tmp";

    if (key_file_override && *key_file_override) {
        cfg->key_file_custom = true;
        snprintf(cfg->key_file_path, sizeof(cfg->key_file_path), "%s",
                 key_file_override);
    } else {
        cfg->key_file_custom = false;
        const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
        if (xdg_cfg && *xdg_cfg) {
            snprintf(cfg->key_file_path, sizeof(cfg->key_file_path),
                     "%.3800s/n210-gemini/api_key", xdg_cfg);
        } else {
            snprintf(cfg->key_file_path, sizeof(cfg->key_file_path),
                     "%.3800s/.config/n210-gemini/api_key", home);
        }
    }

    const char *xdg_data = getenv("XDG_DATA_HOME");
    if (xdg_data && *xdg_data) {
        snprintf(cfg->history_path, sizeof(cfg->history_path),
                 "%.3800s/n210-gemini/history.jsonl", xdg_data);
    } else {
        snprintf(cfg->history_path, sizeof(cfg->history_path),
                 "%.3800s/.local/share/n210-gemini/history.jsonl", home);
    }
}

void config_cleanup(n210_config_t *cfg) {
    if (!cfg) return;
    n210_memzero(cfg->api_key, sizeof(cfg->api_key));
    cfg->key_loaded = false;
}

bool config_load_api_key(n210_config_t *cfg, char *err_buf, size_t err_cap) {
    cfg->key_loaded = false;
    cfg->key_from_env = false;
    cfg->perm_warning = false;
    cfg->perm_msg[0] = '\0';
    n210_memzero(cfg->api_key, sizeof(cfg->api_key));

    const char *env_key = getenv("GEMINI_API_KEY");
    if (env_key && *env_key) {
        snprintf(cfg->api_key, sizeof(cfg->api_key), "%s", env_key);
        trim_key_inplace(cfg->api_key);
        if (cfg->api_key[0] != '\0') {
            cfg->key_from_env = true;
            cfg->key_loaded = true;
            return true;
        }
    }

    if (cfg->key_file_path[0] == '\0') {
        if (err_buf) snprintf(err_buf, err_cap, "Шлях до файлу ключа не задано");
        return false;
    }

    /* Check parent dir permissions only for the app's own config directory */
    if (!cfg->key_file_custom) {
        char dir_copy[PATH_MAX];
        snprintf(dir_copy, sizeof(dir_copy), "%s", cfg->key_file_path);
        char *dir = dirname(dir_copy);
        struct stat dst;
        if (lstat(dir, &dst) == 0) {
            if (S_ISDIR(dst.st_mode) && dst.st_uid == getuid() &&
                (dst.st_mode & 0077) != 0) {
                if (chmod(dir, 0700) == 0) {
                    cfg->perm_warning = true;
                    snprintf(cfg->perm_msg, sizeof(cfg->perm_msg),
                             "Права каталогу ключа виправлено на 0700");
                }
            }
        }
    }

    int fd = open(cfg->key_file_path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) {
        if (err_buf) {
            snprintf(err_buf, err_cap, "Ключ не знайдено (%s)",
                     strerror(errno));
        }
        return false;
    }

    struct stat fst;
    if (fstat(fd, &fst) != 0) {
        if (err_buf) snprintf(err_buf, err_cap, "fstat: %s", strerror(errno));
        close(fd);
        return false;
    }
    if (!S_ISREG(fst.st_mode)) {
        if (err_buf) snprintf(err_buf, err_cap, "Файл ключа не є звичайним файлом");
        close(fd);
        return false;
    }
    if (fst.st_uid != getuid()) {
        if (err_buf) snprintf(err_buf, err_cap, "Файл ключа належить іншому користувачу");
        close(fd);
        return false;
    }
    if ((fst.st_mode & 0077) != 0) {
        if (fchmod(fd, 0600) == 0) {
            cfg->perm_warning = true;
            snprintf(cfg->perm_msg, sizeof(cfg->perm_msg),
                     "Права файлу ключа виправлено на 0600");
        } else {
            if (err_buf) {
                snprintf(err_buf, err_cap,
                         "Небезпечні права на файл ключа (потрібно 0600)");
            }
            close(fd);
            return false;
        }
    }

    char buf[512];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    int saved_errno = errno;
    close(fd);

    if (n < 0) {
        n210_memzero(buf, sizeof(buf));
        if (err_buf) {
            snprintf(err_buf, err_cap, "Помилка читання ключа: %s",
                     strerror(saved_errno));
        }
        return false;
    }

    buf[n] = '\0';
    trim_key_inplace(buf);
    if (buf[0] == '\0') {
        n210_memzero(buf, sizeof(buf));
        if (err_buf) snprintf(err_buf, err_cap, "Файл ключа порожній");
        return false;
    }

    snprintf(cfg->api_key, sizeof(cfg->api_key), "%s", buf);
    n210_memzero(buf, sizeof(buf));
    cfg->key_loaded = true;
    return true;
}

bool config_save_api_key(n210_config_t *cfg, const char *key,
                         char *err_buf, size_t err_cap) {
    if (!cfg || !key) return false;

    char clean[512];
    snprintf(clean, sizeof(clean), "%s", key);
    trim_key_inplace(clean);
    if (clean[0] == '\0') {
        n210_memzero(clean, sizeof(clean));
        if (err_buf) snprintf(err_buf, err_cap, "API-ключ порожній");
        return false;
    }

    char dir_copy[PATH_MAX];
    snprintf(dir_copy, sizeof(dir_copy), "%s", cfg->key_file_path);
    char *dir = dirname(dir_copy);
    if (!ensure_dir_0700(dir, !cfg->key_file_custom, err_buf, err_cap)) {
        n210_memzero(clean, sizeof(clean));
        return false;
    }

    char tmp_path[PATH_MAX];
    snprintf(tmp_path, sizeof(tmp_path), "%.3900s/.api_key.tmp.XXXXXX", dir);
    mode_t old_umask = umask(0077);
    int fd = mkstemp(tmp_path);
    umask(old_umask);
    if (fd < 0) {
        n210_memzero(clean, sizeof(clean));
        if (err_buf) {
            snprintf(err_buf, err_cap, "mkstemp: %s", strerror(errno));
        }
        return false;
    }

    if (fchmod(fd, 0600) != 0) {
        int e = errno;
        close(fd);
        unlink(tmp_path);
        n210_memzero(clean, sizeof(clean));
        if (err_buf) snprintf(err_buf, err_cap, "fchmod: %s", strerror(e));
        return false;
    }

    size_t klen = strlen(clean);
    size_t written = 0;
    while (written < klen) {
        ssize_t w = write(fd, clean + written, klen - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            close(fd);
            unlink(tmp_path);
            n210_memzero(clean, sizeof(clean));
            if (err_buf) snprintf(err_buf, err_cap, "write: %s", strerror(e));
            return false;
        }
        written += (size_t)w;
    }
    if (write(fd, "\n", 1) < 0) {
        /* non-fatal if key written, but handle cleanly */
    }
    fsync(fd);
    close(fd);

    if (rename(tmp_path, cfg->key_file_path) != 0) {
        int e = errno;
        unlink(tmp_path);
        n210_memzero(clean, sizeof(clean));
        if (err_buf) snprintf(err_buf, err_cap, "rename: %s", strerror(e));
        return false;
    }

    snprintf(cfg->api_key, sizeof(cfg->api_key), "%s", clean);
    n210_memzero(clean, sizeof(clean));
    cfg->key_loaded = true;
    cfg->key_from_env = false;
    return true;
}

void config_mask_key(const n210_config_t *cfg, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return;
    if (!cfg || !cfg->key_loaded || cfg->api_key[0] == '\0') {
        snprintf(out, out_cap, "(не задано)");
        return;
    }
    size_t len = strlen(cfg->api_key);
    if (len <= 8) {
        snprintf(out, out_cap, "****");
        return;
    }
    snprintf(out, out_cap, "%.4s...%s", cfg->api_key, cfg->api_key + len - 4);
}

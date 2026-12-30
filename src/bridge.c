#include "bridge.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *g_allowed_shells[] = {
    "bash", "sh", "dash", "zsh", "ash", "fish", "ksh", "mksh", "tcsh", "csh", NULL
};

void bridge_init(bridge_t *b) {
    memset(b, 0, sizeof(*b));
    const char *pane = getenv("N210_TERM_PANE");
    if (pane && *pane) {
        snprintf(b->pane_id, sizeof(b->pane_id), "%s", pane);
    }
    const char *sock = getenv("N210_TMUX_SOCKET");
    if (sock && *sock) {
        snprintf(b->tmux_socket, sizeof(b->tmux_socket), "%s", sock);
    }
}

bool bridge_is_available(const bridge_t *b) {
    return b && b->pane_id[0] != '\0';
}

bool bridge_is_shell_name(const char *cmd) {
    if (!cmd || !*cmd) return false;
    const char *p = cmd;
    while (*p == '-') p++;
    const char *slash = strrchr(p, '/');
    if (slash) p = slash + 1;

    char clean[64];
    size_t i = 0;
    while (p[i] && !isspace((unsigned char)p[i]) && i < sizeof(clean) - 1) {
        clean[i] = p[i];
        i++;
    }
    clean[i] = '\0';
    if (clean[0] == '\0') return false;

    for (size_t s = 0; g_allowed_shells[s] != NULL; s++) {
        if (strcmp(clean, g_allowed_shells[s]) == 0) {
            return true;
        }
    }
    return false;
}

/* Skip an ANSI/VT escape sequence starting at in[pos] == 0x1B.
 * Returns the index after the escape sequence. */
static size_t skip_esc_seq(const char *in, size_t in_len, size_t pos) {
    if (pos >= in_len || (unsigned char)in[pos] != 0x1B) return pos;
    pos++;
    if (pos >= in_len) return pos;

    unsigned char next = (unsigned char)in[pos];
    if (next == '[') {
        /* CSI: ESC [ ... final byte 0x40..0x7E */
        pos++;
        while (pos < in_len) {
            unsigned char b = (unsigned char)in[pos++];
            if (b >= 0x40 && b <= 0x7E) break;
        }
        return pos;
    }
    if (next == ']') {
        /* OSC: ESC ] ... BEL (0x07) or ST (ESC \) */
        pos++;
        while (pos < in_len) {
            unsigned char b = (unsigned char)in[pos++];
            if (b == 0x07) break;
            if (b == 0x1B && pos < in_len && in[pos] == '\\') {
                pos++;
                break;
            }
        }
        return pos;
    }
    if (next == 'P' || next == '_' || next == '^' || next == 'X') {
        /* DCS / APC / PM / SOS terminated by ST */
        pos++;
        while (pos < in_len) {
            unsigned char b = (unsigned char)in[pos++];
            if (b == 0x1B && pos < in_len && in[pos] == '\\') {
                pos++;
                break;
            }
        }
        return pos;
    }
    /* Charset / 2-3 byte ESC sequence */
    if (next >= 0x20 && next <= 0x2F) {
        pos++;
        while (pos < in_len && (unsigned char)in[pos] >= 0x20 &&
               (unsigned char)in[pos] <= 0x2F) {
            pos++;
        }
        if (pos < in_len) pos++;
        return pos;
    }
    pos++;
    return pos;
}

static size_t bridge_valid_utf8_seq(const unsigned char *s, size_t rem) {
    if (rem == 0) return 0;
    unsigned char b0 = s[0];
    if (b0 < 0x80) return 1;
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        return (rem >= 2 && (s[1] & 0xC0) == 0x80) ? 2 : 0;
    }
    if (b0 == 0xE0) {
        return (rem >= 3 && s[1] >= 0xA0 && s[1] <= 0xBF &&
                (s[2] & 0xC0) == 0x80) ? 3 : 0;
    }
    if ((b0 >= 0xE1 && b0 <= 0xEC) || (b0 >= 0xEE && b0 <= 0xEF)) {
        return (rem >= 3 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) ? 3 : 0;
    }
    if (b0 == 0xED) {
        return (rem >= 3 && s[1] >= 0x80 && s[1] <= 0x9F &&
                (s[2] & 0xC0) == 0x80) ? 3 : 0;
    }
    if (b0 == 0xF0) {
        return (rem >= 4 && s[1] >= 0x90 && s[1] <= 0xBF &&
                (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) ? 4 : 0;
    }
    if (b0 >= 0xF1 && b0 <= 0xF3) {
        return (rem >= 4 && (s[1] & 0xC0) == 0x80 &&
                (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) ? 4 : 0;
    }
    if (b0 == 0xF4) {
        return (rem >= 4 && s[1] >= 0x80 && s[1] <= 0x8F &&
                (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) ? 4 : 0;
    }
    return 0;
}

size_t bridge_sanitize_grab(const char *in, size_t in_len,
                            char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    if (!in || in_len == 0) {
        out[0] = '\0';
        return 0;
    }

    char *tmp = malloc(in_len + 1);
    if (!tmp) {
        out[0] = '\0';
        return 0;
    }

    size_t w = 0;
    size_t i = 0;
    while (i < in_len) {
        unsigned char c = (unsigned char)in[i];
        if (c == 0x1B) {
            i = skip_esc_seq(in, in_len, i);
            continue;
        }
        if (c == '\r') {
            i++;
            continue;
        }
        if (c == '\n' || c == '\t') {
            tmp[w++] = (char)c;
            i++;
            continue;
        }
        if (c < 0x20 || c == 0x7F || (c >= 0x80 && c <= 0x9F)) {
            i++;
            continue;
        }
        if (c < 0x80) {
            tmp[w++] = (char)c;
            i++;
            continue;
        }
        /* Strip UTF-8 C1 control block U+0080..U+009F (0xC2 0x80..0x9F) */
        if (c == 0xC2 && i + 1 < in_len &&
            (unsigned char)in[i + 1] >= 0x80 &&
            (unsigned char)in[i + 1] <= 0x9F) {
            i += 2;
            continue;
        }
        size_t seq = bridge_valid_utf8_seq((const unsigned char *)in + i, in_len - i);
        if (seq >= 2) {
            memcpy(tmp + w, in + i, seq);
            w += seq;
            i += seq;
        } else {
            /* Strip invalid lone high byte */
            i++;
        }
    }

    /* Trim trailing blank/whitespace lines */
    while (w > 0 && (tmp[w - 1] == '\n' || tmp[w - 1] == ' ' || tmp[w - 1] == '\t')) {
        w--;
    }
    tmp[w] = '\0';

    size_t max_bytes = out_cap - 1;
    if (max_bytes > BRIDGE_GRAB_MAX_BYTES) {
        max_bytes = BRIDGE_GRAB_MAX_BYTES;
    }

    size_t start = 0;
    if (w > max_bytes) {
        start = w - max_bytes;
        /* Advance past UTF-8 continuation bytes */
        while (start < w && ((unsigned char)tmp[start] & 0xC0) == 0x80) {
            start++;
        }
    }

    size_t copy_len = w - start;
    memcpy(out, tmp + start, copy_len);
    out[copy_len] = '\0';
    free(tmp);
    return copy_len;
}

size_t bridge_sanitize_send(const char *in, size_t in_len,
                            char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    if (!in || in_len == 0) {
        out[0] = '\0';
        return 0;
    }

    size_t w = 0;
    size_t i = 0;
    bool pending_space = false;

    while (i < in_len && w < out_cap - 1) {
        unsigned char c = (unsigned char)in[i];
        if (c == 0x1B) {
            i = skip_esc_seq(in, in_len, i);
            continue;
        }
        if (c == '\r' || c == '\n' || c == '\t') {
            if (w > 0) pending_space = true;
            i++;
            continue;
        }
        if (c < 0x20 || c == 0x7F || (c >= 0x80 && c <= 0x9F)) {
            /* Strip ALL other C0, DEL, and raw 8-bit C1 completely */
            i++;
            continue;
        }
        if (c == 0xC2 && i + 1 < in_len &&
            (unsigned char)in[i + 1] >= 0x80 &&
            (unsigned char)in[i + 1] <= 0x9F) {
            i += 2;
            continue;
        }

        size_t seq = 1;
        if (c >= 0x80) {
            seq = bridge_valid_utf8_seq((const unsigned char *)in + i, in_len - i);
            if (seq < 2) {
                i++;
                continue;
            }
        }

        if (pending_space && c != ' ') {
            if (out[w - 1] != ' ' && w < out_cap - 1) {
                out[w++] = ' ';
            }
            pending_space = false;
        } else if (pending_space && c == ' ') {
            pending_space = false;
        }

        if (w + seq > out_cap - 1) {
            break;
        }
        memcpy(out + w, in + i, seq);
        w += seq;
        i += seq;
    }

    while (w > 0 && out[w - 1] == ' ') {
        w--;
    }
    out[w] = '\0';
    return w;
}

static bool run_tmux_cmd(const bridge_t *b, const char *const args[], int nargs,
                         char **out_buf, size_t *out_len,
                         char *err_buf, size_t err_cap) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        if (err_buf) snprintf(err_buf, err_cap, "pipe: %s", strerror(errno));
        return false;
    }

    /* Build argv: ["tmux", ("-L", socket), args..., NULL] */
    const char *argv_buf[24];
    int idx = 0;
    argv_buf[idx++] = "tmux";
    if (b && b->tmux_socket[0] != '\0') {
        argv_buf[idx++] = "-L";
        argv_buf[idx++] = b->tmux_socket;
    }
    for (int i = 0; i < nargs && idx < 22; i++) {
        argv_buf[idx++] = args[i];
    }
    argv_buf[idx] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(pipefd[0]);
        close(pipefd[1]);
        if (err_buf) snprintf(err_buf, err_cap, "fork: %s", strerror(e));
        return false;
    }

    if (pid == 0) {
        /* Child process: no shell, direct execvp */
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);

        unsetenv("GEMINI_API_KEY");
        /* Cast safe: execvp does not modify strings */
        execvp("tmux", (char *const *)argv_buf);
        _exit(127);
    }

    close(pipefd[1]);

    size_t cap = 4096;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        close(pipefd[0]);
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
        if (err_buf) snprintf(err_buf, err_cap, "Бракує пам'яті");
        return false;
    }

    /* Bounded read loop with 2500ms timeout */
    for (;;) {
        struct pollfd pfd = { .fd = pipefd[0], .events = POLLIN };
        int pr = poll(&pfd, 1, 2500);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            kill(pid, SIGKILL);
            break;
        }
        char tmp[2048];
        ssize_t n = read(pipefd[0], tmp, sizeof(tmp));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;

        if (len + (size_t)n < 256 * 1024) {
            if (len + (size_t)n + 1 > cap) {
                size_t nc = cap * 2;
                while (nc < len + (size_t)n + 1) nc *= 2;
                char *nb = realloc(buf, nc);
                if (!nb) break;
                buf = nb;
                cap = nc;
            }
            memcpy(buf + len, tmp, (size_t)n);
            len += (size_t)n;
        }
    }
    buf[len] = '\0';
    close(pipefd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }

    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (!ok) {
        if (err_buf && err_cap > 0) {
            /* Trim trailing newline from tmux error */
            while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
                buf[--len] = '\0';
            }
            if (len > 0) {
                snprintf(err_buf, err_cap, "tmux: %s", buf);
            } else {
                snprintf(err_buf, err_cap, "Помилка tmux (код %d)",
                         WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            }
        }
        free(buf);
        return false;
    }

    if (out_buf) {
        *out_buf = buf;
        if (out_len) *out_len = len;
    } else {
        free(buf);
    }
    return true;
}

bool bridge_check_pane_shell(const bridge_t *b, char *out_cmd, size_t cmd_cap,
                             char *err_buf, size_t err_cap) {
    if (!bridge_is_available(b)) {
        if (err_buf) {
            snprintf(err_buf, err_cap,
                     "Панель терміналу tmux не підключена (N210_TERM_PANE)");
        }
        return false;
    }

    const char *args[] = {
        "display-message", "-p", "-t", b->pane_id, "#{pane_current_command}"
    };
    char *out = NULL;
    size_t len = 0;
    if (!run_tmux_cmd(b, args, 5, &out, &len, err_buf, err_cap)) {
        return false;
    }

    while (len > 0 && (unsigned char)out[len - 1] <= ' ') {
        out[--len] = '\0';
    }
    if (out_cmd && cmd_cap > 0) {
        snprintf(out_cmd, cmd_cap, "%s", out);
    }

    bool ok = bridge_is_shell_name(out);
    if (!ok && err_buf && err_cap > 0) {
        snprintf(err_buf, err_cap,
                 "Панель зайнята '%s'. Закрийте програму перед /send або /run.",
                 out[0] ? out : "?");
    }
    free(out);
    return ok;
}

bool bridge_grab(const bridge_t *b, int lines, char **out_text, size_t *out_len,
                 char *err_buf, size_t err_cap) {
    if (out_text) *out_text = NULL;
    if (out_len) *out_len = 0;

    if (!bridge_is_available(b)) {
        if (err_buf) {
            snprintf(err_buf, err_cap,
                     "Панель терміналу tmux не підключена (N210_TERM_PANE)");
        }
        return false;
    }

    if (lines <= 0) lines = 60;
    if (lines > 500) lines = 500;

    char start_arg[32];
    snprintf(start_arg, sizeof(start_arg), "-%d", lines);

    const char *args[] = {
        "capture-pane", "-p", "-J", "-S", start_arg, "-t", b->pane_id
    };
    char *raw = NULL;
    size_t raw_len = 0;
    if (!run_tmux_cmd(b, args, 7, &raw, &raw_len, err_buf, err_cap)) {
        return false;
    }

    char *clean = malloc(BRIDGE_GRAB_MAX_BYTES + 1);
    if (!clean) {
        free(raw);
        if (err_buf) snprintf(err_buf, err_cap, "Бракує пам'яті");
        return false;
    }

    size_t clen = bridge_sanitize_grab(raw, raw_len, clean,
                                       BRIDGE_GRAB_MAX_BYTES + 1);
    free(raw);

    if (out_text) *out_text = clean;
    else free(clean);
    if (out_len) *out_len = clen;
    return true;
}

bool bridge_send(const bridge_t *b, const char *raw_code, size_t raw_len,
                 char *err_buf, size_t err_cap) {
    if (!bridge_check_pane_shell(b, NULL, 0, err_buf, err_cap)) {
        return false;
    }
    if (!raw_code || raw_len == 0) {
        if (err_buf) snprintf(err_buf, err_cap, "Порожній блок коду");
        return false;
    }

    size_t cap = raw_len + 1;
    if (cap > 64 * 1024) cap = 64 * 1024;
    char *clean = malloc(cap);
    if (!clean) {
        if (err_buf) snprintf(err_buf, err_cap, "Бракує пам'яті");
        return false;
    }

    size_t clen = bridge_sanitize_send(raw_code, raw_len, clean, cap);
    if (clen == 0) {
        free(clean);
        if (err_buf) {
            snprintf(err_buf, err_cap, "Після очищення команда порожня");
        }
        return false;
    }

    const char *set_args[] = {
        "set-buffer", "-b", "n210_send", "--", clean
    };
    bool ok = run_tmux_cmd(b, set_args, 5, NULL, NULL, err_buf, err_cap);
    free(clean);
    if (!ok) return false;

    const char *paste_args[] = {
        "paste-buffer", "-d", "-p", "-b", "n210_send", "-t", b->pane_id
    };
    if (!run_tmux_cmd(b, paste_args, 7, NULL, NULL, err_buf, err_cap)) {
        const char *del_args[] = { "delete-buffer", "-b", "n210_send" };
        run_tmux_cmd(b, del_args, 3, NULL, NULL, NULL, 0);
        return false;
    }
    return true;
}

bool bridge_send_enter(const bridge_t *b, char *err_buf, size_t err_cap) {
    if (!bridge_check_pane_shell(b, NULL, 0, err_buf, err_cap)) {
        return false;
    }
    const char *args[] = {
        "send-keys", "-t", b->pane_id, "Enter"
    };
    return run_tmux_cmd(b, args, 4, NULL, NULL, err_buf, err_cap);
}

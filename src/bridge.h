#ifndef N210_BRIDGE_H
#define N210_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>

#define BRIDGE_GRAB_MAX_BYTES (12 * 1024)

typedef struct {
    char pane_id[64];
    char tmux_socket[128];
} bridge_t;

void bridge_init(bridge_t *b);
bool bridge_is_available(const bridge_t *b);

/* Checks if target tmux pane foreground process is an interactive shell.
 * Writes current command name to out_cmd (optional) and error to err_buf. */
bool bridge_check_pane_shell(const bridge_t *b, char *out_cmd, size_t cmd_cap,
                             char *err_buf, size_t err_cap);

/* Captures last N lines from target tmux pane, strips ANSI/C0, caps at 12KB.
 * Returns heap-allocated buffer in *out_text (caller frees). */
bool bridge_grab(const bridge_t *b, int lines, char **out_text, size_t *out_len,
                 char *err_buf, size_t err_cap);

/* Sanitizes and pastes command into target tmux pane via set-buffer + paste-buffer -p. */
bool bridge_send(const bridge_t *b, const char *raw_code, size_t raw_len,
                 char *err_buf, size_t err_cap);

/* Sends Enter key to target tmux pane (called only after inline user confirmation). */
bool bridge_send_enter(const bridge_t *b, char *err_buf, size_t err_cap);

/* Pure sanitization helpers exposed for unit testing & /run preview */
size_t bridge_sanitize_grab(const char *in, size_t in_len,
                            char *out, size_t out_cap);
size_t bridge_sanitize_send(const char *in, size_t in_len,
                            char *out, size_t out_cap);
bool bridge_is_shell_name(const char *cmd);

#endif /* N210_BRIDGE_H */

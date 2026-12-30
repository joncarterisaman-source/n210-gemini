#ifndef N210_UI_H
#define N210_UI_H

#include "bridge.h"
#include "chat_store.h"
#include "config.h"
#include "gemini_api.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    UI_STATE_IDLE = 0,
    UI_STATE_WAIT,
    UI_STATE_THINKING,
    UI_STATE_STREAMING,
    UI_STATE_ERROR
} ui_status_t;

typedef struct ui_ctx ui_ctx_t;

ui_ctx_t *ui_create(n210_config_t *cfg, chat_store_t *store,
                    gemini_client_t *client, bridge_t *bridge);
void ui_destroy(ui_ctx_t *ui);

bool ui_init_curses(ui_ctx_t *ui);
void ui_shutdown_curses(ui_ctx_t *ui);

void ui_handle_resize(ui_ctx_t *ui);
void ui_handle_stdin(ui_ctx_t *ui, bool *out_should_quit);
void ui_handle_gemini_event(ui_ctx_t *ui, const gemini_event_t *ev);

void ui_set_status(ui_ctx_t *ui, ui_status_t st, const char *flash_msg);
void ui_mark_dirty(ui_ctx_t *ui, bool immediate);

/* Renders if immediate or 40ms frame coalescing window elapsed.
 * Returns ms until next scheduled frame (or -1 if clean). */
int ui_maybe_render(ui_ctx_t *ui, bool force);

#endif /* N210_UI_H */

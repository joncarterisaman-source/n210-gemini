#include "bridge.h"
#include "chat_store.h"
#include "config.h"
#include "gemini_api.h"
#include "ui.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <unistd.h>

static int g_sig_pipe[2] = { -1, -1 };

static void signal_handler(int sig) {
    int saved = errno;
    char ch = (sig == SIGWINCH) ? 'W' : (sig == SIGINT ? 'I' : 'T');
    if (g_sig_pipe[1] >= 0) {
        ssize_t r = write(g_sig_pipe[1], &ch, 1);
        (void)r;
    }
    errno = saved;
}

static bool setup_signals(void) {
    if (pipe(g_sig_pipe) != 0) return false;
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(g_sig_pipe[i], F_GETFL, 0);
        if (fl >= 0) fcntl(g_sig_pipe[i], F_SETFL, fl | O_NONBLOCK);
        int fdfl = fcntl(g_sig_pipe[i], F_GETFD, 0);
        if (fdfl >= 0) fcntl(g_sig_pipe[i], F_SETFD, fdfl | FD_CLOEXEC);
    }

    signal(SIGPIPE, SIG_IGN);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;

    sigaction(SIGWINCH, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    return true;
}

static void cleanup_signals(void) {
    if (g_sig_pipe[0] >= 0) close(g_sig_pipe[0]);
    if (g_sig_pipe[1] >= 0) close(g_sig_pipe[1]);
    g_sig_pipe[0] = -1;
    g_sig_pipe[1] = -1;
}

static void print_help(const char *prog) {
    printf("Використання: %s [ОПЦІЇ]\n\n"
           "Легкий TUI-клієнт Gemini (v1 Interactions API) для Samsung N210 / antiX.\n\n"
           "Опції:\n"
           "  -m, --model <name>      Модель (helium, neon, carbon, 3.5-lite)\n"
           "  -k, --key-file <path>   Шлях до файлу API-ключа\n"
           "  -a, --ascii             Режим чистих ASCII-рамок (без псевдографіки)\n"
           "  -h, --help              Показати цю довідку\n"
           "  -v, --version           Показати версію\n",
           prog);
}

static void on_gemini_event(const gemini_event_t *ev, void *userdata) {
    ui_ctx_t *ui = (ui_ctx_t *)userdata;
    ui_handle_gemini_event(ui, ev);
}

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
    setlocale(LC_NUMERIC, "C");
    prctl(PR_SET_DUMPABLE, 0);

    const char *model_arg = NULL;
    const char *key_file_arg = NULL;
    bool ascii_mode = false;
    bool explicit_api = false;

    static const struct option long_opts[] = {
        { "api",      no_argument,       NULL, 'A' },
        { "model",    required_argument, NULL, 'm' },
        { "key-file", required_argument, NULL, 'k' },
        { "ascii",    no_argument,       NULL, 'a' },
        { "help",     no_argument,       NULL, 'h' },
        { "version",  no_argument,       NULL, 'v' },
        { NULL,       0,                 NULL,  0  }
    };

    int opt = 0;
    while ((opt = getopt_long(argc, argv, "m:k:ahvV", long_opts, NULL)) != -1) {
        switch (opt) {
        case 'A':
            explicit_api = true;
            break;
        case 'm':
            model_arg = optarg;
            break;
        case 'k':
            key_file_arg = optarg;
            break;
        case 'a':
            ascii_mode = true;
            break;
        case 'h':
            print_help(argv[0]);
            return 0;
        case 'v':
        case 'V':
            printf("n210-gemini %s\n", N210_VERSION);
            return 0;
        default:
            print_help(argv[0]);
            return 1;
        }
    }

    n210_config_t cfg = {0};
    config_init(&cfg, key_file_arg, model_arg, ascii_mode);
    char key_err[192] = "";
    config_load_api_key(&cfg, key_err, sizeof(key_err));

    if (!explicit_api && !key_file_arg && cfg.api_key[0] == '\0' &&
        getenv("N210_NO_LAUNCH_HANDOFF") == NULL) {
        char *launch_argv[4];
        int li = 0;
        launch_argv[li++] = "n210-gemini-launch";
        if (model_arg && model_arg[0] != '\0') {
            launch_argv[li++] = "--model";
            launch_argv[li++] = (char *)model_arg;
        }
        launch_argv[li] = NULL;
        unsetenv("N210_TERM_PANE");
        execvp("n210-gemini-launch", launch_argv);
        execv("/usr/local/bin/n210-gemini-launch", launch_argv);
        execv("/usr/bin/n210-gemini-launch", launch_argv);
    }

    if (!gemini_global_init()) {
        fprintf(stderr, "Не вдалося ініціалізувати libcurl\n");
        config_cleanup(&cfg);
        return 1;
    }

    chat_store_t store = {0};
    chat_store_init(&store);

    bridge_t bridge = {0};
    bridge_init(&bridge);

    gemini_client_t client = {0};
    ui_ctx_t *ui = ui_create(&cfg, &store, &client, &bridge);
    if (!ui || !gemini_client_init(&client, on_gemini_event, ui)) {
        fprintf(stderr, "Помилка ініціалізації клієнта\n");
        ui_destroy(ui);
        gemini_client_cleanup(&client);
        chat_store_free(&store);
        config_cleanup(&cfg);
        gemini_global_cleanup();
        return 1;
    }

    if (!ui_init_curses(ui)) {
        fprintf(stderr, "Не вдалося ініціалізувати ncursesw\n");
        ui_destroy(ui);
        gemini_client_cleanup(&client);
        chat_store_free(&store);
        config_cleanup(&cfg);
        gemini_global_cleanup();
        return 1;
    }

    if (!setup_signals()) {
        perror("setup_signals");
        ui_destroy(ui);
        gemini_client_cleanup(&client);
        chat_store_free(&store);
        config_cleanup(&cfg);
        gemini_global_cleanup();
        return 1;
    }

    if (cfg.perm_warning && cfg.perm_msg[0] != '\0') {
        ui_set_status(ui, UI_STATE_IDLE, cfg.perm_msg);
    }

    bool should_quit = false;
    int pending_frame_ms = -1;

    while (!should_quit) {
        if (pending_frame_ms == 0) {
            pending_frame_ms = ui_maybe_render(ui, true);
        }

        struct pollfd fds[64];
        fds[0].fd = STDIN_FILENO;
        fds[0].events = POLLIN;
        fds[0].revents = 0;

        fds[1].fd = g_sig_pipe[0];
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int curl_timeout = -1;
        int n_curl = gemini_client_get_pollfds(&client, &fds[2], 62, &curl_timeout);
        int nfds = 2 + n_curl;

        int timeout_ms = -1;
        if (curl_timeout >= 0) timeout_ms = curl_timeout;
        if (pending_frame_ms > 0) {
            if (timeout_ms < 0 || pending_frame_ms < timeout_ms) {
                timeout_ms = pending_frame_ms;
            }
        }

        int pr = poll(fds, (nfds_t)nfds, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        /* Process self-pipe signals */
        if (fds[1].revents & POLLIN) {
            char sbuf[32];
            ssize_t n = read(g_sig_pipe[0], sbuf, sizeof(sbuf));
            if (n > 0) {
                bool saw_resize = false;
                for (ssize_t i = 0; i < n; i++) {
                    if (sbuf[i] == 'W') saw_resize = true;
                    else if (sbuf[i] == 'I' || sbuf[i] == 'T') should_quit = true;
                }
                if (saw_resize && !should_quit) {
                    ui_handle_resize(ui);
                }
            }
        }

        if (should_quit) break;

        /* Process keyboard input */
        if (fds[0].revents & POLLIN) {
            ui_handle_stdin(ui, &should_quit);
        }
        if (fds[0].revents & (POLLHUP | POLLERR)) {
            should_quit = true;
        }

        if (should_quit) break;

        /* Process non-blocking libcurl I/O */
        if (client.active) {
            gemini_client_process_io(&client);
        }

        pending_frame_ms = ui_maybe_render(ui, false);
    }

    ui_destroy(ui);
    gemini_client_cleanup(&client);
    chat_store_free(&store);
    config_cleanup(&cfg);
    gemini_global_cleanup();
    cleanup_signals();
    return 0;
}

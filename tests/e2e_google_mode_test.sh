#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
LAUNCH_BIN="$REPO_DIR/packaging/n210-gemini-launch"
GOOGLE_BIN="$REPO_DIR/packaging/n210-gemini-google"
C11_BIN="$REPO_DIR/n210-gemini"

if [ ! -x "$LAUNCH_BIN" ]; then
    echo "ERROR: missing executable $LAUNCH_BIN" >&2
    exit 1
fi
if [ ! -x "$GOOGLE_BIN" ]; then
    echo "ERROR: missing executable $GOOGLE_BIN" >&2
    exit 1
fi
if [ ! -x "$C11_BIN" ]; then
    echo "ERROR: missing executable $C11_BIN (run make first)" >&2
    exit 1
fi

WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/n210_google_e2e.XXXXXX")
SOCK="e2e-google-$$"
SESS="n210-google-e2e"
PTY_PID=""

stop_case() {
    if [ -n "$PTY_PID" ]; then
        kill "$PTY_PID" >/dev/null 2>&1 || true
        wait "$PTY_PID" >/dev/null 2>&1 || true
        PTY_PID=""
    fi
    tmux -L "$SOCK" kill-server >/dev/null 2>&1 || true
}

cleanup() {
    stop_case
    rm -rf "$WORK_DIR"
}
trap cleanup EXIT INT TERM

mkdir -p "$WORK_DIR/mockbin" "$WORK_DIR/mockx11" "$WORK_DIR/home/.local/bin" "$WORK_DIR/xdg_cfg" "$WORK_DIR/xdg_data"
chmod 700 "$WORK_DIR/home" "$WORK_DIR/xdg_cfg" "$WORK_DIR/xdg_data"

STATE_FILE="$WORK_DIR/agy_logged_in"
LOG_FILE="$WORK_DIR/agy.log"
X11_TRAP_FILE="$WORK_DIR/x11_spawned"

cat > "$WORK_DIR/mockx11/xterm" <<EOF
#!/bin/sh
: > "$X11_TRAP_FILE"
echo "ERROR: xterm should NOT have been spawned!" >&2
exit 99
EOF
chmod 0755 "$WORK_DIR/mockx11/xterm"

cat > "$WORK_DIR/mockbin/agy" <<EOF
#!/bin/sh
set -eu
STATE_FILE="$STATE_FILE"
LOG_FILE="$LOG_FILE"
printf 'agy %s\n' "\$*" >> "\$LOG_FILE"

if [ "\${1:-}" = "--version" ]; then
    echo "1.6.7-mock"
    exit 0
fi

if [ "\${1:-}" = "login" ]; then
    if [ "\${2:-}" = "--status" ]; then
        if [ -f "\$STATE_FILE" ]; then
            exit 0
        fi
        exit 1
    fi
    if [ "\${MOCK_AGY_FAIL_LOGIN:-0}" -ne 0 ]; then
        echo "MOCK_LOGIN_ERR: auth rejected" >&2
        exit "\${MOCK_AGY_FAIL_LOGIN}"
    fi
    : > "\$STATE_FILE"
    exit 0
fi

if [ "\${1:-}" = "logout" ]; then
    rm -f "\$STATE_FILE"
    exit 0
fi

MODEL=""
NO_SERVER=0
while [ \$# -gt 0 ]; do
    case "\$1" in
        --model)
            MODEL="\${2:-}"
            shift 2
            ;;
        --no-server)
            NO_SERVER=1
            shift
            ;;
        *)
            shift
            ;;
    esac
done

if [ "\${MOCK_AGY_CRASH_RC:-0}" -ne 0 ]; then
    echo "MOCK_AGY_CRASH: exiting with \${MOCK_AGY_CRASH_RC}" >&2
    exit "\${MOCK_AGY_CRASH_RC}"
fi

printf 'MOCK_AGY_RUNNING model=%s no_server=%s\n' "\$MODEL" "\$NO_SERVER"
while IFS= read -r _line; do
    :
done
EOF
chmod 0755 "$WORK_DIR/mockbin/agy"

start_in_pty() {
    # Runs n210-gemini-launch inside a 128x35 PTY in background; sets PTY_PID
    python3 -c '
import fcntl, os, pty, signal, struct, subprocess, sys, termios
master, slave = pty.openpty()
fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 35, 128, 0, 0))
proc = subprocess.Popen(
    sys.argv[1:],
    stdin=slave,
    stdout=slave,
    stderr=slave,
    close_fds=True,
)
os.close(slave)
def on_term(_sig, _frm):
    proc.terminate()
    sys.exit(0)
signal.signal(signal.SIGTERM, on_term)
while True:
    try:
        data = os.read(master, 4096)
        if not data:
            break
    except OSError:
        break
proc.wait()
' "$@" >/dev/null 2>&1 &
    PTY_PID=$!
}

wait_for_pane_text() {
    target="$1"
    needle="$2"
    timeout_ds="${3:-80}" # deciseconds (8.0s default)
    i=0
    while [ "$i" -lt "$timeout_ds" ]; do
        snap=$(tmux -L "$SOCK" capture-pane -p -t "$target" 2>/dev/null || true)
        case "$snap" in
            *"$needle"*)
                return 0
                ;;
        esac
        sleep 0.1
        i=$((i + 1))
    done
    echo "ERROR: Timed out waiting for '$needle' in pane $target" >&2
    tmux -L "$SOCK" capture-pane -p -t "$target" >&2 || true
    return 1
}

wait_for_two_panes() {
    i=0
    while [ "$i" -lt 80 ]; do
        cnt=$(tmux -L "$SOCK" list-panes -t "$SESS" 2>/dev/null | wc -l || echo 0)
        if [ "$cnt" -eq 2 ]; then
            return 0
        fi
        sleep 0.1
        i=$((i + 1))
    done
    echo "ERROR: Timed out waiting for 2 tmux panes in $SESS" >&2
    return 1
}

wait_for_session_gone() {
    i=0
    while [ "$i" -lt 60 ]; do
        if ! tmux -L "$SOCK" has-session -t "$SESS" 2>/dev/null; then
            return 0
        fi
        sleep 0.1
        i=$((i + 1))
    done
    echo "ERROR: Timed out waiting for session $SESS to exit" >&2
    return 1
}

export HOME="$WORK_DIR/home"
export XDG_CONFIG_HOME="$WORK_DIR/xdg_cfg"
export XDG_DATA_HOME="$WORK_DIR/xdg_data"
BASE_PATH="$PATH"
export PATH="$WORK_DIR/mockbin:$BASE_PATH"
export DISPLAY=""
export N210_TMUX_SOCKET="$SOCK"
export N210_SESSION_NAME="$SESS"
export TERM="xterm-256color"
export LANG="en_US.UTF-8"
export LC_ALL="en_US.UTF-8"
export GEMINI_API_KEY="test-google-e2e-api-key"

echo "=== Case 0: Invalid CLI flags rejected BEFORE X11 + empty HOME guard ==="
rm -f "$X11_TRAP_FILE"
for bad_args in "--bogus-flag" "--model" "--api --login" "--ascii"; do
    rc=0
    # shellcheck disable=SC2086
    DISPLAY=":99" PATH="$WORK_DIR/mockx11:$PATH" "$LAUNCH_BIN" $bad_args >/dev/null 2>"$WORK_DIR/cli_err" || rc=$?
    if [ "$rc" -eq 0 ]; then
        echo "ERROR: Expected non-zero exit for invalid args: $bad_args" >&2
        exit 1
    fi
    if [ -e "$X11_TRAP_FILE" ]; then
        echo "ERROR: X11 terminal was spawned for invalid args: $bad_args" >&2
        exit 1
    fi
    if [ ! -s "$WORK_DIR/cli_err" ]; then
        echo "ERROR: Expected stderr message for invalid args: $bad_args" >&2
        exit 1
    fi
done
# Verify unset/empty HOME does not fail under set -u
env -u HOME "$LAUNCH_BIN" --help >/dev/null
env -u HOME "$GOOGLE_BIN" --help >/dev/null

# Verify --version / -v / -V across all commands without spawning X11
rm -f "$X11_TRAP_FILE"
v_out=$(DISPLAY=":99" PATH="$WORK_DIR/mockbin:$WORK_DIR/mockx11:$BASE_PATH" "$LAUNCH_BIN" --version)
case "$v_out" in
    *"n210-gemini 1.1.2"* ) ;;
    *) echo "ERROR: Unexpected launch --version output: $v_out" >&2; exit 1 ;;
esac
case "$v_out" in
    *"agy: 1.6.7-mock"* ) ;;
    *) echo "ERROR: Missing agy version in launch --version output: $v_out" >&2; exit 1 ;;
esac
v_short=$(DISPLAY=":99" PATH="$WORK_DIR/mockx11:$BASE_PATH" env -u HOME "$LAUNCH_BIN" -v)
case "$v_short" in
    *"n210-gemini 1.1.2"*) ;;
    *) echo "ERROR: Unexpected launch -v output: $v_short" >&2; exit 1 ;;
esac
[ ! -e "$X11_TRAP_FILE" ] || { echo "ERROR: X11 spawned during --version" >&2; exit 1; }
[ "$("$GOOGLE_BIN" --version)" = "n210-gemini-google 1.1.2" ]
[ "$("$C11_BIN" --version)" = "n210-gemini 1.1.2" ]
[ "$("$C11_BIN" -V)" = "n210-gemini 1.1.2" ]

# Bare n210-gemini without GEMINI_API_KEY and without --api must hand off to n210-gemini-launch (not prompt for API key!)
mkdir -p "$WORK_DIR/handoff_bin"
cat > "$WORK_DIR/handoff_bin/n210-gemini-launch" <<'EOF'
#!/bin/sh
printf 'HANDOFF_LAUNCH %s\n' "$*"
exit 0
EOF
chmod 0755 "$WORK_DIR/handoff_bin/n210-gemini-launch"
ho_out=$(env -u GEMINI_API_KEY -u N210_TERM_PANE PATH="$WORK_DIR/handoff_bin:$BASE_PATH" "$C11_BIN" --model neon)
[ "$ho_out" = "HANDOFF_LAUNCH --model neon" ] || { echo "ERROR: bare n210-gemini failed handoff: $ho_out" >&2; exit 1; }
echo "[PASS] Case 0: Invalid/incompatible CLI flags, --version/-v/-V & bare n210-gemini handoff verified"

echo "=== Case 1: Google Sign-In default mode + non-wrapped 63-col pane (capture-pane without -J) + nested TMUX ==="
TMUX="/tmp/fake-nested,123,0" start_in_pty "$LAUNCH_BIN"
wait_for_two_panes
# Verify WITHOUT -J that the 58-char banner & menu options fit on single lines (no 39-col premature wrap!)
wait_for_pane_text "${SESS}:0.0" "==========================================================" 80
wait_for_pane_text "${SESS}:0.0" "[Enter / 1] Увійти через Google у браузері" 80

RAW_SNAP=$(tmux -L "$SOCK" capture-pane -p -t "${SESS}:0.0")
case "$RAW_SNAP" in
    *"=========================================================="*"  [Enter / 1] Увійти через Google у браузері"*)
        ;;
    *)
        echo "ERROR: Banner or menu option wrapped unexpectedly in raw capture-pane:" >&2
        printf '%s\n' "$RAW_SNAP" >&2
        exit 1
        ;;
esac

# Verify 50/50 128x35 split (63/64 cols + 1 border = 128)
PANES_INFO=$(tmux -L "$SOCK" list-panes -t "$SESS" -F '#{pane_index}|#{pane_width}|#{pane_height}|#{pane_active}|#{pane_current_command}')
LEFT_LINE=$(printf '%s\n' "$PANES_INFO" | sed -n '1p')
RIGHT_LINE=$(printf '%s\n' "$PANES_INFO" | sed -n '2p')
LEFT_W=$(printf '%s' "$LEFT_LINE" | cut -d'|' -f2)
LEFT_H=$(printf '%s' "$LEFT_LINE" | cut -d'|' -f3)
RIGHT_W=$(printf '%s' "$RIGHT_LINE" | cut -d'|' -f2)
RIGHT_H=$(printf '%s' "$RIGHT_LINE" | cut -d'|' -f3)
if [ "$LEFT_H" != "35" ] || [ "$RIGHT_H" != "35" ] || [ "$((LEFT_W + RIGHT_W))" -ne 127 ] || [ "$LEFT_W" -lt 63 ] || [ "$LEFT_W" -gt 64 ]; then
    echo "ERROR: Expected 50/50 128x35 split (63/64 cols), got left=${LEFT_W}x${LEFT_H} right=${RIGHT_W}x${RIGHT_H}" >&2
    printf '%s\n' "$PANES_INFO" >&2
    exit 1
fi

# Press Enter in left pane to select [Enter / 1] Google Browser Sign-In
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" Enter
wait_for_pane_text "${SESS}:0.0" "MOCK_AGY_RUNNING model=gemini-helium no_server=1" 80

if [ ! -f "$STATE_FILE" ]; then
    echo "ERROR: Expected mock agy login to mark $STATE_FILE" >&2
    exit 1
fi
if ! grep -q '^agy login --status$' "$LOG_FILE" || ! grep -q '^agy login$' "$LOG_FILE"; then
    echo "ERROR: Expected agy login --status and agy login in log:" >&2
    cat "$LOG_FILE" >&2
    exit 1
fi

# Verify right pane is interactive bash with PATH containing ~/.local/bin:/usr/local/bin
tmux -L "$SOCK" send-keys -t "${SESS}:0.1" -l 'case ":$PATH:" in *":$HOME/.local/bin:/usr/local/bin:"*) printf "%s%s\n" RIGHT_PATH _OK ;; *) printf "BAD:%s\n" "$PATH" ;; esac'
tmux -L "$SOCK" send-keys -t "${SESS}:0.1" Enter
wait_for_pane_text "${SESS}:0.1" "RIGHT_PATH_OK" 50
echo "[PASS] Case 1: Google Sign-In + raw 63-col no-wrap + nested TMUX + bash PATH"

echo "=== Case 2: Mode/action flags on existing session (--model, --new, --logout) ==="
# Existing session has model=gemini-helium; invoking --model neon without --new must recreate it!
start_in_pty "$LAUNCH_BIN" --model neon
wait_for_pane_text "${SESS}:0.0" "MOCK_AGY_RUNNING model=neon no_server=1" 80

# Invoking --logout on existing session must recreate, run agy logout, remove STATE_FILE, and exit cleanly
start_in_pty "$LAUNCH_BIN" --logout
wait_for_session_gone
if [ -f "$STATE_FILE" ]; then
    echo "ERROR: Expected --logout to remove $STATE_FILE" >&2
    exit 1
fi
stop_case
echo "[PASS] Case 2: --model recreates existing session & --logout logs out and exits cleanly"

echo "=== Case 3: --login failure recovery pauses before menu ==="
rm -f "$STATE_FILE"
MOCK_AGY_FAIL_LOGIN=42 start_in_pty "$LAUNCH_BIN" --login --new
wait_for_two_panes
wait_for_pane_text "${SESS}:0.0" "Помилка входу (код 42)." 80
wait_for_pane_text "${SESS}:0.0" "Натисніть Enter для повернення до меню..." 80
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" Enter
wait_for_pane_text "${SESS}:0.0" "Оберіть спосіб входу" 80
stop_case
echo "[PASS] Case 3: --login error code 42 shown and paused before menu"

echo "=== Case 4: agy non-zero exit recovery + [3] API fallback with --model forwarding ==="
: > "$STATE_FILE"
MOCK_AGY_CRASH_RC=7 start_in_pty "$LAUNCH_BIN" --model neon --new
wait_for_two_panes
wait_for_pane_text "${SESS}:0.0" "Помилка: agy завершився з кодом 7." 80
wait_for_pane_text "${SESS}:0.0" "[Enter] Повторити" 80
wait_for_pane_text "${SESS}:0.0" "[3]     API-ключ" 80
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" -l "3"
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" Enter
wait_for_pane_text "${SESS}:0.0" "[neon]" 80
wait_for_pane_text "${SESS}:0.0" "IDLE" 80
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" F10
wait_for_session_gone
stop_case
echo "[PASS] Case 4: agy crash recovery menu + [3] API fallback forwarded --model neon"

echo "=== Case 5: Missing agy + [3] API fallback with --model forwarding ==="
PATH="$BASE_PATH"
# Ensure no real agy is on PATH for this subcase
NO_AGY_PATH=$(printf '%s' "$BASE_PATH" | tr ':' '\n' | while IFS= read -r dir; do
    if [ -n "$dir" ] && [ ! -x "$dir/agy" ]; then
        printf '%s:' "$dir"
    fi
done)
NO_AGY_PATH="${NO_AGY_PATH%:}"
PATH="$NO_AGY_PATH" start_in_pty "$LAUNCH_BIN" --model carbon --new
wait_for_two_panes
wait_for_pane_text "${SESS}:0.0" "Не знайдено Google Antigravity CLI (agy)." 80
wait_for_pane_text "${SESS}:0.0" "[3]     Перейти в легкий режим з API-ключем" 80
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" -l "3"
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" Enter
wait_for_pane_text "${SESS}:0.0" "[carbon]" 80
wait_for_pane_text "${SESS}:0.0" "IDLE" 80
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" F10
wait_for_session_gone
stop_case
export PATH="$WORK_DIR/mockbin:$BASE_PATH"
echo "[PASS] Case 5: Missing agy prompt + [3] API fallback forwarded --model carbon"

echo "=== Case 6: --api fallback mode launches C11 n210-gemini ==="
start_in_pty "$LAUNCH_BIN" --api --new
wait_for_two_panes
wait_for_pane_text "${SESS}:0.0" "[helium]" 80
wait_for_pane_text "${SESS}:0.0" "IDLE" 80

PANES_INFO2=$(tmux -L "$SOCK" list-panes -t "$SESS" -F '#{pane_index}|#{pane_width}|#{pane_height}|#{pane_current_command}')
LEFT_LINE2=$(printf '%s\n' "$PANES_INFO2" | sed -n '1p')
RIGHT_LINE2=$(printf '%s\n' "$PANES_INFO2" | sed -n '2p')
LEFT_W2=$(printf '%s' "$LEFT_LINE2" | cut -d'|' -f2)
LEFT_H2=$(printf '%s' "$LEFT_LINE2" | cut -d'|' -f3)
RIGHT_W2=$(printf '%s' "$RIGHT_LINE2" | cut -d'|' -f2)
RIGHT_H2=$(printf '%s' "$RIGHT_LINE2" | cut -d'|' -f3)
if [ "$LEFT_H2" != "35" ] || [ "$RIGHT_H2" != "35" ] || [ "$((LEFT_W2 + RIGHT_W2))" -ne 127 ] || [ "$LEFT_W2" -lt 63 ] || [ "$LEFT_W2" -gt 64 ]; then
    echo "ERROR: Expected 50/50 128x35 split in --api mode, got left=${LEFT_W2}x${LEFT_H2} right=${RIGHT_W2}x${RIGHT_H2}" >&2
    printf '%s\n' "$PANES_INFO2" >&2
    exit 1
fi

tmux -L "$SOCK" send-keys -t "${SESS}:0.0" F10
wait_for_session_gone
stop_case
echo "[PASS] Case 6: n210-gemini-launch --api launches C11 binary in 63/64 split and exits cleanly on F10"
echo "ALL GOOGLE MODE E2E TESTS PASSED."

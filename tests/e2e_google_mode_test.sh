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

mkdir -p "$WORK_DIR/mockbin" "$WORK_DIR/mockx11" "$WORK_DIR/mockweb" \
    "$WORK_DIR/home/.local/bin" "$WORK_DIR/xdg_cfg" "$WORK_DIR/xdg_data"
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
if [ "\${N210_FORCE_NO_PCLMUL:-0}" = "1" ]; then
    echo "Illegal instruction (mock pclmul crash)" >&2
    exit 132
fi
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
    timeout_ds="${3:-80}"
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

echo "=== Case 0: Invalid CLI flags rejected BEFORE X11, --version, Atom pclmul guard & bare handoff ==="
rm -f "$X11_TRAP_FILE"
for bad_args in "--bogus-flag" "--model" "--api --login" "--api --web" "--web --agy" "--ascii"; do
    rc=0
    # shellcheck disable=SC2086
    DISPLAY=":99" N210_FORCE_CPU_AGY=1 PATH="$WORK_DIR/mockx11:$PATH" "$LAUNCH_BIN" $bad_args >/dev/null 2>"$WORK_DIR/cli_err" || rc=$?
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

# --agy on Atom N450 (no pclmulqdq) must fail cleanly BEFORE spawning X11 or running agy
rc=0
DISPLAY=":99" N210_FORCE_NO_PCLMUL=1 PATH="$WORK_DIR/mockbin:$WORK_DIR/mockx11:$BASE_PATH" "$LAUNCH_BIN" --agy >/dev/null 2>"$WORK_DIR/atom_agy_err" || rc=$?
[ "$rc" -ne 0 ] || { echo "ERROR: --agy should fail on CPU without pclmulqdq" >&2; exit 1; }
[ ! -e "$X11_TRAP_FILE" ] || { echo "ERROR: X11 spawned on rejected --agy" >&2; exit 1; }

# Verify unset/empty HOME does not fail under set -u
env -u HOME "$LAUNCH_BIN" --help >/dev/null
env -u HOME "$GOOGLE_BIN" --help >/dev/null

# Verify --version / -v / -V on pclmul-capable CPU and Atom N450 CPU (without invoking agy!)
rm -f "$X11_TRAP_FILE"
v_out=$(DISPLAY=":99" N210_FORCE_CPU_AGY=1 PATH="$WORK_DIR/mockbin:$WORK_DIR/mockx11:$BASE_PATH" "$LAUNCH_BIN" --version)
case "$v_out" in
    *"n210-gemini 1.2.0"* ) ;;
    *) echo "ERROR: Unexpected launch --version output: $v_out" >&2; exit 1 ;;
esac
case "$v_out" in
    *"agy: 1.6.7-mock"* ) ;;
    *) echo "ERROR: Missing agy version in launch --version output: $v_out" >&2; exit 1 ;;
esac

v_atom=$(DISPLAY=":99" N210_FORCE_NO_PCLMUL=1 PATH="$WORK_DIR/mockbin:$WORK_DIR/mockx11:$BASE_PATH" "$LAUNCH_BIN" --version)
case "$v_atom" in
    *"n210-gemini 1.2.0"*"Google Web"* ) ;;
    *) echo "ERROR: Unexpected Atom N450 --version output: $v_atom" >&2; exit 1 ;;
esac

v_short=$(DISPLAY=":99" PATH="$WORK_DIR/mockx11:$BASE_PATH" env -u HOME "$LAUNCH_BIN" -v)
case "$v_short" in
    *"n210-gemini 1.2.0"*) ;;
    *) echo "ERROR: Unexpected launch -v output: $v_short" >&2; exit 1 ;;
esac
[ ! -e "$X11_TRAP_FILE" ] || { echo "ERROR: X11 spawned during --version" >&2; exit 1; }
[ "$("$GOOGLE_BIN" --version)" = "n210-gemini-google 1.2.0" ]
[ "$("$C11_BIN" --version)" = "n210-gemini 1.2.0" ]
[ "$("$C11_BIN" -V)" = "n210-gemini 1.2.0" ]

# Bare n210-gemini without GEMINI_API_KEY and without --api must ALWAYS hand off to n210-gemini-launch,
# EVEN when N210_TERM_PANE is inherited from the right terminal pane!
mkdir -p "$WORK_DIR/handoff_bin"
cat > "$WORK_DIR/handoff_bin/n210-gemini-launch" <<'EOF'
#!/bin/sh
printf 'HANDOFF_LAUNCH pane=%s args=%s\n' "${N210_TERM_PANE:-unset}" "$*"
exit 0
EOF
chmod 0755 "$WORK_DIR/handoff_bin/n210-gemini-launch"
ho_out=$(env -u GEMINI_API_KEY -u N210_TERM_PANE PATH="$WORK_DIR/handoff_bin:$BASE_PATH" "$C11_BIN" --model neon)
[ "$ho_out" = "HANDOFF_LAUNCH pane=unset args=--model neon" ] || { echo "ERROR: bare n210-gemini failed handoff: $ho_out" >&2; exit 1; }
ho_out2=$(env -u GEMINI_API_KEY N210_TERM_PANE="%7" PATH="$WORK_DIR/handoff_bin:$BASE_PATH" "$C11_BIN")
[ "$ho_out2" = "HANDOFF_LAUNCH pane=unset args=" ] || { echo "ERROR: n210-gemini inside N210_TERM_PANE failed handoff: $ho_out2" >&2; exit 1; }
echo "[PASS] Case 0: CLI validation, --version, Atom pclmul guard & bare handoff verified"

echo "=== Case 1: Atom N450 (no pclmulqdq) default 50/50 Google Web + Terminal split ==="
WEB_LOG="$WORK_DIR/web_split.log"
cat > "$WORK_DIR/mockweb/xprop" <<'EOF'
#!/bin/sh
echo "_NET_WORKAREA(CARDINAL) = 0, 0, 1024, 574"
EOF
cat > "$WORK_DIR/mockweb/firefox" <<EOF
#!/bin/sh
printf 'firefox %s\n' "\$*" >> "$WEB_LOG"
sleep 0.2
EOF
cat > "$WORK_DIR/mockweb/xterm" <<EOF
#!/bin/sh
printf 'xterm %s\n' "\$*" >> "$WEB_LOG"
sleep 0.2
EOF
cat > "$WORK_DIR/mockweb/wmctrl" <<EOF
#!/bin/sh
if [ "\${1:-}" = "-lp" ]; then
    echo "0x01000001  0 111 N210GeminiWeb.N210GeminiWeb antix1 Gemini"
    echo "0x01000002  0 222 N210GeminiTerm.XTerm antix1 N210 Terminal"
    exit 0
fi
printf 'wmctrl %s\n' "\$*" >> "$WEB_LOG"
EOF
chmod 0755 "$WORK_DIR/mockweb/xprop" "$WORK_DIR/mockweb/firefox" "$WORK_DIR/mockweb/xterm" "$WORK_DIR/mockweb/wmctrl"

N210_FORCE_NO_PCLMUL=1 N210_BROWSER="$WORK_DIR/mockweb/firefox" DISPLAY=":99" PATH="$WORK_DIR/mockweb:$WORK_DIR/mockbin:$BASE_PATH" "$LAUNCH_BIN"
sleep 0.3

if ! grep -q "firefox --no-remote --profile $XDG_CONFIG_HOME/n210-gemini/firefox-profile --class N210GeminiWeb --name N210GeminiWeb --width 512 --height 574 https://gemini.google.com/app" "$WEB_LOG"; then
    echo "ERROR: Expected Firefox N210GeminiWeb launch on Atom N450:" >&2
    cat "$WEB_LOG" >&2
    exit 1
fi
if ! grep -q "xterm -class N210GeminiTerm -name N210GeminiTerm .*+512+0 " "$WEB_LOG"; then
    echo "ERROR: Expected xterm N210GeminiTerm right half launch:" >&2
    cat "$WEB_LOG" >&2
    exit 1
fi
if ! grep -q "wmctrl -i -r 0x01000001 -e 0,0,0,512,574" "$WEB_LOG" || \
   ! grep -q "wmctrl -i -r 0x01000002 -e 0,512,0,512,574" "$WEB_LOG"; then
    echo "ERROR: Expected 50/50 wmctrl snap commands:" >&2
    cat "$WEB_LOG" >&2
    exit 1
fi
[ -f "$XDG_CONFIG_HOME/n210-gemini/firefox-profile/user.js" ]
[ -f "$XDG_CONFIG_HOME/n210-gemini/firefox-profile/chrome/userChrome.css" ]

# Also test Chromium --app launch path & --login URL
cat > "$WORK_DIR/mockweb/chromium" <<EOF
#!/bin/sh
printf 'chromium %s\n' "\$*" >> "$WEB_LOG"
sleep 0.2
EOF
chmod 0755 "$WORK_DIR/mockweb/chromium"
: > "$WEB_LOG"
N210_FORCE_NO_PCLMUL=1 N210_BROWSER="$WORK_DIR/mockweb/chromium" DISPLAY=":99" PATH="$WORK_DIR/mockweb:$WORK_DIR/mockbin:$BASE_PATH" "$LAUNCH_BIN" --login
sleep 0.2
if ! grep -q "chromium --app=https://accounts.google.com/ServiceLogin?continue=https%3A%2F%2Fgemini.google.com%2Fapp --class=N210GeminiWeb --name=N210GeminiWeb --user-data-dir=$XDG_CONFIG_HOME/n210-gemini/chromium-profile --window-position=0,0 --window-size=512,574" "$WEB_LOG"; then
    echo "ERROR: Expected Chromium --app login launch:" >&2
    cat "$WEB_LOG" >&2
    exit 1
fi

N210_FORCE_NO_PCLMUL=1 "$LAUNCH_BIN" --logout >/dev/null
[ ! -e "$XDG_CONFIG_HOME/n210-gemini/firefox-profile" ]
[ ! -e "$XDG_CONFIG_HOME/n210-gemini/chromium-profile" ]
echo "[PASS] Case 1: Atom N450 Google Web (Firefox & Chromium --app) + Terminal 50/50 split & --logout verified"

export N210_FORCE_CPU_AGY=1

echo "=== Case 2: agy Google Sign-In mode (when CPU supports pclmulqdq) without any API_KEY menu ==="
TMUX="/tmp/fake-nested,123,0" start_in_pty "$LAUNCH_BIN" --agy
wait_for_two_panes
wait_for_pane_text "${SESS}:0.0" "==========================================================" 80
wait_for_pane_text "${SESS}:0.0" "[Enter / 1] Увійти через Google у браузері" 80

RAW_SNAP=$(tmux -L "$SOCK" capture-pane -p -t "${SESS}:0.0")
case "$RAW_SNAP" in
    *"API-ключ"*|*"API_KEY"*)
        echo "ERROR: Google Sign-In menu must NOT offer API-ключ option:" >&2
        printf '%s\n' "$RAW_SNAP" >&2
        exit 1
        ;;
esac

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

tmux -L "$SOCK" send-keys -t "${SESS}:0.0" Enter
wait_for_pane_text "${SESS}:0.0" "MOCK_AGY_RUNNING model=gemini-helium no_server=1" 80

[ -f "$STATE_FILE" ] || { echo "ERROR: Expected mock agy login to mark $STATE_FILE" >&2; exit 1; }
grep -q '^agy login --status$' "$LOG_FILE"
grep -q '^agy login$' "$LOG_FILE"

tmux -L "$SOCK" send-keys -t "${SESS}:0.1" -l 'case ":$PATH:" in *":$HOME/.local/bin:/usr/local/bin:"*) printf "%s%s\n" RIGHT_PATH _OK ;; *) printf "BAD:%s\n" "$PATH" ;; esac'
tmux -L "$SOCK" send-keys -t "${SESS}:0.1" Enter
wait_for_pane_text "${SESS}:0.1" "RIGHT_PATH_OK" 50
echo "[PASS] Case 2: agy Google Sign-In mode + 63/64 split + no API_KEY menu verified"

echo "=== Case 3: Mode/action flags on existing session (--model, --logout) ==="
start_in_pty "$LAUNCH_BIN" --agy --model neon
wait_for_pane_text "${SESS}:0.0" "MOCK_AGY_RUNNING model=neon no_server=1" 80

start_in_pty "$LAUNCH_BIN" --agy --logout
wait_for_session_gone
[ ! -f "$STATE_FILE" ] || { echo "ERROR: Expected --logout to remove $STATE_FILE" >&2; exit 1; }
stop_case
echo "[PASS] Case 3: --model recreates session & --logout exits cleanly"

echo "=== Case 4: --login failure & agy crash recovery have NO API-key option ==="
rm -f "$STATE_FILE"
MOCK_AGY_FAIL_LOGIN=42 start_in_pty "$LAUNCH_BIN" --agy --login --new
wait_for_two_panes
wait_for_pane_text "${SESS}:0.0" "Помилка входу (код 42)." 80
wait_for_pane_text "${SESS}:0.0" "Натисніть Enter для повернення до меню..." 80
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" Enter
wait_for_pane_text "${SESS}:0.0" "Увійдіть через обліковий запис Google" 80
stop_case

: > "$STATE_FILE"
MOCK_AGY_CRASH_RC=7 start_in_pty "$LAUNCH_BIN" --agy --model neon --new
wait_for_two_panes
wait_for_pane_text "${SESS}:0.0" "Помилка: agy завершився з кодом 7." 80
wait_for_pane_text "${SESS}:0.0" "[Enter] Повторити" 80
CRASH_SNAP=$(tmux -L "$SOCK" capture-pane -p -t "${SESS}:0.0")
case "$CRASH_SNAP" in
    *"API-ключ"*|*"API_KEY"*)
        echo "ERROR: Crash menu must NOT show API-ключ option:" >&2
        printf '%s\n' "$CRASH_SNAP" >&2
        exit 1
        ;;
esac
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" -l "q"
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" Enter
wait_for_session_gone
stop_case
echo "[PASS] Case 4: --login error recovery & crash recovery without API-key option verified"

echo "=== Case 5: --api mode (explicit opt-in) launches C11 n210-gemini ==="
start_in_pty "$LAUNCH_BIN" --api --new
wait_for_two_panes
wait_for_pane_text "${SESS}:0.0" "[helium]" 80
wait_for_pane_text "${SESS}:0.0" "IDLE" 80
tmux -L "$SOCK" send-keys -t "${SESS}:0.0" F10
wait_for_session_gone
stop_case
echo "[PASS] Case 5: n210-gemini-launch --api launches C11 binary in 63/64 split and exits cleanly on F10"
echo "ALL GOOGLE MODE E2E TESTS PASSED."

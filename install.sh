#!/bin/sh
set -eu

AUTO_YES=0
SKIP_DEPS=0
SKIP_AGY=0
PREFIX="/usr/local"

while [ $# -gt 0 ]; do
    case "$1" in
        -y|--yes)
            AUTO_YES=1
            shift
            ;;
        --no-deps)
            SKIP_DEPS=1
            shift
            ;;
        --skip-agy)
            SKIP_AGY=1
            shift
            ;;
        --prefix)
            PREFIX="${2:?Missing argument for --prefix}"
            shift 2
            ;;
        -h|--help)
            echo "Використання: $0 [-y|--yes] [--no-deps] [--skip-agy] [--prefix DIR]"
            exit 0
            ;;
        *)
            echo "Невідома опція: $1" >&2
            exit 1
            ;;
    esac
done

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$SCRIPT_DIR"

ask_yes() {
    prompt="$1"
    if [ "$AUTO_YES" -eq 1 ]; then
        return 0
    fi
    printf '%s [Y/n]: ' "$prompt"
    read -r ans || ans="n"
    case "$ans" in
        ""|[Yy]|[Yy][Ee][Ss]|[Тт]|[Тт][Аа][Кк]) return 0 ;;
        *) return 1 ;;
    esac
}

run_root() {
    if [ "$(id -u)" -eq 0 ]; then
        "$@"
    elif command -v sudo >/dev/null 2>&1; then
        sudo "$@"
    else
        echo "Потрібні права root або sudo для: $*" >&2
        exit 1
    fi
}

# Resolve target user's home directory (handles running under sudo)
TARGET_USER="${SUDO_USER:-}"
TARGET_HOME="${HOME:-}"
IS_SUDO_USER=0
if [ "$(id -u)" -eq 0 ] && [ -n "$TARGET_USER" ] && [ "$TARGET_USER" != "root" ]; then
    SUDO_HOME=$(getent passwd "$TARGET_USER" 2>/dev/null | cut -d: -f6 || true)
    if [ -n "$SUDO_HOME" ] && [ -d "$SUDO_HOME" ]; then
        TARGET_HOME="$SUDO_HOME"
        IS_SUDO_USER=1
    fi
fi

if [ -z "$TARGET_HOME" ]; then
    if command -v id >/dev/null 2>&1; then
        CUR_USER=$(id -un 2>/dev/null || true)
        if [ -n "$CUR_USER" ]; then
            TARGET_HOME=$(getent passwd "$CUR_USER" 2>/dev/null | cut -d: -f6 || true)
        fi
    fi
fi

sh_quote() {
    printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}

run_as_target() {
    if [ "$IS_SUDO_USER" -eq 1 ]; then
        if command -v sudo >/dev/null 2>&1; then
            sudo -u "$TARGET_USER" -H "$@"
        else
            cmd=""
            for arg in "$@"; do
                cmd="$cmd $(sh_quote "$arg")"
            done
            su -s /bin/sh "$TARGET_USER" -c \
                "HOME=$(sh_quote "$TARGET_HOME") USER=$(sh_quote "$TARGET_USER") LOGNAME=$(sh_quote "$TARGET_USER"); export HOME USER LOGNAME; exec$cmd"
        fi
    else
        "$@"
    fi
}

fix_owner() {
    if [ "$IS_SUDO_USER" -eq 1 ]; then
        chown "$(id -u "$TARGET_USER"):$(id -g "$TARGET_USER")" "$@" 2>/dev/null || true
    fi
}

echo "=== Встановлення / Install: n210-gemini v1.7.0 (Samsung N210 / antiX-26.1 / Debian 13) ==="

# 1. Check / install dependencies
if [ "$SKIP_DEPS" -eq 0 ] && command -v apt-get >/dev/null 2>&1; then
    PKGS="tmux libncurses-dev libcurl4-openssl-dev libgtk-3-dev libwebkit2gtk-4.1-dev libvte-2.91-dev xterm make gcc pkg-config curl ca-certificates"
    MISSING=""
    for pkg in $PKGS; do
        if ! dpkg-query -W -f='${Status}' "$pkg" 2>/dev/null | grep -q "install ok installed"; then
            MISSING="$MISSING $pkg"
        fi
    done

    if [ -n "$MISSING" ]; then
        echo "Необхідні пакунки:$MISSING"
        if ask_yes "Встановити відсутні пакунки через apt-get?"; then
            run_root apt-get update
            # shellcheck disable=SC2086
            run_root apt-get install -y --no-install-recommends $MISSING
        fi
    else
        echo "Усі необхідні пакунки вже встановлено."
    fi
fi

# 2. Detect Intel Atom (Bonnell) CPU & build native C11 fallback binary
BONNELL_FLAG=0
if [ -r /proc/cpuinfo ] && grep -qiE 'Atom|Bonnell|N450|N455|N470|N550' /proc/cpuinfo; then
    BONNELL_FLAG=1
    echo "Виявлено процесор Intel Atom — збірка з BONNELL=1 (-march=bonnell -mtune=bonnell)."
else
    echo "Використовується стандартна збірка x86_64."
fi

make clean
if [ "$IS_SUDO_USER" -eq 1 ] && run_as_target test -w "$SCRIPT_DIR" 2>/dev/null; then
    run_as_target make BONNELL="$BONNELL_FLAG"
    run_as_target make BONNELL="$BONNELL_FLAG" test
    run_as_target make BONNELL="$BONNELL_FLAG" strip
else
    make BONNELL="$BONNELL_FLAG"
    make BONNELL="$BONNELL_FLAG" test
    make BONNELL="$BONNELL_FLAG" strip
    if [ "$IS_SUDO_USER" -eq 1 ]; then
        for f in src/*.o tests/*.o n210-gemini unit_tests; do
            [ -e "$f" ] && fix_owner "$f"
        done
    fi
fi

# 3. Install binaries & packaging files (n210-gemini, n210-gemini-google, n210-gemini-launch, tmux.conf, .desktop)
if [ -w "$PREFIX" ] || { [ ! -e "$PREFIX" ] && [ -w "$(dirname "$PREFIX")" ]; }; then
    make PREFIX="$PREFIX" install
else
    run_root make PREFIX="$PREFIX" install
fi

# 4. Install Google Antigravity CLI (agy) ONLY if CPU supports pclmulqdq
if [ "$SKIP_AGY" -eq 0 ]; then
    if [ -r /proc/cpuinfo ] && ! grep -qiE '^flags[[:space:]]*:.*\bpclmulqdq\b' /proc/cpuinfo 2>/dev/null; then
        echo "Процесор без pclmulqdq (Intel Atom N450): пропускаємо agy — працюватиме вхід Google через браузер (gemini.google.com) + bash 50/50 без API-ключа."
    elif PATH="${TARGET_HOME}/.local/bin:/usr/local/bin:$PATH" command -v agy >/dev/null 2>&1; then
        echo "Офіційний Google Antigravity CLI (agy) вже встановлено."
    else
        echo "Встановлення офіційного Google Antigravity CLI (agy)..."
        if command -v curl >/dev/null 2>&1 && command -v bash >/dev/null 2>&1; then
            AGY_INSTALL_CMD='tmp=$(mktemp "${TMPDIR:-/tmp}/agy_install.XXXXXX") || exit 1; rc=0; if curl -fsSL https://antigravity.google/cli/install.sh -o "$tmp"; then bash "$tmp" || rc=$?; else rc=$?; fi; rm -f "$tmp"; exit "$rc"'
            if [ "$IS_SUDO_USER" -eq 1 ]; then
                run_as_target sh -c "$AGY_INSTALL_CMD" \
                    || echo "Попередження: не вдалося встановити agy (доступний веб-режим gemini.google.com)." >&2
            else
                sh -c "$AGY_INSTALL_CMD" \
                    || echo "Попередження: не вдалося встановити agy (доступний веб-режим gemini.google.com)." >&2
            fi
        else
            echo "Попередження: потрібні curl і bash для автоматичного встановлення agy." >&2
        fi
    fi
fi

# 5. IceWM winoptions integration
ICEWM_DIR="${TARGET_HOME}/.icewm"
WINOPTS="${ICEWM_DIR}/winoptions"
SNIPPET="${SCRIPT_DIR}/packaging/icewm-winoptions.snippet"

if [ -f "$SNIPPET" ]; then
    if ask_yes "Оновити/додати правила безрамкового 50/50 вікна у ${WINOPTS}?"; then
        [ -d "$ICEWM_DIR" ] || mkdir -p "$ICEWM_DIR"
        if [ -f "$WINOPTS" ] && grep -q "N210GeminiWeb\.N210GeminiWeb\.geometry" "$WINOPTS"; then
            echo "Правила IceWM уже оновлено у ${WINOPTS}."
        else
            if [ -f "$WINOPTS" ]; then
                tmp_w=$(mktemp "${TMPDIR:-/tmp}/n210_winopts.XXXXXX" 2>/dev/null || true)
                if [ -n "$tmp_w" ]; then
                    grep -vE 'N210Gemini|stterm\.N210Gemini|# N210 Gemini|# 50/50 split for Google Web' "$WINOPTS" > "$tmp_w" || true
                    mv "$tmp_w" "$WINOPTS"
                fi
            fi
            printf '\n' >> "$WINOPTS"
            cat "$SNIPPET" >> "$WINOPTS"
            echo "Правила IceWM оновлено у ${WINOPTS}."
        fi
        fix_owner "$ICEWM_DIR" "$WINOPTS"
        if [ -n "${DISPLAY:-}" ]; then
            if command -v icesh >/dev/null 2>&1 && icesh restart >/dev/null 2>&1; then
                :
            elif command -v pkill >/dev/null 2>&1; then
                pkill -HUP -x icewm >/dev/null 2>&1 || true
            fi
        fi
    fi
fi

# 6. User desktop menu entry (skip duplicate if system PREFIX already installs it)
if [ "$IS_SUDO_USER" -eq 1 ]; then
    USER_LOCAL="${TARGET_HOME}/.local"
    USER_SHARE="${USER_LOCAL}/share"
    USER_APPS="${USER_SHARE}/applications"
else
    USER_SHARE="${XDG_DATA_HOME:-$TARGET_HOME/.local/share}"
    USER_LOCAL=$(dirname "$USER_SHARE")
    USER_APPS="${USER_SHARE}/applications"
fi

SYS_DESKTOP="${PREFIX}/share/applications/n210-gemini.desktop"
NEED_USER_DESKTOP=1
case "$PREFIX" in
    /usr|/usr/local)
        if [ -f "$SYS_DESKTOP" ] && [ ! -e "${USER_APPS}/n210-gemini.desktop" ]; then
            NEED_USER_DESKTOP=0
        fi
        ;;
esac

if command -v tmux >/dev/null 2>&1; then
    if [ "$IS_SUDO_USER" -eq 1 ]; then
        run_as_target tmux -L n210-gemini kill-server >/dev/null 2>&1 || true
    fi
    tmux -L n210-gemini kill-server >/dev/null 2>&1 || true
fi

if [ "$NEED_USER_DESKTOP" -eq 0 ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        run_root update-desktop-database "${PREFIX}/share/applications" >/dev/null 2>&1 || true
    fi
    if [ -f "$SYS_DESKTOP" ]; then
        DESK_DIR="${TARGET_HOME}/Desktop"
        mkdir -p "$DESK_DIR"
        cp "$SYS_DESKTOP" "${DESK_DIR}/n210-gemini.desktop"
        chmod 0755 "${DESK_DIR}/n210-gemini.desktop"
        fix_owner "$DESK_DIR" "${DESK_DIR}/n210-gemini.desktop"
    fi
    echo "Системний ярлик меню та іконку на робочому столі встановлено (${SYS_DESKTOP})."
elif ask_yes "Додати ярлик у меню програм (${USER_APPS})?"; then
    [ -d "$USER_APPS" ] || mkdir -p "$USER_APPS"
    N210_BIN="${PREFIX}/bin/n210-gemini-launch" awk '
        BEGIN {
            b = ENVIRON["N210_BIN"];
            if (b ~ /[ \t"'\''\\$&|;<>()]/) {
                gsub(/\\/, "\\\\", b);
                gsub(/"/, "\\\"", b);
                b = "\"" b "\"";
            }
        }
        /^Exec=/ { print "Exec=" b; next }
        { print }' "${SCRIPT_DIR}/packaging/n210-gemini.desktop" > "${USER_APPS}/n210-gemini.desktop"
    chmod 0755 "${USER_APPS}/n210-gemini.desktop"
    DESK_DIR="${TARGET_HOME}/Desktop"
    mkdir -p "$DESK_DIR"
    cp "${USER_APPS}/n210-gemini.desktop" "${DESK_DIR}/n210-gemini.desktop"
    chmod 0755 "${DESK_DIR}/n210-gemini.desktop"
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "$USER_APPS" >/dev/null 2>&1 || true
    fi
    for p in "$USER_LOCAL" "$USER_SHARE" "$USER_APPS" "${USER_APPS}/n210-gemini.desktop" "${USER_APPS}/mimeinfo.cache" "$DESK_DIR" "${DESK_DIR}/n210-gemini.desktop"; do
        [ -e "$p" ] && fix_owner "$p"
    done
fi

echo ""
echo "Готово! Просто запустіть: ${PREFIX}/bin/n210-gemini-launch"
echo "(або натисніть іконку «N210 Джеміні + Термінал» на робочому столі / у меню IceWM)!"

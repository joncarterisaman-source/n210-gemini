#!/bin/sh
set -eu

AUTO_YES=0
SKIP_DEPS=0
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
        --prefix)
            PREFIX="${2:?Missing argument for --prefix}"
            shift 2
            ;;
        -h|--help)
            echo "Використання: $0 [-y|--yes] [--no-deps] [--prefix DIR]"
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

echo "=== Встановлення n210-gemini (Samsung N210 / antiX-26.1 / Debian 13) ==="

# 1. Check / install dependencies
if [ "$SKIP_DEPS" -eq 0 ] && command -v apt-get >/dev/null 2>&1; then
    PKGS="tmux libncurses-dev libcurl4-openssl-dev xterm make gcc pkg-config"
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

# 2. Detect Intel Atom (Bonnell) CPU
BONNELL_FLAG=0
if [ -r /proc/cpuinfo ] && grep -qiE 'Atom|Bonnell|N450|N455|N470|N550' /proc/cpuinfo; then
    BONNELL_FLAG=1
    echo "Виявлено процесор Intel Atom — збірка з BONNELL=1 (-march=bonnell -mtune=bonnell)."
else
    echo "Використовується стандартна збірка x86_64."
fi

make clean
make BONNELL="$BONNELL_FLAG"
make BONNELL="$BONNELL_FLAG" test
make BONNELL="$BONNELL_FLAG" strip

# 3. Install binaries & packaging files
if [ -w "$PREFIX" ] || { [ ! -e "$PREFIX" ] && [ -w "$(dirname "$PREFIX")" ]; }; then
    make PREFIX="$PREFIX" install
else
    run_root make PREFIX="$PREFIX" install
fi

# Resolve target user's home directory (handles running under sudo)
TARGET_USER="${SUDO_USER:-}"
TARGET_HOME="$HOME"
IS_SUDO_USER=0
if [ "$(id -u)" -eq 0 ] && [ -n "$TARGET_USER" ] && [ "$TARGET_USER" != "root" ]; then
    SUDO_HOME=$(getent passwd "$TARGET_USER" 2>/dev/null | cut -d: -f6 || true)
    if [ -n "$SUDO_HOME" ] && [ -d "$SUDO_HOME" ]; then
        TARGET_HOME="$SUDO_HOME"
        IS_SUDO_USER=1
    fi
fi

fix_owner() {
    if [ "$IS_SUDO_USER" -eq 1 ]; then
        chown "$(id -u "$TARGET_USER"):$(id -g "$TARGET_USER")" "$@" 2>/dev/null || true
    fi
}

# 4. IceWM winoptions integration
ICEWM_DIR="${TARGET_HOME}/.icewm"
WINOPTS="${ICEWM_DIR}/winoptions"
SNIPPET="${SCRIPT_DIR}/packaging/icewm-winoptions.snippet"

if [ -f "$SNIPPET" ]; then
    if ask_yes "Додати правила безрамкового вікна (1024x574) у ${WINOPTS}?"; then
        mkdir -p "$ICEWM_DIR"
        if [ -f "$WINOPTS" ] && grep -q "N210Gemini.N210Gemini.dTitleBar" "$WINOPTS"; then
            echo "Правила IceWM уже присутні у ${WINOPTS}."
        else
            printf '\n' >> "$WINOPTS"
            cat "$SNIPPET" >> "$WINOPTS"
            echo "Правила IceWM додано до ${WINOPTS}."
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

# 5. User desktop menu entry
if [ "$IS_SUDO_USER" -eq 1 ]; then
    USER_APPS="${TARGET_HOME}/.local/share/applications"
else
    USER_APPS="${XDG_DATA_HOME:-$TARGET_HOME/.local/share}/applications"
fi
if ask_yes "Додати ярлик у меню програм (${USER_APPS})?"; then
    mkdir -p "$USER_APPS"
    sed "s|^Exec=.*|Exec=${PREFIX}/bin/n210-gemini-launch|" \
        "${SCRIPT_DIR}/packaging/n210-gemini.desktop" > "${USER_APPS}/n210-gemini.desktop"
    chmod 0644 "${USER_APPS}/n210-gemini.desktop"
    fix_owner "$USER_APPS" "${USER_APPS}/n210-gemini.desktop"
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "$USER_APPS" >/dev/null 2>&1 || true
    fi
fi

echo ""
echo "Готово! Запуск: ${PREFIX}/bin/n210-gemini-launch"
echo "Порада: API-ключ можна задати через GEMINI_API_KEY або прямо у вікні програми (F7)."

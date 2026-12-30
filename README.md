# N210 Gemini

Надлегкий нативний C11 + `ncursesw` + `libcurl` клієнт для **Gemini v1 Interactions API** із вбудованим `tmux`-сплітом (ліворуч — чат з ШІ, праворуч — інтерактивний термінал), оптимізований спеціально для нетбука **Samsung N210** (Intel Atom N450, 2 GB RAM, 5400 RPM HDD, екран 1024×600, **antiX-26.1 / Debian 13 Trixie**, **IceWM 4.1.0**).

Ultra-lightweight native C11 Gemini v1 Interactions API TUI + `tmux` split workspace tuned for Samsung N210 (Atom N450, 1024×600, antiX-26.1 / Debian 13, IceWM).

---

## Особливості / Highlights

- **Нульове навантаження в простої (0% CPU idle):** однопотоковий цикл `poll()` + `curl_multi` + self-pipe (`SIGWINCH`/`SIGINT`/`SIGTERM`), оновлення екрана коалесцуються до 40 мс (~25 FPS), кеш перенесених рядків оновлюється за `O(1)` під час стрімінгу.
- **Мінімум записів на HDD:** історія зберігається лише після завершення відповіді, а не на кожен токен.
- **Повна підтримка української мови (UTF-8):** коректне перенесення слів і позиціонування курсора через `wcwidth()` + `wget_wch()`.
- **Безпечний міст до терміналу (`tmux` без шелу):** `fork`/`execvp`, перевірка активної програми в правій панелі (блокує `/send` та `/run`, якщо запущено `vim`, `htop`, `mc`, `ssh`), санітаризація ANSI/C0/ESC/DEL/переносів рядка.
- **Захист API-ключа:** `prctl(PR_SET_DUMPABLE, 0)`, файл `~/.config/n210-gemini/api_key` з правами `0700`/`0600` і атомарним записом.

---

## Встановлення на antiX-26.1 / Debian 13

```bash
chmod +x install.sh
./install.sh
```

Або вручну / Manual build:

```bash
sudo apt install tmux libncurses-dev libcurl4-openssl-dev xterm make gcc pkg-config
make BONNELL=1        # на Samsung N210 (Atom N450)
make test
make strip
sudo make install
```

Запуск із меню IceWM (**N210 Gemini**) або з терміналу / TTY:

```bash
n210-gemini-launch
```

---

## Налаштування API-ключа / API Key

1. При першому запуску відкриється вбудоване вікно введення `GEMINI_API_KEY` (введення маскується `*`, ключ зберігається в `~/.config/n210-gemini/api_key` з правами `0600`).
2. Або передайте ключ через змінну оточення `GEMINI_API_KEY` чи прапорець `--key-file <шлях>`.
3. Для кастомного endpoint використовуйте `N210_GEMINI_URL` (за замовчуванням `https://generativelanguage.googleapis.com/v1/interactions`).

---

## Гарячі клавіші / Keybindings

| Клавіша | Дія |
| --- | --- |
| `F1` | Компактна довідка |
| `F2` | Змінити модель (`helium` → `neon` → `carbon` → `3.5-lite`) |
| `F3` | `/grab` — захопити останні 60 рядків з правого терміналу |
| `F4` | Показати / сховати думки моделі (`thought_summary`) |
| `F5` | `/new` — розпочати новий діалог |
| `F6` | `/send` — вставити останній блок коду в термінал (без Enter) |
| `F7` | Ввести / змінити `GEMINI_API_KEY` |
| `F10` | Вихід |
| `F12` або `Ctrl+\` | Перемкнути фокус **Чат ⇄ Термінал** |
| `Alt+↑/↓` / `PgUp/PgDn` | Прокрутка чату |
| `Enter` | Надіслати повідомлення або команду |
| `Alt+Enter` / `Ctrl+J` | Новий рядок у полі вводу |
| `Esc` | Зупинити генерацію / закрити вікно / скасувати `/run` |

---

## Слеш-команди / Slash Commands

- `/model [helium|neon|carbon|3.5-lite]` — вибір моделі
- `/grab [N]` — захопити останні `N` рядків (до 12 КБ) з правого терміналу та прикріпити до наступного запиту
- `/explain [N]` — захопити останні `N` рядків і одразу попросити Gemini пояснити вивід або помилку
- `/thoughts` — увімкнути/вимкнути відображення думок моделі
- `/new` — очистити чат та скинути `previous_interaction_id`
- `/send [N]` — безпечно вставити блок коду `#N` (або останній) у праву панель `bash`
- `/run [N]` — попередній перегляд команди `#N` з підтвердженням `[Enter: Виконати / Esc: Ні]`
- `/key` — змінити API-ключ
- `/quit` — вийти

---

## Параметри CLI

```text
n210-gemini [--model <name>] [--key-file <path>] [--ascii] [--help] [--version]
```

# N210 Джеміні + Термінал / N210 Gemini + Terminal (v1.9.0)

> Збережені точки відновлення: **РУТА** (`v1.5.2`, гілка та тег [`ruta`](https://github.com/joncarterisaman-source/n210-gemini/tree/ruta)) і **ПІДЖІОТО** (`v1.3.1`, гілка та тег [`pidzhioto`](https://github.com/joncarterisaman-source/n210-gemini/tree/pidzhioto)).

**Повноцінна одно-віконна програма (`N210 Джеміні + Термінал / N210 Gemini + Terminal`)** для нетбука **Samsung N210** (Intel Atom N450, 2 GB RAM, 5400 RPM HDD, екран 1024×600, **antiX-26.1 / Debian 13 Trixie**, **IceWM 4.1.0**): верхня темна дворядкова панель керування з великим жирним шрифтом (`13px`), проміжками (`6px`) та **центральним блоком `[Джеміні / AI] [F12 ⇄] [Термінал / Term]`**, **власний вбудований браузер WebKit2GTK** для **рекордно швидкого запуску Джеміні / Gemini** зліва (вхід поштою Google без `API_KEY`), **власна іконка** (автоматично на робочому столі й у меню Пуск) та **вбудований VTE-термінал `bash`** справа.

---

## Основні можливості v1.9.0 / Core Features

- **Реальне прискорення запуску Джеміні до межі платформи на 1-ядерному Atom N450**:
  - **Прибрано прихований COOP Process Swap**: вимкнення `CrossOriginOpenerPolicy` та `CrossOriginEmbedderPolicy` у WebKitGTK 2.52 усунуло скасування 1-го запиту, зайвий спавн 2-го `WebKitWebProcess` і повторне завантаження HTML (`LOAD_COMMITTED` зрізано з `812.4 ms` до `636.4 ms`, `-21.7%`, завжди 1 `WebKitWebProcess`).
  - **Усунено race фільтра контенту + прокачка event loop**: `webkit_user_content_filter_store_load` (`n210_fast_v4`) стартує одразу після `gtk_init()` до `webkit_web_view_load_uri()`, а перед `gtk_widget_show_all()` виконується легка прокачка GLib-подій (`T_filter_ready`: `320.4 ms -> 99.4 ms`, `-221 ms`, 0 проскоків заблокованих ресурсів).
  - **Фільтр `n210_fast_v4`** (розширено до блокування `gemini_sparkle`, `_/bscframe`, `gen_204`, `client_204`, `BardChatUi/jserror`, реклами, аналітики, OneGoogle `og/` і Google Sans TTF; залишено виключно іконкові шрифти `luminous-symbols`, вхід Google і BotGuard/WAA).
  - **Одноядерний режим JavaScriptCore + X11/Skia**: `JSC_useFTLJIT=false`, `JSC_useConcurrentJIT=false`, `JSC_useConcurrentGC=false`, `WEBKIT_SKIA_CPU_PAINTING_THREADS=1`, `GIO_USE_VFS=local`, `GSETTINGS_BACKEND=memory`, `GDK_BACKEND=x11`, компіляція `host_app.o` з `-O2 -flto` (виграш на всіх метриках A/B і `-15.9 MiB` RSS; регресивний `CSS_NO_ANIM` виключено).
  - **Повністю відкладений спавн `bash` у VTE**: запускається на `WEBKIT_LOAD_FINISHED` (таймаут `4500 ms`) або миттєво при натисканні `F12`/кліку; із лаунчера прибрано `fc-list` і `xprop|sed`, натомість `icon_from_file` іде до `default_icon_name`.
- **Автоматична іконка на робочому столі й у меню Пуск**: векторна (`n210-gemini.svg`) та PNG-іконка (`n210-gemini.png`) автоматично додаються у меню програм IceWM і в `~/Desktop/n210-gemini.desktop`.
- **Кнопки `Джеміні / AI · F12 ⇄ · Термінал / Term` по центру + великий шрифт (`13px bold`) із проміжками (`6px`)**: 1-й ряд — `F3 Терм→ШІ / Grab` + статус зліва, **`Джеміні / AI · F12 ⇄ · Термінал / Term` по центру**, `F1 Дов / ? · ← · Онов / Reload · Закр / X` справа; 2-й ряд — `Макет (F11) / Split:` та 6 макетів (`50/50 · 62/38 · 75/25 · 35/65 · ШІ / AI · Т / Term`). Повноцінні **`Ctrl+C` / `Ctrl+V`** працюють у будь-якій розкладці.
- **6 варіантів макета / 6 Layout Presets** (кліком по кнопках або клавішею `F11`, чи `--layout` / `-l` з терміналу):
  - `50/50` — Рівний поділ (`50%` ШІ | `50%` Термінал)
  - `62/38` — Більше ШІ / Wide AI (`62%` | `38%`)
  - `75/25` — Фокус ШІ / AI Focus (`75%` | `25%`)
  - `35/65` — Більше Термінал / Wide Term (`35%` | `65%`)
  - `ШІ / AI` (`100/0`) — Лише Джеміні на весь екран
  - `Т / Term` (`0/100`) — Лише Термінал на весь екран
- **Полегшена веб-частина Джеміні (оптимізовано під Atom N450 / 2 GB RAM)**:
  - `WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER` (без глюків застарілого OpenGL `i915`), `WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER`, вимкнений `page_cache` і плавна прокрутка, а також інжектований легкий CSS (`animation-duration: 0.001ms`, `backdrop-filter: none`, приховані зайві дисклеймери).
  - Збереження Google-сесії й cookies у `~/.config/n210-gemini/webkit/` (без жодного `API_KEY`).
  - Кнопка **`Онов / Reload`** перезавантажує лише ліву веб-панель без втрати роботи в правому терміналі `bash`.
- На новіших процесорах із `pclmulqdq` також доступний режим `--agy` (`agy login`), а `.deb` підтягує `libwebkit2gtk-4.1-0` і `libvte-2.91-0` з офіційних репозиторіїв Debian/antiX.

### Перший запуск

1. Запустіть **N210 Gemini** з меню IceWM або виконайте в терміналі:
   ```bash
   n210-gemini-launch
   ```
2. Якщо ви ще не увійшли в акаунт, з'явиться компактне меню українською мовою:
   - `[Enter / 1]` **Увійти через Google у браузері (пошта + пароль)** — відкриє сторінку входу Google (`agy login`).
   - `[2]` **Вхід за посиланням (якщо браузер не відкрився)** — текстове посилання для TTY / копіювання (`agy login --no-browser`).
   - `[3]` **Режим з API-ключем (6 МБ RAM)** — перехід у нативний C11-клієнт `n210-gemini`.
   - `[q]` **Вийти**.
3. Після першого входу наступні запуски одразу відкривають `agy --model gemini-helium --no-server` у лівій панелі поруч із `bash` у правій панелі.
4. Натисніть `F12` або `Ctrl+\`, щоб миттєво перемикати фокус **Чат ⇄ Термінал**.

### Параметри `n210-gemini-launch`

```text
n210-gemini-launch [ОПЦІЇ]
  --login             Примусово виконати вхід у Google (agy login)
  --logout            Вийти з акаунту Google (agy logout)
  --no-browser        Вхід за посиланням без браузера
  -m, --model <id>    Модель Gemini (за замовчуванням gemini-helium)
  --new               Перестворити tmux-сесію
  --api               Запустити ультралегкий C11-клієнт з API-ключем (6 МБ RAM)
  -k, --key-file <p>  Файл API-ключа (разом з --api)
  -a, --ascii         ASCII-рамки (разом з --api)
  -v, --version       Показати версію n210-gemini та agy
  -h, --help          Показати цю довідку
```

---

## Встановлення на antiX-26.1 / Debian 13

```bash
chmod +x install.sh
./install.sh
```

Скрипт автоматично:
1. Перевірить та встановить системні залежності (`tmux`, `libncurses-dev`, `libcurl4-openssl-dev`, `libgtk-3-dev`, `libwebkit2gtk-4.1-dev`, `libvte-2.91-dev`, `make`, `gcc`, `pkg-config`, `curl`).
2. Збере нативні C11-компоненти `n210-gemini` та `n210-gemini-host` (з `-march=bonnell -mtune=bonnell` на Intel Atom).
3. Встановить `n210-gemini`, `n210-gemini-host`, `n210-gemini-google`, `n210-gemini-launch`, `tmux.conf`, власну іконку `.svg`/`.png`, ярлик `.desktop` та правила безрамкового вікна IceWM (`1024x574`).
4. Встановить офіційний `agy` для вашого користувача через `https://antigravity.google/cli/install.sh` (для офлайн-встановлення або CI використовуйте `./install.sh --skip-agy`).

Або вручну / Manual build:

```bash
sudo apt install tmux libncurses-dev libcurl4-openssl-dev libgtk-3-dev libwebkit2gtk-4.1-dev libvte-2.91-dev make gcc pkg-config curl ca-certificates
make BONNELL=1        # на Samsung N210 (Atom N450)
make test
make strip
sudo make install
curl -fsSL https://antigravity.google/cli/install.sh | bash
```

---

## Розширений режим: Ультралегкий C11-клієнт з API-ключем (`--api`, ~6 МБ RAM)

Якщо вам потрібен максимально мінімалістичний режим (~6 МБ RAM, 74 КБ бінарний файл, 0% CPU idle) або робота через `GEMINI_API_KEY` (Gemini v1 Interactions API), запустіть:

```bash
n210-gemini-launch --api
```

### Особливості режиму `--api`

- **Нульове навантаження в простої (0% CPU idle):** однопотоковий цикл `poll()` + `curl_multi` + self-pipe (`SIGWINCH`/`SIGINT`/`SIGTERM`), оновлення екрана коалесцуються до 40 мс (~25 FPS), кеш перенесених рядків оновлюється за `O(1)` під час стрімінгу.
- **Мінімум записів на HDD:** історія зберігається лише після завершення відповіді, а не на кожен токен.
- **Повна підтримка української мови (UTF-8):** коректне перенесення слів і позиціонування курсора через `wcwidth()` + `wget_wch()`.
- **Безпечний міст до терміналу (`tmux` без шелу):** `fork`/`execvp`, перевірка активної програми в правій панелі (блокує `/send` та `/run`, якщо запущено `vim`, `htop`, `mc`, `ssh`), санітаризація ANSI/C0/ESC/DEL/переносів рядка.
- **Захист API-ключа:** `prctl(PR_SET_DUMPABLE, 0)`, файл `~/.config/n210-gemini/api_key` з правами `0700`/`0600` і атомарним записом.

### Налаштування API-ключа (для режиму `--api`)

1. При першому запуску `--api` відкриється вбудоване вікно введення `GEMINI_API_KEY` (введення маскується `*`, ключ зберігається в `~/.config/n210-gemini/api_key` з правами `0600`).
2. Або передайте ключ через змінну оточення `GEMINI_API_KEY` чи прапорець `--key-file <шлях>`.
3. Для кастомного endpoint використовуйте `N210_GEMINI_URL` (за замовчуванням `https://generativelanguage.googleapis.com/v1/interactions`).

### Гарячі клавіші режиму `--api`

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
| `F12` або `Ctrl+\` | Перемкнути фокус **Чат ⇄ Термінал** (працює в обох режимах!) |
| `Alt+↑/↓` / `PgUp/PgDn` | Прокрутка чату |
| `Enter` | Надіслати повідомлення або команду |
| `Alt+Enter` / `Ctrl+J` | Новий рядок у полі вводу |
| `Esc` | Зупинити генерацію / закрити вікно / скасувати `/run` |

### Слеш-команди режиму `--api`

- `/model [helium|neon|carbon|3.5-lite]` — вибір моделі
- `/grab [N]` — захопити останні `N` рядків (до 12 КБ) з правого терміналу та прикріпити до наступного запиту
- `/explain [N]` — захопити останні `N` рядків і одразу попросити Gemini пояснити вивід або помилку
- `/thoughts` — увімкнути/вимкнути відображення думок моделі
- `/new` — очистити чат та скинути `previous_interaction_id`
- `/send [N]` — безпечно вставити блок коду `#N` (або останній) у праву панель `bash`
- `/run [N]` — попередній перегляд команди `#N` з підтвердженням `[Enter: Виконати / Esc: Ні]`
- `/key` — змінити API-ключ
- `/quit` — вийти

### Прямий запуск C11-бінарника

```text
n210-gemini [--model <name>] [--key-file <path>] [--ascii] [--help] [--version]
```

# N210 Gemini v1.2.0

50/50 спліт робочий простір для нетбука **Samsung N210** (Intel Atom N450, 2 GB RAM, 5400 RPM HDD, екран 1024×600, **antiX-26.1 / Debian 13 Trixie**, **IceWM 4.1.0**): ліворуч — **Google Gemini** (вхід через пошту і пароль Google без API-ключа), праворуч — інтерактивний термінал `bash`.

50/50 split workspace tuned for Samsung N210 (Atom N450, 1024×600, antiX-26.1 / Debian 13, IceWM): Google Account sign-in (`gemini.google.com` on Atom N450 / CPUs without `pclmulqdq`, or `agy` CLI on newer CPUs — zero API key prompts) on the left + interactive `bash` on the right.

---

## Основний режим: Вхід через Google-пошту (без `API_KEY`)

У **v1.2.0** програма **ніколи не запитує `GEMINI_API_KEY`** при звичайному запуску — ви входите лише своєю поштою та паролем Google:
- **Чому на Samsung N210 (Intel Atom N450) більше не використовується `agy`?** Офіційний бінарник Google `agy` (362 МБ) вимагає інструкції процесора `pclmulqdq` (`go/sigill-fail-fast`) і падає з `Illegal instruction` на Atom N450. У **v1.2.0** програма автоматично перевіряє процесор: на Atom N450 (і за прапорцем `--web`) ліворуч (`512×574`) відкривається компактний безрамковий браузерний профіль **Google Gemini** (`https://gemini.google.com/app`, де вводиться ваша пошта і пароль Google), а праворуч (`512×574`) — легкий термінал `xterm` + `bash`.
- На новіших процесорах із `pclmulqdq` також доступний термінальний режим `--agy` (`agy login`). При оновленні `install.sh` і `.deb` (`postinst`) автоматично прибирають старі копії з `/usr/local/bin`, оновлюють `~/.icewm/winoptions` і закривають застарілі сесії `tmux`.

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
1. Перевірить та встановить системні залежності (`tmux`, `libncurses-dev`, `libcurl4-openssl-dev`, `xterm`, `make`, `gcc`, `pkg-config`, `curl`).
2. Збере нативний C11-клієнт `n210-gemini` (з `-march=bonnell -mtune=bonnell` на Intel Atom).
3. Встановить `n210-gemini`, `n210-gemini-google`, `n210-gemini-launch`, конфігурацію `tmux.conf`, ярлик `.desktop` та правила безрамкового вікна IceWM (`1024x574`).
4. Встановить офіційний `agy` для вашого користувача через `https://antigravity.google/cli/install.sh` (для офлайн-встановлення або CI використовуйте `./install.sh --skip-agy`).

Або вручну / Manual build:

```bash
sudo apt install tmux libncurses-dev libcurl4-openssl-dev xterm make gcc pkg-config curl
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

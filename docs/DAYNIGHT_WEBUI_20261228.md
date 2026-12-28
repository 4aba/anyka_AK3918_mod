# День/ніч, LED, IR-cut, веб-інтерфейс `/cam`, постійний telnet (2026-12-28)

Стан: усе розгорнуто на камері, перевірено наживо та після `reboot`.
Камера: `192.168.5.144` (Wi‑Fi STA `Quantum`), RTSP `:554`, ONVIF/HTTP `:80`,
LAN-shell `telnetd` `:2323` (автозапуск із `S99cam`).

## Що зроблено

### 1. `rtsp_md` — міст ISP/AE для день/ніч

`prep/camera_src/rtsp_md.c` → `prep/camera_src/rtsp_md`:

- Вимкнено стокову ініціалізацію фотосенсора (`ak_drv_ir_init`,
  `ak_misc_start_photosensitive_switch_ex`), яка на цій платі завжди писала
  `[ak_drv_ir_get_input_level] not inited` (немає `/sys/user-gpio/gpio-ircut_a`,
  `gpio-ircut_b`, `IR_LED`).
- Доданий потік `dn_thread_func`:
  - слухає loopback UDP `127.0.0.1:8556`; команда `MODE 1` (день) / `MODE 0`
    (ніч) викликає `ak_vi_switch_mode(vi_handle, VI_MODE_DAY/NIGHT)`;
  - раз на секунду читає `ak_vpss_isp_get_ae_run_info(vi_handle, &ae)` і шле
    на `127.0.0.1:8555` (той самий UDP-порт, що й для `MOTION`) пакет
    `LUMI <avg> <comp> <dark> <exp> <again> <dgain> <ispdgain>`;
  - пише в лог `[DN] ISP switch -> DAY/NIGHT ret=...` та `[AE] avg=...`.
- `main` зупиняє потік (`dn_stop()`) перед `ak_rtsp_stop`.
- Налаштовується env-змінними `DN_CMD_PORT` (8556), `DN_UDP_ADDR`
  (`127.0.0.1`), `DN_SEND_PORT` (8555); за замовчуванням працює як у S99cam.
- Розмір: 30 522 Б, MD5 `637f35a03fdb58dd87811bb78cdfb774`.
  Джерело: 29 571 Б, MD5 `3cb02725c05a01428b8c86f3b1ba4deb`.

### 2. `onvifd` — керування GPIO, розклад, веб-UI

`prep/camera_src/onvifd.c` → `prep/camera_src/onvifd`:

- Сторінка `GET /cam` (українською, без пароля — лише довірена LAN):
  - швидкі кнопки «День» / «Ніч» (`quick=day|night`);
  - режим `day` / `night` / `auto`;
  - для `auto`: джерело `schedule` (розклад за локальним часом камери) або
    `lumi` (за яскравістю AE з гістерезисом `lumi_thresh` / `lumi_hyst`);
  - розклад `night_start` / `night_end` (за замовчуванням `18:00`–`07:00`);
  - політика IR LED (GPIO58) і білого LED (GPIO51):
    `off` / `on` / `day` / `night` / `night_motion` (увімкнено вночі при русі);
  - полярність імпульсу IR-cut (`ircut_swap=0|1`) і тривалість імпульсу
    (`ircut_pulse_ms`, 50–1000 мс, за замовчуванням 150 мс);
  - показ стану: день/ніч, час камери, стан IR-cut/LED, рух, `lumi`, шлях файлу.
- `GET /cam/api` — JSON з поточним станом і налаштуваннями.
- `POST /cam` (`application/x-www-form-urlencoded`) — збереження налаштувань;
  швидкі кнопки зберігають `mode=day|night`, повна форма — усі поля.
  Відповідь — `303 See Other` на `/cam?saved=1`.
- Конфіг: `/mnt/sdcard/Factory/cam_settings.conf` (SD, переживає перезавантаження;
  якщо файлу немає — діють вбудовані значення за замовчуванням, при першому
  збереженні файл створюється). Env `CAM_SETTINGS_FILE` може змінити шлях.
- Фоновий потік `cam_thread_func` (крок 250 мс):
  - обчислює `night` за режимом/розкладом/`lumi`, керує LED за політиками;
  - при зміні стану/полярності робить імпульс IR-cut:
    `cam_gpio_write(gpio-10, ...)` + `gpio-11` на `pulse_ms`, потім обидва в `0`
    (котушки H-моста не утримуються під напругою);
  - при `swap=0`: день → `GPIO10=1, GPIO11=0` 150 мс, ніч → `GPIO10=0,
    GPIO11=1` 150 мс; `swap=1` інвертує напрямок (якщо день/ніч переплутані);
  - кожні 3 с (і при зміні) шле `MODE 1/0` на `127.0.0.1:8556` процесу `rtsp`;
  - на `127.0.0.1:8555` приймає `LUMI ...` від `rtsp` поруч із `MOTION ...`;
    `GET /status` тепер додає рядок `cam_night=... lumi=... pulses=...`.
- GPIO (sysfs `/sys/user-gpio/gpio-N`): `51` — білий LED, `58` — IR LED
  (`1` = увімкнено, `0` = вимкнено); `10`/`11` — H-міст IR-cut (імпульс).
- Розмір: 63 281 Б, MD5 `3c168a62cb94564619ce9d13ef4becff`.
  Джерело: 92 737 Б, MD5 `d9f0f1a8ead4c1108936388d22d68e21`.

### 3. Часовий пояс камери (важливо для розкладу)

Камера після стокового налаштування мала `TZ=CST-8` (UTC+8, китайський час):
`date` показував на 6 годин більше за Україну, і розклад `18:00–07:00`
спрацьовував би не в той час.

- Створено `/etc/TZ` (JFFS2) з `EET-2EEST,M3.5.0/3,M10.5.0/4` (Україна,
  EET/EEST з правилами переходу на літній час).
- У `/etc/init.d/S99cam` додано `export TZ='EET-2EEST,M3.5.0/3,M10.5.0/4'`
  (для `onvifd`, `rtsp`, `sntp` і логів).
- Перевірено на камері: `date` → `Mon Dec 28 11:08:34 EET 2026` (UTC 09:08),
  логи `onvifd` після SNTP теж у EET; розклад у `/cam` тепер означає
  український локальний час. Сам системний час залишається UTC (NTP).

### 4. Постійний `telnetd` (root-shell на LAN)

- У `/etc/init.d/S99cam` (JFFS2) у кінці скрипта:
  `killall telnetd` → `/bin/busybox telnetd -l /bin/sh -p 2323` з перевіркою
  `$?` (`[+] telnetd LAN shell on port 2323`).
- Перевірено після холодного завантаження і після `reboot`: `telnetd` PID
  піднімається автоматично, порт `2323` слухає (`0x0913`), serial більше не
  потрібен.
- Поточний `/etc/init.d/S99cam`: 4 259 Б, MD5 `f018311a7b0e9602df02fadb76847307`.
  Попередня версія (без TZ, але вже з telnetd): 4 063 Б,
  MD5 `6bb452f55019eb03aef5be29fd1bdc7f`, бекапи:
  `/mnt/sdcard/Factory/S99cam.pre_tz.bak` та на ПК
  `prep/backup_20261228/S99cam.pre_tz.bak`.
  Ще раніший варіант (без telnetd) — `/mnt/sdcard/Factory/S99cam.pre_telnet.bak`
  (3 731 Б, MD5 `4ff27b3b5a9b5234ed91c39bdbea348b`).

## Розгортання та перевірки

- Збірка на `x86-my`: `build_onvif.sh` → `out/onvifd` (MD5 `3c16...`),
  `build_rtsp.sh` → `out/rtsp_md` (MD5 `637f...`); попередження лише
  інформаційні (format-truncation у `fmt_iso8601`).
- x86-перевірка `onvifd`: зібрано `gcc -O2 -std=c99 -D_GNU_SOURCE -Wall -Wextra`
  → `out/onvifd_x86`; `curl` `/`, `/cam`, `/cam/api`, `POST /cam` (усі поля),
  `quick=day`, перевірка файлу `/tmp/test_cam.conf` і `/status` — успішно.
- Заливка на камеру: COM3 був єдиним доступом (ПК не в мережі `192.168.5.x`).
  Спосіб: gzip + base64 потоком у **один** процес `base64 -d` на камері
  (без шелл-форків на кожен рядок), `tools/cam_serial_put.py`.
  - `onvifd` (gzip 27 786 Б → base64 37 048 Б, 488 рядків) — 7.1 с;
  - `rtsp_md` (gzip 10 170 Б → base64 13 560 Б, 179 рядків) — 3.0 с;
  - на камері `gzip -dc` + `md5sum` + `wc -c` → обидва MD5 і розміри збіглися.
  - Примітка: перші спроби заливати через `echo`-чанки (форк shell на кожен
    шматок) двічі збіглися зі зникненням камери; після стабільного живлення
    потік у один процес пройшов без помилок. Для великих файлів через UART
    використовувати саме потоковий метод, а не heredoc/echo-чанки.
- Бекап старих бінарників на камері перед заміною:
  `/mnt/sdcard/Factory/custom/onvifd.pre_dn.bak` (MD5 `36187f26bcc3ccff46d8f6f42c4f6121`),
  `/mnt/sdcard/Factory/custom/rtsp.pre_dn.bak` (MD5 `a88863af219df82a68b203917e9cd0be`);
  локально — `prep/backup_20261228/`.
- Після заміни бінарників і ручного запуску:
  - `onvifd` лог: `starting: http=:80 udp=127.0.0.1:8555`, `cam: settings=... mode=auto auto=schedule`, `DAY ... ircut pulse #1 ... -> ir_led=0 white_led=0`;
  - `rtsp` лог: `[DN] bridge start: LUMI -> 127.0.0.1:8555, MODE commands on 127.0.0.1:8556`, `[DN] ISP switch -> DAY ret=0`, `[AE] avg=47 comp=37 dark=0 exp=1496 again=1808 dgain=256 ispgain=256`, `[MD] enabled`;
  - `GET /status` (через `/mnt/sdcard/Factory/custom/busybox nc 127.0.0.1 80`):
    `cam_night=0 cam_mode=auto cam_auto=schedule night=18:00-07:00 ir_led=night white_led=off ir_on=0 white_on=0 lumi=47 ircut_swap=0 pulses=1`;
  - `GET /cam/api`: `state=day`, `lumi=47`, `pulses=1`, `settings_file=/mnt/sdcard/Factory/cam_settings.conf`.
- Перевірка «швидко: ніч» через HTTP `POST /cam quick=night` з камери:
  - `303 See Other`, `Location: /cam?saved=1`;
  - лог `onvifd`: `settings saved...`, `quick mode=night`, `NIGHT ... ircut pulse #2 swap=0 pulse=150ms -> ir_led=1 white_led=0`;
  - GPIO: `gpio58=1`, `gpio51=0`, `gpio10=0`, `gpio11=0`;
  - `rtsp` лог: `[DN] ISP switch -> NIGHT ret=0`, `sensor fps switch 15 to 10`, `[AE] avg=41 ...`;
  - API: `state=night`, `ir_on=1`, `white_on=0`, `lumi=41`, `pulses=2`.
- Повернення в автоматичний розклад повною формою POST:
  `mode=auto&auto_source=schedule&night_start=18:00&night_end=07:00&lumi_thresh=45&lumi_hyst=10&ir_led=night&white_led=off&ircut_swap=0&ircut_pulse_ms=150`;
  створено `/mnt/sdcard/Factory/cam_settings.conf` (199 Б), стан знову `day`,
  GPIO58/51/10/11 = 0, `pulses=3`.
- Після `sync; reboot` (17.7 с до `login:`): S99cam автоматично підняв
  `sntp`, `onvifd`, `rtsp`, `telnetd`; лог `onvifd` прочитав збережений
  конфіг (`mode=auto auto=schedule`), зробив `DAY ... pulse #1`, `rtsp`
  `[DN] bridge start`, `[AE] avg=47 ...`, `[MD] enabled`; `/cam/api` показує
  `state=day`, `lumi=47`, час `2026-12-28 11:08:46` (EET); порти 80/554/2323
  слухають.
- Після зміни TZ (`/etc/TZ` + S99cam) ще один `reboot`: `date` → EET,
  `TZ=EET-2EEST,M3.5.0/3,M10.5.0/4`, логи `onvifd` в EET, `onvifd`/`rtsp`/
  `telnetd`/`sntp` працюють, `lumi=47`.

## Важливі зауваження

- **Полярність IR-cut не підтверджена візуально.** Обрано: день → імпульс
  `10=1, 11=0` 150 мс; ніч → `10=0, 11=1` 150 мс; потім обидва `0`
  (`ircut_swap=0`). Якщо на потоці вдень немає кольору/фільтр не там, а вночі
  картинка не в інфрачервоному — перемкнути в `/cam` «Полярність імпульсу:
  інвертована» (`ircut_swap=1`) і зберегти. `rtsp_md` від цього не залежить —
  це лише напрямок імпульсу H-моста.
- Політика за замовчуванням: `ir_led=night` (IR LED увімкнено лише в нічному
  режимі), `white_led=off`. Білий LED можна ввімкнути вручну/вночі/при русі
  в `/cam`. `night_motion` використовує стан `motion` з `rtsp` (затримка
  увімкнення LED — до 250 мс опитування + `MD_HOLD_MS`).
- «Авто за яскравістю» (`lumi`) використовує `current_calc_avg_lumi` з AE:
  ніч якщо `lumi <= lumi_thresh`, день якщо `lumi >= lumi_thresh + lumi_hyst`.
  На живих кадрах `lumi` був ~41–71; пороги за замовчуванням 45/10 можуть
  потребувати підстроювання під сцену. «Авто за розкладом» — стабільніший
  варіант за замовчуванням.
- Веб-UI, RTSP, ONVIF, telnetd — **без авторизації**, розраховані лише на
  довірену LAN. `telnetd` на 2323 дає root-shell; якщо він не потрібен,
  прибрати останній блок з `/etc/init.d/S99cam` (бекап
  `/mnt/sdcard/Factory/S99cam.pre_telnet.bak`).
- Файл `cam_settings.conf` на SD має бути звичайним текстом; при відсутності
  SD/файлу діють вбудовані defaults.

## Відкат

На камері (через serial або LAN telnet):
```sh
cd /mnt/sdcard/Factory/custom
cp onvifd.pre_dn.bak onvifd
cp rtsp.pre_dn.bak rtsp
chmod 755 onvifd rtsp
# повернути старий S99cam без TZ/telnetd (за потреби):
cp /mnt/sdcard/Factory/S99cam.pre_telnet.bak /etc/init.d/S99cam
rm -f /etc/TZ /mnt/sdcard/Factory/cam_settings.conf
sync
reboot
```
Після відкату `onvifd`/`rtsp` старого зразка не мають логіки `/cam` і
`[DN]` — це очікувано. Повний відкат `/etc` — у `notes/RECOVERY_20261223.md`.

## Хеші (MD5)

| Файл | Розмір, Б | MD5 |
|---|---:|---|
| `/etc/init.d/S99cam` (JFFS2) | 4259 | `f018311a7b0e9602df02fadb76847307` |
| `/etc/TZ` (JFFS2) | 29 | `a2a6a578432cc48cd6d20688458454e9` |
| `/mnt/sdcard/Factory/custom/onvifd` | 63281 | `3c168a62cb94564619ce9d13ef4becff` |
| `/mnt/sdcard/Factory/custom/rtsp` | 30522 | `637f35a03fdb58dd87811bb78cdfb774` |
| `/mnt/sdcard/Factory/custom/sntp` | 11891 | `fbffea8b54555368d93ac37022db2a30` |
| `/mnt/sdcard/Factory/cam_settings.conf` | 199 | конфіг користувача (не є бінарником) |
| `prep/backup_20261228/onvifd.pre_dn.bak` | 44769 | `36187f26bcc3ccff46d8f6f42c4f6121` |
| `prep/backup_20261228/rtsp.pre_dn.bak` | 26108 | `a88863af219df82a68b203917e9cd0be` |
| `prep/backup_20261228/S99cam.pre_tz.bak` | 4063 | `6bb452f55019eb03aef5be29fd1bdc7f` |
| `/mnt/sdcard/Factory/S99cam.pre_telnet.bak` | 3731 | `4ff27b3b5a9b5234ed91c39bdbea348b` |

## Доступ з ПК

ПК зараз не в мережі `192.168.5.x` (Wi‑Fi вимкнено/без прав), тому з ПК
`http://192.168.5.144/cam` недоступний. Якщо підключити ПК до `Quantum`
(або іншої мережі з маршрутом до `192.168.5.0/24`), доступні:
`http://192.168.5.144/cam`, `/cam/api`, `/status`,
`rtsp://192.168.5.144:554/vs0` та `/vs1`, ONVIF `http://192.168.5.144/onvif/device_service`.
Через serial використовувати `python tools/cam_serial_put.py ...` (заливка)
та `tools/cam_serial_login.py`/`tools/cam_shell.py` (команди); для LAN —
`tools/cam_net.py` через telnet 2323.

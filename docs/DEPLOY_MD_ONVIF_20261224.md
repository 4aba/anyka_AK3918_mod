# Розгортання детекції руху на камері та ONVIF-сервера (2026-12-24)

> **Оновлення 2026-12-28:** поверх цього розгортання встановлено нові
> `rtsp` (міст ISP/AE `[DN]`, `[AE]`, loopback UDP 8556) і `onvifd`
> (сторінка `/cam`, `/cam/api`, керування GPIO51/58 і IR-cut GPIO10/11,
> розклад/яскравість), а `S99cam` тепер постійно піднімає `telnetd` на 2323 і
> виставляє український часовий пояс (`/etc/TZ`). Актуальні хеші, перевірки,
> відкат і деталі — у `notes/DAYNIGHT_WEBUI_20261228.md`. Таблиця нижче
> оновлена на поточний стан.

Стан: камера ввімкнена, у локальній мережі `192.168.5.144` (Wi‑Fi STA
`Quantum`), RTSP і ONVIF працюють після перезавантаження. Synology не
перевірялася й не змінювалася (недоступна з цієї мережі).

## Що працює

- `rtsp` — `/mnt/sdcard/Factory/custom/rtsp` (новий бінарник із
  вбудованим потоком детекції руху на стоковій `libmpi_md.so`), порт `554`,
  потоки `/vs0` (1280×720@15 H.264 + PCMA) і `/vs1` (640×480@15 H.264 + PCMA).
- `onvifd` — `/mnt/sdcard/Factory/custom/onvifd`, HTTP/SOAP на порту `80`:
  Device/Media/Events, PullPoint-підписки, `/status`, `/test/motion`,
  `/cam` (веб-UI день/ніч/LED/IR-cut) і `/cam/api`.
- Детекція руху: `libmpi_md.so` (`prep/.../extracted/app/lecam`), шле стани
  `MOTION <0|1> <event_id>` на `127.0.0.1:8555`; `onvifd` формує події
  `tns1:RuleEngine/CellMotionDetector/Motion` (`IsMotion=true/false`).
- Автозапуск: `/etc/init.d/S99cam` (JFFS2 mtd7) піднімає STA Wi‑Fi, чекає
  DHCP, копіює ISP-конфіг у `/tmp/isp/`, запускає `onvifd`, потім `rtsp`.
  `rcS` викликає `S99cam` замість стокових Closeli/LeCam; `rcS.stock` збережено.
- Після перезавантаження перевірено: `printk=0`, порти `80` і `554` відкриті,
  `onvifd` отримав baseline від `rtsp`, `[MD] enabled` у `/tmp/local_rtsp.log`.

## Хеші (MD5) розгорнутих файлів

| Файл | MD5 |
|---|---|
| `/etc/init.d/S99cam` (JFFS2, з 2026-12-28) | `f018311a7b0e9602df02fadb76847307` |
| `/etc/TZ` (JFFS2, з 2026-12-28) | `a2a6a578432cc48cd6d20688458454e9` |
| `/mnt/sdcard/Factory/custom/rtsp` (`rtsp_md`, 2026-12-28) | `637f35a03fdb58dd87811bb78cdfb774` |
| `/mnt/sdcard/Factory/custom/onvifd` (2026-12-28) | `3c168a62cb94564619ce9d13ef4becff` |
| `/mnt/sdcard/Factory/custom/sntp` | `fbffea8b54555368d93ac37022db2a30` |
| `/mnt/sdcard/Factory/custom/lib/libmpi_md.so` | `68c6c794e1ee545c78c06349d5abff55` |
| `/etc/init.d/rcS` (без змін) | `e91978b447fea0c4a6947da2f6b581b9` |
| `/etc/init.d/rcS.stock` | `318e2b3e16f286ebbea9d243e684ce75` |

Попередні версії (2026-12-24): `S99cam` `a30d26eb50c0d61c5c97443868ae609a`
(бекап `/mnt/sdcard/Factory/S99cam.sta_v1.bak`), `rtsp`
`a88863af219df82a68b203917e9cd0be`, `onvifd` `36187f26bcc3ccff46d8f6f42c4f6121`
(бекапи на камері `custom/rtsp.pre_dn.bak`, `custom/onvifd.pre_dn.bak` і на ПК
`prep/backup_20261228/`).

Резервні копії:
- `prep/backup_20261224/rtsp.stock_bundle` — стоковий `custom/rtsp` бандла
  (MD5 `f0318182a61223a7c91e002ff042a28a`), також на камері
  `/mnt/sdcard/Factory/custom/rtsp.orig_bundle`.
- `prep/backup_20261224/S99cam.sta_v1.bak` — попередній `/etc/init.d/S99cam`
  (MD5 `db2b862ae9bc003e57f20f0ac1ee3b5e`), також на SD
  `/mnt/sdcard/Factory/S99cam.sta_v1.bak`.

## Перевірки

- `python tools/onvif_test.py 192.168.5.144 80 --skip-slow` після перезавантаження:
  `ALL TESTS PASSED in 4.7s` (Device/Media/Events/PullPoint/SOAP fault).
- `tools/rtsp_probe.py 192.168.5.144 /vs1 5` після перезавантаження: 200 OK,
  H.264 + PCMA пакети йдуть.
- Реальні спрацювання детекції руху зафіксовано в `/tmp/local_rtsp.log`
  (`[MD] motion ON/OFF event=...`) і в `/tmp/onvifd.log`
  (`motion=1/0 from rtsp id=... (queued)`), наприклад event_id 1..10.
- Живий тест ONVIF PullPoint (`python tools/onvif_pull_watch.py 192.168.5.144 80 45 5`)
  під час руху перед камерою 2026-12-24 12:18: отримано `IsMotion=false` (id 6),
  `IsMotion=true` (id 7), `IsMotion=false` (id 8). У `/tmp/local_rtsp.log` —
  `motion ON event=7` (t=362114ms) і `motion OFF event=8` (t=369149ms), у
  `/tmp/onvifd.log` — `motion=1/0 from rtsp id=7/8 (queued)`. Ланцюжок
  камера → `libmpi_md` → UDP → `onvifd` → PullPoint підтверджено наживо.
- Пам'ять після старту: ~12–13 МБ використано з 36.8 МБ.

## Важливо про UART-завантаження

Великі передачі через консоль COM3 (heredoc >~20 КБ) вішають камеру
(переповнення буфера tty/запису; після цього не відповідає ні мережа, ні
UART, потрібне фізичне перезавантаження живлення). Не використовувати
`tools/cam_upload.py` для бінарників > ~16 КБ.

Робочі способи (оновлено 2026-12-28):

1. **Через UART (COM3), якщо LAN з ПК недоступна:** `python -X utf8
   tools/cam_serial_put.py SRC REMOTE [--login]` — файл стискається gzip,
   кодується base64 (рядки по 76 символів) і потоково передається в один
   процес `base64 -d` на камері (`gzip -dc` + перевірка MD5/розміру).
   Швидко й без шелл-форків на кожен рядок; перевірено на `onvifd` (7.1 с) і
   `rtsp_md` (3.0 с). Не використовувати `echo`-чанки/heredoc.
2. **Через LAN:** `telnetd` на 2323 тепер піднімається автоматично з `S99cam`
   (постійно, root-shell, лише довірена LAN); з ПК:
   `python tools/cam_net.py put LOCAL REMOTE --mode 755` (base64-рядки по 512
   символів із очікуванням `> `, перевірка MD5). Якщо `telnetd` не потрібен —
   прибрати його блок із `/etc/init.d/S99cam`; бекап без нього —
   `/mnt/sdcard/Factory/S99cam.pre_telnet.bak`.

## Відкат

- Повернути RTSP без MD: `cp /mnt/sdcard/Factory/custom/rtsp.orig_bundle
  /mnt/sdcard/Factory/custom/rtsp` (або завантажити
  `prep/backup_20261224/rtsp.stock_bundle`), прибрати
  `/mnt/sdcard/Factory/custom/onvifd` і `custom/lib/libmpi_md.so`.
- Повернути попередній автозапуск: `cp /mnt/sdcard/Factory/S99cam.sta_v1.bak
  /etc/init.d/S99cam` (MD5 `db2b862ae9bc003e57f20f0ac1ee3b5e`); повний
  відкат `/etc` — у `notes/RECOVERY_20261223.md` (`.stock`).
- Повернути бінарники зразка 2026-12-24 (без `/cam` і `[DN]`):
  `cp /mnt/sdcard/Factory/custom/onvifd.pre_dn.bak onvifd`,
  `cp /mnt/sdcard/Factory/custom/rtsp.pre_dn.bak rtsp` (MD5 `3618...`,
  `a888...`; локальні копії — `prep/backup_20261228/`).
- Повернути `S99cam` зразка 2026-12-24 (з telnetd, але без TZ):
  `cp /mnt/sdcard/Factory/S99cam.pre_tz.bak /etc/init.d/S99cam` (MD5
  `6bb452f55019eb03aef5be29fd1bdc7f`); прибрати `/etc/TZ`. Деталі та хеші
  дня/ночі й веб-UI — у `notes/DAYNIGHT_WEBUI_20261228.md`.

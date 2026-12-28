# Anyka AK3918 (MCD53W1-12E2) — локальний RTSP + ONVIF

Локальна камера на базі Anyka AK3918EV200 (SC1346 + ATBM6031x, 8 MB SPI NOR)
без Closeli/ArcSoft-хмари: власний RTSP-потік, ONVIF-сервіс та детекція руху
на боці камери.

> **Статус (2026-12-28):** RTSP, ONVIF (Device/Media/Events/PullPoint),
> camera-side motion detection, SNTP-синхронізація часу, керування
> день/ніч (GPIO51/58, імпульс IR-cut GPIO10/11, `ak_vi_switch_mode`),
> веб-інтерфейс `/cam` і постійний LAN-shell `telnetd` на 2323 працюють і
> перевірені на живій камері після перезавантаження. Відкритим залишається
> візуальна перевірка полярності IR-cut та інтеграція в Synology Surveillance
> Station (Synology не була доступна з цієї мережі).

## Що працює

- **RTSP** (`:554`):
  - `/vs0` — 1280x720@15 H.264 (yuv420p) + PCMA/8000;
  - `/vs1` — 640x480@15 H.264 (yuv420p) + PCMA/8000.
- **ONVIF** (`:80`, `/onvif/device_service`): Device, Media, Events
  (PullPoint + WS-BaseNotification), запускається з SD-бандла.
- **Детекція руху на камері**: stock `libmpi_md.so` у потоці `rtsp`;
  події `MOTION <0|1> <event_id>` передаються по UDP `127.0.0.1:8555` в
  `onvifd`, який віддає їх ONVIF PullPoint як
  `tns1:RuleEngine/CellMotionDetector/Motion` (`IsMotion`).
  Опційно `ONVIF_EVENT_MODE=alarm|both` додає `MotionAlarm`.
- **Автозапуск без хмари**: `/etc/init.d/S99cam` у JFFS2 (`mtd7`) піднімає
  Wi-Fi STA, DHCP, копіює ISP-конфіг у `/tmp/isp/`, запускає SNTP, `onvifd`
  і `rtsp`, а також постійний `telnetd` на 2323. Оригінальний
  `LeCam`/`watchdog.sh` не запускаються.
- **SNTP**: власний `sntp` (`src/sntp.c`) синхронізує системний час (UDP 123,
  `192.168.5.1`, `pool.ntp.org` тощо) після старту мережі. `/etc/TZ` і
  `export TZ='EET-2EEST,M3.5.0/3,M10.5.0/4'` у `S99cam` задають український
  локальний час для логів, ONVIF `LocalDateTime` і розкладу день/ніч.
- **День/ніч, IR-cut, LED**: `rtsp` має потік `[DN]` — приймає `MODE 1/0` на
  loopback UDP `127.0.0.1:8556` і викликає `ak_vi_switch_mode(VI_MODE_DAY/NIGHT)`,
  а також раз на секунду шле `LUMI ...` з AE (`ak_vpss_isp_get_ae_run_info`) на
  `127.0.0.1:8555`. `onvifd` керує GPIO51 (білий LED), GPIO58 (IR LED),
  GPIO10/11 (H-міст IR-cut: імпульс 150 мс, потім обидва `0`) за режимом
  `day`/`night`/`auto` (розклад або яскравість AE) і політикою
  `off/on/day/night/night_motion`; налаштування зберігаються в
  `/mnt/sdcard/Factory/cam_settings.conf` і переживають перезавантаження.
- **Веб-інтерфейс `/cam`**: українська сторінка налаштувань (режим день/ніч,
  авто за розкладом або яскравістю, пороги, час нічного вікна, LED, полярність
  і тривалість імпульсу IR-cut, швидкі кнопки День/Ніч); `GET /cam/api` — JSON
  стану; `POST /cam` — збереження; `/status` додає рядок `cam_*`. Усе без
  пароля — лише довірена LAN.

## Структура репозиторію

```
src/                 джерела rtsp_md.c, onvifd.c, sntp.c, md_test.c і скрипти збірки
scripts/             S99cam (STA + telnetd + TZ), rcS_local, допоміжні скрипти
sd_card/Factory/     готовий SD-бандл: custom/rtsp, custom/onvifd, custom/sntp, custom/lib/*
tools/               cam_net.py, cam_serial_put.py, onvif_test.py, onvif_pull_watch.py, rtsp_probe.py
docs/                PLAN, DEPLOY, DAYNIGHT_WEBUI, RECOVERY, BACKUP_MANIFEST, нотатки SD-бандла
```

`sd_card/Factory/custom/onvif`, `ptz_daemon`, `busybox`, `web_interface` — залишки
апстрім-бандла, у цьому моді не використовуються. `scripts/S99cam` — саме той
скрипт, що розгорнутий на камері (JFFS2 `/etc/init.d/S99cam`).

## Встановлення на камеру

1. Підготувати FAT32 microSD і скопіювати `sd_card/Factory` у корінь SD
   (щоб був шлях `/mnt/sdcard/Factory/...`).
2. Зробити бекап `/etc` (JFFS2, `mtd7`) камери.
3. Покласти `scripts/S99cam` як `/etc/init.d/S99cam` (chmod 755) і підключити
   його виклик у `/etc/init.d/rcS` замість запуску хмарного застосунку
   (див. `docs/DEPLOY_MD_ONVIF_20261224.md`, `docs/RECOVERY_20261223.md`).
   За бажання створити `/etc/TZ` з `EET-2EEST,M3.5.0/3,M10.5.0/4` (або інший
   POSIX TZ) — `S99cam` також експортує цей TZ для своїх процесів.
4. Створити `/etc/wpa_quantum.conf` (chmod 600) з параметрами своєї Wi-Fi STA
   мережі — **облікові дані Wi-Fi у репозиторій не входять**.
5. У бандлі вже є `sd_card/Factory/cam_settings.conf` з типовими значеннями
   (`auto`/`schedule`, ніч `18:00–07:00`, `ir_led=night`, `white_led=off`,
   `ircut_swap=0`, `ircut_pulse_ms=150`, `lumi_thresh=45`, `lumi_hyst=10`);
   його можна редагувати в `/cam` або вручну. Без цього файлу діють ті самі
   defaults, а файл створюється при першому збереженні.
6. Перезавантажити камеру.

## Перевірка

```sh
ffprobe -rtsp_transport tcp -show_streams rtsp://<CAMERA_IP>:554/vs0
python tools/onvif_test.py <CAMERA_IP> 80 --skip-slow
python tools/onvif_pull_watch.py <CAMERA_IP> 80 45 5   # рух перед камерою
curl http://<CAMERA_IP>/status
curl http://<CAMERA_IP>/cam/api
# браузер: http://<CAMERA_IP>/cam (день/ніч, LED, IR-cut, розклад)
```

Логи на камері: `/tmp/cam_local.log`, `/tmp/onvifd.log`, `/tmp/local_rtsp.log`.
Деплой: `telnetd` на 2323 піднімається автоматично (`S99cam`), з ПК —
`python tools/cam_net.py put LOCAL REMOTE --mode 755`; якщо LAN недоступна,
через COM3 — `python -X utf8 tools/cam_serial_put.py LOCAL REMOTE --login`
(gzip + base64 потоком, перевірка MD5). `cam_serial_put.py` не використовує
`echo`-чанки чи heredoc.

## Збірка

Джерела компілюються ARM/uClibc-крос-компілятором Anyka на Linux-хості
(у нашій конфігурації — `x86-my`, `~/anyka-build/arm-anykav200-crosstool`):

```sh
bash src/build_rtsp.sh      # out/rtsp_md -> sd_card/Factory/custom/rtsp
bash src/build_onvif.sh     # out/onvifd  -> sd_card/Factory/custom/onvifd
bash src/build_sntp.sh      # out/sntp    -> sd_card/Factory/custom/sntp
bash src/build_md_test.sh   # out/md_test (перевірка libmpi_md.so)
```

Скрипти збірки очікують дерево `$HOME/anyka-build/proj` з include/lib з Anyka SDK
(у репозиторій SDK-бібліотеки не входять; готові `.so` лежать у `sd_card/`).

## Безпека та обмеження

- RTSP, ONVIF, веб-UI `/cam` та `telnetd` на 2323 навмисно **без авторизації**
  — розраховано лише на довірену локальну мережу. `telnetd` дає root-shell;
  якщо він не потрібен, прибрати останній блок із `/etc/init.d/S99cam` (бекап
  без нього — `/mnt/sdcard/Factory/S99cam.pre_telnet.bak`, або вихідний
  `scripts/S99cam` відредагувати). Не публікувати порти 80/554/2323 у інтернет.
- `secrets/`, `wifi.txt`, `cam_root_pw.txt`, `wpa_quantum.conf`, повні бекапи
  флеша та логи виключені через `.gitignore`.
- Після cold boot системний годинник скидається на 1970 рік до першої
  SNTP-синхронізації; `sntp` запускається з `S99cam` і зазвичай оновлює час за
  кілька секунд після появи мережі. Якщо мережі немає, `UtcTime` в ONVIF-подіях
  і розклад день/ніч будуть некоректними до синхронізації.
- Полярність IR-cut (`GPIO10/11`) залежить від конкретної плати: у коді
  прийнято `day: 10=1,11=0; night: 10=0,11=1` (імпульс 150 мс, потім обидва
  `0`). Якщо день/ніч переплутані — увімкнути `ircut_swap=1` у `/cam`.
- Прошивка U-Boot не змінювалася; повний бекап оригіналу зберігається локально
  (`docs/BACKUP_MANIFEST_20261223.md`, `docs/RECOVERY_20261223.md`).

## Подяки

- `MuhammedKalkan/Anyka-Camera-Firmware` — базові RTSP/ONVIF-бінарники та IDE.
- Anyka SDK — `libmpi_md.so`, платформні бібліотеки камери.

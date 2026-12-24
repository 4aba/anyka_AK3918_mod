# Anyka AK3918 (MCD53W1-12E2) — локальний RTSP + ONVIF

Локальна камера на базі Anyka AK3918EV200 (SC1346 + ATBM6031x, 8 MB SPI NOR)
без Closeli/ArcSoft-хмари: власний RTSP-потік, ONVIF-сервіс та детекція руху
на боці камери.

> **Статус (2026-12-24):** RTSP, ONVIF (Device/Media/Events/PullPoint) та
> camera-side motion detection працюють і перевірені на живій камері.
> У планах: SNTP/NTP-синхронізація часу, керування IR-cut / IR LED,
> інтеграція в Synology Surveillance Station.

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
  Wi-Fi STA, DHCP, копіює ISP-конфіг у `/tmp/isp/` і запускає `onvifd` + `rtsp`.
  Оригінальний `LeCam`/`watchdog.sh` не запускаються.

## Структура репозиторію

```
src/                 джерела rtsp_md.c, onvifd.c, md_test.c і скрипти збірки
scripts/             S99cam, rcS_local, допоміжні скрипти запуску/діагностики
sd_card/Factory/     готовий SD-бандл: custom/rtsp, custom/onvifd, custom/lib/*
tools/               cam_net.py, onvif_test.py, onvif_pull_watch.py, rtsp_probe.py
docs/                PLAN, DEPLOY, RECOVERY, BACKUP_MANIFEST, нотатки SD-бандла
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
4. Створити `/etc/wpa_quantum.conf` (chmod 600) з параметрами своєї Wi-Fi STA
   мережі — **облікові дані Wi-Fi у репозиторій не входять**.
5. Перезавантажити камеру.

## Перевірка

```sh
ffprobe -rtsp_transport tcp -show_streams rtsp://<CAMERA_IP>:554/vs0
python tools/onvif_test.py <CAMERA_IP> 80 --skip-slow
python tools/onvif_pull_watch.py <CAMERA_IP> 80 45 5   # рух перед камерою
```

Логи на камері: `/tmp/cam_local.log`, `/tmp/onvifd.log`, `/tmp/local_rtsp.log`.
Деплой через тимчасовий LAN `telnetd` + `tools/cam_net.py` (після заливки
обов'язково вбити `telnetd` і перевірити, що порт 2323 закритий).

## Збірка

Джерела компілюються ARM/uClibc-крос-компілятором Anyka на Linux-хості
(у нашій конфігурації — `x86-my`, `~/anyka-build/arm-anykav200-crosstool`):

```sh
bash src/build_rtsp.sh      # out/rtsp_md -> sd_card/Factory/custom/rtsp
bash src/build_onvif.sh     # out/onvifd  -> sd_card/Factory/custom/onvifd
bash src/build_md_test.sh   # out/md_test (перевірка libmpi_md.so)
```

Скрипти збірки очікують дерево `$HOME/anyka-build/proj` з include/lib з Anyka SDK
(у репозиторій SDK-бібліотеки не входять; готові `.so` лежать у `sd_card/`).

## Безпека та обмеження

- RTSP та ONVIF навмисно **без авторизації** — розраховано лише на довірену
  локальну мережу. Не публікувати порти 80/554 у інтернет.
- `secrets/`, `wifi.txt`, `cam_root_pw.txt`, `wpa_quantum.conf`, повні бекапи
  флеша та логи виключені через `.gitignore`.
- Після cold boot годинник камери скидається на 1970 рік (NTP ще не додано),
  тому `UtcTime` в ONVIF-подіях буде 1970 до синхронізації часу.
- Прошивка U-Boot не змінювалася; повний бекап оригіналу зберігається локально
  (`docs/BACKUP_MANIFEST_20261223.md`, `docs/RECOVERY_20261223.md`).

## Подяки

- `MuhammedKalkan/Anyka-Camera-Firmware` — базові RTSP/ONVIF-бінарники та IDE.
- Anyka SDK — `libmpi_md.so`, платформні бібліотеки камери.

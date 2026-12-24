# Безфлешевий тест RTSP на камері (SD-карта, FAT32)

Дата: 2026-12-23. Камера вимкнена; флеш не змінювалася, `backups/` не змінюються.

## Що в бандлі

`prep/sd_card/Factory/` (4 286 968 байт, 4.09 МіБ) — збірка з репозиторію
`MuhammedKalkan/Anyka-Camera-Firmware` (`research/Anyka-Camera-Firmware-main/`):

- `custom/rtsp` — RTSP-сервер. У копії `rtsp` єдиний рядок `/etc/jffs2/` замінено
  на `/tmp/isp/` (та сама довжина, 11 байт), щоб не створювати `/etc/jffs2` у
  JFFS2 і брати ISP-конфіг з tmpfs `/tmp/isp/`;
- `custom/lib/` — 18 бібліотек: 15 з `Factory/custom/lib` репозиторію + 3 додані з
  `src/rtsp/lib` (`libakispsdk.so`, `libakmedia.so`, `libakaudiocodec.so`).
  Усі `DT_NEEDED` для `rtsp` покриваються, крім системних (`libc.so.0` тощо);
- `custom/lib-hybrid/` — 5 бібліотек, яких немає у стоковому `/opt/lecam`:
  `libakae.so`, `libapp_rtsp.so`, `libapp_net.so`, `libplat_drv.so`,
  `libplat_ipcsrv.so` — для гібридного запуску зі стоковими V2.3.03;
- `custom/onvif`, `custom/ptz_daemon`, `custom/busybox`, `custom/web_interface/` —
  ONVIF/PTZ/вебінтерфейс (поки не запускаються; ONVIF у репо без реальних
  подій руху, PTZ, звуку й авто-дня-ночі);
- `start_local.sh` — запуск RTSP з повним набором бібліотек репозиторію
  (лог `/tmp/local_rtsp.log`);
- `start_local_hybrid.sh` — гібрид: стокові `/opt/lecam` V2.3.03 + 5 бібліотек
  репозиторію (лог `/tmp/local_rtsp_hybrid.log`);
- `check_system.sh` — діагностика стану камери (тільки читання);
- `LICENSE` — ліцензія репозиторію.

Обидва скрипти запуску спершу зупиняють штатні `watchdog.sh` і `LeCam` (щоб не
було конфлікту за VI/ISP), але **не чіпають** мережеві скрипти `/opt/network/*`.

## Підготовка SD-карти

1. Використовувати чисту FAT32-карту (краще окрему, не ту, де лежать бекапи).
2. Скопіювати вміст `prep/sd_card/Factory` у корінь карти так, щоб на камері
   було `/mnt/sdcard/Factory/...`.
3. **Не класти** в корінь SD файли з іменами `fwup_autorun.sh`, `fwup_autorun`,
   `fw_update.sh`, `fw_resize.sh`, `*_update_*.tar`, `FactoryTest`,
   `LeCam_debug`: штатні `S06chksd`/`S99arcsoft` можуть їх автоматично виконати.
   Також не вставляти в камеру неформатовані/невідомі карти — штатний
   `automount.sh` може виконати `mkfs.vfat` на розділі, який не зміг змонтувати.
4. У бандл **не включено** `Factory/config.sh`, `rootfs/usr/custom/custom.sh`,
   `update.tar` та інші файли репозиторію, які перепрошивають rootfs/APP.

## Запуск на камері (root shell через UART, COM3)

1. Увімкнути камеру. Для root shell використати вже перевірений RAM-only шлях:
   у U-Boot `setenv init /bin/sh`, `run setcmd`, потім
   `run read_kernel; bootm 0x81808000` (див. `logs/uart_cmd_20261223_203720.log`).
   **`saveenv` не виконувати.**
2. Якщо потрібні `/proc`, `/sys`, `/tmp` — змонтувати (як у handoff/логах).
   `/tmp` має бути tmpfs; `/etc` JFFS2 чіпати не потрібно.
3. Перевірити, що карта змонтована: `mount | grep mnt` та `ls /mnt/sdcard/Factory`.
   Якщо `/mnt/sdcard` порожній — перевірити `ls /dev/mmcblk0*` і змонтувати
   вручну `mount -t vfat /dev/mmcblk0p1 /mnt/sdcard`.
4. Запустити діагностику: `sh /mnt/sdcard/Factory/check_system.sh`.
5. Запустити RTSP:
   - основний варіант: `sh /mnt/sdcard/Factory/start_local.sh`;
   - якщо повний набір бібліотек репо не підходить — запасний:
     `sh /mnt/sdcard/Factory/start_local_hybrid.sh`.
   Якщо SD змонтована як `noexec` і бінарник не запускається — скопіювати в RAM:
   `cp -r /mnt/sdcard/Factory /tmp/Factory && sh /tmp/Factory/start_local.sh`
   (4.1 МБ вільно вміщається в tmpfs 10 МБ).
6. Перевірити: `ps | grep rtsp`, `netstat -ltn | grep 554`, прочитати лог
   `/tmp/local_rtsp.log` або `/tmp/local_rtsp_hybrid.log`.

## Мережа й перевірка з ПК

- У штатному AP-режимі камера піднімає відкриту точку доступу `Cloud_c88063`
  (`wpa=0` у стоковому `hostapd.conf`) з IP **172.14.10.105**. Для першого
  офлайн-тесту ноутбук можна підключити до цієї AP; інтернету на ПК при цьому
  не буде.
- Домашня мережа (SSID у `wifi.txt`, пароль не дублювати в документах) —
  окремий крок; для переходу в STA потрібно налаштувати Wi-Fi камери, поки не
  робили.
- URL для перевірки:
  - `rtsp://172.14.10.105:554/vs0` — основний потік;
  - `rtsp://172.14.10.105:554/vs1` — субпотік.
- На ПК: VLC або `ffprobe -rtsp_transport tcp rtsp://.../vs0` (ffmpeg на ПК
  може бути відсутній — перевірити), потім Synology Surveillance Station.

## Що фіксувати під час тесту

- `check_system.sh`: `uname -a`, завантажені модулі (`sc1346`, `atbm6031x`),
  `/sys/user-gpio`, `sensor_id`, `wlan0`, пам'ять, процеси.
- Лог RTSP: помилки `ak_vi_match_sensor`, VI/ISP, аудіо, прив'язки порту 554.
- З ПК: відповідь на OPTIONS/DESCRIBE, чи грає відео, чи є звук, навантаження
  CPU, стабільність 5–10 хвилин.
- Після тесту: `killall rtsp`; за потреби перезавантажити камеру фізично або
  запустити штатний стек.

## Застереження

- Жодних записів у flash: не виконувати `dd` на `/dev/mtd*`, `saveenv`,
  `flash_erase*`, `mkfs`, `fwup`, не запускати SD-оновлення.
- `/etc` у камері — це вже JFFS2 на mtd7, тому патч `/tmp/isp/` і копія
  `isp_sc1346.conf` у `/tmp/isp` гарантують запуск без запису в flash.
- Сенсор SC1346, Wi-Fi ATBM6031x, FM25Q64 та ядро 3.4.35 з бібліотеками
  репозиторію автором репо не тестувалися — це перший живий тест.
- Після успішного RTSP наступні кроки (кожен — окремо, за потреби з
  підтвердженням): автозапуск (запис у `/etc` JFFS2), ONVIF + детекція руху
  (`libmpi_md.so`/`libak_mrd.so`) і MQTT/Home Assistant, мапінг IR/LED GPIO,
  відключення хмари Closeli.

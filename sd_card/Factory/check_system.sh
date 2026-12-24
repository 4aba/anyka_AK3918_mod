#!/bin/sh
# Діагностика стану камери перед/після запуску RTSP. Тільки читання.

echo "== uname"; uname -a
echo "== mounts"; mount
echo "== SD"; ls -la /mnt/sdcard 2>&1 | head -n 20
echo "== sensor_id"; cat /sys/ak_info_dump/sensor_id 2>&1
echo "== /proc/modules (key)"; grep -E 'sc1346|akcamera|ak_info|atbm|ak_pwm|ak_motor' /proc/modules 2>&1
echo "== wlan0"; ifconfig wlan0 2>&1 | head -n 15
echo "== routes"; route -n 2>&1 | head -n 10
echo "== /sys/user-gpio"; ls -l /sys/user-gpio 2>&1 | head -n 40
echo "== processes"; ps 2>&1 | grep -E 'LeCam|watchdog|rtsp|wifi_stream|wpa|hostapd' | grep -v grep
echo "== listening ports"; netstat -ltn 2>&1 | head -n 20

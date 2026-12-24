#!/bin/sh
# Запуск тестового RTSP (повний набір бібліотек з репозиторію).
# Нічого не пише у flash. Виконувати на камері під root.
# Скрипт лежить у /mnt/sdcard/Factory/start_local.sh

BASE="$(cd "$(dirname "$0")" && pwd)"
LOG=/tmp/local_rtsp.log

echo "[*] stop stock LeCam/watchdog (Wi-Fi network scripts not touched)"
killall watchdog.sh 2>/dev/null
killall LeCam 2>/dev/null
sleep 1
killall -9 LeCam 2>/dev/null

mkdir -p /tmp/isp
if [ -f /lib/modules/sensor/isp_sc1346.conf ]; then
    cp /lib/modules/sensor/isp_sc1346.conf /tmp/isp/isp_sc1346.conf
    chmod 644 /tmp/isp/isp_sc1346.conf
    echo "[*] ISP config copied -> /tmp/isp/isp_sc1346.conf"
else
    echo "[!] /lib/modules/sensor/isp_sc1346.conf not found"
fi

export LD_LIBRARY_PATH="$BASE/custom/lib:/lib:/usr/lib"
echo "[*] LD_LIBRARY_PATH=$LD_LIBRARY_PATH"
echo "[*] starting RTSP (full repo libs), log: $LOG"
"$BASE/custom/rtsp" >"$LOG" 2>&1 &
PID=$!
sleep 3
if kill -0 "$PID" 2>/dev/null; then
    echo "[+] rtsp is running, PID=$PID"
else
    echo "[-] rtsp exited early, log:"
fi
cat "$LOG"
echo "[i] URLs: rtsp://<camera-ip>:554/vs0 (main), rtsp://<camera-ip>:554/vs1 (sub)"

#!/bin/sh
set -e
export PATH="$HOME/anyka-build/arm-anykav200-crosstool/usr/bin:$PATH"
export LD_LIBRARY_PATH="$HOME/anyka-build/hostlibs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
cd "$HOME/anyka-build/proj"
arm-anykav200-linux-uclibcgnueabi-gcc -O2 -std=c99 -Wall -Wextra -s sntp.c -o out/sntp
ls -l out/sntp
file out/sntp
arm-anykav200-linux-uclibcgnueabi-readelf -l out/sntp | grep -E 'interpreter|LOAD' || true

#!/bin/sh
set -e
export PATH="$HOME/anyka-build/arm-anykav200-crosstool/usr/bin:$PATH"
export LD_LIBRARY_PATH="$HOME/anyka-build/hostlibs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
cd "$HOME/anyka-build/proj"
CC=arm-anykav200-linux-uclibcgnueabi-gcc
$CC -O2 -std=c99 -D_GNU_SOURCE -Wall -Wextra onvifd.c -lpthread -o out/onvifd
ls -l out/onvifd
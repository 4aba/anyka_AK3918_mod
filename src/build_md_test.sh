#!/bin/sh
# Build helper on Linux (x86-my) for Anyka binaries.
set -e
export PATH="$HOME/anyka-build/arm-anykav200-crosstool/usr/bin:$PATH"
export LD_LIBRARY_PATH="$HOME/anyka-build/hostlibs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
PROJ="$HOME/anyka-build/proj"
cd "$PROJ"
OUT="${1:-out}"
mkdir -p "$OUT"
CC=arm-anykav200-linux-uclibcgnueabi-gcc
CFLAGS="-O2 -std=c99 -D_GNU_SOURCE -Iinclude/libplat/include -Iinclude/libmpi/include"
LIBS="-Llib -lplat_vi -lplat_thread -lakispsdk -lplat_common -lakuio -lplat_vpss -lplat_ipcsrv -lakstreamenc -lmpi_venc -lapp_rtsp -lapp_net -lplat_ai -lakae -lplat_drv -lmpi_aenc -lakmedia -lmpi_aed -lakaudiocodec"
$CC md_test.c $CFLAGS $LIBS -lmpi_md -o "$OUT/md_test"
ls -l "$OUT/md_test"

#!/bin/sh
set -e
export PATH="$HOME/anyka-build/arm-anykav200-crosstool/usr/bin:$PATH"
export LD_LIBRARY_PATH="$HOME/anyka-build/hostlibs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
cd "$HOME/anyka-build/proj"
CC=arm-anykav200-linux-uclibcgnueabi-gcc
CFLAGS="-O2 -std=c99 -D_GNU_SOURCE -D_POSIX_C_SOURCE=199309L -Iinclude/libplat/include -Iinclude/libmpi/include"
LIBS="-Llib -lplat_vi -lplat_thread -lakispsdk -lplat_common -lakuio -lplat_vpss -lplat_ipcsrv -lakstreamenc -lmpi_venc -lapp_rtsp -lapp_net -lplat_ai -lakae -lplat_drv -lmpi_aenc -lakmedia -lmpi_aed -lakaudiocodec -lmpi_md -lpthread"
mkdir -p out
$CC rtsp_md.c $CFLAGS $LIBS -o out/rtsp_md
ls -l out/rtsp_md
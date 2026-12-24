#!/usr/bin/env python3
"""Збирає SD-бандл для безфлешевого тесту RTSP з репозиторію
MuhammedKalkan/Anyka-Camera-Firmware (AK3918v200).

Джерело: research/Anyka-Camera-Firmware-main (розпакований ZIP з GitHub).
Результат: prep/sd_card/Factory (копіювати на FAT32 SD-карту в корінь).

Що робить:
- копіює Factory/ з репозиторію;
- додає відсутні бібліотеки з src/rtsp/lib (Factory/custom/lib у репо неповний);
- робить копію rtsp і патчить у ній шлях ISP-конфіга /etc/jffs2/ -> /tmp/isp/
  (на стоковій камері /etc — це вже JFFS2, /etc/jffs2 не існує; патч не дає
  писати у flash і дозволяє покласти isp_sc1346.conf у tmpfs /tmp/isp);
- формує Factory/custom/lib-hybrid: 5 бібліотек, яких немає у стоковому
  /opt/lecam (libakae, libapp_rtsp, libapp_net, libplat_drv, libplat_ipcsrv)
  — для тесту rtsp зі стоковими V2.3.03 бібліотеками.
"""
import os
import shutil
import sys
from elftools.elf.elffile import ELFFile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO = os.path.join(ROOT, "research", "Anyka-Camera-Firmware-main")
OUT = os.path.join(ROOT, "prep", "sd_card", "Factory")
PATCH_OLD = b"/etc/jffs2/"
PATCH_NEW = b"/tmp/isp/\x00\x00"  # та сама довжина 11 байт


def needed_libs(path):
    with open(path, "rb") as fh:
        e = ELFFile(fh)
        out = []
        for seg in e.iter_segments():
            if seg["p_type"] == "PT_DYNAMIC":
                for t in seg.iter_tags():
                    if t.entry.d_tag == "DT_NEEDED":
                        out.append(t.needed)
        return out


def main():
    if not os.path.isdir(REPO):
        sys.exit(f"немає {REPO} — спочатку розпакуй ZIP репозиторію")
    if os.path.exists(OUT):
        shutil.rmtree(OUT)
    shutil.copytree(os.path.join(REPO, "Factory"), OUT)

    custom = os.path.join(OUT, "custom")
    full_lib = os.path.join(custom, "lib")
    rtsp = os.path.join(custom, "rtsp")

    # 1. Додати бібліотеки, яких бракує у Factory/custom/lib (вони є в src/rtsp/lib)
    src_lib = os.path.join(REPO, "src", "rtsp", "lib")
    missing = [n for n in needed_libs(rtsp)
               if not os.path.exists(os.path.join(full_lib, n))]
    for n in missing:
        if n.startswith("libc.so"):
            continue  # системна бібліотека камери
        src = os.path.join(src_lib, n)
        if not os.path.exists(src):
            sys.exit(f"НЕ ЗНАЙДЕНО потрібну бібліотеку {n} ні в Factory/custom/lib, ні в src/rtsp/lib")
        shutil.copy2(src, os.path.join(full_lib, n))
        print(f"+ lib -> custom/lib/{n} ({os.path.getsize(src)} B)")

    # 2. Патч шляху ISP-конфіга в копії rtsp (не змінюємо оригінал у research/)
    with open(rtsp, "rb") as fh:
        b = fh.read()
    if b.count(PATCH_OLD) != 1:
        sys.exit(f"очікував 1 входження {PATCH_OLD!r}, знайдено {b.count(PATCH_OLD)}")
    b2 = b.replace(PATCH_OLD, PATCH_NEW)
    assert len(b2) == len(b)
    with open(rtsp, "wb") as fh:
        fh.write(b2)
    print(f"~ patched {rtsp}: {PATCH_OLD!r} -> /tmp/isp/")

    # 3. lib-hybrid: тільки ті бібліотеки, яких немає у стоковому /opt/lecam
    hybrid = os.path.join(custom, "lib-hybrid")
    os.makedirs(hybrid, exist_ok=True)
    for n in ("libakae.so", "libapp_rtsp.so", "libapp_net.so",
              "libplat_drv.so", "libplat_ipcsrv.so"):
        src = os.path.join(full_lib, n)
        shutil.copy2(src, os.path.join(hybrid, n))
        print(f"+ hybrid/{n} ({os.path.getsize(src)} B)")

    # 4. Ліцензія і скрипти запуску/діагностики поруч
    lic = os.path.join(REPO, "LICENSE")
    if os.path.exists(lic):
        shutil.copy2(lic, os.path.join(OUT, "LICENSE"))
    scripts = os.path.join(ROOT, "prep", "camera_scripts")
    for n in ("start_local.sh", "start_local_hybrid.sh", "check_system.sh"):
        shutil.copy2(os.path.join(scripts, n), os.path.join(OUT, n))
        print(f"+ script {n}")

    # 5. Контроль: усі DT_NEEDED для rtsp є або в custom/lib, або системні
    need = needed_libs(rtsp)
    unresolved = [n for n in need if not os.path.exists(os.path.join(full_lib, n))]
    print("NEEDED rtsp:", len(need), "| немає в custom/lib (системні):", unresolved)
    # 6. Гібрид: NEEDED мають бути в lib-hybrid або /opt/lecam (позначимо файлом-списком)
    stock_dir = os.path.join(ROOT, "extracted", "app", "lecam")
    hybrid_missing = [n for n in need
                      if not os.path.exists(os.path.join(hybrid, n))
                      and not os.path.exists(os.path.join(stock_dir, n))
                      and n != "libc.so.0"]
    print("HYBRID: не покрито lib-hybrid + /opt/lecam:", hybrid_missing)
    # 7. Розмір
    total = sum(os.path.getsize(os.path.join(dp, x))
                for dp, _, fn in os.walk(OUT) for x in fn)
    print(f"Готово: {OUT} ({total} байт, {total/1024/1024:.2f} МіБ)")


if __name__ == "__main__":
    main()

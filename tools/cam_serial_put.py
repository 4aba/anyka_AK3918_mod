#!/usr/bin/env python3
"""Upload one file to the AK3918 camera shell over the UART console (COM3).

The file is gzip-compressed, base64-encoded and streamed as 76-char lines into
a single remote `base64 -d` process, then decompressed locally on the camera
with busybox gzip.  This avoids shell forks and survives the slow 115200 UART;
only one short command is ever typed on the serial line.

Usage:
  python -X utf8 tools/cam_serial_put.py SRC REMOTE [--port COM3] [--login]

REMOTE is a path on the camera, e.g. /tmp/onvifd.new.  With --login the script
logs in from the `closeli login:` prompt using secrets/cam_root_pw.txt (the
password is never printed).  The remote MD5 and size are verified at the end.
"""
import argparse
import base64
import gzip
import hashlib
import os
import re
import time

import serial

HOST_PROMPT = b"[root@closeli:"
LOGIN_PROMPT = b"login:"
PW_PROMPT = b"Password:"
DEFAULT_PW_FILE = "secrets/cam_root_pw.txt"


class CamSerial:
    def __init__(self, port="COM3", baud=115200):
        self.s = serial.Serial(port, baud, timeout=0.05, write_timeout=5)
        self.baud = baud

    def close(self):
        try:
            self.s.close()
        except Exception:
            pass

    def _is_shell_prompt_tail(self, buf):
        i = buf.rfind(HOST_PROMPT)
        if i < 0:
            return False
        h = buf.find(b"#", i)
        return h >= 0 and buf[h + 1:].strip(b" \r\n") == b""

    def wait_shell_prompt(self, timeout=10.0):
        buf = b""
        end = time.time() + timeout
        while time.time() < end:
            ch = self.s.read(16384)
            if ch:
                buf += ch
                if self._is_shell_prompt_tail(buf):
                    time.sleep(0.02)
                    buf += self.s.read(16384)
                    return buf
            else:
                time.sleep(0.003)
        raise TimeoutError("no root shell prompt (tail=%r)" % buf[-160:])

    def wait_any(self, markers, timeout=5.0):
        buf = b""
        end = time.time() + timeout
        while time.time() < end:
            ch = self.s.read(16384)
            if ch:
                buf += ch
                for m in markers:
                    if m in buf:
                        return buf, m
            else:
                time.sleep(0.003)
        return buf, None

    def cmd(self, text, timeout=10.0):
        self.s.write(text.encode("utf-8") + b"\r\n")
        return self.wait_shell_prompt(timeout)

    def login_if_needed(self, pw_file):
        if not os.path.exists(pw_file):
            raise RuntimeError("camera is at login prompt; pass --login and provide %s" % pw_file)
        pw = open(pw_file, "r", encoding="utf-8", errors="replace").read().strip()
        if not pw:
            raise RuntimeError("empty password file %s" % pw_file)
        self.s.write(b"root\r\n")
        time.sleep(0.5)
        buf, marker = self.wait_any([PW_PROMPT, HOST_PROMPT], 4.0)
        if marker == PW_PROMPT:
            self.s.write(pw.encode("utf-8") + b"\r\n")
            buf = self.wait_shell_prompt(6.0)
        elif marker == HOST_PROMPT:
            pass
        else:
            raise RuntimeError("unexpected login flow (tail=%r)" % buf[-120:])
        # Do not include the password or raw login buffer in any diagnostic.

    def sync(self, pw_file=None):
        time.sleep(0.2)
        try:
            self.s.read(65536)
        except Exception:
            pass
        self.s.write(b"\r\n")
        buf, marker = self.wait_any([LOGIN_PROMPT, HOST_PROMPT], 3.0)
        if marker == HOST_PROMPT:
            try:
                self.wait_shell_prompt(2.0)
            except Exception:
                pass
            return
        if marker == LOGIN_PROMPT and pw_file:
            self.login_if_needed(pw_file)
            return
        if marker == LOGIN_PROMPT:
            raise RuntimeError("camera is at login prompt; pass --login")
        # Maybe shell is just slow; wait a little more for a prompt.
        try:
            self.wait_shell_prompt(3.0)
        except TimeoutError:
            raise TimeoutError("camera did not answer on %s (powered on?)" % self.s.port)


def stream_upload(ser, src, remote):
    data = open(src, "rb").read()
    md5 = hashlib.md5(data).hexdigest()
    gz = gzip.compress(data, 9)
    b64 = base64.b64encode(gz).decode("ascii")
    lines = [b64[i:i + 76] for i in range(0, len(b64), 76)]
    remote_gz = remote + ".gz"

    t0 = time.time()
    ser.s.write(("base64 -d > %s\r\n" % remote_gz).encode("utf-8"))
    time.sleep(0.15)
    try:
        ser.s.read(65536)
    except Exception:
        pass
    per_line = max(0.001, 77.0 * 10.0 / float(ser.baud))
    for ln in lines:
        ser.s.write(ln.encode("ascii") + b"\n")
        time.sleep(per_line)
        n = ser.s.in_waiting
        if n:
            ser.s.read(n)
    time.sleep(0.3)
    n = ser.s.in_waiting
    if n:
        ser.s.read(n)
    ser.s.write(b"\x04")  # EOF for base64
    ser.wait_shell_prompt(15.0)
    print("  streamed %s: gz=%d B, base64=%d B, %d lines in %.1fs" %
          (os.path.basename(src), len(gz), len(b64), len(lines), time.time() - t0), flush=True)

    out = ser.cmd("gzip -dc %s > %s; md5sum %s; wc -c < %s" %
                  (remote_gz, remote, remote, remote), timeout=15.0)
    txt = out.decode("utf-8", "replace")
    cam_md5 = None
    cam_size = None
    for line in txt.replace("\r", "").split("\n"):
        s = line.strip()
        m = re.match(r"^([0-9a-f]{32})\s+" + re.escape(remote) + r"$", s)
        if m:
            cam_md5 = m.group(1)
        elif re.match(r"^\d+$", s) and len(s) < 12:
            cam_size = int(s)
    print("  local md5=%s size=%d" % (md5, len(data)))
    print("  cam   md5=%s size=%s" % (cam_md5, cam_size))
    if cam_md5 != md5 or cam_size != len(data):
        raise RuntimeError("MD5/size mismatch for %s" % remote)
    ser.cmd("rm -f %s" % remote_gz)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("remote")
    ap.add_argument("--port", default="COM3")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--login", action="store_true",
                    help="log in from the closeli login prompt using --pw-file")
    ap.add_argument("--pw-file", default=DEFAULT_PW_FILE)
    a = ap.parse_args()

    ser = CamSerial(a.port, a.baud)
    try:
        ser.sync(a.pw_file if a.login else None)
        stream_upload(ser, a.src, a.remote)
    finally:
        ser.close()


if __name__ == "__main__":
    main()

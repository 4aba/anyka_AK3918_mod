#!/usr/bin/env python3
"""LAN shell/upload helper for the camera via busybox telnetd.

On the camera (started once over UART):
    /bin/busybox telnetd -l /bin/sh -p 2323

Usage:
    cam_net.py exec "cmd1" ["cmd2" ...]
    cam_net.py put LOCAL REMOTE [--mode 755]

Default target: 192.168.5.144:2323 (override with --host/--port before command).
Upload uses paced base64 heredoc lines (<=512 chars) and waits for the shell's
secondary prompt after every line; sending a whole block at once overflows the
camera's tty input buffer and drops bytes.
"""
import base64
import hashlib
import re
import select
import socket
import sys
import time

PROMPT_RE = re.compile(rb"(?:^|\r?\n)[^\r\n]{0,80}#\s*$")


class TelnetFilter:
    """Incrementally strip Telnet IAC sequences, pass text bytes."""

    def __init__(self):
        self.state = 0  # 0 data, 1 IAC, 3 OPT, 4 SB, 5 SB+IAC
        self.cmd = None

    def feed(self, data):
        out = bytearray()
        for b in data:
            if self.state == 0:
                if b == 0xFF:
                    self.state = 1
                else:
                    out.append(b)
            elif self.state == 1:
                if b == 0xFF:
                    out.append(0xFF)
                    self.state = 0
                elif b in (0xFB, 0xFC, 0xFD, 0xFE):
                    self.cmd = b
                    self.state = 3
                elif b == 0xFA:
                    self.state = 4
                else:
                    self.state = 0
            elif self.state == 3:
                self.state = 0
            elif self.state == 4:
                if b == 0xFF:
                    self.state = 5
            elif self.state == 5:
                self.state = 0 if b == 0xF0 else 4
        return bytes(out)


class CamNet:
    def __init__(self, host="192.168.5.144", port=2323, connect_timeout=5.0, timeout=10.0):
        self.sock = socket.create_connection((host, port), timeout=connect_timeout)
        self.sock.setblocking(False)
        self.filter = TelnetFilter()
        self.buf = bytearray()
        self.timeout = timeout
        # wake the shell and wait for the first prompt
        self.run(b"\r\n", timeout=timeout)

    def close(self):
        try:
            self.sock.close()
        except Exception:
            pass

    def _read_into_buf(self, timeout):
        r, _, _ = select.select([self.sock], [], [], max(0.0, timeout))
        if not r:
            return False
        try:
            chunk = self.sock.recv(16384)
        except BlockingIOError:
            return False
        if not chunk:
            raise EOFError("connection closed by camera telnetd")
        self.buf.extend(self.filter.feed(chunk))
        return True

    def _send_all(self, payload, deadline):
        off = 0
        while off < len(payload):
            if time.time() > deadline:
                raise TimeoutError("send timeout (%d/%d bytes)" % (off, len(payload)))
            r, w, _ = select.select([self.sock], [self.sock], [], 0.05)
            if r:
                self._read_into_buf(0)
            if w:
                try:
                    n = self.sock.send(payload[off:off + 4096])
                    off += n
                except BlockingIOError:
                    pass

    def _wait_for(self, predicate, timeout):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if predicate(bytes(self.buf)):
                return True
            self._read_into_buf(min(0.05, max(0.0, deadline - time.time())))
        return predicate(bytes(self.buf))

    def run(self, payload, timeout=None, allow_cont=False):
        """Send payload and wait for primary prompt (or secondary '> ' if allow_cont)."""
        timeout = self.timeout if timeout is None else timeout
        if isinstance(payload, str):
            payload = payload.encode("ascii")
        self.buf = bytearray()
        # drain any stale bytes first
        while self._read_into_buf(0):
            self.buf = bytearray()
        deadline = time.time() + timeout
        self._send_all(payload, deadline)
        if allow_cont:
            ok = self._wait_for(lambda b: PROMPT_RE.search(b) is not None or b.endswith(b"> "), timeout)
        else:
            ok = self._wait_for(lambda b: PROMPT_RE.search(b) is not None, timeout)
        if not ok:
            raise TimeoutError("no shell prompt within %.1fs; tail=%r" % (timeout, bytes(self.buf[-120:])))
        return bytes(self.buf)

    def cmd(self, command, timeout=None):
        return self.run(command + "\r\n", timeout=timeout)

    def put(self, local, remote, mode="755"):
        data = open(local, "rb").read()
        md5 = hashlib.md5(data).hexdigest()
        b64 = base64.b64encode(data).decode("ascii")
        lines = [b64[i:i + 512] for i in range(0, len(b64), 512)]
        marker = "B64NETEOF"
        self.run("base64 -d > '%s' <<'%s'\r\n" % (remote, marker), timeout=10, allow_cont=True)
        for i, line in enumerate(lines):
            self.run(line + "\r\n", timeout=8, allow_cont=True)
        self.run(marker + "\r\n", timeout=10)
        self.cmd("chmod %s '%s'" % (mode, remote))
        out = self.cmd("md5sum '%s'" % remote)
        txt = out.decode("utf-8", "replace")
        if md5 not in txt:
            raise RuntimeError("md5 mismatch for %s; expected %s; output: %r" % (remote, md5, txt[-300:]))
        print("uploaded %s -> %s (%d bytes, md5 %s)" % (local, remote, len(data), md5))


def main():
    args = sys.argv[1:]
    host, port = "192.168.5.144", 2323
    while args and args[0] in ("--host", "--port"):
        if args[0] == "--host":
            host = args[1]
        else:
            port = int(args[1])
        del args[:2]
    if not args:
        sys.exit(__doc__)
    mode = args[0]
    net = CamNet(host, port)
    try:
        if mode == "exec":
            for c in args[1:]:
                out = net.cmd(c)
                sys.stdout.write(out.decode("utf-8", "replace"))
                sys.stdout.flush()
        elif mode == "put":
            rest = args[1:]
            chmod = "755"
            if "--mode" in rest:
                i = rest.index("--mode")
                chmod = rest[i + 1]
                del rest[i:i + 2]
            if len(rest) != 2:
                sys.exit("usage: cam_net.py put LOCAL REMOTE [--mode 755]")
            net.put(rest[0], rest[1], chmod)
        else:
            sys.exit("unknown command: %s" % mode)
    finally:
        net.close()


if __name__ == "__main__":
    main()

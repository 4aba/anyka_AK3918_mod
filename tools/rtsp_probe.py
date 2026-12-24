#!/usr/bin/env python3
"""Мінімальний RTSP-зонд для камери: OPTIONS/DESCRIBE/TCP SETUP/PLAY +
підрахунок RTP-пакетів за 8 секунд. Нічого не змінює на камері.
usage: rtsp_probe.py HOST[:PORT] PATH [SECONDS]
"""
import socket
import time
import re
import sys
import struct
import select
import datetime
import pathlib

hostport = sys.argv[1]
path = sys.argv[2] if len(sys.argv) > 2 else "/vs0"
secs = float(sys.argv[3]) if len(sys.argv) > 3 else 8.0
if ":" in hostport:
    host, port = hostport.rsplit(":", 1); port = int(port)
else:
    host, port = hostport, 554

log = []
def out(*a):
    s = " ".join(str(x) for x in a)
    print(s)
    log.append(s)

def read_response(sock, buf):
    # повертає (head, body, new_buf)
    while b"\r\n\r\n" not in buf:
        chunk = sock.recv(4096)
        if not chunk:
            raise EOFError("connection closed in headers")
        buf += chunk
    head, _, rest = buf.partition(b"\r\n\r\n")
    m = re.search(rb"Content-Length:\s*(\d+)", head, re.I)
    n = int(m.group(1)) if m else 0
    while len(rest) < n:
        chunk = sock.recv(4096)
        if not chunk:
            raise EOFError("connection closed in body")
        rest += chunk
    return head, rest[:n], rest[n:]

def request(sock, cseq, method, url, headers=None, buf=b""):
    lines = [f"{method} {url} RTSP/1.0", f"CSeq: {cseq}", "User-Agent: camtest-probe"]
    if headers:
        for k, v in headers.items():
            lines.append(f"{k}: {v}")
    sock.sendall(("\r\n".join(lines) + "\r\n\r\n").encode())
    head, body, buf = read_response(sock, buf)
    out(f"\n[{method}] {url}\n" + head.decode("latin1"))
    if body:
        out("--- body ---\n" + body.decode("latin1", "replace"))
    return head, body, buf

def get_cseq(head):
    m = re.search(rb"CSeq:\s*(\d+)", head, re.I)
    return int(m.group(1)) if m else 0

def get_session(head):
    m = re.search(rb"Session:\s*([^;\r\n]+)", head, re.I)
    return m.group(1).decode() if m else ""

base = f"rtsp://{host}:{port}{path}"
out(f"=== RTSP probe {base} ({secs:g}s) at {datetime.datetime.now().isoformat(timespec='seconds')}")
sock = socket.create_connection((host, port), timeout=8)
sock.settimeout(8)
buf = b""
try:
    cseq = 1
    h, b, buf = request(sock, cseq, "OPTIONS", base, buf=buf); cseq += 1
    h, b, buf = request(sock, cseq, "DESCRIBE", base, {"Accept": "application/sdp"}, buf=buf); cseq += 1
    sdp = b.decode("latin1", "replace")
    # знайти треки: m=... та наступний a=control:
    tracks = []
    cur = None
    for line in sdp.splitlines():
        if line.startswith("m="):
            cur = {"m": line, "control": None}
            tracks.append(cur)
        elif line.startswith("a=control:") and cur is not None and cur["control"] is None:
            cur["control"] = line.split(":", 1)[1].strip()
    if not tracks:
        tracks = [{"m": "m=video 0 RTP/AVP 96", "control": "track0"}]
    session = ""
    setup_ok = []
    for i, t in enumerate(tracks):
        ctrl = t["control"] or f"track{i}"
        url = base.rstrip("/") + "/" + ctrl
        mtype = "video" if t["m"].startswith("m=video") else "audio"
        # TCP interleaved: video 0-1, audio 2-3
        ch = 0 if mtype == "video" else 2
        transport = f"RTP/AVP/TCP;unicast;interleaved={ch}-{ch+1}"
        hdrs = {"Transport": transport}
        if session:
            hdrs["Session"] = session
        h, b, buf = request(sock, cseq, "SETUP", url, hdrs, buf=buf); cseq += 1
        status = h.split(b"\r\n", 1)[0].decode("latin1", "replace")
        if "200" in status:
            s2 = get_session(h)
            if s2:
                session = s2
            setup_ok.append((ch, mtype, ctrl, t["m"]))
        else:
            out(f"[!] SETUP failed for {mtype} ({ctrl}): {status}")
    if not setup_ok:
        out("[!] no tracks set up, aborting")
        sys.exit(2)
    hdrs = {"Session": session, "Range": "npt=0.000-"}
    if session and "Timeout" in session:
        pass
    h, b, buf = request(sock, cseq, "PLAY", base, hdrs, buf=buf); cseq += 1
    # читання interleaved RTP
    counts = {0: 0, 1: 0}
    bytes_ = {0: 0, 1: 0}
    first_pkts = {}
    seqs = {}
    pts = {}
    payload_types = {}
    end = time.time() + secs
    last_data = time.time()
    while time.time() < end:
        r, _, _ = select.select([sock], [], [], 0.25)
        if not r:
            continue
        try:
            chunk = sock.recv(65536)
        except socket.timeout:
            continue
        if not chunk:
            out("[!] server closed connection during PLAY")
            break
        buf += chunk
        last_data = time.time()
        # розбір interleaved-кадрів $ ch len(2) payload
        while len(buf) >= 4 and buf[0:1] == b"$":
            ch = buf[1]; ln = struct.unpack(">H", buf[2:4])[0]
            if len(buf) < 4 + ln:
                break
            pkt = buf[4:4+ln]
            buf = buf[4+ln:]
            if len(pkt) >= 12:
                b0, b1, seq, ts = struct.unpack(">BBHI", pkt[:8])
                pt = b1 & 0x7f
                marker = b0 >> 7
                payload_types.setdefault(ch, set()).add(pt)
                counts[ch] = counts.get(ch, 0) + 1
                bytes_[ch] = bytes_.get(ch, 0) + len(pkt)
                if ch not in first_pkts:
                    first_pkts[ch] = (len(pkt), pt, marker, seq, ts, pkt[:24].hex())
                if ch in seqs:
                    prev = seqs[ch]
                    if (seq - prev) & 0xffff not in (1,):
                        # просто фіксуємо стрибки послідовності
                        pass
                seqs[ch] = seq
                pts.setdefault(ch, []).append(ts)
        # якщо в буфері RTSP-відповідь (не $) — вичитати її
        if buf and buf[0:1] != b"$":
            idx = buf.find(b"$")
            if idx == -1:
                idx = len(buf)
            head, _, rest = buf[:idx].partition(b"\r\n\r\n")
            if rest or b"\r\n\r\n" in buf[:idx]:
                out("[rtsp msg during play]\n" + head.decode("latin1", "replace"))
                buf = rest
            else:
                # неповна відповідь — лишаємо
                break
    out("\n=== statistics ===")
    out("session:", session or "<none>")
    for ch in sorted(counts):
        out(f"channel {ch}: packets={counts[ch]} bytes={bytes_.get(ch,0)} pts={payload_types.get(ch)} seq_last={seqs.get(ch)}")
    for ch, fp in sorted(first_pkts.items()):
        out(f"channel {ch} first pkt: len={fp[0]} pt={fp[1]} marker={fp[2]} seq={fp[3]} ts={fp[4]} head={fp[5]}")
    for ch in sorted(pts):
        if pts[ch]:
            out(f"channel {ch} timestamp: first={pts[ch][0]} last={pts[ch][-1]} unique={len(set(pts[ch]))}")
    try:
        h, b, buf = request(sock, cseq, "TEARDOWN", base, {"Session": session} if session else None, buf=buf)
    except Exception as e:
        out("teardown error:", type(e).__name__, e)
finally:
    sock.close()

ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
lp = pathlib.Path(__file__).resolve().parent.parent / "logs" / f"rtsp_probe_{ts}.log"
lp.write_text("\n".join(log) + "\n", encoding="utf-8")
print(f"\n[saved {lp}]")

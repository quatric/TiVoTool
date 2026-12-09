#!/usr/bin/env python3
"""Plays the TiVo side of an HME session against `tivo hmo` and checks the app's commands (layout per the HME SDK as implemented in hmeforpython)."""
import socket, struct, sys
port = int(sys.argv[1])
s = socket.create_connection(("127.0.0.1", port), 5)
s.sendall(b"GET /hme/player HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n\r\n" % port)
buf = b""
def need(n):
    global buf
    while len(buf) < n:
        d = s.recv(65536)
        if not d: raise SystemExit("closed")
        buf += d
    r, buf = buf[:n], buf[n:]
    return r
while b"\r\n\r\n" not in buf:
    buf += s.recv(1)
head, _, buf = buf.partition(b"\r\n\r\n")
assert b"application/x-hme" in head, head
assert need(8) == b"SBTV\0\0\0\x31"
s.sendall(b"SBTV\0\0\0\x31")
def vint(b, o):
    v = sh = 0
    while True:
        c = b[o]; o += 1
        if c & 0x80: break
        v += c << sh; sh += 7
    v += (c & 0x3f) << sh
    return (-v if c & 0x40 else v), o
def vuint(b, o):
    v = sh = 0
    while True:
        c = b[o]; o += 1
        if c & 0x80: break
        v += c << sh; sh += 7
    return v + ((c & 0x7f) << sh), o
def cmd():
    d = b""
    while True:
        n = struct.unpack("!H", need(2))[0]
        if not n: return d
        d += need(n)
def pv(v):
    r = b""; neg = v < 0; v = abs(v)
    while v > 0x3f: r += bytes([v & 0x7f]); v >>= 7
    if neg: v |= 0x40
    return r + bytes([v | 0x80])
def event(*vals):
    d = b"".join(pv(v) for v in vals)
    s.sendall(struct.pack("!H", len(d)) + d + b"\0\0")
d = cmd(); c, o = vint(d, 0); i, o = vint(d, o); assert (c, i) == (6, 2), (c, i)         # root view visible
d = cmd(); c, o = vint(d, 0); i, o = vint(d, o); assert (c, i) == (26, 2048), (c, i)     # add stream
n, o = vuint(d, o); url = d[o:o+n].decode(); assert "/files/" in url, url; first = url
d = cmd(); c, o = vint(d, 0); i, o = vint(d, o); assert c == 8 and i == 2, (c, i)         # set resource on root view
event(4, 2048, 1, 8, 0)                                                                    # key press: pause
d = cmd(); c, o = vint(d, 0); i, o = vint(d, o); assert (c, i) == (42, 2048), (c, i)
assert struct.unpack("!f", d[o:o+4])[0] == 0.0
event(4, 2048, 1, 13, 0)                                                                   # advance: next video
d = cmd(); c, o = vint(d, 0); i, o = vint(d, o); assert (c, i) == (46, 2048), (c, i)      # old stream removed
d = cmd(); c, o = vint(d, 0); i, o = vint(d, o); assert (c, i) == (26, 2049), (c, i)
n, o = vuint(d, o); assert d[o:o+n].decode() != first
print("hme ok")

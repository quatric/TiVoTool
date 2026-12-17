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
        if not d:
            raise SystemExit("closed")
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
        c = b[o]
        o += 1
        if c & 0x80:
            break
        v += c << sh
        sh += 7
    v += (c & 0x3F) << sh
    return (-v if c & 0x40 else v), o


def vuint(b, o):
    v = sh = 0
    while True:
        c = b[o]
        o += 1
        if c & 0x80:
            break
        v += c << sh
        sh += 7
    return v + ((c & 0x7F) << sh), o


def cmd():
    d = b""
    while True:
        n = struct.unpack("!H", need(2))[0]
        if not n:
            return d
        d += need(n)


def pv(v):
    r = b""
    neg = v < 0
    v = abs(v)
    while v > 0x3F:
        r += bytes([v & 0x7F])
        v >>= 7
    if neg:
        v |= 0x40
    return r + bytes([v | 0x80])


def event(*vals):
    d = b"".join(pv(v) for v in vals)
    s.sendall(struct.pack("!H", len(d)) + d + b"\0\0")


def until(want, ident=None):
    while True:
        d = cmd()
        c, o = vint(d, 0)
        i, o = vint(d, o)
        if c == want and (ident is None or i == ident):
            return d, o, i


event(4, 2, 1, 3, 0)  # down: select a.mpg (folders list first)
event(4, 2, 1, 6, 0)  # select: play it
d, o, sid = until(26)
n, o = vuint(d, o)
first = d[o : o + n].decode()
assert first.endswith("/files/a.mpg"), first
event(4, sid, 1, 8, 0)  # pause
d, o, i = until(41, sid)
v, o = vint(d, o)
assert v == 20000, v  # resumed where the last session stopped
d, o, i = until(23)
n, o2 = 0, 0
assert b"Hello subtitle" in d, d  # subtitle cue from a.srt drawn
event(4, sid, 1, 8, 0)  # pause
d, o, i = until(42, sid)
assert struct.unpack("!f", d[o : o + 4])[0] == 0.0
event(4, sid, 1, 13, 0)  # advance: next video
until(46, sid)
d, o, sid2 = until(26)
assert sid2 == sid + 1
event(4, sid2, 1, 28, 0)  # clear: back to the menu
until(46, sid2)
print("hme ok")

#!/usr/bin/env python3
"""Stand-ins for a TiVo used by tests/net.sh: network remote (TCP), Now Playing + download (HTTP), MindRPC via a fake openssl."""

import socketserver, http.server, threading, sys, os, time, hashlib, re

LOG = sys.argv[1]


class Remote(socketserver.StreamRequestHandler):
    def handle(self):
        self.wfile.write(b"CH_STATUS 0101 LOCAL\r")
        while True:
            l = (
                self.rfile.readline(
                    200,
                )
                if False
                else self.request.recv(200)
            )
            if not l:
                break
            for cmd in l.split(b"\r"):
                if cmd:
                    open(LOG, "a").write(cmd.decode() + "\n")
                    self.request.sendall(b"CH_STATUS 0101 LOCAL\r" if cmd.startswith(b"SETCH") else b"")


NP = """<?xml version="1.0" encoding="utf-8"?><TiVoContainer><Details><TotalItems>2</TotalItems></Details><ItemStart>%d</ItemStart>
<Item><Details><Title>Dora &amp; Friends</Title><ContentType>video/x-tivo-raw-tts</ContentType><SourceSize>1048576</SourceSize><Duration>1800000</Duration><CaptureDate>0x5F000000</CaptureDate><EpisodeTitle>Ice Cream</EpisodeTitle></Details>
<Links><Content><ContentType>video/x-tivo-raw-tts</ContentType><Url>http://127.0.0.1:%d/download/a.TiVo?id=1</Url></Content></Links></Item>
<Item><Details><Title>Miracle</Title><ContentType>video/x-tivo-raw-tts</ContentType><SourceSize>2048</SourceSize><Duration>7200000</Duration><CaptureDate>0x5F000001</CaptureDate><CopyProtected>Yes</CopyProtected></Details>
<Links><Content><ContentType>video/x-tivo-raw-tts</ContentType><Url>http://127.0.0.1:%d/download/b.TiVo?id=2</Url></Content></Links></Item></TiVoContainer>"""
MAK = os.environ.get("FAKE_MAK", "1234567890")
NONCE = "abc123nonce"
BUSY = {"n": 1}  # the first download request answers 503, as a busy TiVo does


def md5(x):
    return hashlib.md5(x.encode()).hexdigest()


class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_POST(self):
        """stand-in for account.tivodatabase.com: form_key=<TSN> answers <p id="type">TSN: state</p>"""
        n = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(n).decode()
        tsn = body.split("form_key=", 1)[-1].split("&")[0]
        open(LOG, "a").write("TSN " + tsn + "\n")
        out = ('<html><p>Enter a TSN</p><p id="type">%s: Product Lifetime Service &amp; more</p></html>' % tsn).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(out)))
        self.end_headers()
        self.wfile.write(out)

    def authed(self):
        """HTTP digest as the TiVo does it: user tivo, password = Media Access Key, realm TiVo DVR."""
        a = self.headers.get("Authorization", "")
        if a.startswith("Digest "):
            f = dict(re.findall(r'(\w+)="?([^",]*)"?', a[7:]))
            ha1 = md5("tivo:TiVo DVR:" + MAK)
            ha2 = md5("GET:" + f.get("uri", ""))
            want = (
                md5(
                    ha1
                    + ":"
                    + f.get("nonce", "")
                    + ":"
                    + f.get("nc", "")
                    + ":"
                    + f.get("cnonce", "")
                    + ":"
                    + f.get("qop", "")
                    + ":"
                    + ha2
                )
                if f.get("qop")
                else md5(ha1 + ":" + f.get("nonce", "") + ":" + ha2)
            )
            if f.get("username") == "tivo" and f.get("response") == want and f.get("uri") == self.path:
                return True
        self.send_response(401)
        self.send_header("WWW-Authenticate", 'Digest realm="TiVo DVR", nonce="%s", qop="auth", algorithm=MD5' % NONCE)
        self.send_header("Set-Cookie", "sid=fakesession; path=/")
        self.send_header("Content-Length", "0")
        self.end_headers()
        return False

    def do_GET(self):
        port = self.server.server_address[1]
        if not self.authed():
            return
        if "QueryContainer" in self.path:
            body = (NP % (0, port, port)).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path.startswith("/download/"):
            if "sid=fakesession" not in self.headers.get("Cookie", ""):
                open(LOG, "a").write("NOCOOKIE\n")
                self.send_response(403)
                self.end_headers()
                return
            if BUSY["n"]:
                BUSY["n"] = 0
                open(LOG, "a").write("BUSY\n")
                self.send_response(503)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            body = (
                open(os.environ["FAKE_TIVO"], "rb").read()
                if os.environ.get("FAKE_TIVO")
                else b"TiVoFAKE" + os.urandom(1000)
            )
            open(LOG, "a").write("DOWNLOAD " + self.path + "\n")
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.end_headers()


if __name__ == "__main__":
    rs = socketserver.ThreadingTCPServer(("127.0.0.1", int(sys.argv[2])), Remote)
    rs.daemon_threads = True
    hs = http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[3])), H)
    threading.Thread(target=rs.serve_forever, daemon=True).start()
    hs.serve_forever()

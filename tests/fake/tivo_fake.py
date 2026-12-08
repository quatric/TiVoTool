#!/usr/bin/env python3
"""Stand-ins for a TiVo used by tests/net.sh: network remote (TCP), Now Playing + download (HTTP), MindRPC via a fake openssl."""
import socketserver, http.server, threading, sys, os, time

LOG = sys.argv[1]
class Remote(socketserver.StreamRequestHandler):
    def handle(self):
        self.wfile.write(b"CH_STATUS 0101 LOCAL\r")
        while True:
            l = self.rfile.readline(200, ) if False else self.request.recv(200)
            if not l: break
            for cmd in l.split(b"\r"):
                if cmd:
                    open(LOG, "a").write(cmd.decode() + "\n")
                    self.request.sendall(b"CH_STATUS 0101 LOCAL\r" if cmd.startswith(b"SETCH") else b"")
NP = """<?xml version="1.0" encoding="utf-8"?><TiVoContainer><Details><TotalItems>2</TotalItems></Details><ItemStart>%d</ItemStart>
<Item><Details><Title>Dora &amp; Friends</Title><ContentType>video/x-tivo-raw-tts</ContentType><SourceSize>1048576</SourceSize><Duration>1800000</Duration><CaptureDate>0x5F000000</CaptureDate><EpisodeTitle>Ice Cream</EpisodeTitle></Details>
<Links><Content><ContentType>video/x-tivo-raw-tts</ContentType><Url>http://127.0.0.1:%d/download/a.TiVo?id=1</Url></Content></Links></Item>
<Item><Details><Title>Miracle</Title><ContentType>video/x-tivo-raw-tts</ContentType><SourceSize>2048</SourceSize><Duration>7200000</Duration><CaptureDate>0x5F000001</CaptureDate><CopyProtected>Yes</CopyProtected></Details>
<Links><Content><ContentType>video/x-tivo-raw-tts</ContentType><Url>http://127.0.0.1:%d/download/b.TiVo?id=2</Url></Content></Links></Item></TiVoContainer>"""
class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def do_GET(self):
        port = self.server.server_address[1]
        if "QueryContainer" in self.path:
            body = (NP % (0, port, port)).encode()
            self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
        elif self.path.startswith("/download/"):
            body = open(os.environ["FAKE_TIVO"], "rb").read() if os.environ.get("FAKE_TIVO") else b"TiVoFAKE" + os.urandom(1000)
            open(LOG, "a").write("DOWNLOAD " + self.path + "\n")
            self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
        else: self.send_response(404); self.end_headers()
if __name__ == "__main__":
    rs = socketserver.ThreadingTCPServer(("127.0.0.1", int(sys.argv[2])), Remote); rs.daemon_threads = True
    hs = http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[3])), H)
    threading.Thread(target=rs.serve_forever, daemon=True).start()
    hs.serve_forever()

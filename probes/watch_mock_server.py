#!/usr/bin/env python3
"""Mock server for exercising web/watch.html with pre-made fragmented MP4.

Usage:
  python3 watch_mock_server.py PORT video.mp4 audio.mp4 web/watch.html

It implements the handful of /api/watch endpoints the page calls.  The two
.m4s endpoints return the supplied init+fragments files unchanged.
"""
import http.server
import os
import sys
import time
import urllib.parse

PORT = int(sys.argv[1])
VIDEO = open(sys.argv[2], "rb").read()
AUDIO = open(sys.argv[3], "rb").read()
PAGE = open(sys.argv[4], "rb").read()
STATE = {"volume": 80, "muted": False, "pip_enabled": True,
         "native_available": True, "native_pip": False, "native_audio": False,
         "pip_active": False}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def send_bytes(self, code, ctype, data):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def send_slow(self, ctype, data, delay=0.5, tail=2.0):
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        chunk = 65536
        for i in range(0, len(data), chunk):
            self.wfile.write(data[i:i + chunk])
            self.wfile.flush()
            time.sleep(delay)
        time.sleep(tail)

    def do_GET(self):
        if self.path.startswith("/watch"):
            self.send_bytes(200, "text/html; charset=utf-8", PAGE)
        elif self.path.startswith("/api/watch/info"):
            self.send_bytes(200, "application/json", (
                '{"active":true,"state":3,"key":"guild:1:2:3","name":"Test Stream",'
                '"error":"","ready":true,"codec":"avc1.4D401F","width":640,'
                '"height":360,"audio":true}').encode())
        elif self.path.startswith("/api/watch/video.m4s"):
            self.send_slow("video/mp4", VIDEO)
        elif self.path.startswith("/api/watch/audio.m4s"):
            self.send_slow("audio/mp4", AUDIO)
        elif self.path.startswith("/api/overlay"):
            self.send_bytes(200, "application/json", (
                '{"supported":true,"enabled":true,"volume":%d,"muted":%s,'
                '"pip_enabled":%s,"pip_active":%s,"native_available":%s,"native_pip":%s,"native_audio":%s}'
                % (STATE["volume"], "true" if STATE["muted"] else "false",
                   "true" if STATE["pip_enabled"] else "false",
                   "true" if STATE["pip_active"] else "false",
                   "true" if STATE["native_available"] else "false",
                   "true" if STATE["native_pip"] else "false",
                   "true" if STATE["native_audio"] else "false")).encode())
        else:
            self.send_bytes(404, "text/plain", b"not found\n")

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0") or "0")
        body = self.rfile.read(n) if n else b""
        if self.path.startswith("/api/watch/start"):
            self.send_bytes(200, "application/json", b'{"ok":true,"sid":123}')
        elif self.path.startswith("/api/watch/stop"):
            self.send_bytes(200, "application/json", b'{"ok":true}')
        elif self.path.startswith("/api/pip/upload"):
            with open(os.environ.get("PIP_OUT", "/root/mp4test/pip.jpg"), "wb") as f:
                f.write(body)
            with open(os.environ.get("PIP_LOG", "/root/mp4test/pip.log"), "a") as f:
                f.write("%d\n" % len(body))
            self.send_bytes(200, "application/json", b'{"ok":true}')
        elif self.path.startswith("/api/pip/clear"):
            self.send_bytes(200, "application/json", b'{"ok":true}')
        elif self.path.startswith("/api/overlay"):
            q = urllib.parse.urlsplit(self.path).query
            p = urllib.parse.parse_qs(q)
            if "volume" in p:
                STATE["volume"] = max(0, min(100, int(p["volume"][0])))
            if "muted" in p:
                STATE["muted"] = p["muted"][0] not in ("0", "false", "")
            if "native_pip" in p:
                STATE["native_pip"] = p["native_pip"][0] not in ("0", "false", "")
            if "pip_active" in p:
                STATE["pip_active"] = p["pip_active"][0] not in ("0", "false", "")
            if "pip_enabled" in p:
                STATE["pip_enabled"] = p["pip_enabled"][0] not in ("0", "false", "")
            self.send_bytes(200, "application/json", b'{"ok":true}')
        else:
            self.send_bytes(404, "text/plain", b"not found\n")


http.server.ThreadingHTTPServer(("0.0.0.0", PORT), Handler).serve_forever()

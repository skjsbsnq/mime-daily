#!/usr/bin/env python3
"""Loopback-only HTTP/BITS fixture for batch18-bits-contract.c; no on-disk state."""

import argparse
import re
from http.server import BaseHTTPRequestHandler, HTTPServer
from uuid import uuid4

GET_SIZE = 4093
FRAGMENT_MAX = 1024 * 1024
UPLOAD_SIZE = FRAGMENT_MAX + 257
REPLY = b"batch18 BITS reply\0\xff\n"
PROTOCOL = "{7df0354d-249b-430f-820d-3d2a9bef4931}"
MAX_SESSIONS = 16


def pattern(start, length):
    return bytes((((i ^ (i >> 8) ^ (i >> 16)) * 29) + 13) & 0xff
                 for i in range(start, start + length))


GET_BODY = pattern(0, GET_SIZE)


class Session:
    def __init__(self, path):
        self.path = path
        self.received = 0
        self.closed = False


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 10
    sessions = {}

    def log_message(self, *_):
        pass  # Do not log request headers, bodies or arbitrary request paths.

    def respond(self, status, body=b"", **headers):
        self.close_connection = True
        self.send_response(status)
        self.send_header("Connection", "close")
        self.send_header("Content-Length", str(len(body)))
        for key, value in headers.items():
            self.send_header(key, value)
        self.end_headers()
        if self.command != "HEAD" and body:
            self.wfile.write(body)

    def do_GET(self):
        if self.path in ("/get", "/range"):
            if self.path == "/get" or self.command == "HEAD":
                return self.respond(200, GET_BODY, **{"Accept-Ranges": "bytes"})
            field = self.headers.get("Range", "")
            match = re.fullmatch(r"bytes=([0-9]{1,10})-([0-9]{0,10})", field)
            if match:
                first = int(match[1])
                last = min(int(match[2]), GET_SIZE - 1) if match[2] else GET_SIZE - 1
                if first <= last:
                    return self.respond(206, GET_BODY[first:last + 1], **{
                        "Accept-Ranges": "bytes", "Content-Range": f"bytes {first}-{last}/{GET_SIZE}"
                    })
            return self.respond(416, **{"Content-Range": f"bytes */{GET_SIZE}"})
        if self.path.startswith("/reply/"):
            sid = self.path[len("/reply/"):]
            session = self.sessions.get(sid)
            if session and session.closed and session.path == "/upload-reply":
                self.respond(200, REPLY)
                if self.command == "GET":
                    del self.sessions[sid]
                return
        self.respond(404)

    do_HEAD = do_GET

    def packet_length(self):
        fields = self.headers.get_all("Content-Length", [])
        if self.headers.get("Transfer-Encoding") is not None:
            return -1
        if not fields:
            return 0
        if len(fields) != 1 or not re.fullmatch(r"[0-9]{1,7}", fields[0]):
            return -1
        length = int(fields[0])
        return length if length <= FRAGMENT_MAX else -1

    def verify_fragment(self, start, length):
        while length:
            n = min(length, 16384)
            if self.rfile.read(n) != pattern(start, n):
                return False
            length -= n
            start += n
        return True

    def ack(self, sid, **headers):
        self.respond(200, **{"BITS-Packet-Type": "Ack", "BITS-Session-Id": sid, **headers})

    def do_BITS_POST(self):
        if self.path not in ("/upload", "/upload-reply"):
            return self.respond(404)
        length = self.packet_length()
        kind = self.headers.get("BITS-Packet-Type", "")
        if kind == "Create-Session":
            offered = self.headers.get("BITS-Supported-Protocols", "").lower().split(",")
            if length != 0 or PROTOCOL not in [p.strip() for p in offered]:
                return self.respond(400)
            if len(self.sessions) >= MAX_SESSIONS:
                return self.respond(503)
            sid = str(uuid4())
            self.sessions[sid] = Session(self.path)
            return self.ack(sid, **{"BITS-Protocol": PROTOCOL})

        sid = self.headers.get("BITS-Session-Id", "")
        session = self.sessions.get(sid)
        if not session or session.path != self.path:
            return self.respond(404)
        if kind == "Cancel-Session" and length == 0:
            del self.sessions[sid]
            return self.ack(sid)
        if kind == "Fragment" and length > 0 and not session.closed:
            value = self.headers.get("Content-Range", "")
            match = re.fullmatch(r"bytes ([0-9]{1,7})-([0-9]{1,7})/([0-9]{1,7})", value)
            if match:
                first, last, total = map(int, match.groups())
                if (first == session.received and last < total == UPLOAD_SIZE and
                        last - first + 1 == length and self.verify_fragment(first, length)):
                    session.received = last + 1
                    return self.ack(sid, **{"BITS-Received-Content-Range": str(session.received)})
        if kind == "Close-Session" and length == 0 and session.received == UPLOAD_SIZE and not session.closed:
            if self.path == "/upload-reply":
                session.closed = True
                self.ack(sid, **{"BITS-Reply-Url": f"/reply/{sid}"})
                print("BITS_UPLOAD_OK reply", flush=True)
            else:
                del self.sessions[sid]
                self.ack(sid)
                print("BITS_UPLOAD_OK plain", flush=True)
            return
        self.respond(400)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=0, help="loopback port (0 selects a free port)")
    args = parser.parse_args()
    if not 0 <= args.port <= 65535:
        parser.error("port must be in 0..65535")
    # One request at a time, with bounded per-connection I/O and session state.
    with HTTPServer(("127.0.0.1", args.port), Handler) as server:
        print(f"BITS_HTTP_PORT={server.server_port}", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()

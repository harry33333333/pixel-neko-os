#!/usr/bin/env python3
"""Tiny loopback HTTP/1.1 origin used by the curl transport host tests.

It is only a test fixture: runs on 127.0.0.1, serves plain/gzip/deflate/raw
deflate/brotli/chunked/redirect/404/HEAD cases and records request headers so
tests can check that the browser-provided headers reach the server unchanged.
"""
import gzip
import sys
import threading
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

try:
    import brotli  # type: ignore
except ImportError:  # pragma: no cover
    brotli = None

TEXT = ("Neko Browse transport test payload 0123456789 abcdefghijklmnopqrstuvwxyz\n" * 4000).encode()
CHUNKED_BODY = b"chunked-start\n" + (b"0123456789abcdef" * 8192) * 4 + b"\nchunked-end"
BIG_BODY = b"BIG:" + (b"Neko!" * 20000) * 12 + b":END\n"
LAST_HEADERS = {}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):  # keep test output quiet
        pass

    def _record_headers(self):
        LAST_HEADERS.clear()
        for k, v in self.headers.items():
            LAST_HEADERS[k.lower()] = v

    def _send(self, code, body, ctype="text/plain; charset=utf-8", extra=None):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if extra:
            for k, v in extra.items():
                self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):  # noqa: N802
        self._record_headers()
        path = self.path.split("?", 1)[0]
        if path == "/plain":
            self._send(200, b"hello plain\n")
        elif path == "/status404":
            self._send(404, b"not found body\n")
        elif path == "/gzip":
            self._send(200, gzip.compress(TEXT), extra={"Content-Encoding": "gzip"})
        elif path == "/deflate":
            self._send(200, zlib.compress(TEXT), extra={"Content-Encoding": "deflate"})
        elif path == "/rawdeflate":
            c = zlib.compressobj(9, zlib.DEFLATED, -15)
            self._send(200, c.compress(TEXT) + c.flush(), extra={"Content-Encoding": "deflate"})
        elif path == "/br" and brotli is not None:
            self._send(200, brotli.compress(TEXT), extra={"Content-Encoding": "br"})
        elif path == "/br-chunked" and brotli is not None:
            data = brotli.compress(TEXT)
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Encoding", "br")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for i in range(0, len(data), 61):
                piece = data[i:i + 61]
                self.wfile.write(b"%x\r\n" % len(piece) + piece + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        elif path == "/gzip-chunked":
            data = gzip.compress(TEXT)
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Encoding", "gzip")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for i in range(0, len(data), 37):
                piece = data[i:i + 37]
                self.wfile.write(b"%x\r\n" % len(piece) + piece + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        elif path == "/chunked":
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for i in range(0, len(CHUNKED_BODY), 65536):
                piece = CHUNKED_BODY[i:i + 65536]
                self.wfile.write(b"%x\r\n" % len(piece) + piece + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        elif path == "/big":
            self._send(200, BIG_BODY)
        elif path == "/redirect":
            self._send(302, b"redirect body\n", extra={"Location": "/plain"})
        elif path == "/redirect-https":
            self._send(301, b"redirect https\n", extra={"Location": "https://example.com/"})
        elif path == "/echo-headers":
            body = "\n".join(f"{k}: {v}" for k, v in sorted(LAST_HEADERS.items())).encode() + b"\n"
            self._send(200, body)
        else:
            self._send(404, b"unknown\n")

    def do_HEAD(self):  # noqa: N802
        self._record_headers()
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", "12345")
        self.end_headers()


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 18080
    srv = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    srv.daemon_threads = True
    print(f"listening on 127.0.0.1:{port}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()

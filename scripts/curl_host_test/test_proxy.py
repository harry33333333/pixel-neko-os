#!/usr/bin/env python3
"""Loopback HTTP CONNECT proxy (Basic auth) + SOCKS5 (no auth) for host tests.

Usage: test_proxy.py [http_port=18081] [socks_port=18082] [user=neko] [pass=secret]
HTTP proxy requires Proxy-Authorization: Basic user:pass for every request
(CONNECT tunnels included); SOCKS5 accepts no-auth and resolves domain names
on the proxy side (the client asks for socks5h://).
"""
import base64
import select
import socket
import sys
import threading
from urllib.parse import urlsplit


def relay(a, b):
    a.setblocking(False)
    b.setblocking(False)
    while True:
        try:
            r, _, _ = select.select([a, b], [], [], 60)
        except OSError:
            return
        if not r:
            return
        for s in r:
            other = b if s is a else a
            try:
                data = s.recv(65536)
            except OSError:
                data = b""
            if not data:
                return
            try:
                other.sendall(data)
            except OSError:
                return


def read_head(conn):
    data = b""
    while b"\r\n\r\n" not in data:
        try:
            chunk = conn.recv(4096)
        except OSError:
            return None, b""
        if not chunk:
            break
        data += chunk
        if len(data) > 65536:
            break
    head, _, rest = data.partition(b"\r\n\r\n")
    return (head.split(b"\r\n") if head else []), rest


def handle_http(conn, auth):
    try:
        lines, rest = read_head(conn)
        if not lines or not lines[0]:
            return
        parts = lines[0].split(b" ", 2)
        if len(parts) < 2:
            return
        method, target = parts[0], parts[1]
        headers = lines[1:]
        if auth is not None:
            want = b"Basic " + base64.b64encode(auth.encode())
            got = None
            for h in headers:
                if h.lower().startswith(b"proxy-authorization:"):
                    got = h.split(b":", 1)[1].strip()
            if got != want:
                conn.sendall(
                    b"HTTP/1.1 407 Proxy Authentication Required\r\n"
                    b'Proxy-Authenticate: Basic realm="neko"\r\n'
                    b"Content-Length: 0\r\nConnection: close\r\n\r\n"
                )
                return
        if method == b"CONNECT":
            host, _, port = target.decode().rpartition(":")
            upstream = socket.create_connection((host, int(port)), timeout=15)
            conn.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")
            if rest:
                upstream.sendall(rest)
            relay(conn, upstream)
        else:
            u = urlsplit(target.decode())
            host = u.hostname or "127.0.0.1"
            port = u.port or 80
            path = u.path or "/"
            if u.query:
                path += "?" + u.query
            upstream = socket.create_connection((host, port), timeout=15)
            out = method + b" " + path.encode() + b" HTTP/1.1\r\n" + b"\r\n".join(headers) + b"\r\n\r\n"
            upstream.sendall(out + rest)
            relay(conn, upstream)
    except OSError:
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


def http_proxy_server(port, auth):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(64)
    print(f"http proxy on 127.0.0.1:{port} auth={'yes' if auth else 'no'}", flush=True)
    while True:
        conn, _ = srv.accept()
        threading.Thread(target=handle_http, args=(conn, auth), daemon=True).start()


def recv_exact(conn, n):
    data = b""
    while len(data) < n:
        chunk = conn.recv(n - len(data))
        if not chunk:
            raise OSError("eof")
        data += chunk
    return data


def handle_socks(conn):
    try:
        hdr = recv_exact(conn, 2)
        if hdr[0] != 5:
            return
        methods = recv_exact(conn, hdr[1])
        if 0 not in methods:
            conn.sendall(b"\x05\xff")
            return
        conn.sendall(b"\x05\x00")
        req = recv_exact(conn, 4)
        if req[0] != 5 or req[1] != 1:
            conn.sendall(b"\x05\x07\x00\x01\x00\x00\x00\x00\x00\x00")
            return
        atyp = req[3]
        if atyp == 3:
            ln = recv_exact(conn, 1)[0]
            host = recv_exact(conn, ln).decode()
        elif atyp == 1:
            host = socket.inet_ntoa(recv_exact(conn, 4))
        elif atyp == 4:
            host = socket.inet_ntop(socket.AF_INET6, recv_exact(conn, 16))
        else:
            conn.sendall(b"\x05\x08\x00\x01\x00\x00\x00\x00\x00\x00")
            return
        port = int.from_bytes(recv_exact(conn, 2), "big")
        upstream = socket.create_connection((host, port), timeout=15)
        conn.sendall(b"\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00")
        relay(conn, upstream)
    except OSError:
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


def socks_server(port):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(64)
    print(f"socks5 proxy on 127.0.0.1:{port}", flush=True)
    while True:
        conn, _ = srv.accept()
        threading.Thread(target=handle_socks, args=(conn,), daemon=True).start()


def main():
    http_port = int(sys.argv[1]) if len(sys.argv) > 1 else 18081
    socks_port = int(sys.argv[2]) if len(sys.argv) > 2 else 18082
    user = sys.argv[3] if len(sys.argv) > 3 else "neko"
    password = sys.argv[4] if len(sys.argv) > 4 else "secret"
    threading.Thread(target=http_proxy_server, args=(http_port, f"{user}:{password}"), daemon=True).start()
    threading.Thread(target=socks_server, args=(socks_port,), daemon=True).start()
    threading.Event().wait()


if __name__ == "__main__":
    main()

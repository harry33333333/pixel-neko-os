#!/usr/bin/env python3
"""Boot both NICs under QEMU; exercise DHCP, ARP, TCP, HTTP and Ring 3 drawing.

Only isolated SLIRP and a loopback HTTP fixture are used. The publishable ISO
is never changed; this script takes the separately prepared net-smoke ISO.
"""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import subprocess
import sys
import threading
import time


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        if self.path != "/smoke":
            self.send_error(404)
            return
        self.server.request_seen.set()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Transfer-Encoding", "chunked")
        self.send_header("Connection", "close")
        self.end_headers()
        # More than one Ethernet frame, large enough to exercise RX-ring wrap
        # as well as TCP payload checksums and the HTTP chunk parser.
        for chunk in [b"<!doctype html><title>Network smoke</title><h1>Pixel Neko networking</h1>",
                      b"<p>TCP payload</p>" * 3050]:
            self.wfile.write(f"{len(chunk):x}\r\n".encode() + chunk + b"\r\n")
        self.wfile.write(b"0\r\n\r\n")
        self.close_connection = True


def run(iso, nic):
    logfile = Path(f"qemu-network-{nic}-serial.log")
    console = Path(f"qemu-network-{nic}-console.log")
    capture = Path(f"qemu-network-{nic}.pcap")
    logfile.write_bytes(b"")
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        server.request_seen = threading.Event()
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            args = [
                "qemu-system-x86_64", "-machine", "pc,accel=tcg", "-cpu", "max", "-smp", "2",
                "-m", "512M", "-display", "none", "-monitor", "none", "-no-reboot",
                "-boot", "order=d", "-cdrom", str(iso), "-serial", f"file:{logfile}",
                "-netdev", f"user,id=n0,restrict=on,guestfwd=tcp:10.0.2.100:8080-tcp:127.0.0.1:{server.server_port}",
                "-device", f"{nic},netdev=n0",
                "-object", f"filter-dump,id=trace,netdev=n0,file={capture}",
            ]
            with console.open("wb") as stderr, subprocess.Popen(args, stdout=stderr, stderr=stderr) as qemu:
                try:
                    # Neko Browse v3 starts QuickJS/renderer threads and parses
                    # its embedded shims; allow extra headroom under TCG.
                    deadline = time.monotonic() + 180
                    while qemu.poll() is None and time.monotonic() < deadline:
                        serial = logfile.read_bytes()
                        if (b"[BROWSE] HTTP HTML rendered" in serial and
                                b"[NET ] DHCP lease:" in serial and server.request_seen.is_set()):
                            print(f"PASS: {nic}: DHCP lease and Ring 3 HTTP render", flush=True)
                            return
                        if b"KERNEL PANIC" in serial or b"[P3 FATAL]" in serial:
                            break
                        time.sleep(0.2)
                finally:
                    if qemu.poll() is None:
                        qemu.kill()
        finally:
            server.shutdown()
            thread.join()
    if capture.is_file():
        try:
            packets = subprocess.run(['tcpdump', '-nn', '-r', str(capture)], capture_output=True,
                                     text=True, timeout=5, check=False).stdout.splitlines()
            print('Packet capture:')
            print(*packets[:8], '...', *packets[-20:], sep=chr(10))
        except (OSError, subprocess.TimeoutExpired):
            pass
    raise RuntimeError(f"{nic} did not render the fixture\n{console.read_text(errors='replace')}\n"
                       f"{logfile.read_text(errors='replace')[-10000:]}")


if __name__ == "__main__":
    run(Path(sys.argv[1]).resolve(strict=True), sys.argv[2])

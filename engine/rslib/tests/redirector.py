#!/usr/bin/env python3
"""redirector.py --listen 127.0.0.1:PORT --cert CERT.pem --key KEY.pem --to URL [--log FILE]
[--mode MODE]: a TLS server for engine/rslib's redirect and hostile-server tests
(tests/host_correctness.sh, sections 10a and 12). By default (--mode 308) it answers every request
with 308 Permanent Redirect to URL, as a sync server that moves an account answers /sync/meta
(rslib then retries at the Location and reports it as new_endpoint). The test points it at the real
TLS front under another host name (127.0.0.1 instead of localhost), so a client that trusts the
test CA for localhost only must refuse the redirect's host.

Other modes, a hostile server's replies:
  302    302 Found to URL (a client must not follow it: it would take the sync header along)
  bomb   200 with a zstd frame of RLE blocks that expands to 25 MiB, declaring 100 bytes
  big    the same frame, declaring 4294967295 bytes (a client that preallocates what a server
         declares would abort)

It reads each request's body first (Content-Length or chunked), so the client gets the answer and
not a broken connection. Loopback only. The log names the method and path of each request and the
sync header's client string, never anything else of a header (the sync header holds the host key).
"""
import argparse
import http.server
import json
import ssl
import sys

BODY_MAX = 1 << 20


def zstd_rle_bomb(blocks=200):
    """A zstd frame of RLE blocks of 128 KiB each (25 MiB for 200): a window of 128 KiB, no
    content size, no checksum (RFC 8878 3.1.1)."""
    out = bytearray(b"\x28\xb5\x2f\xfd\x00\x38")
    for i in range(blocks):
        last = 1 if i == blocks - 1 else 0
        out += ((131072 << 3) | (1 << 1) | last).to_bytes(3, "little") + b"A"
    return bytes(out)


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    target = ""
    log_path = None
    mode = "308"

    def log_message(self, fmt, *args):  # no request lines on stderr (they would name nothing secret, but stay quiet)
        pass

    def note(self, line):
        if self.log_path:
            with open(self.log_path, "a") as f:
                f.write(line + "\n")

    def read_body(self):
        if "chunked" in self.headers.get("Transfer-Encoding", "").lower():
            total = 0
            while True:
                line = self.rfile.readline(1024)
                size = int(line.split(b";")[0].strip() or b"0", 16)
                if size == 0:
                    while self.rfile.readline(1024) not in (b"\r\n", b"\n", b""):
                        pass
                    return
                total += size
                if total > BODY_MAX:
                    raise ValueError("body too large")
                self.rfile.read(size)
                self.rfile.readline(1024)
        n = int(self.headers.get("Content-Length") or 0)
        if n > BODY_MAX:
            raise ValueError("body too large")
        if n:
            self.rfile.read(n)

    def answer(self):
        try:
            self.read_body()
        except (ValueError, OSError):
            self.close_connection = True
            return
        # the client string of the sync header (its "c"), never the rest: "k" is the host key
        try:
            client = json.loads(self.headers.get("anki-sync") or "{}").get("c", "")
        except ValueError:
            client = "?"
        self.note(f"{self.mode} {self.command} {self.path.split('?')[0]} client={client}")
        if self.mode in ("bomb", "big"):
            body = zstd_rle_bomb()
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("anki-original-size", "100" if self.mode == "bomb" else "4294967295")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            self.close_connection = True
            return
        self.send_response(302 if self.mode == "302" else 308)
        self.send_header("Location", self.target)
        self.send_header("Content-Length", "0")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True

    do_POST = answer
    do_GET = answer


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--listen", required=True)
    ap.add_argument("--cert", required=True)
    ap.add_argument("--key", required=True)
    ap.add_argument("--to", required=True)
    ap.add_argument("--log")
    ap.add_argument("--mode", default="308", choices=["308", "302", "bomb", "big"])
    a = ap.parse_args(argv)
    host, port = a.listen.rsplit(":", 1)
    if host not in ("127.0.0.1", "localhost", "::1"):
        sys.exit("redirector: loopback only")
    Handler.target = a.to
    Handler.log_path = a.log
    Handler.mode = a.mode
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(a.cert, a.key)
    srv = http.server.ThreadingHTTPServer((host, int(port)), Handler)
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    print(f"redirector: {a.listen} -> {a.to}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main(sys.argv[1:])

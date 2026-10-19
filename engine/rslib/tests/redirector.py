#!/usr/bin/env python3
"""redirector.py --listen 127.0.0.1:PORT --cert CERT.pem --key KEY.pem --to URL [--log FILE]: a TLS
server for engine/rslib's redirect test (tests/host_correctness.sh, section 10a). It answers every
request with 308 Permanent Redirect to URL, as a sync server that moves an account answers
/sync/meta (rslib then retries at the Location and reports it as new_endpoint). The test points it
at the real TLS front under another host name (127.0.0.1 instead of localhost), so a client that
trusts the test CA for localhost only must refuse the redirect's host.

It reads each request's body first (Content-Length or chunked), so the client gets the answer and
not a broken connection. Loopback only. The log names the method and path of each request, never a
header (the sync header holds the host key).
"""
import argparse
import http.server
import ssl
import sys

BODY_MAX = 1 << 20


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    target = ""
    log_path = None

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
        self.note(f"308 {self.command} {self.path.split('?')[0]}")
        self.send_response(308)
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
    a = ap.parse_args(argv)
    host, port = a.listen.rsplit(":", 1)
    if host not in ("127.0.0.1", "localhost", "::1"):
        sys.exit("redirector: loopback only")
    Handler.target = a.to
    Handler.log_path = a.log
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(a.cert, a.key)
    srv = http.server.ThreadingHTTPServer((host, int(port)), Handler)
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    print(f"redirector: {a.listen} -> {a.to}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main(sys.argv[1:])

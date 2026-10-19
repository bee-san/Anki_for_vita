#!/usr/bin/env python3
"""A TLS front for the local sync server, for the client's TLS and interrupted-sync tests:

    tlsproxy.py --listen 127.0.0.1:PORT --backend 127.0.0.1:PORT --cert CERT.pem --key KEY.pem
                [--drop-after-requests N] [--drop-after-bytes N] [--log FILE] [--tls12-only]

Accepts TLS 1.2 and 1.3 with the given certificate and forwards each connection to the plain-HTTP
backend. It reads the client's requests as HTTP/1.1 (headers, then a Content-Length or chunked
body), so it can count them across all connections:

  --drop-after-requests N  once N requests have been forwarded, the next request that arrives is not
                           forwarded: its connection and the backend's are closed. Once only; after
                           that every request passes, so a retry can complete.
  --drop-after-bytes N     once N bytes of responses (all connections together) have been forwarded,
                           the connection that carries the next byte is closed, mid-response. Once only.
  --log FILE               one line per request: its number, method and path. Never a header or a
                           body: the sync header holds the host key.

make_test_certs.sh makes a test CA and certificates (good, wrong host, expired, self-signed) so a
client can be checked to refuse every bad one. Listens on loopback only.
"""
import argparse
import asyncio
import ssl
import sys

HEADER_MAX = 64 * 1024


class Chaos:
    def __init__(self, after_requests, after_bytes, log):
        self.after_requests = after_requests
        self.after_bytes = after_bytes
        self.requests = 0
        self.response_bytes = 0
        self.dropped_request = False
        self.dropped_bytes = False
        self.log = log

    def request_starts(self):
        """True: forward the request that starts now; False: drop its connection (once)."""
        if self.after_requests is not None and not self.dropped_request and self.requests >= self.after_requests:
            self.dropped_request = True
            self.note(f"drop before request {self.requests + 1}")
            return False
        self.requests += 1
        self.note(f"request {self.requests}")
        return True

    def response_room(self, n):
        """How many of the next n response bytes may pass before the drop (n when no drop is due)."""
        if self.after_bytes is None or self.dropped_bytes:
            return n
        room = self.after_bytes - self.response_bytes
        if room >= n:
            return n
        self.dropped_bytes = True
        self.note(f"drop after {self.after_bytes} response bytes")
        return max(room, 0)

    def note(self, line):
        if self.log:
            with open(self.log, "a") as f:
                f.write(line + "\n")


class RequestParser:
    """Finds where each HTTP/1.1 request starts in the client's byte stream, without changing it:
    headers to the blank line, then a Content-Length body or a chunked one (chunks, trailers)."""

    HEAD, BODY, CHUNK_SIZE, CHUNK_DATA, TRAILER = range(5)

    def __init__(self):
        self.state = self.HEAD
        self.buf = bytearray()   # the header block, a chunk-size line or a trailer line so far
        self.remaining = 0       # body or chunk bytes still to pass
        self.heads = []          # (method, path) of each header block completed

    def feed(self, data):
        """The offsets in data where a request's first byte is."""
        starts = []
        i, n = 0, len(data)
        while i < n:
            if self.state == self.HEAD:
                if not self.buf:
                    starts.append(i)
                old = len(self.buf)
                self.buf += data[i:]
                k = self.buf.find(b"\r\n\r\n", max(0, old - 3))
                if k < 0:
                    if len(self.buf) > HEADER_MAX:
                        raise ValueError("headers too long")
                    return starts
                head = bytes(self.buf[:k + 4])
                i += k + 4 - old  # the bytes of data[i:] that complete the header block
                self.buf = bytearray()
                self.start_body(head)
            elif self.state in (self.BODY, self.CHUNK_DATA):
                step = min(self.remaining, n - i)
                self.remaining -= step
                i += step
                if self.remaining == 0:
                    self.state = self.HEAD if self.state == self.BODY else self.CHUNK_SIZE
            else:  # a line: a chunk's size, or a trailer
                j = data.find(b"\n", i)
                if j < 0:
                    self.buf += data[i:]
                    if len(self.buf) > HEADER_MAX:
                        raise ValueError("line too long")
                    return starts
                self.buf += data[i:j + 1]
                i = j + 1
                line = bytes(self.buf).rstrip(b"\r\n")
                self.buf = bytearray()
                if self.state == self.CHUNK_SIZE:
                    size = int(line.split(b";")[0].strip() or b"0", 16)
                    if size:
                        self.state, self.remaining = self.CHUNK_DATA, size + 2
                    else:
                        self.state = self.TRAILER
                elif not line:  # the blank line after the trailers: the request is complete
                    self.state = self.HEAD
        return starts

    def start_body(self, head):
        lines = head.decode("latin-1").split("\r\n")
        method, path = (lines[0].split(" ") + ["", ""])[:2]
        self.heads.append((method, path.split("?")[0]))
        fields = {}
        for line in lines[1:]:
            if ":" in line:
                key, value = line.split(":", 1)
                fields[key.strip().lower()] = value.strip()
        if "chunked" in fields.get("transfer-encoding", "").lower():
            self.state = self.CHUNK_SIZE
        else:
            self.remaining = int(fields.get("content-length", "0") or "0")
            self.state = self.BODY if self.remaining else self.HEAD


async def client_to_server(reader, writer, chaos, close_both):
    """The client's bytes to the backend as they come (one write per read, as a plain pipe), with
    each request counted at its first byte, so a drop falls exactly between two requests."""
    parser = RequestParser()
    try:
        while True:
            data = await reader.read(65536)
            if not data:
                break
            cut = None
            for off in parser.feed(data):
                if not chaos.request_starts():
                    cut = off
                    break
            for method, path in parser.heads:
                chaos.note(f"{method} {path}")
            parser.heads.clear()
            if cut is not None:
                if cut:
                    writer.write(data[:cut])
                    await writer.drain()
                close_both()
                return
            writer.write(data)
            await writer.drain()
    except (ConnectionError, ssl.SSLError, ValueError):
        pass
    finally:
        # the client is done sending: half-close the backend's side, as a pipe would, so a
        # response still on its way reaches the client
        try:
            if writer.can_write_eof():
                writer.write_eof()
            else:
                writer.close()
        except Exception:
            pass


async def server_to_client(reader, writer, chaos, close_both):
    try:
        while True:
            data = await reader.read(65536)
            if not data:
                break
            room = chaos.response_room(len(data))
            if room < len(data):
                if room:
                    writer.write(data[:room])
                    await writer.drain()
                close_both()
                return
            chaos.response_bytes += len(data)
            writer.write(data)
            await writer.drain()
    except (ConnectionError, ssl.SSLError):
        pass
    finally:
        try:
            writer.close()  # the client's side
        except Exception:
            pass


async def handle(client_r, client_w, backend, chaos):
    host, port = backend
    try:
        server_r, server_w = await asyncio.open_connection(host, port)
    except OSError:
        client_w.close()
        return

    def close_both():
        for w in (client_w, server_w):
            try:
                w.close()
            except Exception:
                pass

    await asyncio.gather(client_to_server(client_r, server_w, chaos, close_both),
                         server_to_client(server_r, client_w, chaos, close_both))


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--listen", required=True)
    ap.add_argument("--backend", required=True)
    ap.add_argument("--cert", required=True)
    ap.add_argument("--key", required=True)
    ap.add_argument("--tls12-only", action="store_true")
    ap.add_argument("--drop-after-requests", type=int)
    ap.add_argument("--drop-after-bytes", type=int)
    ap.add_argument("--log")
    a = ap.parse_args(argv)
    lhost, lport = a.listen.rsplit(":", 1)
    if lhost not in ("127.0.0.1", "localhost", "::1"):
        sys.exit("tlsproxy: loopback only")
    bhost, bport = a.backend.rsplit(":", 1)
    if bhost not in ("127.0.0.1", "localhost", "::1"):
        sys.exit("tlsproxy: the backend must be on loopback")
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    if a.tls12_only:
        ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(a.cert, a.key)
    chaos = Chaos(a.drop_after_requests, a.drop_after_bytes, a.log)

    async def run():
        srv = await asyncio.start_server(lambda r, w: handle(r, w, (bhost, int(bport)), chaos), lhost, int(lport),
                                         ssl=ctx)
        print(f"tlsproxy: {a.listen} -> {a.backend}", flush=True)
        async with srv:
            await srv.serve_forever()

    asyncio.run(run())


if __name__ == "__main__":
    main(sys.argv[1:])

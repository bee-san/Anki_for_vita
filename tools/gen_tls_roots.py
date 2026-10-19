#!/usr/bin/env python3
"""The Anki sync client's compiled-in TLS roots (src/core/tls_roots.c) from a pinned Mozilla bundle.

    gen_tls_roots.py --pem CACERT.PEM [-o src/core/tls_roots.c]
    gen_tls_roots.py --pem CACERT.PEM --check      # exit 1 if src/core/tls_roots.c differs

CACERT.PEM is certifi 2026.7.22's cacert.pem (tools/requirements-anki.txt pins that certifi; its
wheel's cacert.pem has the SHA-256 below, checked here): Mozilla's CA set as certifi ships it.
Each certificate becomes a BearSSL trust anchor (br_x509_trust_anchor: the subject's DER name,
flagged a CA, and its RSA or EC public key), as BearSSL's `brssl ta` writes them; a certificate
with another key type is reported and left out. To update the roots, pin a newer certifi in
tools/requirements-anki.txt, put its cacert.pem's SHA-256 here and run this again. A self-hosted
server's own CA needs no rebuild: the app reads extra roots from a PEM file at run time
(src/core/tls.h afv_tls_parse_pem_roots, docs/anki-sync.md).
"""
import argparse
import base64
import hashlib
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "src" / "core" / "tls_roots.c"
CERTIFI_VERSION = "2026.7.22"
PEM_SHA256 = "9cc2a774b5198dcff14d9be1e66091f538975d867ce029a96bce15a55dfd730f"

RSA = "1.2.840.113549.1.1.1"
EC = "1.2.840.10045.2.1"
CURVES = {  # BearSSL's BR_EC_* curve IDs (RFC 4492)
    "1.2.840.10045.3.1.7": ("BR_EC_secp256r1", 23),
    "1.3.132.0.34": ("BR_EC_secp384r1", 24),
    "1.3.132.0.35": ("BR_EC_secp521r1", 25),
}


def der(data, at):
    """(tag, header length, content length) of the DER element at data[at]."""
    tag = data[at]
    n = data[at + 1]
    if n < 0x80:
        return tag, 2, n
    k = n & 0x7F
    if not 1 <= k <= 4:
        raise ValueError("bad DER length")
    return tag, 2 + k, int.from_bytes(data[at + 2:at + 2 + k], "big")


def children(data, at):
    """The elements inside the constructed element at data[at]: [(start, tag, hlen, clen)]."""
    tag, h, n = der(data, at)
    out, p, end = [], at + h, at + h + n
    while p < end:
        t, hh, nn = der(data, p)
        out.append((p, t, hh, nn))
        p += hh + nn
    if p != end:
        raise ValueError("DER element overruns its parent")
    return out


def oid(content):
    first = content[0]
    parts = [first // 40, first % 40]
    v = 0
    for b in content[1:]:
        v = v << 7 | (b & 0x7F)
        if not b & 0x80:
            parts.append(v)
            v = 0
    return ".".join(map(str, parts))


def integer(data, start, h, n):
    v = data[start + h:start + h + n]
    while len(v) > 1 and v[0] == 0:
        v = v[1:]
    return v


def anchor(cert):
    """(subject DER, ('rsa', n, e) | ('ec', curve, point)) of one DER certificate."""
    tbs = children(cert, 0)[0][0]
    fields = children(cert, tbs)
    if fields[0][1] == 0xA0:  # [0] version
        fields = fields[1:]
    # serial, signature, issuer, validity, subject, subjectPublicKeyInfo
    s, _, sh, sn = fields[4]
    subject = cert[s:s + sh + sn]
    spki = fields[5][0]
    alg, key = children(cert, spki)
    alg_parts = children(cert, alg[0])
    alg_oid = oid(cert[alg_parts[0][0] + alg_parts[0][2]:alg_parts[0][0] + alg_parts[0][2] + alg_parts[0][3]])
    ks, kt, kh, kn = key
    if kt != 0x03 or cert[ks + kh] != 0:
        raise ValueError("bad subjectPublicKey")
    bits = cert[ks + kh + 1:ks + kh + kn]
    if alg_oid == RSA:
        seq = children(bits, 0)
        return subject, ("rsa", integer(bits, seq[0][0], seq[0][2], seq[0][3]),
                         integer(bits, seq[1][0], seq[1][2], seq[1][3]))
    if alg_oid == EC:
        p = alg_parts[1]
        curve = oid(cert[p[0] + p[2]:p[0] + p[2] + p[3]])
        if curve not in CURVES:
            raise ValueError(f"EC curve {curve}")
        return subject, ("ec", CURVES[curve][0], bits)
    raise ValueError(f"key algorithm {alg_oid}")


def c_bytes(name, data):
    lines = [f"static const unsigned char {name}[] = {{"]
    for i in range(0, len(data), 12):
        lines.append("\t" + ", ".join(f"0x{b:02X}" for b in data[i:i + 12]) + ("," if i + 12 < len(data) else ""))
    lines.append("};")
    return "\n".join(lines)


def generate(pem_text):
    blocks = re.findall(r"(?:# Label: \"([^\"]*)\"\n(?:#[^\n]*\n)*)?-----BEGIN CERTIFICATE-----\n(.*?)-----END CERTIFICATE-----",
                        pem_text, re.S)
    parts, entries, skipped = [], [], []
    for label, body in blocks:
        cert = base64.b64decode("".join(body.split()))
        try:
            subject, key = anchor(cert)
        except (ValueError, IndexError) as e:
            skipped.append(f"{label or '?'}: {e}")
            continue
        i = len(entries)
        parts.append(f"/* {label} */")
        parts.append(c_bytes(f"TA{i}_DN", subject))
        if key[0] == "rsa":
            parts.append(c_bytes(f"TA{i}_RSA_N", key[1]))
            parts.append(c_bytes(f"TA{i}_RSA_E", key[2]))
            entries.append(f"\t{{\n\t\t{{ (unsigned char *)TA{i}_DN, sizeof TA{i}_DN }},\n\t\tBR_X509_TA_CA,\n"
                           f"\t\t{{\n\t\t\tBR_KEYTYPE_RSA,\n\t\t\t{{ .rsa = {{\n\t\t\t\t(unsigned char *)TA{i}_RSA_N, "
                           f"sizeof TA{i}_RSA_N,\n\t\t\t\t(unsigned char *)TA{i}_RSA_E, sizeof TA{i}_RSA_E,\n"
                           f"\t\t\t}} }}\n\t\t}}\n\t}}")
        else:
            parts.append(c_bytes(f"TA{i}_EC_Q", key[2]))
            entries.append(f"\t{{\n\t\t{{ (unsigned char *)TA{i}_DN, sizeof TA{i}_DN }},\n\t\tBR_X509_TA_CA,\n"
                           f"\t\t{{\n\t\t\tBR_KEYTYPE_EC,\n\t\t\t{{ .ec = {{\n\t\t\t\t{key[1]},\n"
                           f"\t\t\t\t(unsigned char *)TA{i}_EC_Q, sizeof TA{i}_EC_Q,\n\t\t\t}} }}\n\t\t}}\n\t}}")
    head = (f"/* Generated by tools/gen_tls_roots.py from certifi {CERTIFI_VERSION}'s cacert.pem\n"
            f" * (SHA-256 {PEM_SHA256}): {len(entries)} trust anchors.\n"
            " * Do not edit: change the generator or its pinned bundle. */\n"
            "#include \"tls_roots.h\"\n")
    body = "\n\n".join(parts)
    table = ("const br_x509_trust_anchor afv_tls_roots[] = {\n" + ",\n".join(entries) + "\n};\n"
             f"const size_t afv_tls_roots_num = {len(entries)};\n")
    return head + "\n" + body + "\n\n" + table, len(entries), skipped


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--pem", required=True, help="certifi's cacert.pem")
    ap.add_argument("-o", "--output", default=str(OUT))
    ap.add_argument("--check", action="store_true", help="fail if the output differs from what it would be")
    a = ap.parse_args(argv)
    raw = Path(a.pem).read_bytes()
    digest = hashlib.sha256(raw).hexdigest()
    if digest != PEM_SHA256:
        print(f"gen_tls_roots: {a.pem}: SHA-256 {digest}, not certifi {CERTIFI_VERSION}'s {PEM_SHA256}",
              file=sys.stderr)
        return 2
    text, n, skipped = generate(raw.decode("ascii"))
    for s in skipped:
        print(f"gen_tls_roots: left out {s}", file=sys.stderr)
    out = Path(a.output)
    if a.check:
        if not out.exists() or out.read_text() != text:
            print(f"gen_tls_roots: {out} is not certifi {CERTIFI_VERSION}'s roots: run tools/gen_tls_roots.py",
                  file=sys.stderr)
            return 1
        print(f"gen_tls_roots: {out}: {n} roots, up to date")
        return 0
    out.write_text(text)
    print(f"gen_tls_roots: wrote {out}: {n} roots ({len(skipped)} left out)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

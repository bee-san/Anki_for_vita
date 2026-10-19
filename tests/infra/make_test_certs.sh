#!/usr/bin/env bash
# make_test_certs.sh OUTDIR: a throwaway test CA and server certificates for the sync client's
# TLS tests (never used outside the host tests):
#   ca.pem / ca.key          the test CA (the client is given ca.pem as an extra root)
#   good.pem / good.key      CN=localhost, SAN DNS:localhost, IP:127.0.0.1, valid now, from ca
#   wronghost.pem / .key     SAN DNS:wrong.invalid only, from ca           -> must be refused
#   expired.pem / .key       valid 2020-01-01..2020-12-31, from ca         -> must be refused
#   selfsigned.pem / .key    SAN localhost, self-signed, not from ca       -> must be refused
#   otherca.pem              a second CA, which signed nothing the server uses
set -euo pipefail
out=${1:?OUTDIR}
mkdir -p "$out"; cd "$out"
o=openssl
$o ecparam -name prime256v1 -genkey -noout -out ca.key 2>/dev/null
$o req -x509 -new -key ca.key -sha256 -days 30 -subj "/CN=anki-sync test CA" \
  -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" -out ca.pem
$o ecparam -name prime256v1 -genkey -noout -out otherca.key 2>/dev/null
$o req -x509 -new -key otherca.key -sha256 -days 30 -subj "/CN=anki-sync other CA" \
  -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" -out otherca.pem
leaf() { # name san [startdate enddate]
  $o ecparam -name prime256v1 -genkey -noout -out "$1.key" 2>/dev/null
  $o req -new -key "$1.key" -subj "/CN=$1" -out "$1.csr"
  printf 'basicConstraints=CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=%s\n' "$2" > "$1.ext"
  if [ $# -ge 4 ]; then
    # an explicit validity (openssl x509 -not_before/-not_after: OpenSSL 3.4+; else ca's -startdate)
    if $o x509 -help 2>&1 | grep -q -- -not_before; then
      $o x509 -req -in "$1.csr" -CA ca.pem -CAkey ca.key -CAcreateserial -not_before "$3" -not_after "$4" \
        -extfile "$1.ext" -sha256 -out "$1.pem" 2>/dev/null
    else
      mkdir -p cadb; : > cadb/index.txt; echo 01 > cadb/serial
      printf '[ca]\ndefault_ca=d\n[d]\ndir=cadb\ndatabase=cadb/index.txt\nserial=cadb/serial\nnew_certs_dir=cadb\npolicy=p\ndefault_md=sha256\nunique_subject=no\n[p]\ncommonName=supplied\n' > ca.cnf
      $o ca -batch -config ca.cnf -cert ca.pem -keyfile ca.key -in "$1.csr" -startdate "$3" -enddate "$4" \
        -extfile "$1.ext" -out "$1.pem" -notext 2>/dev/null
    fi
  else
    $o x509 -req -in "$1.csr" -CA ca.pem -CAkey ca.key -CAcreateserial -days 30 -extfile "$1.ext" -sha256 -out "$1.pem" 2>/dev/null
  fi
  rm -f "$1.csr" "$1.ext"
}
leaf good "DNS:localhost,IP:127.0.0.1"
leaf wronghost "DNS:wrong.invalid"
leaf expired "DNS:localhost,IP:127.0.0.1" 20200101000000Z 20201231000000Z
$o ecparam -name prime256v1 -genkey -noout -out selfsigned.key 2>/dev/null
$o req -x509 -new -key selfsigned.key -sha256 -days 30 -subj "/CN=localhost" \
  -addext "subjectAltName=DNS:localhost,IP:127.0.0.1" -out selfsigned.pem
for c in good wronghost expired selfsigned; do $o x509 -in $c.pem -noout -subject -dates | tr '\n' ' '; echo; done

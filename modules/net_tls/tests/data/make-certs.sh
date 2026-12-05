#!/bin/sh
# The certificates net_tls's tests use (net slice 3, T9), made with the openssl command and
# checked in beside this script. Run by hand, from anywhere; it writes into its own
# directory and replaces the set whole. Needs OpenSSL 3.4 or later (-not_before, -not_after).
#
# For now (Decided 7): an engine tool that makes roots and peer certificates without
# OpenSSL replaces this script when it exists, and the set is made again with it.
#
# Every good certificate is valid from 2026 to the end of 2125, so the set does not go stale
# under the tests. The private keys of the authorities are not kept: the set is made again
# whole, never added to. Every PKCS#12 file's password is "korvid-test", in OpenSSL 3's
# default form (AES-256 and PBKDF2), which Windows 10 1709 and later import.
set -eu
cd "$(dirname "$0")"
OPENSSL=${OPENSSL:-openssl}
PASS=korvid-test
FROM=20260101000000Z
TO=21251231235959Z
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

ver=$("$OPENSSL" version | awk '{print $2}')
case "$ver" in
  3.[4-9]*|3.[1-9][0-9]*|[4-9].*) ;;
  *) echo "make-certs.sh: needs OpenSSL 3.4 or later, found $ver" >&2; exit 1 ;;
esac

ec_key()  { "$OPENSSL" genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$1" 2>/dev/null; }
rsa_key() { "$OPENSSL" genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out "$1" 2>/dev/null; }

# An authority: root NAME CN.
root() {
  ec_key "$work/$1.key"
  "$OPENSSL" req -x509 -new -key "$work/$1.key" -subj "/CN=$2" -not_before $FROM -not_after $TO \
    -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" \
    -out "$1.pem"
}

# A certificate: sign NAME KEYTYPE ISSUER CN SAN EKU [FROM TO] [CA].
# ISSUER is a name made before (its .pem here and .key in the work directory), or "self".
sign() {
  name=$1 type=$2 issuer=$3 cn=$4 san=$5 eku=$6 from=${7:-$FROM} to=${8:-$TO} ca=${9:-}
  "${type}_key" "$work/$name.key"
  {
    if [ -n "$ca" ]; then
      echo "basicConstraints=critical,CA:TRUE,pathlen:0"
      echo "keyUsage=critical,keyCertSign,cRLSign"
    else
      echo "basicConstraints=critical,CA:FALSE"
      echo "keyUsage=critical,digitalSignature,keyEncipherment"
      echo "extendedKeyUsage=$eku"
      [ -n "$san" ] && echo "subjectAltName=$san"
    fi
    echo "subjectKeyIdentifier=hash"
    [ "$issuer" != self ] && echo "authorityKeyIdentifier=keyid"
  } > "$work/$name.ext"
  "$OPENSSL" req -new -key "$work/$name.key" -subj "/CN=$cn" -out "$work/$name.csr"
  if [ "$issuer" = self ]; then
    "$OPENSSL" x509 -req -in "$work/$name.csr" -key "$work/$name.key" -not_before "$from" -not_after "$to" \
      -set_serial "0x$("$OPENSSL" rand -hex 8)" -extfile "$work/$name.ext" -out "$work/$name.crt" 2>/dev/null
  else
    "$OPENSSL" x509 -req -in "$work/$name.csr" -CA "$issuer.pem" -CAkey "$work/$issuer.key" -not_before "$from" -not_after "$to" \
      -set_serial "0x$("$OPENSSL" rand -hex 8)" -extfile "$work/$name.ext" -out "$work/$name.crt" 2>/dev/null
  fi
}

# A PKCS#12 file of NAME's key and certificate, and the chain after it: p12 NAME [CHAIN.pem...].
p12() {
  name=$1; shift
  if [ $# -gt 0 ]; then cat "$@" > "$work/$name.chain"; else : > "$work/$name.chain"; fi
  if [ -s "$work/$name.chain" ]; then
    "$OPENSSL" pkcs12 -export -inkey "$work/$name.key" -in "$work/$name.crt" -certfile "$work/$name.chain" \
      -name "$name" -passout "pass:$PASS" -out "$name.p12"
  else
    "$OPENSSL" pkcs12 -export -inkey "$work/$name.key" -in "$work/$name.crt" -name "$name" -passout "pass:$PASS" -out "$name.p12"
  fi
}

pin() { "$OPENSSL" pkey -in "$work/$1.key" -pubout -outform DER | "$OPENSSL" dgst -sha256 -r | awk -v n="$1" '{print $1 "  " n}'; }

LOCAL="DNS:localhost,IP:127.0.0.1,IP:::1"

root root  "Korvid Test Root"
root root2 "Korvid Test Root 2"
sign inter ec root "Korvid Test Intermediate" "" "" "$FROM" "$TO" ca
cp "$work/inter.crt" inter.pem
sign server       ec    root  "localhost" "$LOCAL"           serverAuth
sign server-chain ec    inter "localhost" "$LOCAL"           serverAuth
sign server-rsa   rsa   root  "localhost" "$LOCAL"           serverAuth
sign expired      ec    root  "localhost" "$LOCAL"           serverAuth 20190101000000Z 20201231235959Z
sign future       ec    root  "localhost" "$LOCAL"           serverAuth 21000101000000Z "$TO"
sign other-name   ec    root  "other.test" "DNS:other.test"  serverAuth
sign self         ec    self  "localhost" "$LOCAL"           serverAuth
sign client       ec    root  "Korvid Test Client" ""        clientAuth
sign client-other ec    root2 "Korvid Test Client 2" ""      clientAuth

p12 server
p12 server-chain inter.pem
p12 server-rsa
p12 expired
p12 future
p12 other-name
p12 self
p12 client
p12 client-other

{
  echo "# SHA-256 of each key's SubjectPublicKeyInfo (DER), as NetTls::pins takes them. Made by make-certs.sh."
  for n in root root2 inter server server-chain server-rsa expired future other-name self client client-other; do pin "$n"; done
} > pins.txt

echo "make-certs.sh: made the set with OpenSSL $ver in $(pwd)"

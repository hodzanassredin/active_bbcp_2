#!/bin/sh
# Память простаивающего TLS-соединения по этапам: tools/tls-mem.sh [N]
BB=$(cd "$(dirname "$0")/.." && pwd); export BB
D=$BB/.work/tlsweb; mkdir -p "$D"
[ -f "$D/ec.pem" ] || openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout "$D/ec.key" -out "$D/ec.pem" -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost" -days 30 >/dev/null 2>&1
BB_KERNEL=active "$BB/tools/iso.sh" "$BB/tools/go64.sh" Console $(python3 "$BB/.work/closure.py" CryptoTLSPush) CryptoTLSPush Crypto_devTlsMem 2>&1 | grep -v "^compiling"
exec unshare -rmnpf --mount-proc python3 "$BB/tools/tls-mem.py" "$@"

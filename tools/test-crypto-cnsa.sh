#!/bin/sh
# Режим CNSA нашего TLS (Context.SetCnsa, ADR 0082) против openssl 3.5 и новее: SecP384r1MLKEM1024 и MLKEM1024
# в обе стороны, отказ клиенту без CNSA. Нужен openssl с постквантовыми группами (OPENSSL=путь; иначе SKIP).
#
#   tools/iso.sh tools/test-crypto-cnsa.sh
set -u
. "$(dirname "$0")/env.sh"
OPENSSL="${OPENSSL:-/usr/bin/openssl}"
[ -x "$OPENSSL" ] || { echo "SKIP test-crypto-cnsa: нет openssl"; exit 0; }
$OPENSSL list -kem-algorithms 2>/dev/null | grep -qi "mlkem1024" || { echo "SKIP test-crypto-cnsa: openssl без ML-KEM-1024"; exit 0; }
[ -x "$INTERP" ] || { echo "test-crypto-cnsa: нет $INTERP" >&2; exit 2; }
"$BB/tools/go64.sh" CryptoAosCommStreams CryptoAosTCP CryptoTLS Crypto_devTLSWeb >/tmp/crypto-cnsa-build.log 2>&1 || { tail -20 /tmp/crypto-cnsa-build.log >&2; exit 2; }
TMP=$(mktemp -d); PIDS=""
trap 'for p in $PIDS; do kill $p 2>/dev/null; done; rm -rf "$TMP"' EXIT
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
port() { python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }
cd "$TMP"
printf '[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n[dn]\nCN=localhost\n[v3]\nsubjectAltName=DNS:localhost\nbasicConstraints=critical,CA:TRUE\n' > o.cnf
$OPENSSL ecparam -name secp384r1 -genkey -noout -out k.pem >/dev/null 2>&1
$OPENSSL pkcs8 -topk8 -nocrypt -in k.pem -out localhost.key >/dev/null 2>&1
$OPENSSL req -new -x509 -key localhost.key -sha384 -days 30 -config o.cnf -out localhost.pem >/dev/null 2>&1

serve() { # $1 — лог; сервер в режиме CNSA
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Serve\n' | LD_LIBRARY_PATH="$INSTALL" timeout 40 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CERT="$TMP/localhost.pem" --CRYPTO_TLS_KEY="$TMP/localhost.key" \
		--CRYPTO_TLS_ALPN="http/1.1" --CRYPTO_TLS_N=1 --CRYPTO_TLS_SECS=30 --CRYPTO_TLS_CNSA=1 ) >"$1" 2>&1 &
	PIDS="$PIDS $!"; SPID=$!
	i=0; while ! grep -q ready "$1" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
}
client() { # $1 — группа openssl
	printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile localhost.pem \
		-tls1_3 -groups "$1" -ciphersuites TLS_AES_256_GCM_SHA384 -sigalgs ecdsa_secp384r1_sha384 -brief 2>&1 </dev/null
}
for G in SecP384r1MLKEM1024 MLKEM1024; do
	P=$(port); serve "$TMP/s-$G.log"
	out=$(client $G)
	echo "$out" | grep -q "Negotiated TLS1.3 group: $G" && check "сервер CNSA, s_client -groups $G" ok || check "сервер CNSA, $G" bad "$out"
	wait $SPID 2>/dev/null
done
P=$(port); serve "$TMP/s-x.log"
out=$(client X25519MLKEM768)
echo "$out" | grep -q "alert handshake failure" && check "сервер CNSA отвергает X25519MLKEM768" ok || check "отказ X25519MLKEM768" bad "$out"
kill $SPID 2>/dev/null
P=$(port)
$OPENSSL s_server -accept $P -cert localhost.pem -key localhost.key -tls1_3 -groups SecP384r1MLKEM1024:MLKEM1024:X25519MLKEM768 -www -quiet >"$TMP/ss.log" 2>&1 &
PIDS="$PIDS $!"; sleep 1
out=$( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
	--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CA="$TMP/localhost.pem" --CRYPTO_TLS_NAME=localhost --CRYPTO_TLS_CNSA=1 2>&1 )
echo "$out" | grep -q "group= 4589 suite= 4866 cnsa=yes" && check "наш клиент CNSA против s_server: группа 4589, набор 4866, соединение CNSA" ok || check "клиент CNSA" bad "$out"
[ $FAILS -eq 0 ] && echo "== test-crypto-cnsa: провалов 0" || echo "== test-crypto-cnsa: провалов $FAILS"
exit $FAILS

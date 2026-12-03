#!/bin/sh
# ML-DSA в TLS 1.3 (ADR 0090) против openssl 3.5 и новее: схемы подписи mldsa44/65/87 (0x0904-0x0906) в CertificateVerify у
# нашего сервера (клиент s_client) и нашего клиента (сервер s_server), закрытый ключ PKCS#8 в трёх формах (seed, расширенный,
# оба), ключ клиента при проверке клиента, режим CNSA — только mldsa87. Нужен openssl с ML-DSA (OPENSSL=путь; иначе SKIP).
#
#   OPENSSL=.work/ossl/inst/bin/openssl LD_LIBRARY_PATH=.work/ossl/inst/lib64 tools/iso.sh tools/test-crypto-mldsa-tls.sh
set -u
. "$(dirname "$0")/env.sh"
OPENSSL="${OPENSSL:-/usr/bin/openssl}"
[ -x "$OPENSSL" ] || { echo "SKIP test-crypto-mldsa-tls: нет openssl"; exit 0; }
$OPENSSL list -signature-algorithms 2>/dev/null | grep -qi "ML-DSA-87" || { echo "SKIP test-crypto-mldsa-tls: openssl без ML-DSA"; exit 0; }
[ -x "$INTERP" ] || { echo "test-crypto-mldsa-tls: нет $INTERP" >&2; exit 2; }
"$BB/tools/go64.sh" CryptoAosCommStreams CryptoAosTCP CryptoTLS Crypto_devTLSWeb >/tmp/crypto-mldsa-build.log 2>&1 || { tail -20 /tmp/crypto-mldsa-build.log >&2; exit 2; }
TMP=$(mktemp -d); PIDS=""
trap 'for p in $PIDS; do kill $p 2>/dev/null; done; rm -rf "$TMP"' EXIT
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
port() { python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }
cd "$TMP"
: > empty.cnf; OPENSSL_CONF="$TMP/empty.cnf"; export OPENSSL_CONF
printf '[req]\ndistinguished_name=dn\nprompt=no\n[dn]\nCN=ca\n[v3]\nbasicConstraints=critical,CA:TRUE\n' > ca.cnf
printf 'subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\n' > leaf.ext
$OPENSSL req -x509 -newkey ml-dsa-87 -nodes -keyout ca.key -out ca.pem -days 30 -config ca.cnf -extensions v3 >/dev/null 2>&1
mkleaf() { # $1 набор (44/65/87), $2 формат ключа (seed-only, priv-only, seed-priv), $3 имя
	$OPENSSL genpkey -algorithm ml-dsa-$1 -provparam ml-dsa.output_formats=$2 -out $3.key >/dev/null 2>&1
	$OPENSSL req -new -key $3.key -subj /CN=localhost -config ca.cnf -out $3.csr >/dev/null 2>&1
	$OPENSSL x509 -req -in $3.csr -CA ca.pem -CAkey ca.key -CAcreateserial -days 30 -extfile leaf.ext -out $3.pem >/dev/null 2>&1
}
mkleaf 44 seed-only l44; mkleaf 65 priv-only l65; mkleaf 87 seed-priv l87; mkleaf 87 priv-only l87p
# ключ клиента
mkleaf 65 seed-only c65
cat ca.pem >> /dev/null

serve() { # $1 лог, $2 сертификат, $3 ключ, $4 доп. переменные
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Serve\n' | LD_LIBRARY_PATH="$INSTALL" timeout 40 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CERT="$2" --CRYPTO_TLS_KEY="$3" \
		--CRYPTO_TLS_ALPN="http/1.1" --CRYPTO_TLS_N=1 --CRYPTO_TLS_SECS=30 $4 ) >"$1" 2>&1 &
	PIDS="$PIDS $!"; SPID=$!
	i=0; while ! grep -q ready "$1" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
}
sclient() { # $1 sigalgs
	printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile "$TMP/ca.pem" \
		-tls1_3 -sigalgs "$1" 2>&1 </dev/null
}
for T in "l44 44" "l65 65" "l87 87" "l87p 87"; do
	set -- $T; P=$(port); serve "$TMP/s-$1.log" "$TMP/$1.pem" "$TMP/$1.key" ""
	out=$(sclient mldsa$2)
	echo "$out" | grep -q "Verification: OK" && echo "$out" | grep -qi "Peer signature type: mldsa$2" && check "наш сервер, ключ $1, s_client mldsa$2" ok || check "наш сервер $1" bad "$out"
	wait $SPID 2>/dev/null
done
# режим CNSA: mldsa87 принимается, mldsa65 отвергается
P=$(port); serve "$TMP/s-c87.log" "$TMP/l87.pem" "$TMP/l87.key" "--CRYPTO_TLS_CNSA=1"
out=$(sclient mldsa87); echo "$out" | grep -q "Verification: OK" && check "сервер CNSA, ML-DSA-87" ok || check "сервер CNSA, ML-DSA-87" bad "$out"
wait $SPID 2>/dev/null
P=$(port); serve "$TMP/s-c65.log" "$TMP/l65.pem" "$TMP/l65.key" "--CRYPTO_TLS_CNSA=1"
out=$(sclient mldsa65); echo "$out" | grep -qi "alert" && check "сервер CNSA отвергает ML-DSA-65" ok || check "сервер CNSA, ML-DSA-65" bad "$out"
kill $SPID 2>/dev/null

oclient() { # $1 доп. переменные
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CA="$TMP/ca.pem" --CRYPTO_TLS_NAME=localhost $1 2>&1 )
}
for T in "l44 mldsa44 2308" "l65 mldsa65 2309" "l87 mldsa87 2310"; do
	set -- $T; P=$(port)
	$OPENSSL s_server -accept $P -cert $1.pem -key $1.key -tls1_3 -www -quiet >"$TMP/ss.log" 2>&1 &
	PIDS="$PIDS $!"; sleep 1
	out=$(oclient "")
	echo "$out" | grep -q "scheme= $3" && check "наш клиент, s_server с ключом $1: схема $3" ok || check "клиент $1" bad "$out"
	kill $! 2>/dev/null
done
# наш клиент в режиме CNSA: ML-DSA-87 принимается, ML-DSA-65 отвергается
P=$(port); $OPENSSL s_server -accept $P -cert l87.pem -key l87.key -tls1_3 -groups SecP384r1MLKEM1024:MLKEM1024 -ciphersuites TLS_AES_256_GCM_SHA384 -www -quiet >"$TMP/ss.log" 2>&1 & PIDS="$PIDS $!"; sleep 1
out=$(oclient "--CRYPTO_TLS_CNSA=1"); echo "$out" | grep -q "scheme= 2310" && check "клиент CNSA, ML-DSA-87" ok || check "клиент CNSA 87" bad "$out"
kill $! 2>/dev/null
P=$(port); $OPENSSL s_server -accept $P -cert l65.pem -key l65.key -tls1_3 -groups SecP384r1MLKEM1024:MLKEM1024 -ciphersuites TLS_AES_256_GCM_SHA384 -www -quiet >"$TMP/ss.log" 2>&1 & PIDS="$PIDS $!"; sleep 1
out=$(oclient "--CRYPTO_TLS_CNSA=1"); echo "$out" | grep -q "FAILED" && check "клиент CNSA отвергает ML-DSA-65" ok || check "клиент CNSA 65" bad "$out"
kill $! 2>/dev/null
# проверка клиента: s_server требует сертификат клиента, наш клиент подписывает ML-DSA-65
P=$(port); $OPENSSL s_server -accept $P -cert l87.pem -key l87.key -tls1_3 -Verify 1 -CAfile ca.pem -www -quiet >"$TMP/ss.log" 2>&1 & PIDS="$PIDS $!"; sleep 1
out=$(oclient "--CRYPTO_TLS_CCERT=$TMP/c65.pem --CRYPTO_TLS_CKEY=$TMP/c65.key"); echo "$out" | grep -q "scheme= 2310" && check "наш клиент с сертификатом ML-DSA-65, s_server -Verify" ok || check "клиентский сертификат" bad "$out"
[ -s "$TMP/ss.log" ] && grep -qi "error\|fail" "$TMP/ss.log" && check "s_server принял подпись клиента" bad "$(cat $TMP/ss.log)"
kill $! 2>/dev/null
[ $FAILS -eq 0 ] && echo "== test-crypto-mldsa-tls: провалов 0" || echo "== test-crypto-mldsa-tls: провалов $FAILS"
exit $FAILS

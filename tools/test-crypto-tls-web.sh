#!/bin/sh
# ALPN, SNI (виртуальные хосты), срок рукопожатия, экспортёр ключей TLS 1.3 (RFC 8446, 7.5) и TLS 1.2 (RFC 5705) и HTTPS нашего TLS против
# openssl и curl.
#
#   tools/iso.sh tools/test-crypto-tls-web.sh
#
# Сертификаты — во временном каталоге (корень, host1 для localhost, host2 для alt.test). Сервер —
# Crypto_devTLSWeb.Serve (ядро по умолчанию), клиенты — openssl s_client, curl и наш Crypto_devTLSWeb.Client.
set -u
. "$(dirname "$0")/env.sh"
OPENSSL="${OPENSSL:-/usr/bin/openssl}"
[ -x "$OPENSSL" ] || { echo "SKIP test-crypto-tls-web: нет openssl"; exit 0; }
[ -x "$INTERP" ] || { echo "test-crypto-tls-web: нет $INTERP" >&2; exit 2; }
"$BB/tools/go64.sh" CryptoAosCommStreams CryptoAosTCP CryptoTLS Crypto_devTLSWeb >/tmp/crypto-tlsweb-build.log 2>&1 || { tail -20 /tmp/crypto-tlsweb-build.log >&2; exit 2; }
TMP=$(mktemp -d); PIDS=""
trap 'for p in $PIDS; do kill $p 2>/dev/null; done; rm -rf "$TMP"' EXIT
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
port() { python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }

cd "$TMP"
$OPENSSL req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -subj "/CN=test-ca" -days 30 >/dev/null 2>&1
for h in localhost alt.test; do
	$OPENSSL req -newkey rsa:2048 -nodes -keyout $h.key -out $h.csr -subj "/CN=$h" >/dev/null 2>&1
	printf "subjectAltName=DNS:$h\n" > $h.ext
	$OPENSSL x509 -req -in $h.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out $h.pem -days 30 -extfile $h.ext >/dev/null 2>&1
done

serve() { # аргументы окружения заданы вызывающим; $1 — лог
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Serve\n' | LD_LIBRARY_PATH="$INSTALL" timeout 60 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CERT="$TMP/localhost.pem" --CRYPTO_TLS_KEY="$TMP/localhost.key" \
		--CRYPTO_TLS_CERT2="$TMP/alt.test.pem" --CRYPTO_TLS_KEY2="$TMP/alt.test.key" --CRYPTO_TLS_NAME2="alt.test" \
		--CRYPTO_TLS_ALPN="$ALPN" --CRYPTO_TLS_HS_MS="${HS:-10000}" --CRYPTO_TLS_N="$N" --CRYPTO_TLS_SECS=40 ) >"$1" 2>&1 &
	PIDS="$PIDS $!"; SPID=$!
	i=0; while ! grep -q ready "$1" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
}

# 1. openssl s_client: ALPN выбран сервером, SNI выбирает сертификат хоста
P=$(port); ALPN="h2,http/1.1"; N=6; serve "$TMP/s1.log"
out=$(printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -alpn "http/1.1,h2" -CAfile ca.pem -verify_hostname localhost -tls1_3 -quiet 2>&1)
echo "$out" | grep -q "alpn=h2 sni=localhost" && check "TLS1.3 ALPN по предпочтению сервера (h2) и SNI localhost" ok || check "TLS1.3 ALPN/SNI" bad "$out"
out=$(printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | $OPENSSL s_client -connect 127.0.0.1:$P -servername alt.test -alpn "http/1.1" -CAfile ca.pem -verify_hostname alt.test -tls1_2 -quiet 2>&1)
echo "$out" | grep -q "alpn=http/1.1 sni=alt.test" && check "TLS1.2 ALPN http/1.1, виртуальный хост alt.test (свой сертификат)" ok || check "TLS1.2 ALPN/SNI alt.test" bad "$out"
out=$(printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -alpn "spdy/3" -CAfile ca.pem -tls1_3 -quiet 2>&1)
echo "$out" | grep -q "alpn= sni=localhost" && check "нет общего ALPN: рукопожатие идёт без ALPN" ok || check "нет общего ALPN" bad "$out"
# 1а. экспортёр TLS 1.3: наш сервер (Connection.ExportKeyingMaterial) и openssl s_client -keymatexport дают одно и то же
out=$(printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile ca.pem -tls1_3 -keymatexport EXPORTER-bb -keymatexportlen 32 -ign_eof 2>&1)
km=$(echo "$out" | sed -n 's/.*Keying material: *\([0-9A-F]*\).*/\1/p' | head -1)
ours=$(echo "$out" | sed -n 's/.* exp=\([0-9A-F]*\).*/\1/p' | head -1)
[ -n "$km" ] && [ "$km" = "$ours" ] && check "экспортёр TLS 1.3 сервера совпал с openssl (32 байта)" ok || check "экспортёр сервера" bad "openssl=$km наш=$ours"
# 1б. экспортёр TLS 1.2 (RFC 5705): PRF(master_secret, метка, client_random + server_random) — то же против openssl
out=$(printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile ca.pem -tls1_2 -keymatexport EXPORTER-bb -keymatexportlen 32 -ign_eof 2>&1)
km=$(echo "$out" | sed -n 's/.*Keying material: *\([0-9A-F]*\).*/\1/p' | head -1)
ours=$(echo "$out" | sed -n 's/.* exp=\([0-9A-F]*\).*/\1/p' | head -1)
[ -n "$km" ] && [ "$km" = "$ours" ] && check "экспортёр TLS 1.2 сервера совпал с openssl (32 байта)" ok || check "экспортёр сервера TLS 1.2" bad "openssl=$km наш=$ours"
# 2. curl по HTTPS (ALPN h2,http/1.1 от curl; сервер выбирает h2 из списка, но говорит HTTP/1.1 — поэтому для curl список только http/1.1)
out=$(curl -s --http1.1 --cacert ca.pem --resolve localhost:$P:127.0.0.1 https://localhost:$P/ 2>&1)
echo "$out" | grep -q "sni=localhost" && check "curl https://localhost (ответ получен)" ok || check "curl" bad "$out"
wait $SPID 2>/dev/null
grep -q "served ok= 6" "$TMP/s1.log" && check "сервер обслужил 6 соединений" ok || check "сервер обслужил 6" bad "$(cat $TMP/s1.log)"

# 3. срок рукопожатия: молчащий клиент отпускает Accept
P=$(port); ALPN="http/1.1"; N=2; HS=1500; serve "$TMP/s2.log"
python3 - "$P" <<'PY' &
import socket,sys,time
s=socket.create_connection(("127.0.0.1",int(sys.argv[1]))); time.sleep(25)
PY
CPID=$!
sleep 2.5
out=$(printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | timeout 8 $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile ca.pem -tls1_3 -quiet 2>&1)
echo "$out" | grep -q "sni=localhost" && check "после молчащего клиента сервер принимает следующего (срок 1,5 с)" ok || check "срок рукопожатия" bad "$out"
kill $CPID 2>/dev/null; wait $SPID 2>/dev/null
grep -q "failed= 1" "$TMP/s2.log" && check "срыв рукопожатия учтён (failed= 1)" ok || check "failed= 1" bad "$(cat $TMP/s2.log)"

# 4. наш клиент: ALPN и SNI против openssl s_server
P=$(port)
$OPENSSL s_server -accept $P -cert localhost.pem -key localhost.key -alpn "h2,http/1.1" -www -quiet >"$TMP/ss.log" 2>&1 &
PIDS="$PIDS $!"; sleep 1
out=$( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
	--CRYPTO_TLS_ADDR="localhost:$P" --CRYPTO_TLS_CA="$TMP/ca.pem" --CRYPTO_TLS_NAME=localhost --CRYPTO_TLS_ALPN="http/1.1,h2" 2>&1 )
echo "$out" | grep -q "client alpn=h2" && check "наш клиент: ALPN h2 от s_server (TLS 1.3)" ok || check "клиент ALPN" bad "$out"
# экспортёр клиента: s_server печатает материал в журнал соединения (без -www; stdin держит sleep), набор AES-256/SHA-384
P=$(port)
sleep 15 | $OPENSSL s_server -accept $P -cert localhost.pem -key localhost.key -keymatexport EXPORTER-bb -keymatexportlen 32 >"$TMP/ss2.log" 2>&1 &
PIDS="$PIDS $!"; sleep 1
out=$( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
	--CRYPTO_TLS_ADDR="localhost:$P" --CRYPTO_TLS_CA="$TMP/ca.pem" --CRYPTO_TLS_NAME=localhost 2>&1 )
sleep 1
km=$(sed -n 's/.*Keying material: *\([0-9A-F]*\).*/\1/p' "$TMP/ss2.log" | head -1)
ours=$(echo "$out" | sed -n 's/.* exp=\([0-9A-F]*\).*/\1/p' | head -1)
[ -n "$km" ] && [ "$km" = "$ours" ] && check "экспортёр TLS 1.3 клиента совпал с openssl s_server" ok || check "экспортёр клиента" bad "openssl=$km наш=$ours"
# экспортёр клиента TLS 1.2: s_server только с TLS 1.2
P=$(port)
sleep 15 | $OPENSSL s_server -accept $P -cert localhost.pem -key localhost.key -tls1_2 -keymatexport EXPORTER-bb -keymatexportlen 32 >"$TMP/ss3.log" 2>&1 &
PIDS="$PIDS $!"; sleep 1
out=$( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
	--CRYPTO_TLS_ADDR="localhost:$P" --CRYPTO_TLS_CA="$TMP/ca.pem" --CRYPTO_TLS_NAME=localhost 2>&1 )
sleep 1
km=$(sed -n 's/.*Keying material: *\([0-9A-F]*\).*/\1/p' "$TMP/ss3.log" | head -1)
ours=$(echo "$out" | sed -n 's/.* exp=\([0-9A-F]*\).*/\1/p' | head -1)
[ -n "$km" ] && [ "$km" = "$ours" ] && check "экспортёр TLS 1.2 клиента совпал с openssl s_server" ok || check "экспортёр клиента TLS 1.2" bad "openssl=$km наш=$ours"
echo "tests: failed $FAILS"
[ $FAILS -eq 0 ]

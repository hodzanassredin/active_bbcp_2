#!/bin/sh
# Ранние данные TLS 1.3 (0-RTT) в HTTPS нашего WebServer против OpenSSL 3.5 (ADR 0128): GET из ранних данных обслуживается,
# небезопасный метод получает 425 Too Early (RFC 8470), без разрешения сервера ранних данных нет, повтор тикета отвергнут.
#
#   BB_KERNEL=active tools/iso.sh tools/test-web-early.sh
set -u
. "$(dirname "$0")/env.sh"
OPENSSL="${OPENSSL35:-$HOME/.local/bin/openssl35}"
[ -x "$OPENSSL" ] || { echo "SKIP test-web-early: нет $OPENSSL"; exit 0; }
[ -x "$INTERP" ] || { echo "test-web-early: нет $INTERP" >&2; exit 2; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush WebHttp WebDeflate WebZstd WebBrotliDict WebBrotli WebEncoding WebServer WebTls JsonBase JsonWrite Web_devBench >/tmp/web-early-build.log 2>&1 || { tail -20 /tmp/web-early-build.log >&2; exit 2; }
TMP=$(mktemp -d); trap 'kill $SPID 2>/dev/null; rm -rf "$TMP"' EXIT
FAILS=0; SPID=""
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
cd "$TMP"
$OPENSSL req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout k.pem -out c.pem -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost" -days 2 >/dev/null 2>&1
printf 'GET /plaintext HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' > get.txt
printf 'POST /plaintext HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\nConnection: close\r\n\r\nabc' > post.txt

start() { # $1 — значение WEB_TLS_EARLY ('' — выключено)
	kill $SPID 2>/dev/null
	P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
	( echo Web_devBench.Serve; sleep 60 ) | WEB_PORT=$P WEB_TLS_CERT="$TMP/c.pem" WEB_TLS_KEY="$TMP/k.pem" WEB_TLS_TICKETS=1 WEB_TLS_EARLY="$1" BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv.log" 2>&1 &
	SPID=$!
	i=0; while ! grep -q ready "$TMP/srv.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
}
session() { # новая полная сессия с тикетом в $1
	printf 'GET /plaintext HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' | timeout 10 $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile c.pem -tls1_3 -ign_eof -sess_out "$1" >/dev/null 2>&1
}
early() { # $1 — файл сессии, $2 — файл запроса
	timeout 10 $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile c.pem -tls1_3 -ign_eof -sess_in "$1" -early_data "$2" </dev/null 2>&1
}

start 16384
session s1.pem
out=$(early s1.pem get.txt)
echo "$out" | grep -q "Early data was accepted" && echo "$out" | grep -q "Hello, World!" && check "GET из ранних данных обслужен" ok || check "GET в ранних данных" bad "$out"
session s2.pem
out=$(early s2.pem post.txt)
echo "$out" | grep -q "Early data was accepted" && echo "$out" | grep -q "425" && ! echo "$out" | grep -q "HTTP/1.1 200" && check "POST из ранних данных — 425 Too Early, обработчик не вызван" ok || check "POST в ранних данных" bad "$out"
session s3.pem
out=$(early s3.pem get.txt)
out2=$(early s3.pem get.txt)
echo "$out2" | grep -q "Early data was rejected" && check "повтор того же тикета для ранних данных отвергнут" ok || check "повтор тикета" bad "$out2"
start ""
session s4.pem
out=$(early s4.pem get.txt)
echo "$out" | grep -q "Early data was not sent" && echo "$out" | grep -q "Reused, TLSv1.3" && check "ранние данные выключены по умолчанию: возобновление идёт, ранних данных нет" ok || check "ранние данные выключены" bad "$out"
[ $FAILS -eq 0 ] && echo "tests: failed 0" || { echo "tests: failed $FAILS"; exit 1; }

#!/bin/sh
# HTTPS нашего WebServer (Web_devBench + WebTls) против curl и openssl s_client, TLS 1.2 и 1.3, keep-alive.
#
#   BB_KERNEL=active tools/iso.sh tools/test-web-https.sh
set -u
. "$(dirname "$0")/env.sh"
[ -x "$INTERP" ] || { echo "test-web-https: нет $INTERP" >&2; exit 2; }
command -v curl >/dev/null && command -v openssl >/dev/null || { echo "SKIP test-web-https: нужны curl и openssl"; exit 0; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush WebHttp WebDeflate WebZstd WebBrotliDict WebBrotli WebEncoding WebMultipart WebServer WebTls JsonBase JsonWrite Web_devBench >/tmp/web-https-build.log 2>&1 || { tail -20 /tmp/web-https-build.log >&2; exit 2; }
TMP=$(mktemp -d); trap 'kill $SPID 2>/dev/null; rm -rf "$TMP"' EXIT
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout "$TMP/k.pem" -out "$TMP/c.pem" -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost" -days 2 >/dev/null 2>&1
P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
( echo Web_devBench.Serve; sleep 40 ) | WEB_PORT=$P WEB_TLS_CERT="$TMP/c.pem" WEB_TLS_KEY="$TMP/k.pem" BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
for v in 1.2 1.3; do
	out=$(curl -s --http1.1 --tlsv$v --tls-max $v --cacert "$TMP/c.pem" --resolve localhost:$P:127.0.0.1 "https://localhost:$P/plaintext" 2>&1)
	[ "$out" = "Hello, World!" ] && check "curl TLS $v /plaintext" ok || check "curl TLS $v" bad "$out"
done
out=$(curl -s --http1.1 --cacert "$TMP/c.pem" --resolve localhost:$P:127.0.0.1 "https://localhost:$P/json" "https://localhost:$P/json" 2>&1)
[ "$out" = '{"message":"Hello, World!"}{"message":"Hello, World!"}' ] && check "curl: два запроса на одном соединении (/json)" ok || check "curl keep-alive" bad "$out"
out=$(printf 'GET /plaintext HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n' | openssl s_client -connect 127.0.0.1:$P -tls1_3 -quiet 2>/dev/null)
echo "$out" | grep -q "Hello, World!" && check "openssl s_client TLS 1.3" ok || check "openssl s_client" bad "$out"
out=$(curl -s --http1.1 --cacert "$TMP/c.pem" --resolve localhost:$P:127.0.0.1 -o /dev/null -w '%{http_code}' "https://localhost:$P/nothere" 2>&1)
[ "$out" = "404" ] && check "curl: 404 на неизвестный путь" ok || check "curl 404" bad "$out"
[ $FAILS -eq 0 ] && echo "tests: failed 0" || { echo "tests: failed $FAILS"; exit 1; }

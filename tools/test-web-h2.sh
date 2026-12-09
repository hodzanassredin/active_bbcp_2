#!/bin/sh
# HTTP/2 нашего WebServer (Web_devH2Serve.Serve, ALPN h2 в CryptoTLS) против curl и openssl s_client.
#
#   BB_KERNEL=active tools/iso.sh tools/test-web-h2.sh
set -u
. "$(dirname "$0")/env.sh"
[ -x "$INTERP" ] || { echo "test-web-h2: нет $INTERP" >&2; exit 2; }
command -v curl >/dev/null && command -v openssl >/dev/null || { echo "SKIP test-web-h2: нужны curl и openssl"; exit 0; }
curl --version | grep -q nghttp2 || { echo "SKIP test-web-h2: curl без HTTP/2"; exit 0; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush WebHttp WebDeflate WebZstd WebBrotliDict WebBrotli WebEncoding WebMultipart WebUpload WebServer WebTls WebHpack WebH2 WebWs WebWsDeflate WebWsServer WebConnect CryptoSHA1 CryptoBase64 UnitAssert Web_devH2Client Web_devH2Tls Web_devH2Serve >/tmp/web-h2-build.log 2>&1 || { tail -20 /tmp/web-h2-build.log >&2; exit 2; }
TMP=$(mktemp -d); trap 'kill $SPID 2>/dev/null; rm -rf "$TMP"' EXIT
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
( echo Web_devH2Serve.Serve; sleep 60 ) | WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
U="https://localhost:$P"; R="--resolve localhost:$P:127.0.0.1 -k -s"
out=$(curl $R --http2 -w ' %{http_version}' "$U/hello" 2>&1)
[ "$out" = "Hello h2 2" ] && check "curl --http2 /hello (HTTP/2)" ok || check "curl --http2 /hello" bad "$out"
out=$(curl $R --http1.1 -w ' %{http_version}' "$U/hello" 2>&1)
[ "$out" = "Hello h2 1.1" ] && check "curl --http1.1 /hello (откат по ALPN)" ok || check "curl --http1.1" bad "$out"
out=$(curl $R --http2 -I "$U/hello" 2>&1 | head -1 | tr -d '\r')
[ "$out" = "HTTP/2 200 " ] && check "curl --http2 HEAD" ok || check "curl HEAD" bad "$out"
out=$(curl $R --http2 -o /dev/null -w '%{http_code}' "$U/nothere" 2>&1)
[ "$out" = "404" ] && check "curl --http2 404" ok || check "curl 404" bad "$out"
head -c 300000 /dev/urandom > "$TMP/up.bin"
curl $R --http2 --data-binary @"$TMP/up.bin" -H 'Content-Type: application/octet-stream' -o "$TMP/down.bin" "$U/echo"
cmp -s "$TMP/up.bin" "$TMP/down.bin" && check "curl --http2 POST 300 КБ, эхо" ok || check "curl POST 300 КБ" bad "не совпало"
out=$(curl $R --http2 "$U/big" | wc -c)
[ "$out" = "1000000" ] && check "curl --http2 загрузка 1 МБ" ok || check "curl big" bad "$out"
out=$(curl $R --http2 --parallel --parallel-immediate -w '%{http_version} ' "$U/hello" "$U/hello" "$U/hello" "$U/hello" 2>&1)
[ "$out" = "Hello h2Hello h2Hello h2Hello h2 2 2 2 2 " ] || [ "$(echo "$out" | grep -o 'Hello h2' | wc -l)" = 4 ] && check "curl --parallel: 4 запроса одним соединением" ok || check "curl parallel" bad "$out"
# h2c (ADR 0114): тот же набор маршрутов без TLS
kill $SPID 2>/dev/null
P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
( echo Web_devH2Serve.ServeClear; sleep 60 ) | WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv2.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv2.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
C="http://127.0.0.1:$P"
out=$(curl -s --http2-prior-knowledge -w ' %{http_version}' "$C/hello" 2>&1)
[ "$out" = "Hello h2 2" ] && check "curl --http2-prior-knowledge (h2c)" ok || check "curl prior knowledge" bad "$out"
out=$(curl -s --http2 -w ' %{http_version}' "$C/hello" 2>&1)
[ "$out" = "Hello h2 2" ] && check "curl --http2 по http:// (Upgrade: h2c)" ok || check "curl Upgrade h2c" bad "$out"
curl -s --http2 --data-binary @"$TMP/up.bin" -H 'Content-Type: application/octet-stream' -o "$TMP/down2.bin" "$C/echo"
cmp -s "$TMP/up.bin" "$TMP/down2.bin" && check "curl --http2 POST 300 КБ по Upgrade h2c" ok || check "curl Upgrade POST" bad "не совпало"
out=$(curl -s --http1.1 -w ' %{http_version}' "$C/hello" 2>&1)
[ "$out" = "Hello h2 1.1" ] && check "curl --http1.1 к тому же порту" ok || check "curl http1.1 h2c-порт" bad "$out"
# nghttp2 (ADR 0122): h2load и клиент Extended CONNECT на libnghttp2 (tools/h2ws-check.c). Собранный в ~/.local/nghttp2
# (NGHTTP2_PREFIX); без него раздел пропускается.
NG="${NGHTTP2_PREFIX:-$HOME/.local/nghttp2}"
if [ -x "$NG/bin/h2load" ] && [ -f "$NG/include/nghttp2/nghttp2.h" ] && command -v gcc >/dev/null; then
	kill $SPID 2>/dev/null
	P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
	( echo Web_devH2Serve.ServeWs; sleep 60 ) | WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv3.log" 2>&1 &
	SPID=$!
	i=0; while ! grep -q ready "$TMP/srv3.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
	out=$("$NG/bin/h2load" -n 2000 -c 2 -m 10 "http://127.0.0.1:$P/hello" 2>&1)
	echo "$out" | grep -q "2000 succeeded, 0 failed" && check "h2load: 2000 запросов h2c без ошибок" ok || check "h2load" bad "$out"
	sav=$(echo "$out" | sed -n 's/.*space savings \([0-9]*\)\..*/\1/p' | head -1)
	[ "${sav:-0}" -ge 40 ] && check "h2load: HPACK с динамической таблицей, экономия заголовков $sav%" ok || check "h2load: экономия заголовков" bad "${sav:-?}%"
	gcc -O1 -o "$TMP/h2ws-check" "$BB/tools/h2ws-check.c" -I"$NG/include" -L"$NG/lib" -lnghttp2 -lz 2>"$TMP/gcc.log" || { check "сборка h2ws-check" bad "$(head -3 "$TMP/gcc.log")"; }
	if [ -x "$TMP/h2ws-check" ]; then
		out=$("$TMP/h2ws-check" "$P" 2>&1)
		echo "$out" | grep -q "tests: failed 0" && check "libnghttp2: Extended CONNECT, WebSocket по h2 (эхо, pong, Close)" ok || check "libnghttp2 WebSocket по h2" bad "$out"
		# permessage-deflate по h2 (ADR 0131): сервер со сжатием (WS_DEFLATE=6), клиент сжимает и распаковывает zlib
		kill $SPID 2>/dev/null
		P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
		( echo Web_devH2Serve.ServeWs; sleep 60 ) | WS_DEFLATE=6 WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv4.log" 2>&1 &
		SPID=$!
		i=0; while ! grep -q ready "$TMP/srv4.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
		out=$("$TMP/h2ws-check" "$P" deflate 2>&1)
		echo "$out" | grep -q "tests: failed 0" && check "libnghttp2 + zlib: permessage-deflate по h2 (RFC 8441 + RFC 7692)" ok || check "permessage-deflate по h2" bad "$out"
	fi
else
	echo "SKIP nghttp2: нет $NG (сборка: configure --enable-app --prefix=\$HOME/.local/nghttp2, нужны libev и c-ares)"
fi
# потоковая загрузка по h2c (ADR 0133): тело идёт в обработчик по мере прихода DATA, предел тела сервера 64 КиБ, а файл — 8 МиБ
kill $SPID 2>/dev/null
P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
( echo Web_devH2Serve.ServeUp; sleep 120 ) | WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv4.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv4.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
C="http://127.0.0.1:$P"
head -c 8388608 /dev/urandom > "$TMP/big.bin"
want=$(python3 -c "print(sum(open('$TMP/big.bin','rb').read()) % 1000000007)")
out=$(curl -s --http2-prior-knowledge -F "note=hi" -F "file=@$TMP/big.bin" -w ' %{http_version}' "$C/up")
[ "$out" = "bytes=8388608 sum=$want 2" ] && check "curl --http2-prior-knowledge -F: 8 МиБ multipart потоком (WebUpload)" ok || check "curl multipart по h2c" bad "$out"
out=$(curl -s --http2-prior-knowledge --data-binary @"$TMP/big.bin" -H 'Content-Type: application/octet-stream' "$C/raw")
[ "$out" = "bytes=8388608 sum=$want" ] && check "curl --http2-prior-knowledge: POST 8 МиБ с длиной, потоком" ok || check "curl POST потоком" bad "$out"
out=$(cat "$TMP/big.bin" | curl -s --http2-prior-knowledge -T - "$C/raw")
[ "$out" = "bytes=8388608 sum=$want" ] && check "curl --http2-prior-knowledge: PUT 8 МиБ без длины (chunked)" ok || check "curl PUT без длины" bad "$out"
# h2c по Upgrade с телом потоком (ADR 0144): тело HTTP/1.1 идёт в обработчик по мере прихода, 101 — с началом ответа (потоком 1)
out=$(curl -s --http2 --data-binary @"$TMP/big.bin" -H 'Content-Type: application/octet-stream' -w ' %{http_version}' "$C/raw")
[ "$out" = "bytes=8388608 sum=$want 2" ] && check "curl --http2 (Upgrade h2c): POST 8 МиБ с длиной, потоком" ok || check "curl Upgrade POST потоком" bad "$out"
out=$(cat "$TMP/big.bin" | curl -s --http2 -T - -w ' %{http_version}' "$C/raw")
[ "$out" = "bytes=8388608 sum=$want 2" ] && check "curl --http2 (Upgrade h2c): PUT 8 МиБ без длины (chunked)" ok || check "curl Upgrade PUT chunked" bad "$out"
out=$(curl -s --http2 -F "note=hi" -F "file=@$TMP/big.bin" -w ' %{http_version}' "$C/up")
[ "$out" = "bytes=8388608 sum=$want 2" ] && check "curl --http2 (Upgrade h2c) -F: 8 МиБ multipart потоком" ok || check "curl Upgrade multipart" bad "$out"
# заключительные поля HTTP/1.1 после chunked-тела доходят до Handler.Chunk пустым вызовом (ADR 0165); внешний клиент — python
out=$(python3 - "$P" <<'PYEOF'
import socket, sys
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
s.sendall(b"POST /raw HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\nTrailer: X-Sum\r\nConnection: close\r\n\r\n"
	b"3\r\nabc\r\n0\r\nX-Sum: 294\r\n\r\n")
r = b""
while True:
	d = s.recv(65536)
	if not d: break
	r += d
print(r.split(b"\r\n\r\n", 1)[-1].decode())
PYEOF
)
[ "$out" = "bytes=3 sum=294 tail=294" ] && check "python: заключительное поле HTTP/1.1 дошло до Chunk" ok || check "заключительное поле HTTP/1.1 в Chunk" bad "$out"
head -c 1048576 /dev/urandom > "$TMP/up1m.bin"
if [ -x "$NG/bin/h2load" ]; then
	out=$("$NG/bin/h2load" -n 20 -c 2 -m 4 -d "$TMP/up1m.bin" "$C/raw" 2>&1)
	echo "$out" | grep -q "20 succeeded, 0 failed" && check "h2load: 20 запросов по 1 МиБ потоком" ok || check "h2load потоковая загрузка" bad "$out"
fi
# Обычный CONNECT (ADR 0184): без WEB_CONNECT — 501; с ним — прокси к 127.0.0.1 (политика Web_devH2Serve.Local). Цель —
# python http.server; h1 — curl -p -x http://, h2 — curl --proxy-http2 к прокси по TLS (ALPN h2), отказ политики — 403.
kill $SPID 2>/dev/null
mkdir -p "$TMP/www"; head -c 3000000 /dev/urandom > "$TMP/www/t.bin"
T=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
( cd "$TMP/www" && exec python3 -m http.server --bind 127.0.0.1 "$T" ) >"$TMP/www.log" 2>&1 &
WPID=$!
P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
( echo Web_devH2Serve.ServeClear; sleep 60 ) | WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv5.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv5.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
out=$(curl -s --noproxy "" -p -x "http://127.0.0.1:$P" -o /dev/null -w '%{http_connect}' "http://127.0.0.1:$T/t.bin" 2>&1)
[ "$out" = "501" ] && check "CONNECT без SetConnect — 501" ok || check "CONNECT по умолчанию" bad "$out"
kill $SPID 2>/dev/null
P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
( echo Web_devH2Serve.ServeClear; sleep 60 ) | WEB_CONNECT=1 WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv6.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv6.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
i=0; while ! curl -s -o /dev/null "http://127.0.0.1:$T/" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
curl -s --noproxy "" -p -x "http://127.0.0.1:$P" -o "$TMP/t1.bin" "http://127.0.0.1:$T/t.bin"
cmp -s "$TMP/www/t.bin" "$TMP/t1.bin" && check "curl -p -x http:// (HTTP/1.1 CONNECT): 3 МБ через туннель" ok || check "curl -p -x h1" bad "не совпало"
out=$(curl -s --noproxy "" -p -x "http://127.0.0.1:$P" -o /dev/null -w '%{http_connect}' "http://localhost:$T/t.bin" 2>&1)
[ "$out" = "403" ] && check "CONNECT к цели вне политики — 403" ok || check "политика CONNECT" bad "$out"
kill $SPID 2>/dev/null
P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
( echo Web_devH2Serve.Serve; sleep 60 ) | WEB_CONNECT=1 WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv7.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv7.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
curl -s -v --noproxy "" -p --proxy-http2 --proxy-insecure -x "https://127.0.0.1:$P" -o "$TMP/t2.bin" "http://127.0.0.1:$T/t.bin" 2>"$TMP/p2.log"
if cmp -s "$TMP/www/t.bin" "$TMP/t2.bin" && grep -qi "CONNECT tunnel: HTTP/2" "$TMP/p2.log"; then
	check "curl --proxy-http2 -p -x https:// (CONNECT по HTTP/2): 3 МБ через туннель" ok
else check "curl --proxy-http2" bad "$(grep -i 'http/2\|CONNECT\|< HTTP' "$TMP/p2.log" | head -5)"; fi
kill $WPID 2>/dev/null
[ $FAILS -eq 0 ] && echo "tests: failed 0" || { echo "tests: failed $FAILS"; exit 1; }

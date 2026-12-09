#!/bin/sh
# Динамическая таблица HPACK клиента WebH2Client против внешнего сервера с малым SETTINGS_HEADER_TABLE_SIZE (ADR 0179):
# nghttpd (nghttp2, строгий декодер: после уменьшения ждёт обновления размера) с --header-table-size 0, 64, 256 и 4096;
# порча WebH2Client.mutNoPeerLimit должна давать отказ nghttpd. Наш сервер (Web_devCompressServe, WEB_HTAB) с малой
# таблицей — против h2load (nghttp2) и против нашего клиента. Печатает байты заголовков на 100 одинаковых запросов.
#
#   tools/iso.sh tools/test-web-hpack.sh
set -u
. "$(dirname "$0")/env.sh"
NG="${NGHTTP2_HOME:-$HOME/.local/nghttp2}"
[ -x "$NG/bin/nghttpd" ] && [ -x "$NG/bin/h2load" ] || { echo "SKIP test-web-hpack: нет nghttpd/h2load в $NG"; exit 0; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush Taskarch Tasks AsyncIO WebHttp WebDeflate WebZstd WebBrotliDict WebBrotli WebEncoding Os LinOs WebServer WebTls WebHpack WebH2 WebWs WebWsDeflate WebWsServer WebH2Client WebClient CryptoSHA1 CryptoBase64 Web_devCompressServe >/tmp/web-hpack-build.log 2>&1 || { tail -20 /tmp/web-hpack-build.log >&2; exit 2; }
TMP=$(mktemp -d); SPID=""
trap 'kill $SPID 2>/dev/null; rm -rf "$TMP"' EXIT
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
freeport() { python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }
waitport() { i=0; while ! python3 -c "import socket;socket.create_connection(('127.0.0.1',$1),0.2)" 2>/dev/null && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done; }
fetch() { ( echo Web_devCompressServe.FetchH2N ) | FETCH_URL="$1" FETCH_N=100 FETCH_MUT="${2:-0}" BB_KERNEL=active "$BB/tools/run64.sh" 2>&1 | grep '^h2n'; }
mkdir -p "$TMP/www"; printf 'hello' > "$TMP/www/hello"
for t in 0 64 256 4096; do
	P=$(freeport)
	"$NG/bin/nghttpd" --no-tls -d "$TMP/www" --header-table-size=$t "$P" >"$TMP/ng$t.log" 2>&1 &
	SPID=$!; waitport "$P"
	out=$(fetch "http://127.0.0.1:$P/hello")
	echo "nghttpd --header-table-size=$t: $out"
	echo "$out" | grep -q '^h2n ok=100 ' && check "nghttpd таблица $t: 100 запросов нашего клиента" ok || check "nghttpd таблица $t" bad "$out"
	if [ "$t" -lt 4096 ]; then
		out=$(fetch "http://127.0.0.1:$P/hello" 1)
		echo "$out" | grep -q '^h2n ok=100 ' && check "порча mutNoPeerLimit, таблица $t" bad "nghttpd принял: $out" || check "порча mutNoPeerLimit отвергнута nghttpd (таблица $t): $out" ok
	fi
	kill $SPID 2>/dev/null; wait $SPID 2>/dev/null; SPID=""
done
for t in 0 64; do
	P=$(freeport)
	( echo Web_devCompressServe.Serve; sleep 60 ) | WEB_HTAB=$t WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv$t.log" 2>&1 &
	SPID=$!
	i=0; while ! grep -q ready "$TMP/srv$t.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
	out=$("$NG/bin/h2load" -n 200 -c 2 -m 4 "http://127.0.0.1:$P/small" 2>&1)
	echo "$out" | grep -q "200 succeeded, 0 failed" && check "h2load против нашего сервера, таблица $t: 200 запросов" ok || check "h2load таблица $t" bad "$(echo "$out" | tail -5)"
	out=$(fetch "http://127.0.0.1:$P/small")
	echo "наш сервер WEB_HTAB=$t: $out"
	echo "$out" | grep -q '^h2n ok=100 ' && check "наш клиент против нашего сервера, таблица $t" ok || check "наш клиент/сервер таблица $t" bad "$out"
	kill $SPID 2>/dev/null; wait $SPID 2>/dev/null; SPID=""
done
echo "== test-web-hpack: провалов $FAILS"
[ "$FAILS" -eq 0 ]

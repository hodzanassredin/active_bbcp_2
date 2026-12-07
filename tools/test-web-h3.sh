#!/bin/sh
# HTTP/3 нашего сервера (Web_devH3Serve: WebQuic + WebH3 на UDP) против независимой реализации aioquic
# (tools/h3-check.py) и, если curl собран с HTTP/3, против curl --http3.
#
#   BB_KERNEL=active tools/iso.sh tools/test-web-h3.sh
#
# aioquic: uv venv ~/.local/aioquic-venv && VIRTUAL_ENV=~/.local/aioquic-venv uv pip install aioquic (не системно).
# curl --http3: нужен curl с ngtcp2/nghttp3 (curl --version показывает HTTP3); системный curl 8.5.0 Ubuntu собран без него,
# берётся $CURL или ~/.local/curl-h3/bin/curl. С curl: /hello, поток /sse, загрузка 2 МБ потоком в /up, /hdr дважды одним
# соединением (QPACK nghttp3).
set -u
. "$(dirname "$0")/env.sh"
[ -x "$INTERP" ] || { echo "test-web-h3: нет $INTERP" >&2; exit 2; }
PY="${AIOQUIC_PYTHON:-$HOME/.local/aioquic-venv/bin/python}"
[ -x "$PY" ] || { echo "SKIP test-web-h3: нет $PY (uv venv ~/.local/aioquic-venv; uv pip install aioquic)"; exit 0; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush WebHttp WebMultipart WebServer WebHpack WebQuicWire WebQuicCrypto WebQuic WebQpack WebH3 LinQuicUdp LinQuicServer Web_devH3Serve >/tmp/web-h3-build.log 2>&1 || { tail -20 /tmp/web-h3-build.log >&2; exit 2; }
TMP=$(mktemp -d); SPID=""; trap '[ -n "$SPID" ] && kill $SPID 2>/dev/null; rm -rf "$TMP"' EXIT
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
start() { # $1 — команда Oberon
	P=$(python3 -c 'import socket;s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM);s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
	( echo "$1"; sleep 120 ) | WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv.log" 2>&1 &
	SPID=$!
	i=0; while ! grep -q ready "$TMP/srv.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
}
start Web_devH3Serve.Serve
out=$("$PY" "$BB/tools/h3-check.py" "$P" 2>&1); rc=$?
echo "$out"
[ $rc -eq 0 ] || FAILS=$((FAILS+1))
kill $SPID 2>/dev/null; SPID=""
start Web_devH3Serve.ServeRetry
out=$("$PY" "$BB/tools/h3-check.py" "$P" 2>&1); rc=$?
echo "$out" | sed 's/^PASS /PASS [Retry] /; s/^FAIL /FAIL [Retry] /'
[ $rc -eq 0 ] || FAILS=$((FAILS+1))
kill $SPID 2>/dev/null; SPID=""
# хвосты QUIC (ADR 0141): обновление ключей, миграция, 0-RTT — tools/quic-check.py (aioquic без asyncio)
start Web_devH3Serve.Serve
out=$("$PY" "$BB/tools/quic-check.py" "$P" ${QUIC_CHECK_ARGS:-} 2>&1); rc=$?
echo "$out" | sed 's/^PASS /PASS [quic] /; s/^FAIL /FAIL [quic] /'
[ $rc -eq 0 ] || FAILS=$((FAILS+1))
kill $SPID 2>/dev/null; SPID=""
CURL="${CURL:-$HOME/.local/curl-h3/bin/curl}"; [ -x "$CURL" ] || CURL=curl
if "$CURL" --version | grep -qi http3; then
	start Web_devH3Serve.Serve
	C="$CURL -k -s --http3-only --resolve localhost:$P:127.0.0.1"
	out=$($C -w ' %{http_version}' "https://localhost:$P/hello" 2>&1)
	[ "$out" = "Hello h3 3" ] && check "curl --http3 /hello" ok || check "curl --http3" bad "$out"
	out=$($C "https://localhost:$P/sse" 2>&1 | tr '\n' ' ')
	[ "$out" = "tick 0 tick 1 tick 2 tick 3 tick 4 " ] && check "curl --http3 /sse потоком" ok || check "curl /sse" bad "$out"
	head -c 2000000 /dev/urandom >"$TMP/up.bin"
	out=$($C --data-binary @"$TMP/up.bin" "https://localhost:$P/up" 2>&1)
	[ "$out" = "got 2000000" ] && check "curl --http3 POST /up 2 МБ" ok || check "curl /up" bad "$out"
	out=$($C -H 'Transfer-Encoding: chunked' --data-binary @"$TMP/up.bin" "https://localhost:$P/up" 2>&1)
	[ "$out" = "got 2000000" ] && check "curl --http3 POST /up без длины" ok || check "curl /up без длины" bad "$out"
	out=$($C -D - "https://localhost:$P/hdr" "https://localhost:$P/hdr" 2>&1 | grep -ci '^x-trace: abcdefgh')
	[ "$out" = "2" ] && check "curl --http3 /hdr дважды (QPACK)" ok || check "curl /hdr" bad "$out"
	kill $SPID 2>/dev/null; SPID=""
else
	echo "SKIP curl --http3: curl без HTTP/3 (системный Ubuntu); внешняя сверка — aioquic выше"
fi
[ $FAILS -eq 0 ] && echo "tests: failed 0" || { echo "tests: failed $FAILS"; exit 1; }

#!/bin/sh
# permessage-deflate (RFC 7692, ADR 0131) против внешних реализаций:
#  - python websockets (zlib) как клиент нашего сервера Web_devWsEcho (WS_DEFLATE=6): размеры 0..1 МБ, параметры согласования,
#    фрагменты, параллельные соединения (tools/ws-deflate-check.py client);
#  - наш клиент WebWsClient (Web_devWsDeflateCli) против эхо-сервера python websockets со сжатием;
#  - WebSocket по h2 со сжатием проверяет tools/test-web-h2.sh (libnghttp2 + zlib).
#
#   BB_KERNEL=active tools/iso.sh tools/test-web-ws-deflate.sh
set -u
. "$(dirname "$0")/env.sh"
[ -x "$INTERP" ] || { echo "test-web-ws-deflate: нет $INTERP" >&2; exit 2; }
python3 -c 'import websockets' 2>/dev/null || { echo "SKIP test-web-ws-deflate: нужен python3 websockets"; exit 0; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush Taskarch Tasks AsyncIO WebHttp WebDeflate WebZstd WebBrotliDict WebBrotli WebEncoding WebMultipart WebServer WebTls WebWs WebWsDeflate WebWsServer WebWsClient CryptoSHA1 CryptoBase64 Web_devWsEcho Web_devWsDeflateCli >/tmp/web-wsdef-build.log 2>&1 || { tail -20 /tmp/web-wsdef-build.log >&2; exit 2; }
TMP=$(mktemp -d); trap 'kill $SPID $PYPID 2>/dev/null; rm -rf "$TMP"' EXIT
SPID=""; PYPID=""
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
freeport() { python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }
HERE="$(cd "$(dirname "$0")" && pwd)"
# 1. python websockets -> наш сервер (с переносом окна и без)
for mode in takeover notakeover; do
	P=$(freeport); T=1; [ $mode = notakeover ] && T=0
	( echo Web_devWsEcho.Serve; sleep 150 ) | WS_DEFLATE=6 WS_TAKEOVER=$T WS_MAX=8000000 WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv-$mode.log" 2>&1 &
	SPID=$!
	i=0; while ! grep -q ready "$TMP/srv-$mode.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
	out=$(python3 "$HERE/ws-deflate-check.py" client "$P" 2>&1)
	echo "$out" | grep -v "^PASS" | grep -v "^tests:" | sed "s/^/  [$mode] /"
	echo "$out" | grep -q "tests: failed 0" && check "python websockets (zlib) -> наш сервер, сервер $mode: $(echo "$out" | grep -c '^PASS') проверок" ok || check "python websockets -> сервер ($mode)" bad "$(echo "$out" | grep -v '^PASS' | head -5)"
	kill $SPID 2>/dev/null; SPID=""
done
# 2. наш клиент -> python websockets со сжатием
for v in "WS_NOCTX=0 WS_BITS=0" "WS_NOCTX=1 WS_BITS=0" "WS_NOCTX=0 WS_BITS=9"; do
	P=$(freeport)
	WS_CHECK_SECONDS=60 python3 "$HERE/ws-deflate-check.py" server "$P" >"$TMP/py.log" 2>&1 &
	PYPID=$!
	i=0; while ! grep -q ready "$TMP/py.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
	out=$(echo Web_devWsDeflateCli.Run | env $v WS_URL="ws://127.0.0.1:$P/" BB_KERNEL=active "$BB/tools/run64.sh" 2>&1)
	echo "$out" | grep -q "tests: failed 0" && check "наш клиент -> python websockets со сжатием ($v)" ok || check "клиент -> python websockets ($v)" bad "$(echo "$out" | grep -v '^PASS' | head -5)"
	kill $PYPID 2>/dev/null; PYPID=""
done
[ $FAILS -eq 0 ] && echo "tests: failed 0" || { echo "tests: failed $FAILS"; exit 1; }

#!/bin/sh
# WebTransport по HTTP/3 нашего сервера (Web_devWtServe: WebQuic + WebH3 + WebH3Transport на UDP) против независимой реализации
# aioquic (tools/wt-check.py). Chrome headless — tools/wt-chrome.sh.
#
#   BB_KERNEL=active tools/iso.sh tools/test-web-wt.sh
#
# Chrome: tools/wt-chrome.sh.
# aioquic: uv venv ~/.local/aioquic-venv && VIRTUAL_ENV=~/.local/aioquic-venv uv pip install aioquic (не системно).
set -u
. "$(dirname "$0")/env.sh"
[ -x "$INTERP" ] || { echo "test-web-wt: нет $INTERP" >&2; exit 2; }
PY="${AIOQUIC_PYTHON:-$HOME/.local/aioquic-venv/bin/python}"
[ -x "$PY" ] || { echo "SKIP test-web-wt: нет $PY (uv venv ~/.local/aioquic-venv; uv pip install aioquic)"; exit 0; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush WebHttp WebMultipart WebServer WebHpack WebQuicWire WebQuicCrypto WebQuic WebQpack WebH3 WebTransport WebH3Transport LinQuicUdp LinQuicServer Web_devWtServe >/tmp/web-wt-build.log 2>&1 || { tail -20 /tmp/web-wt-build.log >&2; exit 2; }
TMP=$(mktemp -d); SPID=""; trap '[ -n "$SPID" ] && kill $SPID 2>/dev/null; rm -rf "$TMP"' EXIT
P=$(python3 -c 'import socket;s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM);s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
( echo "Web_devWtServe.Serve"; sleep 120 ) | WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
grep -q ready "$TMP/srv.log" || { echo "test-web-wt: сервер не поднялся"; cat "$TMP/srv.log"; echo "tests: failed 1"; exit 1; }
out=$("$PY" "$BB/tools/wt-check.py" "$P" 2>&1); rc=$?
echo "$out"
if [ $rc -ne 0 ]; then echo "--- журнал сервера ---"; tail -30 "$TMP/srv.log"; echo "tests: failed 1"; exit 1; fi
echo "tests: failed 0"

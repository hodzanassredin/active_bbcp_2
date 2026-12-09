#!/bin/sh
# Autobahn|Testsuite (fuzzingclient, docker crossbario/autobahn-testsuite, сеть хоста) против нашего сервера
# Web_devWsEcho со сжатием permessage-deflate (RFC 7692, ADR 0131): разделы 12.* и 13.* (по умолчанию), либо кейсы аргументами.
# Нет docker или образа — SKIP. Успех — все кейсы OK/NON-STRICT/INFORMATIONAL (сводка tools/web-bench/ws-autobahn-summary.py).
#
#   [WS_TAKEOVER=0] tools/test-ws-autobahn.sh ["12.*" "13.*" ...]   (WS_TAKEOVER=0 — сервер без переноса окна)
# Журналы и отчёт — .work/logs/autobahn/.
set -u
BB=$(cd "$(dirname "$0")/.." && pwd)
cd "$BB"
IMG=crossbario/autobahn-testsuite
command -v docker >/dev/null 2>&1 || { echo "SKIP test-ws-autobahn: нет docker"; exit 0; }
docker image inspect "$IMG" >/dev/null 2>&1 || { echo "SKIP test-ws-autobahn: нет образа $IMG (docker pull $IMG)"; exit 0; }
CASES=${*:-"12.* 13.*"}
OUT="$BB/.work/logs/autobahn"; rm -rf "$OUT/reports"; mkdir -p "$OUT/reports"
P=$(python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])')
CASES_JSON=$(for c in $CASES; do printf '"%s",' "$c"; done | sed 's/,$//')
cat > "$OUT/fuzzingclient.json" <<JSON
{ "outdir": "/reports", "servers": [ { "agent": "abb", "url": "ws://127.0.0.1:$P" } ],
  "cases": [ $CASES_JSON ], "exclude-cases": [], "exclude-agent-cases": {} }
JSON
NAME="abb-autobahn-$$"
FIFO="$OUT/stdin.fifo"; rm -f "$FIFO"; mkfifo "$FIFO"
SPID=""
cleanup() {
	docker rm -f "$NAME" >/dev/null 2>&1
	exec 3>&- 2>/dev/null
	[ -n "$SPID" ] && kill "$SPID" 2>/dev/null
	rm -f "$FIFO"
}
trap cleanup EXIT INT TERM
BB_KERNEL=active "$BB/tools/go64.sh" WebDeflate WebWs WebWsDeflate WebWsServer Web_devWsEcho >"$OUT/build.log" 2>&1 || { tail -20 "$OUT/build.log" >&2; exit 2; }
WS_DEFLATE=6 WS_TAKEOVER=${WS_TAKEOVER:-1} WEB_PORT=$P BB_KERNEL=active tools/run64.sh < "$FIFO" > "$OUT/server.log" 2>&1 &
SPID=$!
exec 3> "$FIFO"
echo Web_devWsEcho.Serve >&3
i=0; while ! grep -q "ready" "$OUT/server.log" && [ $i -lt 100 ]; do sleep 0.2; i=$((i+1)); done
grep -q ready "$OUT/server.log" || { echo "FAIL test-ws-autobahn: сервер не поднялся"; tail -5 "$OUT/server.log"; exit 1; }
docker run --rm --name "$NAME" --network host -u "$(id -u):$(id -g)" -v "$OUT/fuzzingclient.json:/config/fuzzingclient.json:ro" -v "$OUT/reports:/reports" \
	"$IMG" wstest -m fuzzingclient -s /config/fuzzingclient.json > "$OUT/wstest.log" 2>&1
rc=$?
[ -f "$OUT/reports/index.json" ] || { echo "FAIL test-ws-autobahn: нет отчёта (wstest $rc)"; tail -5 "$OUT/wstest.log"; exit 1; }
python3 "$BB/tools/web-bench/ws-autobahn-summary.py" "$OUT/reports/index.json" | tee "$OUT/summary.txt"
bad=$(grep -c "^   " "$OUT/summary.txt")
echo "tests: failed $bad"
[ "$bad" -eq 0 ]

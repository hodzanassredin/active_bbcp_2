#!/bin/sh
# Проверка WebSocket-сервера набором Autobahn|Testsuite (fuzzingclient, docker, сеть хоста).
#
#   tools/web-bench/ws-autobahn.sh [кейсы, по умолчанию "1.* 2.* 3.* 4.* 5.* 6.* 7.* 9.* 10.*"]
#
# Сервер — Web_devWsEcho на порту 19001 (ядро active), отчёт — .work/autobahn/reports/servers/index.json.
# 12.* и 13.* (permessage-deflate) исключены: сервер Endpoint по умолчанию без расширения (ADR 0131); включить —
# WS_DEFLATE у Web_devWsEcho и убрать исключение.
set -u
BB=$(cd "$(dirname "$0")/../.." && pwd)
cd "$BB"
CASES=${*:-"1.* 2.* 3.* 4.* 5.* 6.* 7.* 9.* 10.*"}
OUT="$BB/.work/autobahn"; mkdir -p "$OUT/reports"
CASES_JSON=$(for c in $CASES; do printf '"%s",' "$c"; done | sed 's/,$//')
cat > "$OUT/fuzzingclient.json" <<JSON
{ "outdir": "/reports", "servers": [ { "agent": "abb", "url": "ws://127.0.0.1:19001" } ],
  "cases": [ $CASES_JSON ], "exclude-cases": [ "12.*", "13.*" ], "exclude-agent-cases": {} }
JSON
# сервер читает команды из fifo; закрыли fifo (exec 3>&-) — консоль получила конец ввода и вышла;
# запасной путь — kill по pid, найденному по порту (чужие процессы не трогаем)
FIFO="$OUT/stdin.fifo"; rm -f "$FIFO"; mkfifo "$FIFO"
WEB_PORT=19001 BB_KERNEL=active tools/run64.sh < "$FIFO" > "$OUT/server.log" 2>&1 &
exec 3> "$FIFO"
echo Web_devWsEcho.Serve >&3
i=0; while ! grep -q "ready" "$OUT/server.log" && [ $i -lt 100 ]; do sleep 0.2; i=$((i+1)); done
docker run --rm --network host -v "$OUT/fuzzingclient.json:/config/fuzzingclient.json" -v "$OUT/reports:/reports" \
	crossbario/autobahn-testsuite wstest -m fuzzingclient -s /config/fuzzingclient.json > "$OUT/wstest.log" 2>&1
echo "wstest exit $?"
exec 3>&-
sleep 1
SPID=$(ss -ltnp 2>/dev/null | grep ":19001 " | sed -n 's/.*pid=\([0-9]*\).*/\1/p' | head -1)
[ -n "$SPID" ] && kill "$SPID"
tail -3 "$OUT/wstest.log"

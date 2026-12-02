#!/bin/sh
# Замер N простаивающих WebSocket на ядре active: tools/web-bench/ws-idle.sh 1000 10000 50000 100000
# Сервер и клиент — в своём сетевом пространстве (как techempower.sh).
BB=$(cd "$(dirname "$0")/../.." && pwd)
exec unshare -rmnpf --mount-proc sh -c '
	mount -t tmpfs tmpfs /tmp
	ip link set lo up
	sysctl -qw net.ipv4.ip_local_port_range="1024 65535" net.core.somaxconn=65535 net.ipv4.tcp_max_syn_backlog=65535 >/dev/null 2>&1
	ulimit -n 1048576
	cd "$0"
	( echo Web_devWsEcho.Serve; sleep 100000 ) | WEB_PORT=19001 WS_PING=0 WS_IDLE=3600000 BB_KERNEL=active tools/run64.sh > /tmp/srv.log 2>&1 &
	i=0; while ! grep -q ready /tmp/srv.log && [ $i -lt 100 ]; do sleep 0.2; i=$((i+1)); done
	pid=$(pgrep -f "active/blackbox-console\$" | head -1)
	python3 tools/web-bench/ws-idle.py 19001 $pid "$@"
	kill $pid $(pgrep -x sleep) 2>/dev/null; exit 0
' "$BB" "$@"

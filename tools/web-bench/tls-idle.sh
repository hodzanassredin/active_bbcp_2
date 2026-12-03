#!/bin/sh
# Замер N простаивающих HTTPS (Web_devBench) или, с MODE=ws, wss (Web_devWsEcho): tools/web-bench/tls-idle.sh 100 1000 5000
BB=$(cd "$(dirname "$0")/../.." && pwd)
D=$BB/.work/tlsweb; mkdir -p "$D"
[ -f "$D/ec.pem" ] || openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout "$D/ec.key" -out "$D/ec.pem" -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost" -days 30 >/dev/null 2>&1
export MODE=${MODE:-http}
exec unshare -rmnpf --mount-proc sh -c '
	mount -t tmpfs tmpfs /tmp
	ip link set lo up
	sysctl -qw net.ipv4.ip_local_port_range="1024 65535" net.core.somaxconn=65535 net.ipv4.tcp_max_syn_backlog=65535 >/dev/null 2>&1
	ulimit -n 1048576
	cd "$0"; D=$1; shift
	if [ "$MODE" = ws ]; then mod=Web_devWsEcho; flag=--ws; else mod=Web_devBench; flag=; fi
	( echo $mod.Serve; sleep 100000 ) | WEB_PORT=18080 WS_PING=0 WS_IDLE=3600000 WEB_TLS_CERT=$D/ec.pem WEB_TLS_KEY=$D/ec.key BB_KERNEL=active tools/run64.sh > /tmp/srv.log 2>&1 &
	i=0; while ! grep -q ready /tmp/srv.log && [ $i -lt 100 ]; do sleep 0.2; i=$((i+1)); done
	pid=$(pgrep -f "active/blackbox-console\$" | head -1)
	python3 tools/web-bench/tls-idle.py 18080 $pid $flag "$@"
	kill $pid $(pgrep -x sleep) 2>/dev/null; exit 0
' "$BB" "$D" "$@"

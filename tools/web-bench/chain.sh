#!/bin/sh
# Замер WebChain против голого WebServer (ADR 0091): /json и /users/42 через таблицу маршрутов и цепочку
# против /bare/json и /bare/users/42 обычными WebServer.Handle. Клиент — tools/web-bench/load (.work/web-load).
#
#   tools/web-bench/chain.sh [повторов] [секунд] [соединений]
#
# Сервер и клиент — в своём сетевом пространстве (unshare -n -p), как у techempower.sh.
set -u
BB=$(cd "$(dirname "$0")/../.." && pwd)
reps=${1:-3}; secs=${2:-6}; conns=${3:-64}
exec unshare -rmnpf --mount-proc sh -c '
	mount -t tmpfs tmpfs /tmp
	ip link set lo up
	sysctl -qw net.ipv4.ip_local_port_range="1024 65535" net.core.somaxconn=65535 >/dev/null 2>&1
	ulimit -n 1048576
	cd "$0"; reps=$1; secs=$2; conns=$3
	( echo Web_devBenchChain.Serve; sleep 100000 ) | WEB_PORT=18080 BB_KERNEL=active tools/run64.sh > /tmp/srv.log 2>&1 &
	i=0; while ! grep -q ready /tmp/srv.log && [ $i -lt 100 ]; do sleep 0.2; i=$((i+1)); done
	pid=$(pgrep -f "active/blackbox-console\$" | head -1)
	[ -n "$pid" ] || { echo "нет процесса сервера"; cat /tmp/srv.log; exit 1; }
	for p in /plaintext /bare/json /json /bare/users/42 /users/42; do
		r=0; while [ $r -lt $reps ]; do
			.work/web-load -addr 127.0.0.1:18080 -path $p -c $conns -pipe 1 -d $secs -warm 2 -pid $pid -label "$p" -srcips 4
			r=$((r+1))
		done
	done
	kill $pid $(pgrep -x sleep) 2>/dev/null; exit 0
' "$BB" "$reps" "$secs" "$conns"

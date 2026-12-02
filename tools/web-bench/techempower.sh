#!/bin/sh
# Сравнение серверов по методике TechEmpower (раунд 23): plaintext (конвейер 16,
# 256..16384 соединений) и json (16..512 соединений), loopback, одна машина.
#
#   tools/web-bench/techempower.sh <abb|gonet|gofast|rust> <число нитей> [повторов] [секунд]
#
# Сервер и клиент — в своём сетевом пространстве (unshare -n -p), чтобы не влиять на хост.
# Нужно: .work/web-load, .work/web-gonet, .work/web-gofast, .work/rust-target/release/webbench-minihttp
# (сборка — tools/web-bench/README в журнале docs/current-tasks.md), для abb — go64.sh Web_devBench.
set -u
BB=$(cd "$(dirname "$0")/../.." && pwd)
kind=$1; procs=$2; reps=${3:-3}; secs=${4:-6}
exec unshare -rmnpf --mount-proc sh -c '
	mount -t tmpfs tmpfs /tmp
	ip link set lo up
	sysctl -qw net.ipv4.ip_local_port_range="1024 65535" net.core.somaxconn=65535 net.ipv4.tcp_max_syn_backlog=65535 >/dev/null 2>&1
	ulimit -n 1048576
	cd "$0"; kind=$1; procs=$2; reps=$3; secs=$4
	case "$kind" in
		abb) ( echo Web_devBench.Serve; sleep 100000 ) | WEB_PORT=18080 BB_KERNEL=active tools/run64.sh > /tmp/srv.log 2>&1 & ;;
		gonet) GOMAXPROCS=$procs .work/web-gonet -addr 127.0.0.1:18080 > /tmp/srv.log 2>&1 & ;;
		gofast) GOMAXPROCS=$procs .work/web-gofast -addr 127.0.0.1:18080 > /tmp/srv.log 2>&1 & ;;
		rust) .work/rust-target/release/webbench-minihttp 127.0.0.1:18080 $procs > /tmp/srv.log 2>&1 & ;;
	esac
	i=0; while ! grep -q ready /tmp/srv.log && [ $i -lt 100 ]; do sleep 0.2; i=$((i+1)); done
	if [ "$kind" = abb ]; then pid=$(pgrep -f "active/blackbox-console\$" | head -1); else pid=$(pgrep -f "web-go|webbench-minihttp" | head -1); fi
	[ -n "$pid" ] || { echo "нет процесса сервера"; cat /tmp/srv.log; exit 1; }
	for cfg in "/plaintext 256 16" "/plaintext 1024 16" "/plaintext 4096 16" "/plaintext 16384 16" "/json 16 1" "/json 64 1" "/json 256 1" "/json 512 1"; do
		set -- $cfg
		case "$1" in ${ONLY:-*}) ;; *) continue;; esac
		r=0; while [ $r -lt $reps ]; do
			.work/web-load -addr 127.0.0.1:18080 -path $1 -c $2 -pipe $3 -d $secs -warm 2 -pid $pid -label "$kind-$procs" -srcips 4
			r=$((r+1))
		done
	done
	kill $pid $(pgrep -x sleep) 2>/dev/null; exit 0
' "$BB" "$kind" "$procs" "$reps" "$secs"

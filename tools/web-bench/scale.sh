#!/bin/sh
# Замер простаивающих соединений (ADR «HTTP: задачи или акторы»).
#
#   tools/web-bench/scale.sh <task|codec> <стек, байт|0> <slab 0|1> <N> [метка]
#
# Сервер Web_devScale и клиент tools/web-bench/scale/main.go — разные процессы в
# своих пространствах сети и процессов (unshare -n -p: свой conntrack, свой
# диапазон портов, pgrep и kill видят только своих; на хост ничего не влияет).
# Нужно: tools/build64.sh --kernel active, go64.sh Web_devScale и клиент:
#   go build -o .work/web-scale tools/web-bench/scale/main.go
set -u
BB=$(cd "$(dirname "$0")/../.." && pwd)
mode=$1; stack=$2; slab=$3; n=$4; label=${5:-$mode-$stack-$slab}
exec unshare -rmnpf --mount-proc sh -c '
	mount -t tmpfs tmpfs /tmp
	ip link set lo up
	sysctl -qw net.ipv4.ip_local_port_range="1024 65535" net.core.somaxconn=65535 \
		net.ipv4.tcp_max_syn_backlog=65535 >/dev/null 2>&1
	ulimit -n 1048576
	cd "$0"
	log=$(mktemp)
	( echo Web_devScale.Serve; sleep 100000 ) | WEB_MODE="$1" WEB_STACK="$2" WEB_SLAB="$3" BB_KERNEL=active tools/run64.sh > "$log" 2>&1 &
	i=0; while ! grep -q "ready" "$log" && [ $i -lt 100 ]; do sleep 0.2; i=$((i+1)); done
	pid=$(pgrep -f "active/blackbox-console$" | head -1)
	[ -n "$pid" ] || { echo "нет процесса сервера"; cat "$log"; exit 1; }
	.work/web-scale -n "$4" -pid "$pid" -label "$5" -srcips ${SRCIPS:-24} -samples ${SAMPLES:-3000}
	grep -q "TRAP REPORT" "$log" && head -60 "$log"
	kill $pid; kill $(pgrep -x sleep) 2>/dev/null; exit 0
' "$BB" "$mode" "$stack" "$slab" "$n" "$label"

#!/bin/sh
# HTTPS plaintext/json: abb (Web_devBench + WebTls) против gofast (fasthttp + crypto/tls), loopback в своём netns.
#
#   tools/web-bench/https.sh <abb|gofast> <нитей> [повторов] [секунд]
# Сертификат ECDSA P-256 создаётся в .work/tlsweb (openssl). Соединения открываются до замера, рукопожатия не в счёт.
set -u
BB=$(cd "$(dirname "$0")/../.." && pwd)
kind=$1; procs=$2; reps=${3:-3}; secs=${4:-6}
D=$BB/.work/tlsweb; mkdir -p "$D"
[ -f "$D/ec.pem" ] || openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout "$D/ec.key" -out "$D/ec.pem" -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost" -days 30 >/dev/null 2>&1
exec unshare -rmnpf --mount-proc sh -c '
	mount -t tmpfs tmpfs /tmp
	ip link set lo up
	sysctl -qw net.ipv4.ip_local_port_range="1024 65535" net.core.somaxconn=65535 >/dev/null 2>&1
	ulimit -n 1048576
	cd "$0"; kind=$1; procs=$2; reps=$3; secs=$4; D=$5
	case "$kind" in
		abb) ( echo Web_devBench.Serve; sleep 100000 ) | WEB_PORT=18080 WEB_TLS_CERT=$D/ec.pem WEB_TLS_KEY=$D/ec.key BB_KERNEL=active tools/run64.sh > /tmp/srv.log 2>&1 & ;;
		gofast) GOMAXPROCS=$procs .work/web-gofast -addr 127.0.0.1:18080 -cert $D/ec.pem -key $D/ec.key > /tmp/srv.log 2>&1 & ;;
	esac
	i=0; while ! grep -q ready /tmp/srv.log && [ $i -lt 100 ]; do sleep 0.2; i=$((i+1)); done
	if [ "$kind" = abb ]; then pid=$(pgrep -f "active/blackbox-console\$" | head -1); else pid=$(pgrep -f "web-gofast" | head -1); fi
	[ -n "$pid" ] || { echo "нет процесса сервера"; cat /tmp/srv.log; exit 1; }
	for cfg in "/plaintext 256 16" "/plaintext 1024 16" "/json 64 1" "/json 256 1"; do
		set -- $cfg
		case "$1" in ${ONLY:-*}) ;; *) continue;; esac
		r=0; while [ $r -lt $reps ]; do
			.work/web-load -tls -addr 127.0.0.1:18080 -path $1 -c $2 -pipe $3 -d $secs -warm 2 -pid $pid -label "$kind-$procs-tls" -srcips 4
			r=$((r+1))
		done
	done
	kill $pid $(pgrep -x sleep) 2>/dev/null; exit 0
' "$BB" "$kind" "$procs" "$reps" "$secs" "$D"

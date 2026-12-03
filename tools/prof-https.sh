#!/bin/sh
# Профиль сервера HTTPS под нагрузкой (выборочный профайлер tools/prof.sh): tools/prof-https.sh [путь] [соединений] [конвейер]
set -u
. "$(dirname "$0")/env.sh"
path=${1:-/plaintext}; conns=${2:-256}; pipe=${3:-16}
work="$BB/.work/prof"; mkdir -p "$work"
cc -O2 -shared -fPIC -o "$work/bbprof.so" "$BB/tools/prof/bbprof.c"
BB_KERNEL=active "$BB/tools/go64.sh" Dev_devProfMap >/dev/null
D=$BB/.work/tlsweb
rm -f "$work/f.fifo"; mkfifo "$work/f.fifo"
( cd "$INSTALL" && WEB_PORT=19444 WEB_TLS_CERT=$D/ec.pem WEB_TLS_KEY=$D/ec.key BBPROF_OUT="$work/samples.bin" BBPROF_US=200 LD_PRELOAD="$work/bbprof.so" \
	LD_LIBRARY_PATH="$INSTALL" "$INTERP" < "$work/f.fifo" > "$work/out.txt" 2>&1 ) &
exec 7> "$work/f.fifo"
echo Web_devBench.Serve >&7
sleep 3
"$BB/.work/web-load" -tls -addr 127.0.0.1:19444 -path $path -c $conns -pipe $pipe -d 8 -warm 2 -label prof
echo Dev_devProfMap.Map >&7
sleep 5
exec 7>&-
sleep 1
grep -v '^PROFMAP' "$work/out.txt" | tail -5
python3 "$BB/tools/prof/resolve.py" "$work/samples.bin" "$work/out.txt" 30

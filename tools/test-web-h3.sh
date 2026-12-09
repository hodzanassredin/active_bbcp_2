#!/bin/sh
# HTTP/3 нашего сервера (Web_devH3Serve: WebQuic + WebH3 на UDP) против независимой реализации aioquic
# (tools/h3-check.py) и, если curl собран с HTTP/3, против curl --http3.
#
#   BB_KERNEL=active tools/iso.sh tools/test-web-h3.sh
#   tools/iso.sh tools/test-web-h3.sh --world 32      # сервер на i386 (build/BB32LIN-active; сначала tools/test32.sh --kernel active)
#   tools/iso.sh tools/test-web-h3.sh --world win64   # сервер под wine (build/BB64WIN-active; сначала tools/test-win64.sh --kernel active)
#
# Сервер — WebQuicServer (ADR 0147) на Os: один исходник для трёх миров; клиенты (aioquic, curl) — на Linux.
#
# aioquic: uv venv ~/.local/aioquic-venv && VIRTUAL_ENV=~/.local/aioquic-venv uv pip install aioquic (не системно).
# 0-RTT curl: нужен curl с SSLS-EXPORT (--enable-ssls-export: сеанс QUIC в файле между запусками) — $CURL_SSLS или
# ~/.local/curl-h3-ssls/bin/curl; без него раздел пропускается.
# curl --http3: нужен curl с ngtcp2/nghttp3 (curl --version показывает HTTP3); системный curl 8.5.0 Ubuntu собран без него,
# берётся $CURL или ~/.local/curl-h3/bin/curl. С curl: /hello, поток /sse, загрузка 2 МБ потоком в /up, /hdr дважды одним
# соединением (QPACK nghttp3).
set -u
. "$(dirname "$0")/env.sh"
[ -x "$INTERP" ] || { echo "test-web-h3: нет $INTERP" >&2; exit 2; }
PY="${AIOQUIC_PYTHON:-$HOME/.local/aioquic-venv/bin/python}"
[ -x "$PY" ] || { echo "SKIP test-web-h3: нет $PY (uv venv ~/.local/aioquic-venv; uv pip install aioquic)"; exit 0; }
WORLD=64
case "${1:-}" in --world) WORLD="${2:-}"; shift 2;; esac
case "$WORLD" in
	64) BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush WebHttp WebMultipart WebServer WebHpack WebQuicWire WebQuicCrypto WebQuic WebQpack WebH3 Os LinOs WebQuicServer Web_devH3Serve >/tmp/web-h3-build.log 2>&1 || { tail -20 /tmp/web-h3-build.log >&2; exit 2; };;
	32) BB32="$BB/build/BB32LIN-active"
		[ -f "$BB32/Web_dev/Code/H3Serve.ocf" ] || { echo "test-web-h3: нет Web_devH3Serve в $BB32 (tools/test32.sh --kernel active)" >&2; exit 2; };;
	win64) WIN="$BB/build/BB64WIN-active"
		command -v wine >/dev/null 2>&1 || { echo "SKIP test-web-h3 --world win64: нет wine"; exit 0; }
		[ -f "$WIN/Web_dev/Code/H3Serve.ocf" ] || { echo "test-web-h3: нет Web_devH3Serve в $WIN (tools/test-win64.sh --kernel active)" >&2; exit 2; };;
	*) echo "test-web-h3: --world 64|32|win64" >&2; exit 2;;
esac
TMP=$(mktemp -d); SPID=""; trap 'stop; rm -rf "$TMP"' EXIT
stop() { # сервер и его конвейер (sleep, run64/wine): дети $SPID по pid, затем сам $SPID
	[ -n "$SPID" ] || return 0
	for c in $(pgrep -P "$SPID" 2>/dev/null); do pkill -P "$c" 2>/dev/null; kill "$c" 2>/dev/null; done
	kill "$SPID" 2>/dev/null; SPID=""
	[ "$WORLD" = win64 ] && WINEPREFIX="$BB/.work/wine64" wineserver -k 2>/dev/null
	return 0
}
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
# Порт, свободный и по UDP, и по TCP (ADR 0187): Web_devH3Alt слушает TCP на том же номере, а порт, свободный по UDP,
# бывает занят по TCP — например, сервером, оставшимся от чужого прогона.
freeport() {
	python3 -c '
import socket
while True:
	u=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); u.bind(("127.0.0.1",0)); p=u.getsockname()[1]
	t=socket.socket(socket.AF_INET,socket.SOCK_STREAM)
	try: t.bind(("127.0.0.1",p)); print(p); break
	except OSError: pass
	finally: t.close(); u.close()'
}
N=0
start() { # $1 — команда Oberon; KEEP_P=1 — тот же порт, что у прошлого сервера (сеанс curl привязан к хосту и порту).
	# Журнал каждого запуска — свой файл, созданный здесь, до фона (ADR 0187): перенаправление
	# `>файл &` выполняет фоновый потомок, и под нагрузкой он обнулял общий журнал позже первой проверки — цикл видел
	# «ready» прошлого сервера, а проверка после цикла — пустой файл.
	N=$((N+1)); LOG="$TMP/srv$N.log"; : >"$LOG"
	[ "${KEEP_P:-0}" = 1 ] || P=$(freeport); P2=$(freeport)
	case "$WORLD" in
	64) ( echo "$1"; sleep 120 ) | WEB_PORT=$P WEB_PORT2=$P2 BB_KERNEL=active "$BB/tools/run64.sh" >>"$LOG" 2>&1 &;;
	32) ( echo "$1"; sleep 120 ) | (cd "$BB32" && WEB_PORT=$P WEB_PORT2=$P2 LD_LIBRARY_PATH="$BB32" exec ./blackbox-console) >>"$LOG" 2>&1 &;;
	win64) ( echo "$1"; sleep 120 ) | (cd "$WIN" && WEB_PORT=$P WEB_PORT2=$P2 WINEPREFIX="$BB/.work/wine64" WINEARCH=win64 WINEDEBUG=-all \
			DISPLAY= WAYLAND_DISPLAY= exec wine ./blackbox-console.exe) >>"$LOG" 2>&1 &;;
	esac
	SPID=$!
	i=0; up=0	# одна проверка решает и выход из цикла, и вердикт; провал запуска входит в итог
	while [ $i -lt 300 ]; do grep -q ready "$LOG" && { up=1; break; }; sleep 0.2; i=$((i+1)); done
	[ $up -eq 1 ] || { echo "FAIL сервер ($WORLD) не поднялся за 60 с ($1):"; tail -5 "$LOG"; FAILS=$((FAILS+1)); }
}
start Web_devH3Serve.Serve
out=$("$PY" "$BB/tools/h3-check.py" "$P" 2>&1); rc=$?
echo "$out"
[ $rc -eq 0 ] || FAILS=$((FAILS+1))
stop
start Web_devH3Serve.ServeRetry
out=$("$PY" "$BB/tools/h3-check.py" "$P" 2>&1); rc=$?
echo "$out" | sed 's/^PASS /PASS [Retry] /; s/^FAIL /FAIL [Retry] /'
[ $rc -eq 0 ] || FAILS=$((FAILS+1))
stop
# хвосты QUIC (ADR 0145): обновление ключей, миграция, 0-RTT — tools/quic-check.py (aioquic без asyncio)
start Web_devH3Serve.Serve
out=$("$PY" "$BB/tools/quic-check.py" "$P" ${QUIC_CHECK_ARGS:-} 2>&1); rc=$?
echo "$out" | sed 's/^PASS /PASS [quic] /; s/^FAIL /FAIL [quic] /'
[ $rc -eq 0 ] || FAILS=$((FAILS+1))
stop
# stateless reset, preferred_address, disable_active_migration (ADR 0186) — второй сокет сервера на $P2
start Web_devH3Serve.ServePref
out=$("$PY" "$BB/tools/quic-check.py" "$P" --pref "$P2" 2>&1); rc=$?
echo "$out" | sed 's/^PASS /PASS [pref] /; s/^FAIL /FAIL [pref] /'
[ $rc -eq 0 ] || FAILS=$((FAILS+1))
stop
CURL="${CURL:-$HOME/.local/curl-h3/bin/curl}"; [ -x "$CURL" ] || CURL=curl
if "$CURL" --version | grep -qi http3; then
	start Web_devH3Serve.Serve
	C="$CURL -k -s -m 60 --http3-only --resolve localhost:$P:127.0.0.1"
	out=$($C -w ' %{http_version}' "https://localhost:$P/hello" 2>&1)
	[ "$out" = "Hello h3 3" ] && check "curl --http3 /hello" ok || check "curl --http3" bad "$out"
	out=$($C "https://localhost:$P/sse" 2>&1 | tr '\n' ' ')
	[ "$out" = "tick 0 tick 1 tick 2 tick 3 tick 4 " ] && check "curl --http3 /sse потоком" ok || check "curl /sse" bad "$out"
	head -c 2000000 /dev/urandom >"$TMP/up.bin"
	out=$($C --data-binary @"$TMP/up.bin" "https://localhost:$P/up" 2>&1)
	[ "$out" = "got 2000000" ] && check "curl --http3 POST /up 2 МБ" ok || check "curl /up" bad "$out"
	out=$($C -H 'Transfer-Encoding: chunked' --data-binary @"$TMP/up.bin" "https://localhost:$P/up" 2>&1)
	[ "$out" = "got 2000000" ] && check "curl --http3 POST /up без длины" ok || check "curl /up без длины" bad "$out"
	out=$($C -D - "https://localhost:$P/hdr" "https://localhost:$P/hdr" 2>&1 | grep -ci '^x-trace: abcdefgh')
	[ "$out" = "2" ] && check "curl --http3 /hdr дважды (QPACK)" ok || check "curl /hdr" bad "$out"
	stop
	# Alt-Svc (ADR 0171): HTTPS по TCP и h3 по UDP на одном порту. curl с HTTP/3 собран без nghttp2, по TCP идёт HTTP/1.1:
	# видит Alt-Svc, запоминает в файле --alt-svc, второй запрос сам ведёт по HTTP/3. Поле в HTTP/2 — системным curl --http2.
	# Только мир 64 (Web_devH3Alt собирается здесь же).
	if [ "$WORLD" = 64 ]; then
		BB_KERNEL=active "$BB/tools/go64.sh" WebTls WebH2 Web_devH2Client WebH2Client Web_devH2Tls Web_devH3Alt >>/tmp/web-h3-build.log 2>&1 || { tail -20 /tmp/web-h3-build.log >&2; exit 2; }
		start Web_devH3Alt.Serve
		A="$CURL -k -s -m 60 --alt-svc $TMP/altsvc.txt --resolve localhost:$P:127.0.0.1"
		out=$($A -D - -o /dev/null -w 'v%{http_version}' "https://localhost:$P/hello" 2>&1 | tr -d '\r' | grep -i '^alt-svc:\|^v')
		[ "$(echo $out)" = "Alt-Svc: h3=\":$P\"; ma=86400 v1.1" ] && check "Alt-Svc в ответе HTTP/1.1" ok || check "Alt-Svc HTTP/1.1" bad "$out"
		out=$($A -w '%{http_version}' -o /dev/null "https://localhost:$P/hello" 2>&1)
		[ "$out" = "3" ] && check "curl --alt-svc: второй запрос сам по HTTP/3" ok || check "переход на h3 по Alt-Svc" bad "$out"
		if curl --version | grep -q HTTP2; then
			out=$(curl -k -s -m 60 --http2 --resolve localhost:$P:127.0.0.1 -D - -o /dev/null -w 'v%{http_version}' "https://localhost:$P/hello" 2>&1 | tr -d '\r' | grep -i '^alt-svc:\|^v')
			[ "$(echo $out)" = "alt-svc: h3=\":$P\"; ma=86400 v2" ] && check "Alt-Svc в ответе HTTP/2 (системный curl)" ok || check "Alt-Svc HTTP/2" bad "$out"
		fi
		stop
	fi
else
	echo "SKIP curl --http3: curl без HTTP/3 (системный Ubuntu); внешняя сверка — aioquic выше"
fi
# 0-RTT внешним клиентом (ADR 0189): curl с сохранением сеанса QUIC между запусками (--ssl-sessions; сборка
# --enable-ssls-export, в curl -V — SSLS-EXPORT) и --tls-earlydata. Правду о приёме говорит сервер: /zero — «early N pkts M»
# (рукопожатий с принятым 0-RTT и разобранных в них пакетов 0-RTT); %{tls_earlydata} curl лишь печатается — curl 8.23 с
# ngtcp2 1.26/OpenSSL 3.5 называет отвергнутые ранние данные принятыми. Тикеты — из Serve; отказ — на сервере без ранних
# данных (ServeNoEarly) и с другим контекстом ранних данных (ServeDgram: DATAGRAM 1200 — другой отпечаток, RFC 9001, 4.6.2);
# сеанс curl привязан к порту, поэтому эти серверы встают на тот же порт. WEB_TLS_MUT — порчи CryptoTLS на сервере (биты
# mutations: 16 — mutEarlyOff, 65536 — mutNoEctx), чтобы показать, что проверка их ловит.
CURL0="${CURL_SSLS:-$HOME/.local/curl-h3-ssls/bin/curl}"; [ -x "$CURL0" ] || CURL0="$CURL"
if "$CURL0" --version | grep -q SSLS-EXPORT && "$CURL0" --version | grep -qi http3; then
	z() { # $1 — файл сеанса, дальше — аргументы curl: тело и « ed=N»
		f=$1; shift
		"$CURL0" -k -s -m 60 --http3-only --resolve "localhost:$P:127.0.0.1" --tls-earlydata --ssl-sessions "$TMP/$f" \
			-w ' ed=%{tls_earlydata}' "$@" 2>&1
	}
	zero() { "$CURL0" -k -s -m 60 --http3-only --resolve "localhost:$P:127.0.0.1" "https://localhost:$P/zero" 2>&1; }
	start Web_devH3Serve.Serve
	out=$(z s0 "https://localhost:$P/hello"); n=$(zero)
	[ "$out" = "Hello h3 ed=0" ] && [ "$n" = "early 0 pkts 0" ] && check "curl 0-RTT: первый запуск — полное рукопожатие, тикет сохранён" ok \
		|| check "curl 0-RTT первый" bad "$out / $n"
	cp "$TMP/s0" "$TMP/s1"; cp "$TMP/s0" "$TMP/s2"; cp "$TMP/s0" "$TMP/s3"
	out=$(z s1 "https://localhost:$P/hello"); n=$(zero)
	case "$n" in "early 1 pkts "[1-9]*) r=ok;; *) r=bad;; esac
	[ "${out% ed=*}" = "Hello h3" ] && [ $r = ok ] && check "curl 0-RTT: GET /hello в ранних данных, сервер принял ($n; curl: ${out##* })" ok \
		|| check "curl 0-RTT GET" bad "$out / $n"
	head -c 3000 /dev/urandom >"$TMP/u3k"
	out=$(z s1 --data-binary @"$TMP/u3k" "https://localhost:$P/up"); n=$(zero)
	case "$n" in "early 2 pkts "[1-9]*) r=ok;; *) r=bad;; esac
	[ "${out% ed=*}" = "got 3000" ] && [ $r = ok ] && check "curl 0-RTT: POST /up 3000 байт с ранними данными, тело целиком ($n)" ok \
		|| check "curl 0-RTT POST" bad "$out / $n"
	stop
	for v in NoEarly Dgram; do
		case $v in NoEarly) f=s2; what="сервер без ранних данных";; Dgram) f=s3; what="другой контекст ранних данных (DATAGRAM)";; esac
		sleep 1; KEEP_P=1 start Web_devH3Serve.Serve$v
		out=$(z $f "https://localhost:$P/hello"); n=$(zero)
		[ "${out% ed=*}" = "Hello h3" ] && [ "$n" = "early 0 pkts 0" ] && check "curl 0-RTT: $what — отказ, ответ через 1-RTT ($n)" ok \
			|| check "curl 0-RTT отказ: $what" bad "$out / $n"
		stop
	done
else
	echo "SKIP curl 0-RTT: нет curl с SSLS-EXPORT (\$CURL_SSLS или ~/.local/curl-h3-ssls/bin/curl; сборка curl --enable-ssls-export)"
fi
[ $FAILS -eq 0 ] && echo "tests ($WORLD): failed 0" || { echo "tests: failed $FAILS"; exit 1; }

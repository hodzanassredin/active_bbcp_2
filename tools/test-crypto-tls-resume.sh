#!/bin/sh
# Возобновление по PSK и ранние данные TLS 1.3 нашего CryptoTLS против OpenSSL 3.5 (ADR 0128).
#
#   BB_KERNEL=active tools/iso.sh tools/test-crypto-tls-resume.sh
#
# Наш сервер (Crypto_devTLSWeb.Serve) — клиент `openssl s_client -sess_out/-sess_in/-early_data`: полное рукопожатие и сохранённая
# сессия, возобновление (Reused), ранние данные приняты, повтор того же тикета для ранних данных отвергнут, при выключенных
# ранних данных (по умолчанию) отвергнуты.
# Наш клиент (Crypto_devTLSWeb.Client, CRYPTO_TLS_REPEAT) — `openssl s_server`: три соединения на одном контексте, второе и
# третье возобновлены; ранние данные принимает s_server с -early_data.
# Нужен openssl 3.5 (OPENSSL35, по умолчанию ~/.local/bin/openssl35); без него — SKIP.
set -u
. "$(dirname "$0")/env.sh"
OPENSSL="${OPENSSL35:-$HOME/.local/bin/openssl35}"
[ -x "$OPENSSL" ] || { echo "SKIP test-crypto-tls-resume: нет $OPENSSL"; exit 0; }
[ -x "$INTERP" ] || { echo "test-crypto-tls-resume: нет $INTERP" >&2; exit 2; }
"$BB/tools/go64.sh" CryptoAosCommStreams CryptoAosTCP CryptoTLS Crypto_devTLSWeb >/tmp/crypto-tlsresume-build.log 2>&1 || { tail -20 /tmp/crypto-tlsresume-build.log >&2; exit 2; }
TMP=$(mktemp -d); PIDS=""
trap 'for p in $PIDS; do kill $p 2>/dev/null; done; rm -rf "$TMP"' EXIT
FAILS=0
TKEY=""
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
port() { python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }
cd "$TMP"
$OPENSSL req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout k.pem -out c.pem -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost" -days 2 >/dev/null 2>&1
printf 'GET /early HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' > req.txt

serve() { # $1 — лог; окружение TICKETS, EARLY, N задано вызывающим
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Serve\n' | LD_LIBRARY_PATH="$INSTALL" timeout 60 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CERT="$TMP/c.pem" --CRYPTO_TLS_KEY="$TMP/k.pem" \
		--CRYPTO_TLS_ALPN="http/1.1" --CRYPTO_TLS_N="$N" --CRYPTO_TLS_SECS=40 \
		${TICKETS:+--CRYPTO_TLS_TICKETS=1} ${EARLY:+--CRYPTO_TLS_EARLY=$EARLY} ${TKEY:+--CRYPTO_TLS_TICKETKEY=$TKEY} ) >"$1" 2>&1 &
	PIDS="$PIDS $!"; SPID=$!
	i=0; while ! grep -q ready "$1" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
}
sc() { # аргументы s_client; stdin — запрос
	printf 'GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' | timeout 10 $OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile c.pem -tls1_3 -ign_eof "$@" 2>&1
}

# 1. наш сервер с тикетами и ранними данными
P=$(port); TICKETS=1; EARLY=16384; N=5; serve "$TMP/s1.log"
out=$(sc -sess_out s1.pem)
echo "$out" | grep -q "resumed=no" && check "сервер: полное рукопожатие, тикет выдан" ok || check "полное рукопожатие" bad "$out"
[ -s s1.pem ] && check "сервер: s_client сохранил сессию (NewSessionTicket принят OpenSSL)" ok || check "сессия сохранена" bad "нет файла"
out=$(sc -sess_in s1.pem)
echo "$out" | grep -q "Reused, TLSv1.3" && echo "$out" | grep -q "resumed=yes early=no" && check "сервер: возобновление по тикету (Reused, resumed=yes)" ok || check "возобновление" bad "$out"
out=$($OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile c.pem -tls1_3 -sess_in s1.pem -early_data req.txt -ign_eof </dev/null 2>&1)
echo "$out" | grep -q "Early data was accepted" && echo "$out" | grep -q "early=yes" && check "сервер: ранние данные приняты, запрос обработан" ok || check "ранние данные" bad "$out"
out=$($OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile c.pem -tls1_3 -sess_in s1.pem -early_data req.txt -ign_eof </dev/null 2>&1)
echo "$out" | grep -q "Early data was rejected" && check "сервер: тикет уже использован для ранних данных — повтор отвергнут" ok || check "повтор ранних данных" bad "$out"
echo "$out" | grep -q "Reused, TLSv1.3" && check "сервер: при отказе от ранних данных возобновление остаётся" ok || check "возобновление при отказе" bad "$out"
wait $SPID 2>/dev/null

# 2. сервер без тикетов (по умолчанию): s_client нечего возобновлять
P=$(port); TICKETS=""; EARLY=""; N=2; serve "$TMP/s2.log"
out=$(sc -sess_out s2.pem)
echo "$out" | grep -q "resumed=no" && check "сервер без тикетов: полное рукопожатие" ok || check "без тикетов" bad "$out"
out=$(sc -sess_in s2.pem)
echo "$out" | grep -q "Reused" && check "сервер без тикетов: возобновление не произошло" bad "$out" || check "сервер без тикетов: возобновления нет" ok
wait $SPID 2>/dev/null

# 3. тикеты есть, ранние данные выключены (по умолчанию): отвергнуты, возобновление идёт
P=$(port); TICKETS=1; EARLY=""; N=2; serve "$TMP/s3.log"
out=$(sc -sess_out s3.pem)
out=$($OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile c.pem -tls1_3 -sess_in s3.pem -early_data req.txt -ign_eof </dev/null 2>&1)
echo "$out" | grep -q "Early data was not sent" && echo "$out" | grep -q "Reused, TLSv1.3" && check "сервер: ранние данные выключены по умолчанию — в тикете нет early_data, OpenSSL их не шлёт, возобновление цело" ok || check "ранние данные выключены" bad "$out"
wait $SPID 2>/dev/null

# 5. тикеты без хранения (ADR 0140): тикет одного процесса годен другому с тем же ключом; чужой ключ — полное рукопожатие
K1=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
K2=ff0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
P=$(port); TICKETS=1; EARLY=16384; TKEY=$K1; N=1; serve "$TMP/s5a.log"
out=$(sc -sess_out s5.pem)
echo "$out" | grep -q "resumed=no" && [ -s s5.pem ] && check "без хранения: процесс A выдал тикет" ok || check "без хранения: тикет" bad "$out"
wait $SPID 2>/dev/null
P=$(port); N=3; serve "$TMP/s5b.log"
out=$(sc -sess_in s5.pem)
echo "$out" | grep -q "Reused, TLSv1.3" && echo "$out" | grep -q "resumed=yes" && check "без хранения: процесс B (тот же ключ) возобновил тикет A" ok || check "без хранения: другой процесс" bad "$out"
out=$($OPENSSL s_client -connect 127.0.0.1:$P -servername localhost -CAfile c.pem -tls1_3 -sess_in s5.pem -early_data req.txt -ign_eof </dev/null 2>&1)
echo "$out" | grep -q "Early data was accepted" && echo "$out" | grep -q "early=yes" && check "без хранения: ранние данные по тикету A приняты процессом B" ok || check "без хранения: ранние данные" bad "$out"
wait $SPID 2>/dev/null
P=$(port); TKEY=$K2; N=1; serve "$TMP/s5c.log"
out=$(sc -sess_in s5.pem)
echo "$out" | grep -q "Reused" && check "без хранения: чужой ключ" bad "$out" || { echo "$out" | grep -q "resumed=no" && check "без хранения: процесс с чужим ключом — полное рукопожатие" ok || check "без хранения: чужой ключ" bad "$out"; }
wait $SPID 2>/dev/null
TKEY=""
# curl: два запроса подряд в одном вызове, второй — новое соединение по тикету без хранения
if command -v curl >/dev/null 2>&1; then
	P=$(port); TICKETS=1; EARLY=""; TKEY=$K1; N=2; serve "$TMP/s5d.log"
	out=$(timeout 20 curl -s --tlsv1.3 --cacert c.pem --resolve localhost:$P:127.0.0.1 -H "Connection: close" \
		"https://localhost:$P/a" "https://localhost:$P/b" 2>&1)
	echo "$out" | grep -q "resumed=no" && echo "$out" | grep -q "resumed=yes" && check "curl: второе соединение возобновлено тикетом без хранения" ok || check "curl" bad "$out"
	wait $SPID 2>/dev/null; TKEY=""
fi

# 4. наш клиент против openssl s_server
P=$(port)
$OPENSSL s_server -accept 127.0.0.1:$P -tls1_3 -cert c.pem -key k.pem -www -early_data >"$TMP/ss.log" 2>&1 &
PIDS="$PIDS $!"; SSPID=$!
sleep 1
out=$( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
	--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CA="$TMP/c.pem" --CRYPTO_TLS_NAME=localhost --CRYPTO_TLS_REPEAT=3 2>&1 )
echo "$out" | grep -Eq "client n= ?1 resumed=no" && check "клиент: первое соединение полное" ok || check "клиент n=1" bad "$out"
echo "$out" | grep -Eq "client n= ?2 resumed=yes" && echo "$out" | grep -Eq "client n= ?3 resumed=yes" && check "клиент: второе и третье возобновлены тикетом s_server" ok || check "клиент возобновление" bad "$out"
out=$( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
	--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CA="$TMP/c.pem" --CRYPTO_TLS_NAME=localhost --CRYPTO_TLS_REPEAT=3 \
	--CRYPTO_TLS_REQ='GET / HTTP/1.0||||' 2>&1 )
echo "$out" | grep -Eq "client n= ?2 resumed=yes early=yes" && check "клиент: ранние данные приняты s_server" ok || check "клиент ранние данные" bad "$out"
kill $SSPID 2>/dev/null

[ $FAILS -eq 0 ] && echo "tests: failed 0" || { echo "tests: failed $FAILS"; exit 1; }

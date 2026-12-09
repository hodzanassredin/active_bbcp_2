#!/bin/sh
# OCSP-степлинг (status_request) нашего CryptoTLS против OpenSSL 3.5 (ADR 0131).
#
#   BB_KERNEL=active tools/iso.sh tools/test-tls-ocsp.sh
#
# Ответы делает настоящий ответчик `openssl ocsp` (HTTP, -index, -port) и `-respout`.
# Наш сервер (Crypto_devTLSWeb.Serve, CRYPTO_TLS_OCSP=файл DER) — клиент `openssl s_client -status`: ответ вложен в запись листа,
# good/revoked видны как есть; без файла «no response sent».
# Наш клиент (Crypto_devTLSWeb.Client, CRYPTO_TLS_OCSP=0|1|2) — `openssl s_server -status_file`: режим 2 с good — рукопожатие;
# с revoked, чужим ответом, без ответа — отказ; режим 1 без ответа — рукопожатие; режим 0 — не просит.
# Наш клиент с CRYPTO_TLS_OCSP_AIA=<мс> сам спрашивает ответчика из AIA листа s_server (ADR 0169, мягкий отказ): good —
# рукопожатие; revoked (TLS 1.3 и 1.2) и чужой nonce — отказ; ответчик недоступен — рукопожатие; выключено — запроса нет.
# ADR 0192: сервер берёт ответ GET (RFC 6960, A.1) и у https-ответчика (прокси python перед openssl ocsp пишет метод и схему);
# ответ о центре цепочки (CRYPTO_TLS_OCSP_CA) в записи центра не мешает s_client (лист good, цепочка проверена).
# Нужен openssl 3.5 (OPENSSL35, по умолчанию ~/.local/bin/openssl35); без него — SKIP.
set -u
. "$(dirname "$0")/env.sh"
OPENSSL="${OPENSSL35:-$HOME/.local/bin/openssl35}"
[ -x "$OPENSSL" ] || { echo "SKIP test-tls-ocsp: нет $OPENSSL"; exit 0; }
[ -x "$INTERP" ] || { echo "test-tls-ocsp: нет $INTERP" >&2; exit 2; }
"$BB/tools/go64.sh" CryptoAosCommStreams CryptoAosTCP CryptoX509 CryptoTLS CryptoOcspFetch Crypto_devTLSWeb >/tmp/tls-ocsp-build.log 2>&1 || { tail -20 /tmp/tls-ocsp-build.log >&2; exit 2; }
TMP=$(mktemp -d); PIDS=""
trap 'for p in $PIDS; do kill $p 2>/dev/null; done; [ -n "${KEEP:-}" ] || rm -rf "$TMP"' EXIT
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
port() { python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }
cd "$TMP"
O="$OPENSSL"; export no_proxy=127.0.0.1 NO_PROXY=127.0.0.1
$O ecparam -name prime256v1 -genkey -noout -out ca.key
$O req -x509 -new -key ca.key -subj "/CN=Ocsp Interop CA" -days 30 -out ca.pem -addext basicConstraints=critical,CA:TRUE -addext keyUsage=critical,keyCertSign,cRLSign
$O ecparam -name prime256v1 -genkey -noout -out k.key
$O pkcs8 -topk8 -nocrypt -in k.key -out k.pem
$O req -new -key k.key -subj "/CN=localhost" -out k.csr
printf 'subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\n' > e.cnf
$O x509 -req -in k.csr -CA ca.pem -CAkey ca.key -set_serial 4097 -days 30 -extfile e.cnf -out c.pem 2>/dev/null
$O ecparam -name prime256v1 -genkey -noout -out k2.key
$O req -new -key k2.key -subj "/CN=other" -out k2.csr
$O x509 -req -in k2.csr -CA ca.pem -CAkey ca.key -set_serial 4098 -days 30 -extfile e.cnf -out c2.pem 2>/dev/null
printf 'V\t99991231235959Z\t\t1001\tunknown\t/CN=localhost\nV\t99991231235959Z\t\t1002\tunknown\t/CN=other\nV\t99991231235959Z\t\t1003\tunknown\t/CN=aia\n' > idx_good
printf 'R\t99991231235959Z\t260101000000Z\t1001\tunknown\t/CN=localhost\nV\t99991231235959Z\t\t1002\tunknown\t/CN=other\n' > idx_rev

# настоящий ответчик по HTTP: good, revoked, ответ о другом сертификате
RP=$(port)
$O ocsp -index idx_good -port $RP -rsigner ca.pem -rkey ca.key -CA ca.pem -ndays 1 >"$TMP/resp.log" 2>&1 &
PIDS="$PIDS $!"; sleep 1
$O ocsp -issuer ca.pem -cert c.pem -url http://127.0.0.1:$RP -respout good.der -noverify >/dev/null 2>&1
$O ocsp -issuer ca.pem -cert c2.pem -url http://127.0.0.1:$RP -respout other.der -noverify >/dev/null 2>&1
$O ocsp -issuer ca.pem -cert c.pem -reqout rq.der >/dev/null 2>&1
$O ocsp -index idx_rev -CA ca.pem -rsigner ca.pem -rkey ca.key -reqin rq.der -respout revoked.der -ndays 1 -resp_no_certs >/dev/null 2>&1
# лист с AIA (URL этого ответчика) и must-staple (tls_feature status_request), ADR 0146; цепочка с корнем — издатель для Refresh
printf 'subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\nauthorityInfoAccess=OCSP;URI:http://127.0.0.1:%s/\ntlsfeature=status_request\n' $RP > e3.cnf
$O x509 -req -in k.csr -CA ca.pem -CAkey ca.key -set_serial 4099 -days 30 -extfile e3.cnf -out c3.pem 2>/dev/null
cat c3.pem ca.pem > c3chain.pem
[ -s good.der ] && [ -s revoked.der ] && [ -s other.der ] && check "ответчик openssl ocsp выдал ответы" ok || check "ответчик" bad "$(cat resp.log)"

serve() { # $1 — лог; OCSPF — файл ответа или пусто; N — число соединений
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Serve\n' | LD_LIBRARY_PATH="$INSTALL" timeout 60 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CERT="$TMP/c.pem" --CRYPTO_TLS_KEY="$TMP/k.pem" \
		--CRYPTO_TLS_ALPN="http/1.1" --CRYPTO_TLS_N="$N" --CRYPTO_TLS_SECS=40 \
		${OCSPF:+--CRYPTO_TLS_OCSP="$TMP/$OCSPF"} ) >"$1" 2>&1 &
	PIDS="$PIDS $!"; SPID=$!
	i=0; while ! grep -q ready "$1" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
}
sc() { printf 'GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' | timeout 10 $O s_client -connect 127.0.0.1:$P -servername localhost -CAfile ca.pem -tls1_3 -status -ign_eof "$@" 2>&1; }

# 1. наш сервер, клиент s_client -status
P=$(port); OCSPF=good.der; N=1; serve "$TMP/s1.log"
out=$(sc)
echo "$out" | grep -q "OCSP Response Status: successful" && echo "$out" | grep -q "Cert Status: good" && check "сервер: s_client получил good в записи сертификата" ok || check "сервер good" bad "$out"
echo "$out" | grep -q "Verify return code: 0 (ok)" && check "сервер: рукопожатие s_client с проверкой цепочки" ok || check "цепочка" bad "$out"
wait $SPID 2>/dev/null
grep -q "ocsp loaded" "$TMP/s1.log" && check "сервер принял файл ответа" ok || check "сервер принял файл" bad "$(cat $TMP/s1.log)"
P=$(port); OCSPF=revoked.der; N=1; serve "$TMP/s2.log"
out=$(sc)
echo "$out" | grep -q "Cert Status: revoked" && check "сервер: ответ revoked доставлен как есть (решает клиент)" ok || check "сервер revoked" bad "$out"
wait $SPID 2>/dev/null
P=$(port); OCSPF=; N=1; serve "$TMP/s3.log"
out=$(sc)
echo "$out" | grep -q "no response sent" && check "сервер без файла: «no response sent»" ok || check "сервер без файла" bad "$out"
wait $SPID 2>/dev/null
P=$(port); OCSPF=good.der; N=1; serve "$TMP/s4.log"
out=$(printf 'GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' | timeout 10 $O s_client -connect 127.0.0.1:$P -servername localhost -CAfile ca.pem -tls1_3 -ign_eof 2>&1)
echo "$out" | grep -q "OCSP response" && check "сервер: клиент не просил — ответа в рукопожатии нет" bad "$out" || check "сервер: без status_request ответ не шлётся" ok
wait $SPID 2>/dev/null
printf 'garbage' > junk.der
P=$(port); OCSPF=junk.der; N=0; serve "$TMP/s5.log"
wait $SPID 2>/dev/null
grep -q "ocsp REJECTED" "$TMP/s5.log" && check "сервер не принимает негодный файл ответа" ok || check "негодный файл" bad "$(cat $TMP/s5.log)"

# 3. OCSP по AIA: наш сервер сам берёт ответ у openssl ocsp (запрос с nonce), s_client видит good и nonce ответчика (ADR 0146)
serve_aia() { # $1 — лог; $2 — CRYPTO_TLS_OCSP_AIA
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Serve\n' | LD_LIBRARY_PATH="$INSTALL" timeout 60 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CERT="$TMP/c3chain.pem" --CRYPTO_TLS_KEY="$TMP/k.pem" \
		--CRYPTO_TLS_ALPN="http/1.1" --CRYPTO_TLS_N=1 --CRYPTO_TLS_SECS=40 --CRYPTO_TLS_OCSP_AIA="$2" ) >"$1" 2>&1 &
	PIDS="$PIDS $!"; SPID=$!
	i=0; while ! grep -q ready "$1" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
}
P=$(port); serve_aia "$TMP/a1.log" 2
out=$(sc)
echo "$out" | grep -q "Cert Status: good" && echo "$out" | grep -q "OCSP Nonce" && check "сервер AIA: s_client получил good с nonce" ok || check "сервер AIA good" bad "$out"
wait $SPID 2>/dev/null
grep -q "ocsp aia ok" "$TMP/a1.log" && check "сервер: ответ взят у ответчика из AIA, nonce строго" ok || check "сервер AIA" bad "$(cat $TMP/a1.log)"
# ответчик молчит (порт без слушателя): Refresh отвечает отказом, сервер работает без ответа
DEAD=$(port)
sed "s/127.0.0.1:$RP/127.0.0.1:$DEAD/" e3.cnf > e4.cnf
$O x509 -req -in k.csr -CA ca.pem -CAkey ca.key -set_serial 4099 -days 30 -extfile e4.cnf -out c4.pem 2>/dev/null
cp c3chain.pem c3keep.pem; cat c4.pem ca.pem > c3chain.pem
P=$(port); serve_aia "$TMP/a2.log" 1
out=$(sc); echo "$out" | grep -q "no response sent" && check "сервер AIA: без ответа рукопожатие идёт" ok || check "сервер AIA без ответа" bad "$out"
wait $SPID 2>/dev/null
grep -q "ocsp aia FAILED res=" "$TMP/a2.log" && check "сервер AIA: ответчик недоступен — отказ" ok || check "сервер AIA недоступен" bad "$(cat $TMP/a2.log)"
# ответчик подменяет nonce (ADR 0146, «Не сделано»): отдаёт на любой запрос заранее подписанный ответ openssl о том же листе,
# но с nonce чужого запроса. Подпись и статус верны, nonce не тот — Refresh отказывает в обоих режимах (порча mutNoNonceCheck — «ok»)
FAKE=$(port)
sed "s/127.0.0.1:$RP/127.0.0.1:$FAKE/" e3.cnf > e5.cnf
$O x509 -req -in k.csr -CA ca.pem -CAkey ca.key -set_serial 4099 -days 30 -extfile e5.cnf -out c5.pem 2>/dev/null
cat c5.pem ca.pem > c3chain.pem
$O ocsp -issuer ca.pem -cert c5.pem -reqout rqn.der >/dev/null 2>&1
$O ocsp -index idx_good -CA ca.pem -rsigner ca.pem -rkey ca.key -reqin rqn.der -respout stale.der -ndays 1 >/dev/null 2>&1
$O ocsp -respin stale.der -resp_text -noverify 2>/dev/null | grep -q "OCSP Nonce" && check "ответ с чужим nonce подписан" ok || check "ответ с чужим nonce" bad "нет nonce в stale.der"
python3 -I -c '
import sys, http.server
body = open(sys.argv[2], "rb").read()
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        self.rfile.read(int(self.headers.get("Content-Length", 0)))
        self.send_response(200); self.send_header("Content-Type", "application/ocsp-response")
        self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def log_message(self, *a): pass
http.server.HTTPServer(("127.0.0.1", int(sys.argv[1])), H).serve_forever()
' "$FAKE" "$TMP/stale.der" &
PIDS="$PIDS $!"; sleep 1
for m in 2 1; do
	P=$(port); serve_aia "$TMP/n$m.log" $m
	out=$(sc); echo "$out" | grep -q "no response sent" && check "сервер AIA (режим $m): ответ с чужим nonce не степлится" ok || check "сервер AIA чужой nonce $m" bad "$out"
	wait $SPID 2>/dev/null
	grep -q "ocsp aia FAILED res= *113" "$TMP/n$m.log" && check "сервер AIA (режим $m): чужой nonce — отказ ErrNonce" ok || check "сервер AIA чужой nonce $m" bad "$(cat $TMP/n$m.log)"
done
cp c3keep.pem c3chain.pem

# 2. наш клиент против openssl s_server -status_file
cli() { # $1 — режим; $2 — файл ответа или пусто; печатает вывод клиента
	P=$(port)
	if [ -n "$2" ]; then SF="-status_file $2"; else SF=""; fi
	$O s_server -accept 127.0.0.1:$P -tls1_3 -cert c.pem -key k.pem -www $SF >"$TMP/ss.log" 2>&1 &
	SSPID=$!; PIDS="$PIDS $SSPID"; sleep 1
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CA="$TMP/ca.pem" --CRYPTO_TLS_NAME=localhost --CRYPTO_TLS_OCSP="$1" 2>&1 )
	kill $SSPID 2>/dev/null; wait $SSPID 2>/dev/null
}
out=$(cli 2 good.der);    echo "$out" | grep -q "client alpn=" && check "клиент: режим 2, good от ответчика — рукопожатие" ok || check "клиент режим 2 good" bad "$out"
out=$(cli 1 good.der);    echo "$out" | grep -q "client alpn=" && check "клиент: режим 1, good — рукопожатие" ok || check "клиент режим 1 good" bad "$out"
out=$(cli 2 revoked.der); echo "$out" | grep -q "client FAILED" && check "клиент: revoked — отказ" ok || check "клиент revoked" bad "$out"
out=$(cli 2 other.der);   echo "$out" | grep -q "client FAILED" && check "клиент: ответ о другом сертификате — отказ" ok || check "клиент чужой ответ" bad "$out"
out=$(cli 2 "");          echo "$out" | grep -q "client FAILED" && check "клиент: режим 2, ответа нет — отказ" ok || check "клиент режим 2 без ответа" bad "$out"
out=$(cli 1 "");          echo "$out" | grep -q "client alpn=" && check "клиент: режим 1, ответа нет — рукопожатие" ok || check "клиент режим 1 без ответа" bad "$out"
# must-staple: s_server с листом c3 (tls_feature), без ответа — наш клиент в режиме 1 отказывает; с ответом — нет
mcli() { # $1 — файл ответа или пусто
	P=$(port)
	if [ -n "$1" ]; then SF="-status_file $1"; else SF=""; fi
	$O s_server -accept 127.0.0.1:$P -tls1_3 -cert c3.pem -key k.pem -www $SF >"$TMP/ss.log" 2>&1 &
	SSPID=$!; PIDS="$PIDS $SSPID"; sleep 1
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CA="$TMP/ca.pem" --CRYPTO_TLS_NAME=localhost --CRYPTO_TLS_OCSP=1 2>&1 )
	kill $SSPID 2>/dev/null; wait $SSPID 2>/dev/null
}
$O ocsp -issuer ca.pem -cert c3.pem -url http://127.0.0.1:$RP -respout good3.der -noverify >/dev/null 2>&1
out=$(mcli "");        echo "$out" | grep -q "client FAILED" && check "клиент: must-staple без ответа, режим 1 — отказ" ok || check "клиент must-staple без ответа" bad "$out"
out=$(mcli good3.der); echo "$out" | grep -q "client alpn=" && check "клиент: must-staple с ответом — рукопожатие" ok || check "клиент must-staple с ответом" bad "$out"
out=$(cli 0 revoked.der); echo "$out" | grep -q "client alpn=" && check "клиент: режим 0 не просит — рукопожатие даже при revoked у сервера" ok || check "клиент режим 0" bad "$out"

# 4. наш клиент сам спрашивает ответчика из AIA (ADR 0169): s_server без степлинга, лист с AIA
RR=$(port)
printf 'R\t99991231235959Z\t260101000000Z\t1003\tunknown\t/CN=aia\n' > idx_rev3
$O ocsp -index idx_rev3 -port $RR -rsigner ca.pem -rkey ca.key -CA ca.pem -ndays 1 >"$TMP/resp-rev.log" 2>&1 &
PIDS="$PIDS $!"
sed "s/127.0.0.1:$RP/127.0.0.1:$RR/" e3.cnf > e6.cnf
$O x509 -req -in k.csr -CA ca.pem -CAkey ca.key -set_serial 4099 -days 30 -extfile e6.cnf -out c6.pem 2>/dev/null
# счётчик запросов: ответчик с чужим nonce (stale.der о c5), каждый POST — строка в hits
CNT=$(port); : > hits
python3 -I -c '
import sys, http.server
body = open(sys.argv[2], "rb").read()
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        self.rfile.read(int(self.headers.get("Content-Length", 0)))
        open(sys.argv[3], "a").write("post\n")
        self.send_response(200); self.send_header("Content-Type", "application/ocsp-response")
        self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def log_message(self, *a): pass
http.server.HTTPServer(("127.0.0.1", int(sys.argv[1])), H).serve_forever()
' "$CNT" "$TMP/stale.der" "$TMP/hits" &
PIDS="$PIDS $!"; sleep 1
sed "s/127.0.0.1:$RP/127.0.0.1:$CNT/" e3.cnf > e7.cnf
$O x509 -req -in k.csr -CA ca.pem -CAkey ca.key -set_serial 4099 -days 30 -extfile e7.cnf -out c7.pem 2>/dev/null
$O ocsp -issuer ca.pem -cert c7.pem -reqout rq7.der >/dev/null 2>&1
$O ocsp -index idx_good -CA ca.pem -rsigner ca.pem -rkey ca.key -reqin rq7.der -respout stale.der -ndays 1 >/dev/null 2>&1
acli() { # $1 — лист; $2 — CRYPTO_TLS_OCSP_AIA (пусто — выключено); $3 — версия s_server
	P=$(port)
	$O s_server -accept 127.0.0.1:$P $3 -cert $1 -key k.pem -www >"$TMP/ss.log" 2>&1 &
	SSPID=$!; PIDS="$PIDS $SSPID"; sleep 1
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Client\n' | LD_LIBRARY_PATH="$INSTALL" timeout 30 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CA="$TMP/ca.pem" --CRYPTO_TLS_NAME=localhost ${2:+--CRYPTO_TLS_OCSP_AIA="$2"} 2>&1 )
	kill $SSPID 2>/dev/null; wait $SSPID 2>/dev/null
}
out=$(acli c3.pem 3000 -tls1_3); echo "$out" | grep -q "client alpn=.* aia= 0" && check "клиент AIA: ответчик good — рукопожатие" ok || check "клиент AIA good" bad "$out"
out=$(acli c6.pem 3000 -tls1_3); echo "$out" | grep -q "client FAILED .*cert= 389 aia= 9" && check "клиент AIA: revoked (TLS 1.3) — отказ" ok || check "клиент AIA revoked 1.3" bad "$out"
out=$(acli c6.pem 3000 -tls1_2); echo "$out" | grep -q "client FAILED .*cert= 389 aia= 9" && check "клиент AIA: revoked (TLS 1.2) — отказ" ok || check "клиент AIA revoked 1.2" bad "$out"
out=$(acli c4.pem 3000 -tls1_3); echo "$out" | grep -q "client alpn=.* aia= -1" && check "клиент AIA: ответчик недоступен — рукопожатие (мягкий отказ)" ok || check "клиент AIA недоступен" bad "$out"
out=$(acli c4.pem 3000 -tls1_2); echo "$out" | grep -q "client alpn=.* aia= -1" && check "клиент AIA: недоступен (TLS 1.2) — рукопожатие" ok || check "клиент AIA недоступен 1.2" bad "$out"
out=$(acli c7.pem 3000 -tls1_3); echo "$out" | grep -q "client FAILED .*cert= 393 aia= 13" && [ "$(wc -l < hits)" -eq 1 ] && check "клиент AIA: чужой nonce — отказ, один запрос" ok || check "клиент AIA чужой nonce" bad "$out hits=$(wc -l < hits)"
: > hits
out=$(acli c7.pem "" -tls1_3); echo "$out" | grep -q "client alpn=.* aia= -2" && [ ! -s hits ] && check "клиент AIA: выключено — запроса нет" ok || check "клиент AIA выключено" bad "$out hits=$(wc -l < hits)"

# 5. автообновление степлинга сервером (ADR 0174): ответчик с nextUpdate через минуту (-nmin 1), доля 500 — обновление
# на 30-й секунде; ответчик гаснет — прежний годный ответ отдаётся, после nextUpdate степлинга нет
RN=$(port)
$O ocsp -index idx_good -port $RN -rsigner ca.pem -rkey ca.key -CA ca.pem -nmin 1 >"$TMP/resp-n.log" 2>&1 &
RNPID=$!; PIDS="$PIDS $RNPID"; sleep 1
sed "s/127.0.0.1:$RP/127.0.0.1:$RN/" e3.cnf > e8.cnf
$O x509 -req -in k.csr -CA ca.pem -CAkey ca.key -set_serial 4099 -days 30 -extfile e8.cnf -out c8.pem 2>/dev/null
cat c8.pem ca.pem > c8chain.pem
P=$(port)
( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Serve\n' | LD_LIBRARY_PATH="$INSTALL" timeout 150 "$INTERP" \
	--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CERT="$TMP/c8chain.pem" --CRYPTO_TLS_KEY="$TMP/k.pem" \
	--CRYPTO_TLS_ALPN="http/1.1" --CRYPTO_TLS_N=4 --CRYPTO_TLS_SECS=130 --CRYPTO_TLS_OCSP_AIA=2 --CRYPTO_TLS_OCSP_AUTO=500 ) >"$TMP/u.log" 2>&1 &
PIDS="$PIDS $!"; SPID=$!
i=0; while ! grep -q ready "$TMP/u.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
T0=$(date +%s)
out=$(sc); echo "$out" | grep -q "Cert Status: good" && check "автообновление: первый ответ отдан" ok || check "автообновление первый" bad "$out $(cat $TMP/u.log)"
u1=$(echo "$out" | grep -m1 "This Update" | sed 's/.*Update: //')
sleep $((T0 + 36 - $(date +%s)))
kill $RNPID 2>/dev/null; wait $RNPID 2>/dev/null
out=$(sc); u2=$(echo "$out" | grep -m1 "This Update" | sed 's/.*Update: //')
echo "$out" | grep -q "Cert Status: good" && [ -n "$u1" ] && [ "$u1" != "$u2" ] && check "автообновление: ответ обновлён до nextUpdate (thisUpdate $u1 -> $u2)" ok || check "автообновление до срока" bad "u1=$u1 u2=$u2 $out"
sleep $((T0 + 50 - $(date +%s)))
out=$(sc); echo "$out" | grep -q "Cert Status: good" && check "автообновление: ответчик погас — прежний годный ответ отдаётся" ok || check "автообновление прежний" bad "$out"
sleep $((T0 + 100 - $(date +%s)))
out=$(sc); echo "$out" | grep -q "no response sent" && check "автообновление: после nextUpdate просроченный ответ не отдаётся" ok || check "автообновление просрочен" bad "$out"
wait $SPID 2>/dev/null
grep -q "ocsp auto refreshes= 2 fails= [1-9]" "$TMP/u.log" && check "автообновление: два обновления, повторы после отказа, Stop в конце" ok || check "автообновление журнал" bad "$(cat $TMP/u.log)"

# 6. GET, https-ответчик, ответ о центре цепочки (ADR 0192). Прокси python (http или https) передаёт запрос ответчику openssl
# как есть (GET — тем же путём, POST — телом) и пишет «метод схема» в mlog
$O ecparam -name prime256v1 -genkey -noout -out px.key
$O req -new -key px.key -subj "/CN=127.0.0.1" -out px.csr
printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\nbasicConstraints=CA:FALSE\n' > px.cnf
$O x509 -req -in px.csr -CA ca.pem -CAkey ca.key -set_serial 4100 -days 30 -extfile px.cnf -out px.pem 2>/dev/null
proxy() { # $1 — порт; $2 — tls или пусто
	python3 -I -c '
import sys, ssl, http.server, urllib.request
port, up, mlog, tls = int(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"
    def relay(self, data):
        open(mlog, "a").write("%s %s\n" % (self.command, "https" if tls else "http"))
        r = urllib.request.urlopen(urllib.request.Request(up + self.path, data=data,
            headers={"Content-Type": "application/ocsp-request"} if data is not None else {}), timeout=5)
        body = r.read()
        self.send_response(200); self.send_header("Content-Type", "application/ocsp-response")
        self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def do_GET(self): self.relay(None)
    def do_POST(self): self.relay(self.rfile.read(int(self.headers.get("Content-Length", 0))))
    def log_message(self, *a): pass
srv = http.server.HTTPServer(("127.0.0.1", port), H)
if tls:
    c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); c.load_cert_chain(sys.argv[5], sys.argv[6])
    srv.socket = c.wrap_socket(srv.socket, server_side=True)
srv.serve_forever()
' "$1" "http://127.0.0.1:$RP" "$TMP/mlog" "$2" "$TMP/px.pem" "$TMP/px.key" &
	PIDS="$PIDS $!"; sleep 1
}
leafaia() { # $1 — URL ответчика; пишет c9chain.pem
	printf 'subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\nauthorityInfoAccess=OCSP;URI:%s\n' "$1" > e9.cnf
	$O x509 -req -in k.csr -CA ca.pem -CAkey ca.key -set_serial 4099 -days 30 -extfile e9.cnf -out c9.pem 2>/dev/null
	cat c9.pem ca.pem > c9chain.pem
}
serve9() { # $1 — лог; остальное — доп. параметры Serve
	log=$1; shift
	( cd "$INSTALL" && printf 'Crypto_devTLSWeb.Serve\n' | LD_LIBRARY_PATH="$INSTALL" timeout 60 "$INTERP" \
		--CRYPTO_TLS_ADDR="127.0.0.1:$P" --CRYPTO_TLS_CERT="$TMP/c9chain.pem" --CRYPTO_TLS_KEY="$TMP/k.pem" \
		--CRYPTO_TLS_ALPN="http/1.1" --CRYPTO_TLS_N=1 --CRYPTO_TLS_SECS=40 --CRYPTO_TLS_OCSP_AIA=2 "$@" ) >"$log" 2>&1 &
	PIDS="$PIDS $!"; SPID=$!
	i=0; while ! grep -q ready "$log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
}
PH=$(port); proxy $PH ""
leafaia "http://127.0.0.1:$PH/"
: > mlog; P=$(port); serve9 "$TMP/g1.log" --CRYPTO_TLS_OCSP_GET=1
out=$(sc); echo "$out" | grep -q "Cert Status: good" && echo "$out" | grep -q "OCSP Nonce" && check "GET: ответ взят GET с nonce, s_client видит good" ok || check "GET good" bad "$out $(cat $TMP/g1.log)"
wait $SPID 2>/dev/null
[ "$(cat mlog)" = "GET http" ] && check "GET: ответчик получил ровно один GET" ok || check "GET метод" bad "mlog=$(cat mlog)"
: > mlog; P=$(port); serve9 "$TMP/g2.log"
out=$(sc); wait $SPID 2>/dev/null
[ "$(cat mlog)" = "POST http" ] && echo "$out" | grep -q "Cert Status: good" && check "GET выключен: POST, как раньше" ok || check "POST по умолчанию" bad "mlog=$(cat mlog) $out"
PS=$(port); proxy $PS tls
leafaia "https://127.0.0.1:$PS/"
for m in "" "--CRYPTO_TLS_OCSP_GET=1"; do
	: > mlog; P=$(port); serve9 "$TMP/h1.log" --CRYPTO_TLS_OCSP_TLSCA="$TMP/ca.pem" $m
	out=$(sc); wait $SPID 2>/dev/null
	want="POST https"; [ -n "$m" ] && want="GET https"
	echo "$out" | grep -q "Cert Status: good" && [ "$(cat mlog)" = "$want" ] && check "https-ответчик ($want): good, nonce строго" ok || check "https $want" bad "mlog=$(cat mlog) $out $(cat $TMP/h1.log)"
done
: > mlog; P=$(port); serve9 "$TMP/h2.log"
out=$(sc); wait $SPID 2>/dev/null
echo "$out" | grep -q "no response sent" && grep -q "ocsp aia FAILED res= *2" "$TMP/h2.log" && check "https-ответчик с чужим корнем — рукопожатие TLS не прошло, ответа нет" ok || check "https чужой корень" bad "$out $(cat $TMP/h2.log)"
# ответ о центре: лист c3 от ca, центр «ca» в цепочке; ответ о нём — от самого ca (подписан собой, -issuer ca)
printf 'V\t99991231235959Z\t\t%s\tunknown\t/CN=Ocsp Interop CA\n' "$($O x509 -in ca.pem -noout -serial | cut -d= -f2)" > idx_ca
$O ocsp -issuer ca.pem -cert ca.pem -reqout rqca.der >/dev/null 2>&1
$O ocsp -index idx_ca -CA ca.pem -rsigner ca.pem -rkey ca.key -reqin rqca.der -respout ca.der -ndays 1 >/dev/null 2>&1
cp c3chain.pem c9chain.pem
P=$(port); serve9 "$TMP/c1.log" --CRYPTO_TLS_OCSP_CA="$TMP/ca.der"
out=$(sc); wait $SPID 2>/dev/null
grep -q "ocsp ca loaded" "$TMP/c1.log" && echo "$out" | grep -q "Cert Status: good" && echo "$out" | grep -q "Verify return code: 0 (ok)" && check "ответ о центре в записи центра: s_client — лист good, цепочка проверена" ok || check "ответ о центре" bad "$out $(cat $TMP/c1.log)"

[ $FAILS -eq 0 ] && echo "tests: failed 0" || { echo "tests: failed $FAILS"; exit 1; }

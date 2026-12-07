#!/bin/sh
# WebTransport по HTTP/3 нашего сервера (Web_devWtServe) из настоящего Chrome (headless): датаграмма, двусторонний поток
# 50 000 байт с сверкой, односторонний поток сервера, закрытие сессии с кодом 7. Chrome верит самоподписанному сертификату
# по хешу открытого ключа (--ignore-certificate-errors-spki-list), адрес — 127.0.0.1 (localhost Chrome берёт по IPv6).
#
#   BB_KERNEL=active tools/iso.sh tools/wt-chrome.sh      (нужен google-chrome; нет — SKIP)
set -u
. "$(dirname "$0")/env.sh"
CHROME="${CHROME:-$(command -v google-chrome || command -v chromium)}"
[ -n "$CHROME" ] || { echo "SKIP wt-chrome: нет google-chrome"; exit 0; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush WebHttp WebMultipart WebServer WebHpack WebQuicWire WebQuicCrypto WebQuic WebQpack WebH3 WebTransport WebH3Transport LinQuicUdp LinQuicServer Web_devWtServe >/tmp/wt-chrome-build.log 2>&1 || { tail -20 /tmp/wt-chrome-build.log >&2; exit 2; }
TMP=$(mktemp -d); PIDS=""; trap 'kill $PIDS 2>/dev/null; rm -rf "$TMP"' EXIT
free_port() { python3 -c 'import socket;s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM);s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }
P=$(free_port); PP=$(free_port)
sed -n '/Add(cert/s/.*Add(cert, "\(.*\)");/\1/p' "$BB/Web_dev/Mod/WtServe.cp" >"$TMP/c.pem"
SPKI=$(openssl x509 -in "$TMP/c.pem" -noout -pubkey | openssl pkey -pubin -outform der | openssl dgst -sha256 -binary | base64)
( echo "Web_devWtServe.Serve"; sleep 90 ) | WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv.log" 2>&1 &
PIDS="$!"
cp "$BB/tools/wt-chrome.html" "$TMP/index.html"; cd "$TMP"
python3 "$BB/tools/wt-chrome-page.py" "$PP" >"$TMP/page.log" 2>&1 & PIDS="$PIDS $!"
i=0; while ! grep -q ready "$TMP/srv.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
timeout 25 "$CHROME" --headless=new --no-sandbox --disable-gpu --user-data-dir="$TMP/prof" --ignore-certificate-errors-spki-list="$SPKI" \
	--origin-to-force-quic-on=127.0.0.1:$P "http://127.0.0.1:$PP/index.html#$P" >/dev/null 2>&1
cat "$TMP/page.log"
for k in "ready" "datagram dg1" "bidi echo 50000 true" "server uni hello from server (uni)" "closed 7" "DONE"; do
	grep -q "PAGE: $k" "$TMP/page.log" || { echo "FAIL wt-chrome: нет «$k»"; tail -10 "$TMP/srv.log"; echo "tests: failed 1"; exit 1; }
done
echo "tests: failed 0"

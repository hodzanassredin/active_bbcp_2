#!/bin/sh
# Сжатие ответов и распаковка (ADR 0128; br и zstd — tools/test-web-brzstd.sh, ADR 0202) против внешних реализаций: сервер Web_devCompressServe против curl (--compressed,
# HTTP/1.1 и h2c), gzip и python zlib (распаковка наших gzip/deflate, размер против gzip -6); клиент WebClient против
# python http.server (gzip, deflate, raw deflate, chunked, без сжатия).
#
#   BB_KERNEL=active tools/iso.sh tools/test-web-compress.sh
set -u
. "$(dirname "$0")/env.sh"
[ -x "$INTERP" ] || { echo "test-web-compress: нет $INTERP" >&2; exit 2; }
command -v curl >/dev/null && command -v python3 >/dev/null && command -v gzip >/dev/null || { echo "SKIP test-web-compress: нужны curl, gzip и python3"; exit 0; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush Taskarch Tasks AsyncIO WebHttp WebDeflate WebZstd WebBrotliDict WebBrotli WebEncoding Os LinOs WebServer WebTls WebHpack WebH2 WebWs WebWsDeflate WebWsServer WebH2Client WebClient CryptoSHA1 CryptoBase64 Web_devCompressServe >/tmp/web-compress-build.log 2>&1 || { tail -20 /tmp/web-compress-build.log >&2; exit 2; }
TMP=$(mktemp -d); trap 'kill $SPID $PPID2 2>/dev/null; rm -rf "$TMP"' EXIT
SPID=""; PPID2=""
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
freeport() { python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }
P=$(freeport)
F0="$BB/docs/adr/0106-web-http2-alpn.md"; F1="$BB/Crypto/Mod/TLS.cp"; F2="$BB/Std/Mod/Inflate.cp"; F3="$INTERP"
( echo Web_devCompressServe.Serve; sleep 120 ) | PACK_FILES="$F0:$F1:$F2:$F3" WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
U="http://127.0.0.1:$P"
curl -s "$U/text" -o "$TMP/text.id"; curl -s "$U/json" -o "$TMP/json.id"
[ "$(wc -c < "$TMP/text.id")" = 60000 ] && check "сервер: /text без Accept-Encoding — 60000 байт" ok || check "/text identity" bad "$(wc -c < "$TMP/text.id")"
# gzip: распаковка системным gzip
curl -s -H 'Accept-Encoding: gzip' -D "$TMP/h" "$U/text" -o "$TMP/text.gz"
grep -qi '^content-encoding: gzip' "$TMP/h" && grep -qi '^vary: accept-encoding' "$TMP/h" && check "gzip: Content-Encoding и Vary" ok || check "gzip: заголовки" bad "$(cat "$TMP/h")"
gzip -dc < "$TMP/text.gz" 2>"$TMP/gzerr" | cmp -s - "$TMP/text.id" && check "gzip -dc распаковывает наш gzip, тело совпадает" ok || check "gzip -dc" bad "$(cat "$TMP/gzerr")"
gzip -t "$TMP/text.gz" 2>"$TMP/gzerr" && check "gzip -t: CRC-32 и длина верны" ok || check "gzip -t" bad "$(cat "$TMP/gzerr")"
a=$(wc -c < "$TMP/text.gz"); b=$(gzip -6 -c < "$TMP/text.id" | wc -c)
[ "$a" -le $((b * 115 / 100)) ] && check "размер нашего gzip $a не больше gzip -6 ($b) более чем на 15%" ok || check "размер gzip" bad "наш $a, gzip -6 $b"
# качество: размер на реальных файлах (текст ADR, исходник на 250 КБ, исходник Pascal, исполняемый файл) против gzip -6 и gzip -1
n=0
for f in "$F0" "$F1" "$F2" "$F3"; do
	curl -s "$U/f$n" -o "$TMP/f.id"; curl -s -H 'Accept-Encoding: gzip' "$U/f$n" -o "$TMP/f.gz"
	cmp -s "$TMP/f.id" "$f" || { head -c "$(wc -c < "$TMP/f.id")" "$f" | cmp -s - "$TMP/f.id" || check "/f$n: тело без сжатия равно файлу" bad "не совпало"; }
	gzip -dc < "$TMP/f.gz" 2>/dev/null | cmp -s - "$TMP/f.id" && r=ok || r=bad
	a=$(wc -c < "$TMP/f.gz"); b6=$(gzip -6 -c < "$TMP/f.id" | wc -c); b1=$(gzip -1 -c < "$TMP/f.id" | wc -c); o=$(wc -c < "$TMP/f.id")
	[ "$r" = ok ] && [ "$a" -le $((b6 * 110 / 100 + 64)) ] && check "$(basename "$f"): $o байт -> наш $a, gzip -6 $b6, gzip -1 $b1 (не хуже gzip -6 на 10%)" ok || check "$(basename "$f"): размер" bad "$o -> наш $a, gzip -6 $b6, gzip -1 $b1, распаковка $r"
	n=$((n+1))
done
# deflate (zlib): python
curl -s -H 'Accept-Encoding: deflate' -D "$TMP/h" "$U/json" -o "$TMP/json.z"
grep -qi '^content-encoding: deflate' "$TMP/h" && check "deflate: Content-Encoding" ok || check "deflate: заголовки" bad "$(cat "$TMP/h")"
python3 - "$TMP/json.z" "$TMP/json.id" <<'PY' && check "python zlib.decompress распаковывает наш deflate (zlib), тело совпадает" ok || check "python zlib" bad "не совпало"
import sys, zlib
z = open(sys.argv[1], 'rb').read(); o = open(sys.argv[2], 'rb').read()
d = zlib.decompress(z)
sys.exit(0 if d == o else 1)
PY
# curl --compressed
curl -s --compressed "$U/text" | cmp -s - "$TMP/text.id" && check "curl --compressed (HTTP/1.1)" ok || check "curl --compressed" bad "тело не совпало"
out=$(curl -s --compressed -D - -o /dev/null "$U/text" | tr -d '\r' | grep -ci '^content-encoding')
[ "$out" = 1 ] && check "curl --compressed: ответ был сжат" ok || check "curl --compressed: Content-Encoding" bad "$out"
# не сжимается
curl -s -H 'Accept-Encoding: compress' -D "$TMP/h" "$U/text" -o /dev/null; grep -qi '^content-encoding' "$TMP/h" && check "compress: не поддержан, ответ без кодирования" bad "$(cat "$TMP/h")" || check "compress: ответ без кодирования" ok
curl -s -H 'Accept-Encoding: gzip' -D "$TMP/h" "$U/small" -o /dev/null; grep -qi '^content-encoding' "$TMP/h" && check "/small: меньше порога" bad "$(cat "$TMP/h")" || check "/small: меньше порога, без кодирования" ok
curl -s -H 'Accept-Encoding: gzip' -D "$TMP/h" "$U/bin" -o /dev/null; grep -qi '^content-encoding' "$TMP/h" && check "/bin: тип не сжимаемый" bad "$(cat "$TMP/h")" || check "/bin: тип application/octet-stream не сжимается" ok
curl -s -H 'Accept-Encoding: gzip' -D "$TMP/h" "$U/rand" -o /dev/null; grep -qi '^content-encoding' "$TMP/h" && check "/rand: несжимаемые данные" bad "$(cat "$TMP/h")" || check "/rand: несжимаемые данные не раздуваются" ok
curl -s -H 'Accept-Encoding: gzip' -I -D "$TMP/h" "$U/text" -o /dev/null; grep -qi '^content-encoding: gzip' "$TMP/h" && check "HEAD: Content-Encoding как у GET" ok || check "HEAD" bad "$(cat "$TMP/h")"
# HTTP/2 (h2c)
curl -s --http2-prior-knowledge --compressed -w '%{http_version}' "$U/text" -o "$TMP/h2.out" > "$TMP/ver"
[ "$(cat "$TMP/ver")" = 2 ] && cmp -s "$TMP/h2.out" "$TMP/text.id" && check "curl --http2-prior-knowledge --compressed: HTTP/2, тело совпадает" ok || check "curl h2 --compressed" bad "версия $(cat "$TMP/ver")"
curl -s --http2-prior-knowledge -H 'Accept-Encoding: gzip' -D "$TMP/h" "$U/text" -o "$TMP/h2.gz"
grep -qi '^content-encoding: gzip' "$TMP/h" && gzip -dc < "$TMP/h2.gz" | cmp -s - "$TMP/text.id" && check "h2: gzip -dc распаковывает ответ потока" ok || check "h2 gzip" bad "$(cat "$TMP/h")"
curl -s --http2 --compressed "$U/json" | cmp -s - "$TMP/json.id" && check "curl --http2 (Upgrade h2c) --compressed" ok || check "curl Upgrade --compressed" bad "тело не совпало"
# наш клиент против нашего сервера: по HTTP/1.1 и h2c
want_len=60000
want_crc=$(python3 -c "import zlib,sys;c=zlib.crc32(open('$TMP/text.id','rb').read());print(c-(1<<32) if c>=(1<<31) else c)")
out=$( ( echo Web_devCompressServe.Fetch ) | FETCH_URL="$U/text" BB_KERNEL=active "$BB/tools/run64.sh" 2>&1 | grep '^h1')
echo "$out" | grep -q "err=0 status=200 len=$want_len crc=$want_crc decoded=1" && check "WebClient: gzip от нашего сервера распакован, CRC-32 тела верен" ok || check "WebClient против сервера" bad "$out"
out=$( ( echo Web_devCompressServe.FetchH2 ) | FETCH_URL="$U/text" BB_KERNEL=active "$BB/tools/run64.sh" 2>&1 | grep '^h2')
echo "$out" | grep -q "err=0 status=200 len=$want_len crc=$want_crc decoded=1" && check "WebH2Client: gzip по h2c распакован, CRC-32 тела верен" ok || check "WebH2Client против сервера" bad "$out"
kill $SPID 2>/dev/null; SPID=""
# WebClient против python http.server
cat > "$TMP/srv.py" <<'PY'
import gzip, http.server, socketserver, sys, zlib
words = "alpha beta gamma <b>delta</b> epsilon zeta, eta; theta. iota kappa lambda mu nu xi omicron pi rho".split()
x = 7; out = []
for _ in range(20000):
    x = (x * 1103515245 + 12345) & 0x7FFFFFFF
    out.append(words[(x >> 8) % len(words)])
DATA = " ".join(out).encode()[:100000]
def rawdeflate(d):
    c = zlib.compressobj(6, zlib.DEFLATED, -15); return c.compress(d) + c.flush()
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def send(self, enc, body, chunked=False):
        self.send_response(200); self.send_header("Content-Type", "text/plain")
        if enc: self.send_header("Content-Encoding", enc)
        if chunked:
            self.send_header("Transfer-Encoding", "chunked"); self.end_headers()
            for i in range(0, len(body), 777):
                p = body[i:i+777]; self.wfile.write(b"%x\r\n" % len(p) + p + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        else:
            self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def do_GET(self):
        p = self.path
        if p == "/gzip": self.send("gzip", gzip.compress(DATA))
        elif p == "/xgzip": self.send("x-gzip", gzip.compress(DATA))
        elif p == "/deflate": self.send("deflate", zlib.compress(DATA))
        elif p == "/rawdeflate": self.send("deflate", rawdeflate(DATA))
        elif p == "/gzipchunked": self.send("gzip", gzip.compress(DATA), True)
        elif p == "/plain": self.send(None, DATA)
        elif p == "/data": self.send(None, DATA)
        else: self.send_error(404)
socketserver.TCPServer.allow_reuse_address = True
with socketserver.TCPServer(("127.0.0.1", int(sys.argv[1])), H) as s:
    s.serve_forever()
PY
PP=$(freeport)
python3 "$TMP/srv.py" $PP & PPID2=$!
sleep 1
dcrc=$(python3 - <<'PY'
import zlib
words = "alpha beta gamma <b>delta</b> epsilon zeta, eta; theta. iota kappa lambda mu nu xi omicron pi rho".split()
x = 7; out = []
for _ in range(20000):
    x = (x * 1103515245 + 12345) & 0x7FFFFFFF
    out.append(words[(x >> 8) % len(words)])
d = " ".join(out).encode()[:100000]
c = zlib.crc32(d); print(len(d), c - (1 << 32) if c >= (1 << 31) else c)
PY
)
dlen=${dcrc% *}; dc=${dcrc#* }
for path in gzip xgzip deflate rawdeflate gzipchunked plain; do
	out=$( ( echo Web_devCompressServe.Fetch ) | FETCH_URL="http://127.0.0.1:$PP/$path" BB_KERNEL=active "$BB/tools/run64.sh" 2>&1 | grep '^h1')
	exp="decoded=1"; [ "$path" = plain ] && exp="decoded=0"
	echo "$out" | grep -q "err=0 status=200 len=$dlen crc=$dc $exp" && check "WebClient против python: /$path" ok || check "WebClient против python /$path" bad "$out"
done
kill $PPID2 2>/dev/null; PPID2=""
[ $FAILS -eq 0 ] && echo "tests: failed 0" || { echo "tests: failed $FAILS"; exit 1; }

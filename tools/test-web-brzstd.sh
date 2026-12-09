#!/bin/sh
# br и zstd (ADR 0202) против внешних реализаций:
#  - сервер Web_devCompressServe: ответы br и zstd читают python brotli (эталонная библиотека Google), системный zstd и
#    curl --compressed (HTTP/1.1 и h2c); размеры на файлах против brotli q1/q5 и zstd -1/-3;
#  - сервер распаковывает тела запросов, сжатые системным zstd (-1, -19 --long, несколько кадров) и python brotli (q1, q11,
#    lgwin 24), и curl --data-binary с Content-Encoding;
#  - клиент WebClient: ответы python-сервера в br (q5, q11) и zstd (-3, -19) распаковываются; тело запроса, сжатое нашим br
#    и zstd, распаковывают python brotli и системный zstd (сервер на python);
#  - Bench: наши скорость и размер (gzip -6, br, zstd) рядом с zstd -b1/-b3 и python brotli q1/q5 — только печать.
#
#   BB_KERNEL=active tools/iso.sh tools/test-web-brzstd.sh
set -u
. "$(dirname "$0")/env.sh"
[ -x "$INTERP" ] || { echo "test-web-brzstd: нет $INTERP" >&2; exit 2; }
command -v curl >/dev/null && command -v python3 >/dev/null && command -v zstd >/dev/null && python3 -c 'import brotli' 2>/dev/null \
	|| { echo "SKIP test-web-brzstd: нужны curl, zstd, python3 и python brotli"; exit 0; }
BB_KERNEL=active "$BB/tools/go64.sh" CryptoTLS CryptoTLSPush Taskarch Tasks AsyncIO WebHttp WebDeflate WebZstd WebBrotliDict WebBrotli WebEncoding Os LinOs WebServer WebTls WebHpack WebH2 WebWs WebWsDeflate WebWsServer WebH2Client WebClient CryptoSHA1 CryptoBase64 Web_devCompressServe >/tmp/web-brzstd-build.log 2>&1 || { tail -20 /tmp/web-brzstd-build.log >&2; exit 2; }
TMP=$(mktemp -d); trap 'kill $SPID $PPID2 2>/dev/null; rm -rf "$TMP"' EXIT
SPID=""; PPID2=""
FAILS=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1: $3"; FAILS=$((FAILS+1)); fi; }
freeport() { python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1])'; }
unbr() { python3 -c 'import brotli,sys;sys.stdout.buffer.write(brotli.decompress(sys.stdin.buffer.read()))'; }
P=$(freeport)
F0="$BB/docs/adr/0106-web-http2-alpn.md"; F1="$BB/Crypto/Mod/TLS.cp"; F2="$BB/Std/Mod/Inflate.cp"; F3="$INTERP"
( echo Web_devCompressServe.Serve; sleep 300 ) | PACK_FILES="$F0:$F1:$F2:$F3" WEB_PORT=$P BB_KERNEL=active "$BB/tools/run64.sh" >"$TMP/srv.log" 2>&1 &
SPID=$!
i=0; while ! grep -q ready "$TMP/srv.log" && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done
U="http://127.0.0.1:$P"
curl -s "$U/text" -o "$TMP/text.id"
# --- ответы сервера ---
for enc in br zstd; do
	curl -s -H "Accept-Encoding: $enc" -D "$TMP/h" "$U/text" -o "$TMP/text.$enc"
	grep -qi "^content-encoding: $enc" "$TMP/h" && grep -qi '^vary: accept-encoding' "$TMP/h" && check "$enc: Content-Encoding и Vary" ok || check "$enc: заголовки" bad "$(cat "$TMP/h")"
	if [ $enc = br ]; then unbr < "$TMP/text.br" > "$TMP/text.d" 2>"$TMP/err"; else zstd -q -d -c < "$TMP/text.zstd" > "$TMP/text.d" 2>"$TMP/err"; fi
	cmp -s "$TMP/text.d" "$TMP/text.id" && check "$enc: внешний распаковщик читает наш ответ, тело совпадает" ok || check "$enc: распаковка" bad "$(cat "$TMP/err")"
	curl -s --compressed -H "Accept-Encoding: $enc" "$U/text" | cmp -s - "$TMP/text.id" && check "curl --compressed ($enc, HTTP/1.1)" ok || check "curl --compressed $enc" bad "тело не совпало"
	curl -s --http2-prior-knowledge --compressed -H "Accept-Encoding: $enc" -w '%{http_version}' "$U/json" -o "$TMP/h2.out" > "$TMP/ver"
	curl -s "$U/json" -o "$TMP/json.id"
	[ "$(cat "$TMP/ver")" = 2 ] && cmp -s "$TMP/h2.out" "$TMP/json.id" && check "curl h2c --compressed ($enc)" ok || check "curl h2c $enc" bad "версия $(cat "$TMP/ver")"
done
zstd -q -t "$TMP/text.zstd" && check "zstd -t: XXH64 и размер кадра верны" ok || check "zstd -t" bad "проверка кадра"
curl -s -H 'Accept-Encoding: gzip, deflate, br, zstd' -D "$TMP/h" "$U/text" -o /dev/null
grep -qi '^content-encoding: gzip' "$TMP/h" && check "как браузер (gzip, deflate, br, zstd): при равных весах gzip" ok || check "порядок" bad "$(cat "$TMP/h")"
# размеры на файлах
n=0
for f in "$F0" "$F1" "$F2" "$F3"; do
	curl -s "$U/f$n" -o "$TMP/f.id"
	curl -s -H 'Accept-Encoding: br' "$U/f$n" -o "$TMP/f.br"; curl -s -H 'Accept-Encoding: zstd' "$U/f$n" -o "$TMP/f.zst"
	unbr < "$TMP/f.br" 2>/dev/null | cmp -s - "$TMP/f.id" && rb=ok || rb=bad
	zstd -q -d -c < "$TMP/f.zst" 2>/dev/null | cmp -s - "$TMP/f.id" && rz=ok || rz=bad
	o=$(wc -c < "$TMP/f.id"); a=$(wc -c < "$TMP/f.br"); b=$(wc -c < "$TMP/f.zst")
	q1=$(python3 -c "import brotli,sys;print(len(brotli.compress(open(sys.argv[1],'rb').read(),quality=1)))" "$TMP/f.id")
	q5=$(python3 -c "import brotli,sys;print(len(brotli.compress(open(sys.argv[1],'rb').read(),quality=5)))" "$TMP/f.id")
	z1=$(zstd -q -1 -c < "$TMP/f.id" | wc -c); z3=$(zstd -q -3 -c < "$TMP/f.id" | wc -c)
	# простейший упаковщик: не хуже brotli q1 и zstd -1 больше чем на 25%
	[ $rb = ok ] && [ "$a" -le $((q1 * 125 / 100 + 64)) ] && check "$(basename "$f"): $o -> br $a (brotli q1 $q1, q5 $q5)" ok || check "$(basename "$f"): br" bad "$o -> $a, q1 $q1, распаковка $rb"
	[ $rz = ok ] && [ "$b" -le $((z1 * 125 / 100 + 64)) ] && check "$(basename "$f"): $o -> zstd $b (zstd -1 $z1, -3 $z3)" ok || check "$(basename "$f"): zstd" bad "$o -> $b, -1 $z1, распаковка $rz"
	n=$((n+1))
done
# --- тела запросов, сжатые внешними ---
post() { # $1 кодирование, $2 файл сжатого, $3 исходный, $4 подпись
	curl -s -X POST -H "Content-Encoding: $1" -H 'Content-Type: application/octet-stream' --data-binary @"$2" -D "$TMP/ph" "$U/echo" -o "$TMP/echo.out"
	grep -qi '^x-decoded: 1' "$TMP/ph" && cmp -s "$TMP/echo.out" "$3" && check "сервер распаковал тело запроса: $4" ok || check "тело запроса $4" bad "$(head -1 "$TMP/ph") $(wc -c < "$TMP/echo.out")"
}
for lv in -1 -19; do zstd -q $lv -c < "$F1" > "$TMP/b.zst"; post zstd "$TMP/b.zst" "$F1" "zstd $lv, $(wc -c < "$F1") байт"; done
zstd -q --ultra -22 --long=27 -c < "$F3" > "$TMP/b.zst"; post zstd "$TMP/b.zst" "$F3" "zstd --ultra -22 --long, $(wc -c < "$F3") байт"
{ zstd -q -3 -c < "$F0"; zstd -q -3 -c < "$F2"; } > "$TMP/b.zst"; cat "$F0" "$F2" > "$TMP/b.plain"; post zstd "$TMP/b.zst" "$TMP/b.plain" "два кадра zstd"
for q in 1 11; do
	python3 -c "import brotli,sys;sys.stdout.buffer.write(brotli.compress(open(sys.argv[1],'rb').read(),quality=$q,lgwin=24))" "$F1" > "$TMP/b.br"
	post br "$TMP/b.br" "$F1" "brotli q$q lgwin 24"
done
python3 -c "import brotli,sys;sys.stdout.buffer.write(brotli.compress(open(sys.argv[1],'rb').read(),quality=11))" "$F3" > "$TMP/b.br"
post br "$TMP/b.br" "$F3" "brotli q11, исполняемый файл"
gzip -9 -c < "$F1" > "$TMP/b.gz"; post gzip "$TMP/b.gz" "$F1" "gzip -9"
curl -s -X POST -H 'Content-Encoding: compress' --data-binary @"$F0" -D "$TMP/ph" "$U/echo" -o /dev/null
grep -q ' 415' "$TMP/ph" && grep -qi '^accept-encoding: gzip, deflate, br, zstd' "$TMP/ph" && check "неизвестное кодирование тела — 415 с Accept-Encoding" ok || check "415" bad "$(cat "$TMP/ph")"
kill $SPID 2>/dev/null; SPID=""
# --- наш клиент против python ---
cat > "$TMP/srv.py" <<'PY'
import brotli, gzip, http.server, socketserver, subprocess, sys, zlib
DATA = open(sys.argv[2], "rb").read()
def zstd(d, *a):
    return subprocess.run(["zstd", "-q", "-c"] + list(a), input=d, stdout=subprocess.PIPE, check=True).stdout
BODIES = {"/br5": ("br", brotli.compress(DATA, quality=5)), "/br11": ("br", brotli.compress(DATA, quality=11)),
          "/zstd3": ("zstd", zstd(DATA, "-3")), "/zstd19": ("zstd", zstd(DATA, "-19", "--long"))}
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def reply(self, enc, body):
        self.send_response(200); self.send_header("Content-Type", "text/plain")
        if enc: self.send_header("Content-Encoding", enc)
        self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def do_GET(self):
        if self.path in BODIES: self.reply(*BODIES[self.path])
        else: self.send_error(404)
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        enc = self.headers.get("Content-Encoding", "")
        if enc == "br": body = brotli.decompress(body)
        elif enc == "zstd": body = subprocess.run(["zstd", "-q", "-d", "-c"], input=body, stdout=subprocess.PIPE, check=True).stdout
        elif enc == "gzip": body = gzip.decompress(body)
        self.reply(None, body)
socketserver.TCPServer.allow_reuse_address = True
with socketserver.TCPServer(("127.0.0.1", int(sys.argv[1])), H) as s:
    s.serve_forever()
PY
PP=$(freeport)
python3 "$TMP/srv.py" $PP "$F1" & PPID2=$!
sleep 1
crc=$(python3 -c "import zlib,sys;c=zlib.crc32(open(sys.argv[1],'rb').read());print(c-(1<<32) if c>=(1<<31) else c)" "$F1"); len=$(wc -c < "$F1")
for path in br5 br11 zstd3 zstd19; do
	out=$( ( echo Web_devCompressServe.Fetch ) | FETCH_URL="http://127.0.0.1:$PP/$path" BB_KERNEL=active "$BB/tools/run64.sh" 2>&1 | grep '^h1')
	echo "$out" | grep -q "err=0 status=200 len=$len crc=$crc decoded=1" && check "WebClient распаковал /$path от python" ok || check "WebClient /$path" bad "$out"
done
# тело запроса: наш /text (60 КБ), сжатый нашим кодированием, распаковывает python; ответ — тело как есть
want=$( ( echo Web_devCompressServe.Post ) | FETCH_URL="http://127.0.0.1:$PP/echo" BB_KERNEL=active "$BB/tools/run64.sh" 2>&1 | grep '^post')
for enc in gzip br zstd; do
	out=$( ( echo Web_devCompressServe.Post ) | FETCH_ENC=$enc FETCH_URL="http://127.0.0.1:$PP/echo" BB_KERNEL=active "$BB/tools/run64.sh" 2>&1 | grep '^post')
	[ -n "$want" ] && [ "$out" = "$want" ] && echo "$out" | grep -q 'err=0 status=200 len=60000' && check "WebClient сжал тело запроса $enc, python распаковал" ok || check "тело запроса $enc" bad "$out / $want"
done
kill $PPID2 2>/dev/null; PPID2=""
# --- скорость и размер (печать) ---
echo "BENCH файл байт кодирование сжато сжатие_МБ/с распаковка_МБ/с (наши)"
( echo Web_devCompressServe.Bench ) | PACK_FILES="$F0:$F1:$F2:$F3" BB_KERNEL=active "$BB/tools/run64.sh" 2>&1 | grep '^bench' | sed 's/^/BENCH /' > "$TMP/bench"
cat "$TMP/bench"
grep -q BAD "$TMP/bench" && check "Bench: круг упаковать — распаковать" bad "$(grep BAD "$TMP/bench")" || check "Bench: круг упаковать — распаковать" ok
for f in "$F1" "$F3"; do
	for l in 1 3; do echo "BENCH system zstd -b$l $(basename "$f"): $(zstd -b$l -i1 "$f" 2>&1 | tr '\r' '\n' | grep -E 'MB/s,' | tail -1 | sed 's/.*->//')"; done
	python3 - "$f" <<'PY'
import brotli, sys, time
d = open(sys.argv[1], "rb").read()
for q in (1, 5):
    t = time.time(); n = 0
    while time.time() - t < 0.3: c = brotli.compress(d, quality=q); n += 1
    ct = (time.time() - t) / n; t = time.time(); m = 0
    while time.time() - t < 0.3: brotli.decompress(c); m += 1
    dt = (time.time() - t) / m
    print("BENCH python brotli q%d %s: %d -> %d, %.0f MB/s, %.0f MB/s" % (q, sys.argv[1].split("/")[-1], len(d), len(c), len(d) / ct / 1e6, len(d) / dt / 1e6))
PY
done
[ $FAILS -eq 0 ] && echo "tests: failed 0" || { echo "tests: failed $FAILS"; exit 1; }

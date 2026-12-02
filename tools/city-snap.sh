#!/bin/sh
# Кадры «Города и эпидемии» без экрана: мир ObxCity (виртуальные акторы) идёт до
# заданных суток, на каждых — кадр в PPM и PNG: карта районов и кривая S, E, I, R.
#
#   tools/city-snap.sh                                   # 8 x 8 районов по 312 жителей: сутки 0, 30, 45, 60
#   tools/city-snap.sh --days 0,35,60,100 --out docs/img --name city
#   tools/city-snap.sh --side 10 --pd 480 --seed 5 --size 1000
#   tools/city-snap.sh --keep-ppm                        # оставить и PPM
#
# Ключи: --out каталог (по умолчанию .work/city), --side районов по стороне, --pd жителей в
# районе (кратно 24), --seed зерно, --cases заразных в начале (по умолчанию жителей / 400),
# --total суток ряда, --days сутки кадров через запятую, --hour час кадра в сутках (по
# умолчанию 13: жители на работе и в школе), --size ширина кадра в точках, --name начало имён
# файлов, --keep-ppm — не стирать PPM. PNG собирает python3 из PPM.
# Перед запуском — tools/build64.sh.
set -eu
. "$(dirname "$0")/env.sh"

OUT="$BB/.work/city"; SIDE=8; PD=312; SEED=2; CASES=""; TOTAL=120; DAYS=0,30,45,60; HOUR=13; SIZE=800; NAME=""; KEEP=0
while [ $# -gt 0 ]; do
	case "$1" in
		--out) OUT=$2; shift 2;;
		--side) SIDE=$2; shift 2;;
		--pd) PD=$2; shift 2;;
		--seed) SEED=$2; shift 2;;
		--cases) CASES=$2; shift 2;;
		--total) TOTAL=$2; shift 2;;
		--days) DAYS=$2; shift 2;;
		--hour) HOUR=$2; shift 2;;
		--size) SIZE=$2; shift 2;;
		--name) NAME=$2; shift 2;;
		--keep-ppm) KEEP=1; shift;;
		*) echo "city-snap: неизвестный ключ $1" >&2; exit 2;;
	esac
done
[ -n "$NAME" ] || NAME="city-s$SEED"
[ -n "$CASES" ] || CASES=$((SIDE * SIDE * PD / 400))
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
"$BB/tools/go64.sh" ActorV ActorVGrain ActorVRemind ActorVWindow ObxCity Obx_devCitySnap > "${TMPDIR:-/tmp}/city-compile.log" 2>&1 \
	|| { tail -20 "${TMPDIR:-/tmp}/city-compile.log"; exit 1; }
cmd=$(mktemp)
trap 'rm -f "$cmd"' EXIT
echo "Obx_devCitySnap.Run" > "$cmd"
(cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" nice "$INTERP" --OUT="$OUT" --NAME="$NAME" --DAYS="$DAYS" \
	--SIDE="$SIDE" --PD="$PD" --SEED="$SEED" --CASES="$CASES" --TOTAL="$TOTAL" --HOUR="$HOUR" --SIZE="$SIZE" < "$cmd")
python3 - "$OUT" "$NAME" "$KEEP" <<'PY'
import glob, os, struct, sys, zlib
out, name, keep = sys.argv[1], sys.argv[2], sys.argv[3] == "1"
for ppm in sorted(glob.glob(f"{out}/{name}-*.ppm")):
    data = open(ppm, "rb").read()
    parts = data.split(b"\n", 1)
    magic, w, h, mx = parts[0].split()
    w, h = int(w), int(h)
    pix = parts[1][: w * h * 3]
    raw = b"".join(b"\x00" + pix[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) \
        + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
    open(ppm[:-4] + ".png", "wb").write(png)
    if not keep:
        os.remove(ppm)
    print(ppm[:-4] + ".png")
PY

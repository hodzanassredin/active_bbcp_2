#!/bin/sh
# Кадры Particle Life без экрана: мир ObxLife (виртуальные акторы) идёт до
# заданных шагов, на каждом — снимок в PPM и PNG.
#
#   tools/plife-snap.sh                                  # 16 x 16 клеток, 6 видов, зерно 1: кадры 0, 300, 1000
#   tools/plife-snap.sh --seed 5 --steps 0,500,2000 --out docs/img
#   tools/plife-snap.sh --g 24 --per 20 --k 5 --size 900 --name life5
#   tools/plife-snap.sh --keep-ppm                         # оставить и PPM
#
# Ключи: --out каталог (по умолчанию .work/plife), --g клеток по стороне,
# --k видов, --per частиц на клетку, --seed зерно (матрица притяжения и
# начальные положения), --steps шаги кадров через запятую, --size сторона
# кадра в точках, --name начало имён файлов, --keep-ppm — не стирать PPM.
# PNG собирает python3 из PPM.
# Перед запуском — tools/build64.sh.
set -eu
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

OUT="$BB/.work/plife"; G=16; K=6; PER=16; SEED=1; STEPS=0,300,1000; SIZE=800; NAME=""; KEEP=0
while [ $# -gt 0 ]; do
	case "$1" in
		--out) OUT=$2; shift 2;;
		--g) G=$2; shift 2;;
		--k) K=$2; shift 2;;
		--per) PER=$2; shift 2;;
		--seed) SEED=$2; shift 2;;
		--steps) STEPS=$2; shift 2;;
		--size) SIZE=$2; shift 2;;
		--name) NAME=$2; shift 2;;
		--keep-ppm) KEEP=1; shift;;
		*) echo "plife-snap: неизвестный ключ $1" >&2; exit 2;;
	esac
done
[ -n "$NAME" ] || NAME="plife-s$SEED"
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
"$BB/tools/go64.sh" ActorV ActorVGrain ObxLife Obx_devLifeSnap > "${TMPDIR:-/tmp}/plife-compile.log" 2>&1 \
	|| { tail -20 "${TMPDIR:-/tmp}/plife-compile.log"; exit 1; }
cmd=$(mktemp)
trap 'rm -f "$cmd"' EXIT
echo "Obx_devLifeSnap.Run" > "$cmd"
(cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" nice "$INTERP" --OUT="$OUT" --NAME="$NAME" --STEPS="$STEPS" \
	--G="$G" --K="$K" --PER="$PER" --SEED="$SEED" --SIZE="$SIZE" < "$cmd")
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

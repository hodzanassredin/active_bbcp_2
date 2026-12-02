#!/bin/sh
# Кадры «Города и эпидемии» без экрана: мир ObxCity (виртуальные акторы) идёт до
# заданных суток, на каждых — кадр в PPM и PNG: карта районов и кривая S, E, I, R.
#
#   tools/city-snap.sh                                   # 8 x 8 районов по 312 жителей: сутки 0, 30, 45, 60
#   tools/city-snap.sh --days 0,35,60,100 --out docs/img --name city
#   tools/city-snap.sh --side 10 --pd 480 --seed 5 --size 1000
#   tools/city-snap.sh --keep-ppm                        # оставить и PPM
#   tools/city-snap.sh --map --total 200 --days 0,50,80,110 --out docs/img --name city-osm   # карта OpenStreetMap
#
# Ключи: --out каталог (по умолчанию .work/city), --side районов по стороне, --pd жителей в
# районе (кратно 24), --seed зерно, --cases заразных в начале (по умолчанию жителей / 400),
# --total суток ряда, --days сутки кадров через запятую, --hour час кадра в сутках (по
# умолчанию 13: жители на работе и в школе), --size ширина кадра в точках, --name начало имён
# файлов, --keep-ppm — не стирать PPM. PNG собирает python3 (Pillow) из PPM и подписей: сутки, час,
# легенда цветов, оси и подпись цвета карты — по-русски; цвет района — доля болеющих сейчас (E + I).
# Режим «карта»: --map [файл] (по умолчанию Obx/Rsrc/City/kaluga.cmap, Калуга; нужны данные
# tools/city-osm-fetch.py), --cases заразных в начале (по умолчанию 1/400 жителей), --at район вспышки
# (-2 самый населённый, -1 по всему городу); --side и --pd не нужны; кадр с атрибуцией
# «© OpenStreetMap contributors, ODbL», районы 1 км, точки зданий.
# Перед запуском — tools/build64.sh.
set -eu
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

OUT="$BB/.work/city"; SIDE=8; PD=312; SEED=2; CASES=""; TOTAL=120; DAYS=0,30,45,60; HOUR=13; SIZE=800; NAME=""; KEEP=0
MAP=""; AT=-2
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
		--map) if [ $# -ge 2 ] && [ "${2#-}" = "$2" ]; then MAP=$2; shift 2; else MAP="Obx/Rsrc/City/kaluga.cmap"; shift; fi;;
		--at) AT=$2; shift 2;;
		*) echo "city-snap: неизвестный ключ $1" >&2; exit 2;;
	esac
done
[ -n "$NAME" ] || { if [ -n "$MAP" ]; then NAME="city-osm-s$SEED"; else NAME="city-s$SEED"; fi; }
if [ -z "$CASES" ]; then
	if [ -n "$MAP" ]; then CASES=-25; else CASES=$((SIDE * SIDE * PD / 400)); fi
fi
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
"$BB/tools/go64.sh" ActorV ActorVGrain ActorVRemind ActorVWindow ObxCityMap ObxCity Obx_devCitySnap > "${TMPDIR:-/tmp}/city-compile.log" 2>&1 \
	|| { tail -20 "${TMPDIR:-/tmp}/city-compile.log"; exit 1; }
cmd=$(mktemp)
trap 'rm -f "$cmd"' EXIT
echo "Obx_devCitySnap.Run" > "$cmd"
(cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" nice "$INTERP" --OUT="$OUT" --NAME="$NAME" --DAYS="$DAYS" \
	--SIDE="$SIDE" --PD="$PD" --SEED="$SEED" --CASES="$CASES" --TOTAL="$TOTAL" --HOUR="$HOUR" --SIZE="$SIZE" \
	--MAP="$MAP" --AT="$AT" < "$cmd")
python3 - "$OUT" "$NAME" "$KEEP" <<'PY'
# PPM + подписи <имя>.lab (модуль Obx_devCitySnap кириллицы не рисует) -> PNG. Нужен Pillow и DejaVu Sans.
import glob, os, sys
from PIL import Image, ImageDraw, ImageFont
out, name, keep = sys.argv[1], sys.argv[2], sys.argv[3] == "1"
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
WHITE, GREY, TXT = (255, 255, 255), (160, 170, 190), (210, 218, 232)
LEG = ["здоров (S)", "заражён, ещё не заразен (E)", "болен, заразен (I)", "переболел (R)"]
for ppm in sorted(glob.glob(f"{out}/{name}-*.ppm")):
    data = open(ppm, "rb").read()
    head, pix = data.split(b"\n", 1)
    _, w, h, _ = head.split()
    w, h = int(w), int(h)
    img = Image.frombytes("RGB", (w, h), pix[: w * h * 3])
    d = ImageDraw.Draw(img)
    lab = ppm[:-4] + ".lab"
    for ln in open(lab, encoding="ascii"):
        f = ln.split()
        kind, (x, y, fs, a, b, c, e) = f[0], [int(v) for v in f[1:]]
        font = ImageFont.truetype(FONT, fs)
        if kind == "title":
            t = f"сутки {a}, час {b}   |   жителей {c}   |   болеют сейчас (E+I): {e}"
            d.text((x, y), t, font=font, fill=WHITE)
        elif kind == "leg":
            d.text((x, y), LEG[a], font=font, fill=TXT)
        elif kind == "cap":
            d.text((x, y), "район 1 км: доля болеющих сейчас" if a == 1 else "район: доля болеющих сейчас", font=font, fill=TXT)
        elif kind == "osm":
            d.text((x, y), "© OpenStreetMap contributors, ODbL", font=font, fill=(200, 205, 215))
        elif kind == "cap0":
            d.text((x, y), "0 %", font=font, fill=GREY, anchor="ra")
        elif kind == "cap1":
            d.text((x, y), f"{a} % и больше", font=font, fill=GREY)
        elif kind == "ytitle":
            d.text((x, y), "% жителей", font=font, fill=TXT)
        elif kind == "xtitle":
            d.text((x, y), "сутки", font=font, fill=TXT)
        elif kind == "num":
            d.text((x, y), str(a), font=font, fill=GREY)
        elif kind == "pct":
            d.text((x, y), f"{a} %", font=font, fill=GREY)
    img.save(ppm[:-4] + ".png", optimize=True)
    os.remove(lab)
    if not keep:
        os.remove(ppm)
    print(ppm[:-4] + ".png")
PY

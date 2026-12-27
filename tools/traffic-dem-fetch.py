#!/usr/bin/env python3
"""Рельеф Калуги из Copernicus DEM GLO-30 -> Obx/Rsrc/Traffic/kaluga.dem (формат DEM1).

Источник: Copernicus DEM GLO-30 (ЕКА/Airbus, 30 м, DSM), открытый бакет AWS
s3://copernicus-dem-30m (без ключей), плитка Copernicus_DSM_COG_10_N54_00_E036_00_DEM.
Лицензия: Copernicus DEM, свободное использование с указанием источника
("Produced using Copernicus WorldDEM-30 (c) DLR e.V. 2010-2014 and (c) Airbus Defence and Space GmbH 2014-2018
provided under COPERNICUS by the European Union and ESA; all rights reserved").

Рамка и проекция те же, что у kaluga.tmap: x = (lon-lon0)*111320*cos(latc), y = (lat-lat0)*110574, метры от юго-запада.
Сетка с шагом STEP метров, билинейная выборка из плитки; высоты int16 в дециметрах.

Формат DEM1 (little-endian): "DEM1", u32 cols, u32 rows, u32 step_m, i32 minDm, затем rows*cols int16;
строки с юга на север (j=0 — юг), столбцы с запада на восток; узел (i,j) в точке x=i*step, y=j*step.

Запуск: python3 -I tools/traffic-dem-fetch.py [--tif путь.tif]   (без --tif скачивает плитку в .work/traffic-osm)
"""
import math, os, struct, sys, urllib.request
from PIL import Image

Image.MAX_IMAGE_PIXELS = None
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BBOX = (54.44, 36.08, 54.60, 36.42)
STEP = 40
TILE = "Copernicus_DSM_COG_10_N54_00_E036_00_DEM"
URL = "https://copernicus-dem-30m.s3.amazonaws.com/%s/%s.tif" % (TILE, TILE)
OUT = os.path.join(ROOT, "Obx", "Rsrc", "Traffic", "kaluga.dem")


def main():
    tif = None
    if "--tif" in sys.argv:
        tif = sys.argv[sys.argv.index("--tif") + 1]
    if tif is None:
        cache = os.path.join(ROOT, ".work", "traffic-osm")
        os.makedirs(cache, exist_ok=True)
        tif = os.path.join(cache, TILE + ".tif")
        if not os.path.exists(tif):
            urllib.request.urlretrieve(URL, tif)
    im = Image.open(tif)
    W, H = im.size  # 2400 x 3600: плитка 1 градус, строка 0 — широта 55
    s, w, n, e = BBOX
    kx, ky = 111320.0 * math.cos(math.radians((s + n) / 2)), 110574.0
    cols = int((e - w) * kx // STEP) + 1
    rows = int((n - s) * ky // STEP) + 1
    # окно плитки с запасом
    px0, px1 = int((w - 36) * W) - 2, int((e - 36) * W) + 3
    py0, py1 = int((55 - n) * H) - 2, int((55 - s) * H) + 3
    win = im.crop((px0, py0, px1, py1))
    ww, wh = win.size
    data = struct.unpack("<%df" % (ww * wh), win.tobytes())

    def px(ix, iy):
        return data[min(max(iy, 0), wh - 1) * ww + min(max(ix, 0), ww - 1)]

    vals = []
    for j in range(rows):
        lat = s + j * STEP / ky
        fy = (55 - lat) * H - 0.5 - py0
        for i in range(cols):
            lon = w + i * STEP / kx
            fx = (lon - 36) * W - 0.5 - px0
            x0, y0 = math.floor(fx), math.floor(fy)
            tx, ty = fx - x0, fy - y0
            h = (px(x0, y0) * (1 - tx) * (1 - ty) + px(x0 + 1, y0) * tx * (1 - ty)
                 + px(x0, y0 + 1) * (1 - tx) * ty + px(x0 + 1, y0 + 1) * tx * ty)
            vals.append(int(round(h * 10)))
    mn, mx = min(vals), max(vals)
    with open(OUT, "wb") as f:
        f.write(b"DEM1" + struct.pack("<IIIi", cols, rows, STEP, mn))
        f.write(struct.pack("<%dh" % len(vals), *vals))
    print("kaluga.dem: %dx%d шаг %d м, высоты %.1f..%.1f м, %d байт" % (cols, rows, STEP, mn / 10, mx / 10, os.path.getsize(OUT)))


main()

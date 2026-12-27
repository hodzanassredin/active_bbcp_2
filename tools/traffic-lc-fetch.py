#!/usr/bin/env python3
"""Покров земли Калуги из OpenStreetMap -> Obx/Rsrc/Traffic/kaluga.lc (формат LC1) для 3D-вида демо машин (ADR 0071).

Источник: OpenStreetMap, Overpass API (зеркало maps.mail.ru), © OpenStreetMap contributors, ODbL. Рамка и проекция — как у kaluga.tmap
(x = (lon-lon0)*111320*cos(latc), y = (lat-lat0)*110574, метры от юго-западного угла).

Классы (байт на тексель): 0 прочее (поле по умолчанию), 1 вода (natural=water, waterway=riverbank, water=*, реки и ручьи линиями),
2 лес (landuse=forest, natural=wood, scrub), 3 луг и парк (landuse=grass|meadow|recreation_ground|village_green|cemetery,
natural=grassland, leisure=park|garden|pitch), 4 жилая застройка (landuse=residential), 5 промзона и торговля
(landuse=industrial|commercial|retail|railway|garages), 6 пашня и сады (landuse=farmland|orchard|vineyard|allotments|farmyard),
7 болото (natural=wetland). Порядок рисования снизу вверх: 6, 3, 4, 5, 2, 7, 1; ручьи и реки линиями — поверх всего.
Многоугольники с дырами (relation type=multipolygon): кольца собираются из путей по совпадающим концам, внутренние вырезаются.

Растр: шаг TEXEL = 12 м, столбец i — x = i*TEXEL, строка j — y = j*TEXEL (строка 0 — юг). Размер 1831 x 1475.
Формат LC1 (little-endian): "LC1 " (0x2031434C), u32 cols, u32 rows, u32 texel (м), u32 длина остатка в байтах; затем по строкам с юга на север серии
(u8 класс, u16 длина серии), серии строки дают ровно cols текселей. Размер файла — в выводе скрипта.

Запуск: python3 -I tools/traffic-lc-fetch.py [--from-cache]   (кэш плиток .work/traffic-osm/lc-<вид>-<i>-<j>.json)
"""
import importlib.util
import math
import os
import struct
import sys

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
spec = importlib.util.spec_from_file_location("trafficosm", os.path.join(HERE, "traffic-osm-fetch.py"))
osm = importlib.util.module_from_spec(spec)
sys.argv_saved = sys.argv
spec.loader.exec_module(osm)

BBOX = osm.BBOX
TEXEL = 12
TILES = 4
OUT = os.path.join(ROOT, "Obx", "Rsrc", "Traffic", "kaluga.lc")
CACHE = os.path.join(ROOT, ".work", "traffic-osm")

WATER, FOREST, GRASS, RESID, INDUS, FARM, WETLAND = 1, 2, 3, 4, 5, 6, 7
ORDER = [FARM, GRASS, RESID, INDUS, FOREST, WETLAND, WATER]
AREA_TAGS = ("natural|water|wood|scrub|grassland|wetland|water", "waterway|riverbank", "landuse|forest|meadow|grass|residential|industrial|"
             "commercial|retail|railway|garages|farmland|orchard|vineyard|allotments|farmyard|recreation_ground|village_green|cemetery",
             "leisure|park|garden|pitch")
Q_WATER = ('(way{b}[natural=water];way{b}[waterway=riverbank];way{b}[water];relation{b}[natural=water];relation{b}[waterway=riverbank];'
           'way{b}[waterway~"^(stream|river|canal)$"];);out geom tags;')
Q_LAND = ('(way{b}[landuse~"^(forest|meadow|grass|residential|industrial|commercial|retail|railway|garages|farmland|orchard|vineyard|'
          'allotments|farmyard|recreation_ground|village_green|cemetery)$"];way{b}[natural~"^(wood|scrub|grassland|wetland)$"];'
          'way{b}[leisure~"^(park|garden|pitch)$"];relation{b}[landuse~"^(forest|meadow|grass|residential|industrial|commercial|retail)$"];'
          'relation{b}[natural~"^(wood|scrub|grassland|wetland)$"];relation{b}[leisure~"^(park|garden)$"];);out geom tags;')


def classify(tags):
    lu, nat, lei = tags.get("landuse", ""), tags.get("natural", ""), tags.get("leisure", "")
    if nat == "water" or tags.get("waterway") == "riverbank" or "water" in tags:
        return WATER
    if lu == "forest" or nat in ("wood", "scrub"):
        return FOREST
    if nat == "wetland":
        return WETLAND
    if lu in ("meadow", "grass", "recreation_ground", "village_green", "cemetery") or nat == "grassland" or lei in ("park", "garden", "pitch"):
        return GRASS
    if lu == "residential":
        return RESID
    if lu in ("industrial", "commercial", "retail", "railway", "garages"):
        return INDUS
    if lu in ("farmland", "orchard", "vineyard", "allotments", "farmyard"):
        return FARM
    return 0


def rings_of(members):
    """Кольца из путей отношения по совпадающим концам: список точек (lat, lon)."""
    segs = [[(p["lat"], p["lon"]) for p in m["geometry"]] for m in members if m.get("geometry")]
    rings = []
    while segs:
        cur = segs.pop()
        grown = True
        while grown and cur[0] != cur[-1]:
            grown = False
            for k, s in enumerate(segs):
                if s[0] == cur[-1]:
                    cur += s[1:]
                elif s[-1] == cur[-1]:
                    cur += s[::-1][1:]
                elif s[-1] == cur[0]:
                    cur = s[:-1] + cur
                elif s[0] == cur[0]:
                    cur = s[::-1][:-1] + cur
                else:
                    continue
                segs.pop(k)
                grown = True
                break
        if cur[0] == cur[-1] and len(cur) >= 4:
            rings.append(cur)
    return rings


def main():
    s, w, n, e = BBOX
    kx, ky = 111320.0 * math.cos(math.radians((s + n) / 2)), 110574.0
    mapw, maph = (e - w) * kx, (n - s) * ky
    cols, rows = int(math.ceil(mapw / TEXEL)), int(math.ceil(maph / TEXEL))
    els = {}
    for kind, tmpl in (("water", Q_WATER), ("land", Q_LAND)):
        for i in range(TILES):
            for j in range(TILES):
                tb = (s + (n - s) * i / TILES, w + (e - w) * j / TILES, s + (n - s) * (i + 1) / TILES, w + (e - w) * (j + 1) / TILES)
                cache = os.path.join(CACHE, f"lc-{kind}-{i}-{j}.json")
                if "--from-cache" in sys.argv and not os.path.exists(cache):
                    continue
                for el in osm.fetch_tile(osm.ENDPOINT, tmpl, tb, cache):
                    els[(el["type"], el["id"])] = el

    def px(lat, lon):
        return ((lon - w) * kx / TEXEL, (rows - 1) - ((lat - s) * ky / TEXEL))  # строка 0 рисуется сверху: север; потом разворот

    img = Image.new("L", (cols, rows), 0)
    dr = ImageDraw.Draw(img)
    lines = []
    areas = {c: [] for c in ORDER}
    for (typ, _), el in els.items():
        tags = el.get("tags", {})
        if typ == "way":
            geom = el.get("geometry") or []
            if tags.get("waterway") in ("stream", "river", "canal") and "area" not in tags:
                lines.append((tags["waterway"], [px(p["lat"], p["lon"]) for p in geom]))
                continue
            c = classify(tags)
            if c and len(geom) >= 4 and geom[0] == geom[-1]:
                areas[c].append(([[px(p["lat"], p["lon"]) for p in geom]], []))
        elif typ == "relation":
            c = classify(tags)
            if not c:
                continue
            outer = rings_of([m for m in el.get("members", []) if m.get("role") in ("outer", "")])
            inner = rings_of([m for m in el.get("members", []) if m.get("role") == "inner"])
            if outer:
                areas[c].append(([[px(a, b) for a, b in r] for r in outer], [[px(a, b) for a, b in r] for r in inner]))
    for c in ORDER:
        for outer, inner in areas[c]:
            if not inner:
                for r in outer:
                    dr.polygon(r, fill=c)
                continue
            xs = [p[0] for r in outer for p in r]
            ys = [p[1] for r in outer for p in r]
            x0, y0 = max(int(min(xs)) - 1, 0), max(int(min(ys)) - 1, 0)
            x1, y1 = min(int(max(xs)) + 2, cols), min(int(max(ys)) + 2, rows)
            if x1 <= x0 or y1 <= y0:
                continue
            mask = Image.new("L", (x1 - x0, y1 - y0), 0)
            md = ImageDraw.Draw(mask)
            for r in outer:
                md.polygon([(x - x0, y - y0) for x, y in r], fill=255)
            for r in inner:
                md.polygon([(x - x0, y - y0) for x, y in r], fill=0)
            img.paste(c, (x0, y0), mask)
    width = {"stream": 1, "river": 3, "canal": 2}
    for kind, pts in lines:
        if len(pts) >= 2:
            dr.line(pts, fill=WATER, width=width[kind])
    img = img.transpose(Image.FLIP_TOP_BOTTOM)  # строка 0 — юг
    data = img.tobytes()
    out = bytearray()
    count = [0] * 8
    for j in range(rows):
        row = data[j * cols:(j + 1) * cols]
        i = 0
        while i < cols:
            c = row[i]
            k = i
            while k < cols and row[k] == c and k - i < 65535:
                k += 1
            out += struct.pack("<BH", c, k - i)
            count[c] += k - i
            i = k
    out = bytearray(b"LC1 " + struct.pack("<IIII", cols, rows, TEXEL, len(out))) + out
    with open(OUT, "wb") as f:
        f.write(out)
    tot = cols * rows
    names = ["прочее", "вода", "лес", "луг и парк", "жилая", "промзона", "пашня и сады", "болото"]
    print(f"kaluga.lc: {cols} x {rows}, шаг {TEXEL} м, {len(out)} байт; элементов OSM {len(els)}, ручьёв и рек линиями {len(lines)}")
    print("  " + ", ".join(f"{names[c]} {100 * count[c] / tot:.1f}%" for c in range(8)))
    print("© OpenStreetMap contributors, ODbL")


main()

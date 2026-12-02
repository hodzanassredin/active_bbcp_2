#!/usr/bin/python3 -I
"""Карта города из OpenStreetMap для модуля ObxCityMap («Город и эпидемия», режим «карта»).

  python3 -I tools/city-osm-fetch.py                       # Калуга: запрос Overpass + сборка файла
  python3 -I tools/city-osm-fetch.py --raw-only            # только запрос (кэш .work/city-osm/<имя>.json)
  python3 -I tools/city-osm-fetch.py --from-cache          # без сети: собрать файл из кэша
  python3 -I tools/city-osm-fetch.py --city szeged --bbox 46.20,20.05,46.30,20.25 --population 160000

Что делает. Overpass API, по запросу на вид объектов (шлюз публичного сервера обрывает ответ дольше ~30 с, один общий запрос на город
получал 504; при отказе рамка режется на четыре): здания (way с тегом building,
контур — по узлам; multipolygon-relation не берём: публичный сервер на них отдаёт 504, а таких зданий единицы), точки и контуры школ и детских садов, магазинов (shop), контор и прочих мест работы.
Ответ целиком кладётся в кэш `.work/city-osm/<имя>.json` (каталог вне git); препроцессор строит из него
компактный двоичный файл `Obx/Rsrc/City/<имя>.cmap` (формат ниже) без указателей: целые координаты, вид,
вместимость. Запросов пять, с таймаутом, паузой между ними и заголовком User-Agent без личных данных; повторять сразу
не нужно — есть кэш. Сервер по умолчанию — публичный overpass-api.de; `--endpoint` меняет его (зеркало).

Классификация здания (первое подходящее правило):
  школа    amenity=school|kindergarten или building=school|kindergarten
  магазин  тег shop, building=kiosk|supermarket, amenity=restaurant|cafe|fast_food|bar|pharmacy|marketplace
  работа   тег office|industrial|craft, building=office|commercial|retail|industrial|warehouse|hospital|
           university|college|public|civic|government|hotel, прочие amenity
  жилое    building=apartments|residential|house|detached|semidetached_house|terrace|dormitory|bungalow|
           static_caravan; building=yes без других признаков — жилое, если площадь 50..5000 м2, работа, если больше 5000
  остальное (гаражи, сараи, навесы) отбрасывается.

Оценки. Этажей: тег building:levels, иначе по виду (apartments 5, house 2, yes 2, остальное 2). Жителей
(сырых) = площадь * этажей * 0,65 / 25 м2 на человека; затем жителей нормируют на официальное число
(`--population`) методом наибольшего остатка: сумма по файлу равна ему точно. Мест работы (сырых) =
площадь * этажей / 15 м2 (контора, торговля), / 60 (промышленность, склад), / 25 (прочее); школьников и
покупателей — по площади; модель сама нормирует их на число учеников, работающих и покупателей.

Формат файла (little-endian, без указателей):
  заголовок 8 слов по 4 байта: магическое "CMP1" (0x31504D43), версия 1, число зданий nb, жителей всего,
    ширина и высота карты в метрах, широта и долгота юго-западного угла в 1e-6 градуса;
  затем nb записей по 8 байт: x (uint16, метры на восток от угла), y (uint16, метры на север), cap
    (uint16: жителей, мест работы, учеников или покупателей), kind (uint8: 0 жилое, 1 работа, 2 школа,
    3 магазин), flags (uint8, 0).
Здания идут по ячейкам 500 м (по строкам с юга, внутри строки с запада), внутри ячейки — по (y, x).
Проекция равнопромежуточная от широты центра: x = (lon - lon0) * 111320 * cos(lat_c), y = (lat - lat0) * 110574.

© OpenStreetMap contributors, ODbL: https://www.openstreetmap.org/copyright
"""
import argparse
import json
import math
import os
import struct
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

CITIES = {
    # имя: (юг, запад, север, восток, жителей)
    # Калуга: 324 989 — оценка Росстата на 1 января 2025 г. (по статье «Калуга» в Википедии).
    "kaluga": (54.44, 36.08, 54.60, 36.42, 324989),
}
KIND_RES, KIND_WORK, KIND_SCHOOL, KIND_SHOP = 0, 1, 2, 3
RES_BUILDINGS = {"apartments", "residential", "house", "detached", "semidetached_house", "terrace",
                 "dormitory", "bungalow", "static_caravan"}
WORK_BUILDINGS = {"office", "commercial", "retail", "industrial", "warehouse", "hospital", "university",
                  "college", "public", "civic", "government", "hotel", "manufacture", "factory"}
SHOP_AMENITY = {"restaurant", "cafe", "fast_food", "bar", "pharmacy", "marketplace"}
SHOP_BUILDINGS = {"kiosk", "supermarket"}
DEFAULT_LEVELS = {"apartments": 5, "house": 2, "yes": 2, "residential": 3, "dormitory": 5}
CELL = 500  # метров: порядок зданий в файле
USER_AGENT = "active-bb-city-osm-fetch/1.0 (educational epidemic demo)"
NODE_RAW = {KIND_SCHOOL: 40.0, KIND_SHOP: 4.0, KIND_WORK: 6.0}


PIECES = [  # шаблоны запросов: по виду объектов (шлюз публичного сервера режет ответ дольше ~30 секунд)
    "way{b}[building];out geom tags;",
    'way{b}[amenity~"^(school|kindergarten)$"][!building];out geom tags;',
    'node{b}[amenity~"^(school|kindergarten)$"];out tags;',
    "node{b}[shop];out tags;",
    "node{b}[office];out tags;",
]


def post(endpoint, piece, bbox):
    """Один запрос Overpass API на один вид объектов в рамке; None — сервер занят (504, 502, 429)."""
    s, w, n, e = bbox
    q = "[out:json][timeout:300];" + piece.format(b=f"({s:.6f},{w:.6f},{n:.6f},{e:.6f})")
    req = urllib.request.Request(endpoint, data=urllib.parse.urlencode({"data": q}).encode(),
                                 headers={"User-Agent": USER_AGENT})
    t0 = time.time()
    try:
        with urllib.request.urlopen(req, timeout=600) as r:
            body = r.read()
    except urllib.error.HTTPError as ex:
        print(f"  {piece[:28]}... {bbox[0]:.3f},{bbox[1]:.3f}: ответ {ex.code}", file=sys.stderr)
        return None
    print(f"  {piece[:28]}... {bbox[0]:.3f},{bbox[1]:.3f}: {len(body) / 1e6:.1f} МБ за {time.time() - t0:.0f} с", file=sys.stderr)
    return json.loads(body)["elements"]


def fetch_piece(endpoint, piece, bbox, depth=0):
    """Вид объектов целиком; при отказе сервера рамка режется на четыре (до глубины 3), пауза между запросами."""
    for attempt in range(3 if depth else 4):  # занятый сервер отвечает 504 и на мелкие запросы: пауза и повтор
        got = post(endpoint, piece, bbox)
        time.sleep(3)
        if got is not None:
            return got
        time.sleep(20 * (attempt + 1))
    if depth >= 3:
        raise SystemExit("сервер не отдаёт рамку даже мелкой плиткой; попробуйте позже или другой --endpoint")
    s, w, n, e = bbox
    out, seen = [], set()
    for i in range(2):
        for j in range(2):
            tb = (s + (n - s) * i / 2, w + (e - w) * j / 2, s + (n - s) * (i + 1) / 2, w + (e - w) * (j + 1) / 2)
            for el in fetch_piece(endpoint, piece, tb, depth + 1):
                if (el["type"], el["id"]) not in seen:  # элемент на границе плиток приходит дважды
                    seen.add((el["type"], el["id"]))
                    out.append(el)
    return out


def fetch(endpoint, bbox, cache):
    """Все виды объектов города: пять запросов подряд (по виду), с вежливой паузой."""
    elements, seen = [], set()
    print(f"запрос {endpoint} bbox={bbox}", file=sys.stderr)
    for k, piece in enumerate(PIECES):
        part = f"{cache}.{k}"  # готовый вид объектов не запрашиваем заново после обрыва
        if os.path.exists(part):
            with open(part, encoding="utf-8") as f:
                got = json.load(f)
        else:
            got = fetch_piece(endpoint, piece, bbox)
            os.makedirs(os.path.dirname(cache), exist_ok=True)
            with open(part, "w", encoding="utf-8") as f:
                json.dump(got, f, ensure_ascii=False)
        for el in got:
            if (el["type"], el["id"]) not in seen:
                seen.add((el["type"], el["id"]))
                elements.append(el)
    doc = {"elements": elements}
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    with open(cache, "w", encoding="utf-8") as f:
        json.dump(doc, f, ensure_ascii=False)
    return doc


def area_centroid(pts):
    """Площадь (м2) и центр многоугольника по точкам (x, y) в метрах."""
    a2 = cx = cy = 0.0
    n = len(pts)
    for i in range(n):
        x0, y0 = pts[i]
        x1, y1 = pts[(i + 1) % n]
        c = x0 * y1 - x1 * y0
        a2 += c
        cx += (x0 + x1) * c
        cy += (y0 + y1) * c
    if abs(a2) < 1e-6:
        return 0.0, sum(p[0] for p in pts) / n, sum(p[1] for p in pts) / n
    return abs(a2) / 2, cx / (3 * a2), cy / (3 * a2)


def classify(tags, area):
    b = tags.get("building", "")
    am = tags.get("amenity", "")
    if am in ("school", "kindergarten") or b in ("school", "kindergarten"):
        return KIND_SCHOOL
    if "shop" in tags or b in SHOP_BUILDINGS or am in SHOP_AMENITY:
        return KIND_SHOP
    if "office" in tags or "industrial" in tags or "craft" in tags or b in WORK_BUILDINGS or am:
        return KIND_WORK
    if b in RES_BUILDINGS:
        return KIND_RES
    if b == "yes" and 50 <= area <= 5000:
        return KIND_RES
    if b == "yes" and area > 5000:
        return KIND_WORK  # большой корпус без тега: завод, склад, торговый центр
    return None


def levels(tags):
    v = tags.get("building:levels", "")
    try:
        k = float(v.replace(",", ".").split(";")[0])
        if 0 < k < 60:
            return k
    except ValueError:
        pass
    return DEFAULT_LEVELS.get(tags.get("building", "yes"), 2)


def raw_capacity(kind, tags, area):
    floor = area * levels(tags)
    b = tags.get("building", "")
    if kind == KIND_RES:
        return floor * 0.65 / 25.0
    if kind == KIND_WORK:
        if b in ("industrial", "warehouse", "manufacture", "factory") or "industrial" in tags:
            return floor / 60.0
        if b in ("office", "commercial", "retail") or "office" in tags:
            return floor / 15.0
        return floor / 25.0
    if kind == KIND_SCHOOL:
        return floor / (6.0 if tags.get("amenity") == "kindergarten" or b == "kindergarten" else 8.0)
    return max(1.0, floor / 10.0)  # магазин: покупателей


def largest_remainder(raw, total):
    s = sum(raw)
    if s <= 0:
        return [0] * len(raw)
    q = [r * total / s for r in raw]
    fl = [int(x) for x in q]
    order = sorted(range(len(raw)), key=lambda i: (-(q[i] - fl[i]), i))
    for i in order[: total - sum(fl)]:
        fl[i] += 1
    return fl


def merge_schools(blds):
    """Точка и контур одной школы — две записи; сливаем в пределах 60 м, контур сильнее точки."""
    drop, grid = set(), {}
    for i, b in enumerate(blds):
        if b[2] != KIND_SCHOOL:
            continue
        x, y, _, raw = b
        key = (x // 60, y // 60)
        hit = None
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for j in grid.get((key[0] + dx, key[1] + dy), []):
                    if abs(blds[j][0] - x) < 60 and abs(blds[j][1] - y) < 60:
                        hit = j
        if hit is None:
            grid.setdefault(key, []).append(i)
        elif blds[hit][3] == NODE_RAW[KIND_SCHOOL] and raw != NODE_RAW[KIND_SCHOOL]:
            drop.add(hit)
            grid.setdefault(key, []).append(i)
        else:
            drop.add(i)
    return [b for i, b in enumerate(blds) if i not in drop]


def build(doc, bbox, population, out):
    s, w, n, e = bbox
    lat0, lon0 = s, w
    kx = 111320.0 * math.cos(math.radians((s + n) / 2))
    ky = 110574.0

    def proj(lat, lon):
        return ((lon - lon0) * kx, (lat - lat0) * ky)

    blds, skipped = [], {}
    for el in doc["elements"]:
        tags, t = el.get("tags", {}), el["type"]
        if t == "way":
            g = el.get("geometry")
            if not g or len(g) < 3:
                continue
            area, cx, cy = area_centroid([proj(p["lat"], p["lon"]) for p in g])
        elif t == "relation":
            c, bb = el.get("center"), el.get("bounds")
            if not c or not bb:
                continue
            cx, cy = proj(c["lat"], c["lon"])
            x0, y0 = proj(bb["minlat"], bb["minlon"])
            x1, y1 = proj(bb["maxlat"], bb["maxlon"])
            area = 0.6 * (x1 - x0) * (y1 - y0)  # контур по рамке: грубая оценка
        else:
            if "lat" not in el:
                continue
            cx, cy = proj(el["lat"], el["lon"])
            area = 0.0
        if t == "node":
            kind = (KIND_SCHOOL if tags.get("amenity") in ("school", "kindergarten")
                    else KIND_SHOP if "shop" in tags else KIND_WORK)
            raw = NODE_RAW[kind]
        else:
            kind = classify(tags, area)
            if kind is None:
                k = tags.get("building", "?")
                skipped[k] = skipped.get(k, 0) + 1
                continue
            if area < 10:
                continue
            raw = raw_capacity(kind, tags, area)
        if 0 <= cx < 65535 and 0 <= cy < 65535:
            blds.append((int(round(cx)), int(round(cy)), kind, raw))
    blds = merge_schools(blds)
    capres = iter(largest_remainder([b[3] for b in blds if b[2] == KIND_RES], population))
    final = []
    for x, y, k, raw in blds:
        cap = next(capres) if k == KIND_RES else max(1, min(65535, int(round(raw))))
        if cap > 0:
            final.append((x, y, k, min(cap, 65535)))
    final.sort(key=lambda b: (b[1] // CELL, b[0] // CELL, b[1], b[0], b[2]))
    wmax = max(b[0] for b in final) + 1
    hmax = max(b[1] for b in final) + 1
    pop_file = sum(b[3] for b in final if b[2] == KIND_RES)
    head = struct.pack("<8i", 0x31504D43, 1, len(final), pop_file, wmax, hmax,
                       int(round(lat0 * 1e6)), int(round(lon0 * 1e6)))
    body = b"".join(struct.pack("<HHHBB", x, y, c, k, 0) for x, y, k, c in final)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(head + body)
    cnt, cap = [0] * 4, [0] * 4
    for x, y, k, c in final:
        cnt[k] += 1
        cap[k] += c
    names = ["жилых", "работ", "школ и садов", "магазинов"]
    print(f"файл {out}: {len(head) + len(body)} байт, зданий {len(final)}, карта {wmax} x {hmax} м, жителей {pop_file}")
    for k in range(4):
        print(f"  {names[k]}: {cnt[k]}, сумма вместимости {cap[k]}")
    print("  отброшено (вид building):", dict(sorted(skipped.items(), key=lambda kv: -kv[1])[:8]))
    print("© OpenStreetMap contributors, ODbL")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--city", default="kaluga", help="имя города (имя файла); известные: " + ", ".join(CITIES))
    ap.add_argument("--bbox", help="юг,запад,север,восток в градусах (по умолчанию из таблицы известных городов)")
    ap.add_argument("--population", type=int, help="официальное число жителей (по умолчанию из таблицы)")
    ap.add_argument("--endpoint", default="https://overpass-api.de/api/interpreter")
    ap.add_argument("--cache", help="файл кэша ответа (по умолчанию .work/city-osm/<имя>.json)")
    ap.add_argument("--out", help="выходной файл (по умолчанию Obx/Rsrc/City/<имя>.cmap)")
    ap.add_argument("--from-cache", action="store_true", help="не ходить в сеть: собрать из кэша")
    ap.add_argument("--raw-only", action="store_true", help="только запрос, файл не строить")
    a = ap.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    cache = a.cache or os.path.join(root, ".work", "city-osm", a.city + ".json")
    out = a.out or os.path.join(root, "Obx", "Rsrc", "City", a.city + ".cmap")
    known = CITIES.get(a.city)
    bbox = tuple(float(v) for v in a.bbox.split(",")) if a.bbox else (known[:4] if known else None)
    population = a.population or (known[4] if known else None)
    if bbox is None or population is None:
        ap.error("для неизвестного города нужны --bbox и --population")
    if a.from_cache:
        with open(cache, "rb") as f:
            doc = json.load(f)
    else:
        doc = fetch(a.endpoint, bbox, cache)
    if not a.raw_only:
        build(doc, bbox, population, out)


if __name__ == "__main__":
    main()

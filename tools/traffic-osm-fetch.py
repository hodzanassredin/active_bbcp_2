#!/usr/bin/python3 -I
"""Граф дорог из OpenStreetMap для демо «Машины-акторы на дорогах» (модуль ObxTrafficMap, ADR 0071).

  python3 -I tools/traffic-osm-fetch.py                 # Калуга: запросы Overpass + сборка файла
  python3 -I tools/traffic-osm-fetch.py --from-cache    # без сети: собрать файл из кэша
  python3 -I tools/traffic-osm-fetch.py --endpoint https://maps.mail.ru/osm/tools/overpass/api/interpreter

Запросы. Рамка города режется на плитки TILES x TILES; на каждую плитку два запроса: дороги
(way[highway=motorway|trunk|primary|secondary|tertiary|unclassified|residential и их *_link],
`out body geom`: теги, номера узлов, геометрия) и светофоры (node[highway=traffic_signals]). Шлюз
публичного сервера обрывает ответ дольше ~30 с, поэтому плитки мелкие, а готовая плитка лежит в
кэше `.work/traffic-osm/` (вне git) и после обрыва не запрашивается заново. Участок, пришедший
дважды (на границе плиток), берётся один раз. Заголовок User-Agent без личных данных.

Граф. Перекрёстки — узлы OSM, на которых сходятся два и более путей, концы путей и светофоры; узлы
между ними — точки изгиба ребра. Ребро — направленное, от перекрёстка к перекрёстку:
  oneway=yes|1|true, а также junction=roundabout и motorway — в одну сторону вдоль пути; oneway=-1 — против;
  иначе по ребру в каждую сторону (два направленных ребра).
Полос на направление: тег lanes (на двусторонней дороге пополам, не меньше 1; на односторонней весь lanes);
иначе по классу: motorway 2, trunk 2, primary 2, secondary 1 (2, если путь двусторонний с lanes), прочие 1.
Скорость: maxspeed в км/ч (число, «RU:urban»=60, «RU:living_street»=20, «RU:rural»=90, «RU:motorway»=110);
иначе по классу: motorway 90, trunk 80, primary 60, secondary 60, tertiary 50, unclassified 40,
residential 40 (в Калуге городской предел 60 по ПДД РФ, п. 10.2; жилые зоны — 20, берём 40 как среднюю
скорость потока). Светофор — перекрёсток с узлом highway=traffic_signals.

Формат файла `Obx/Rsrc/Traffic/<имя>.tmap` (little-endian, без указателей, всё целые):
  заголовок 8 слов по 4 байта: магическое "TMP1" (0x31504D54), версия 1, число перекрёстков nn, число
    направленных рёбер ne, число точек изгиба np, ширина и высота карты в метрах, число светофоров;
  затем nn записей перекрёстков по 6 байт: x (uint16 метры на восток от юго-западного угла карты),
    y (uint16 метры на север), signal (uint8 0/1), reserved (uint8 0);
  затем ne записей рёбер по 14 байт: from (uint16), to (uint16), len (uint16 дециметры, не больше 6553 м),
    speed (uint8 км/ч), lanes (uint8), class (uint8 0 motorway .. 6 residential), bendCount (uint8),
    bendFirst (uint32 — номер первой точки изгиба в общем списке);
  затем np записей точек изгиба по 4 байта: x (uint16), y (uint16) — вдоль направленного ребра.
Рёбра идут по from, затем to: исходящие рёбра перекрёстка подряд. Проекция — равнопромежуточная от широты центра:
x = (lon - lon0) * 111320 * cos(lat_c), y = (lat - lat0) * 110574 (как у tools/city-osm-fetch.py).
Перекрёстки, не лежащие в главной связной компоненте (сильной), отбрасываются: у каждой машины есть путь.

Здания (режим --buildings, файл `Obx/Rsrc/Traffic/<имя>.bld`): плитки 8 x 8, на плитку один запрос `way[building]` с
`out geom tags` (школы без тега building не берутся: запрос с [!building] медленный), кэш `.work/traffic-osm/bld0-<i>-<j>.json`. Классификация, этажность,
проекция и центр контура — как у tools/city-osm-fetch.py (карта зданий ADR 0066: тот же вид 0 жилое, 1 работа, 2 школа,
3 магазин, тот же отбор зданий меньше 10 м2 и гаражей, те же координаты центра в метрах), поэтому запись здания можно
сопоставить записи карты жителей по (x, y); сверх того в записи — номер пути OSM. Высота: тег height (метры), иначе
building:levels x 3 м, иначе этажность по виду (apartments 5, residential 3, dormitory 5, house и прочее 2), плюс 1 м на крышу;
хранится в 0,5 м, не больше 127 м. Контур упрощается (Дуглас-Пекер, допуск 0,6 м), не больше 255 вершин, против часовой.
Формат .bld (little-endian): заголовок 8 слов: магическое "BLD1" (0x31444C42), версия 1, число зданий nb, число вершин nv,
ширина и высота карты в метрах, широта и долгота юго-западного угла в 1e-6 градуса; затем nb записей: id пути OSM (uint32),
x центра (uint16), y центра (uint16), вид (uint8), высота в 0,5 м (uint8), число вершин k (uint8), затем k пар (x, y) uint16 в метрах.
Здания идут по ячейкам 500 м (по строкам с юга, внутри строки с запада), как в карте жителей.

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

BBOX = (54.44, 36.08, 54.60, 36.42)  # юг, запад, север, восток — та же рамка, что у карты зданий Калуги
TILES = 6
CLASSES = ["motorway", "trunk", "primary", "secondary", "tertiary", "unclassified", "residential"]
CLASS_SPEED = [90, 80, 60, 60, 50, 40, 40]
CLASS_LANES = [2, 2, 2, 1, 1, 1, 1]
HIGHWAY_RE = "^(motorway|trunk|primary|secondary|tertiary|unclassified|residential)(_link)?$"
USER_AGENT = "active-bb-traffic-osm-fetch/1.0 (educational traffic demo)"
ENDPOINT = "https://maps.mail.ru/osm/tools/overpass/api/interpreter"
MAXSPEED_NAMES = {"RU:urban": 60, "RU:living_street": 20, "RU:rural": 90, "RU:motorway": 110, "urban": 60, "rural": 90}


def post(endpoint, query):
    req = urllib.request.Request(endpoint, data=urllib.parse.urlencode({"data": query}).encode(),
                                 headers={"User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            doc = json.loads(r.read())
        if "runtime error" in doc.get("remark", ""):  # сервер оборвал запрос по своему сроку: ответ неполон
            print("  неполный ответ:", doc["remark"], file=sys.stderr)
            return None
        return doc["elements"]
    except (urllib.error.URLError, ValueError, OSError) as ex:
        print(f"  отказ: {ex}", file=sys.stderr)
        return None


def tile_bbox(i, j):
    s, w, n, e = BBOX
    return (s + (n - s) * i / TILES, w + (e - w) * j / TILES, s + (n - s) * (i + 1) / TILES, w + (e - w) * (j + 1) / TILES)


def fetch_tile(endpoint, kind, bbox, cache, depth=0):
    """Одна плитка одного вида; при отказе — до 4 повторов с паузой, затем плитка режется на четыре."""
    if os.path.exists(cache):
        with open(cache, encoding="utf-8") as f:
            return json.load(f)
    s, w, n, e = bbox
    b = f"({s:.6f},{w:.6f},{n:.6f},{e:.6f})"
    if kind not in ("way", "node"):  # шаблон запроса (здания)
        q = "[out:json][timeout:25];" + kind.format(b=b)
    else:
        q = ("[out:json][timeout:25];way" + b + f'[highway~"{HIGHWAY_RE}"];out body geom;' if kind == "way"
             else "[out:json][timeout:25];node" + b + "[highway=traffic_signals];out;")
    for attempt in range(4):
        t0 = time.time()
        got = post(endpoint, q)
        time.sleep(2)
        if got is not None:
            print(f"  {os.path.basename(cache)}: {len(got)} элементов за {time.time() - t0:.0f} с", file=sys.stderr)
            os.makedirs(os.path.dirname(cache), exist_ok=True)
            with open(cache, "w", encoding="utf-8") as f:
                json.dump(got, f)
            return got
        time.sleep(15 * (attempt + 1))
    if depth >= 2:
        raise SystemExit("сервер не отдаёт плитку; попробуйте позже")
    out, seen = [], set()
    for i in range(2):
        for j in range(2):
            tb = (s + (n - s) * i / 2, w + (e - w) * j / 2, s + (n - s) * (i + 1) / 2, w + (e - w) * (j + 1) / 2)
            for el in fetch_tile(endpoint, kind, tb, cache + f".{i}{j}", depth + 1):
                if el["id"] not in seen:
                    seen.add(el["id"])
                    out.append(el)
    with open(cache, "w", encoding="utf-8") as f:
        json.dump(out, f)
    return out


def fetch(endpoint, cachedir, reverse=False):
    ways, nodes = {}, {}
    order = range(TILES - 1, -1, -1) if reverse else range(TILES)
    for i in order:
        for j in order:
            for kind in ("way", "node"):
                got = fetch_tile(endpoint, kind, tile_bbox(i, j), os.path.join(cachedir, f"{kind}-{i}-{j}.json"))
                (ways if kind == "way" else nodes).update({el["id"]: el for el in got})
    return list(ways.values()), list(nodes.values())


def parse_speed(tags, cls):
    v = tags.get("maxspeed", "")
    if v in MAXSPEED_NAMES:
        return MAXSPEED_NAMES[v]
    try:
        k = int(v.split()[0])
        if 5 <= k <= 130:
            return k
    except (ValueError, IndexError):
        pass
    return CLASS_SPEED[cls]


def parse_lanes(tags, cls, oneway):
    try:
        k = int(tags.get("lanes", "").split(";")[0])
        if k > 0:
            return max(1, k if oneway else (k + 1) // 2)
    except ValueError:
        pass
    return CLASS_LANES[cls]


def build(ways, sig_nodes, out):
    s, w, n, e = BBOX
    kx, ky = 111320.0 * math.cos(math.radians((s + n) / 2)), 110574.0
    signals = {el["id"] for el in sig_nodes}
    use = []
    for el in ways:
        g, nd = el.get("geometry"), el.get("nodes")
        tags = el.get("tags", {})
        if not g or not nd or len(g) != len(nd) or len(nd) < 2:
            continue
        if tags.get("access") in ("no", "private") or tags.get("area") == "yes":
            continue
        h = tags.get("highway", "").replace("_link", "")
        if h not in CLASSES:
            continue
        use.append((el, CLASSES.index(h)))
    pos = {}
    cnt = {}
    for el, _ in use:
        for k, (nid, p) in enumerate(zip(el["nodes"], el["geometry"])):
            pos[nid] = ((p["lon"] - w) * kx, (p["lat"] - s) * ky)
            ends = k == 0 or k == len(el["nodes"]) - 1
            cnt[nid] = cnt.get(nid, 0) + (2 if ends else 1)
    junction = {nid for nid, c in cnt.items() if c >= 2 or nid in signals}
    # направленные рёбра: (from_node, to_node, len_m, speed, lanes, cls, bends[list of (x, y)])
    edges = []
    for el, cls in use:
        tags = el["tags"]
        ow = tags.get("oneway", "")
        rev = ow == "-1"
        one = ow in ("yes", "1", "true", "-1") or tags.get("junction") == "roundabout" or cls == 0
        speed, lanes = parse_speed(tags, cls), parse_lanes(tags, cls, one)
        nd = el["nodes"]
        seg = [0]
        for k in range(1, len(nd)):
            if nd[k] in junction or k == len(nd) - 1:
                seg.append(k)
        for a, b in zip(seg, seg[1:]):
            pts = [pos[x] for x in nd[a:b + 1]]
            ln = sum(math.dist(p, q) for p, q in zip(pts, pts[1:]))
            if nd[a] == nd[b] or ln < 1.0:
                continue
            ln = min(ln, 6500.0)
            fw = (nd[a], nd[b], ln, speed, lanes, cls, pts[1:-1])
            bw = (nd[b], nd[a], ln, speed, lanes, cls, pts[-2:0:-1])
            if not one:
                edges += [fw, bw]
            else:
                edges.append(bw if rev else fw)
    def inside(p):
        return 0 <= p[0] < 65535 and 0 <= p[1] < 65535
    edges = [ed for ed in edges if inside(pos[ed[0]]) and inside(pos[ed[1]]) and all(inside(q) for q in ed[6])]  # за рамкой карты — не берём
    # главная сильная компонента: достижимые из узла и достигающие его (два обхода)
    out_adj, in_adj = {}, {}
    for ed in edges:
        out_adj.setdefault(ed[0], []).append(ed[1])
        in_adj.setdefault(ed[1], []).append(ed[0])

    def reach(start, adj):
        seen, st = {start}, [start]
        while st:
            u = st.pop()
            for v in adj.get(u, ()):
                if v not in seen:
                    seen.add(v)
                    st.append(v)
        return seen

    best = set()
    left = set(out_adj) | set(in_adj)
    while left:  # сильные компоненты через пересечение прямого и обратного обхода; берём наибольшую
        r = next(iter(left))
        comp = reach(r, out_adj) & reach(r, in_adj)
        left -= comp
        left.discard(r)
        if len(comp) > len(best):
            best = comp
    before = (len({x for ed in edges for x in ed[:2]}), len(edges))
    edges = [ed for ed in edges if ed[0] in best and ed[1] in best]
    print(f"  до отбора главной компоненты: перекрёстков {before[0]}, рёбер {before[1]}; осталось {len(best)} и {len(edges)}")
    ids = sorted(best, key=lambda i: (int(pos[i][1] // 500), int(pos[i][0] // 500), pos[i][1], pos[i][0], i))
    num = {nid: k for k, nid in enumerate(ids)}
    edges.sort(key=lambda ed: (num[ed[0]], num[ed[1]], ed[2]))
    if len(ids) >= 65535:
        raise SystemExit("перекрёстков больше 65534")
    bends = []
    erecs = []
    for fr, to, ln, sp, la, cl, pts in edges:
        first = len(bends)
        pts = pts[:255]
        bends += [(int(round(x)), int(round(y))) for x, y in pts]
        erecs.append(struct.pack("<HHHBBBBI", num[fr], num[to], max(1, int(round(ln * 10))), sp, la, cl, len(pts), first))
    W = max(int(pos[i][0]) for i in ids) + 1
    H = max(int(pos[i][1]) for i in ids) + 1
    nsig = sum(1 for i in ids if i in signals)
    head = struct.pack("<8i", 0x31504D54, 1, len(ids), len(edges), len(bends), W, H, nsig)
    body = b"".join(struct.pack("<HHBB", int(round(pos[i][0])), int(round(pos[i][1])), 1 if i in signals else 0, 0) for i in ids)
    body += b"".join(erecs)
    body += b"".join(struct.pack("<HH", x, y) for x, y in bends)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(head + body)
    bycls = [0] * 7
    for ed in edges:
        bycls[ed[5]] += 1
    tot = sum(ed[2] for ed in edges) / 1000
    print(f"файл {out}: {len(head) + len(body)} байт; перекрёстков {len(ids)}, рёбер {len(edges)}, изгибов {len(bends)}, "
          f"светофоров {nsig}, карта {W} x {H} м, длина рёбер {tot:.0f} км")
    print("  рёбер по классам:", dict(zip(CLASSES, bycls)))
    print("© OpenStreetMap contributors, ODbL")


# ---------------------------------------------------------------------------------------------------- здания

KIND_RES, KIND_WORK, KIND_SCHOOL, KIND_SHOP = 0, 1, 2, 3
RES_BUILDINGS = {"apartments", "residential", "house", "detached", "semidetached_house", "terrace",
                 "dormitory", "bungalow", "static_caravan"}
WORK_BUILDINGS = {"office", "commercial", "retail", "industrial", "warehouse", "hospital", "university",
                  "college", "public", "civic", "government", "hotel", "manufacture", "factory"}
SHOP_AMENITY = {"restaurant", "cafe", "fast_food", "bar", "pharmacy", "marketplace"}
SHOP_BUILDINGS = {"kiosk", "supermarket"}
DEFAULT_LEVELS = {"apartments": 5, "house": 2, "yes": 2, "residential": 3, "dormitory": 5}
BTILES = 8
CELL = 500
BLD_PIECES = ["way{b}[building];out geom tags;"]  # школы без тега building (запрос с [!building] медленный, 10 с на плитку) не берём


def area_centroid(pts):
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
        return 0.0, sum(p[0] for p in pts) / n, sum(p[1] for p in pts) / n, 0.0
    return abs(a2) / 2, cx / (3 * a2), cy / (3 * a2), a2 / 2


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
        return KIND_WORK
    return None


def height_m(tags):
    h = tags.get("height", "").replace(",", ".").split(" ")[0].replace("m", "")
    try:
        v = float(h)
        if 1 <= v < 300:
            return v
    except ValueError:
        pass
    try:
        k = float(tags.get("building:levels", "").replace(",", ".").split(";")[0])
        if 0 < k < 60:
            return k * 3.0 + 1.0
    except ValueError:
        pass
    return DEFAULT_LEVELS.get(tags.get("building", "yes"), 2) * 3.0 + 1.0


def dp(pts, eps):
    """Дуглас-Пекер для замкнутого контура: делим по самой далёкой от хорды точке."""
    def seg(a, b):
        i0, i1 = a, b
        (x0, y0), (x1, y1) = pts[i0], pts[i1]
        dx, dy = x1 - x0, y1 - y0
        ln = math.hypot(dx, dy) or 1e-9
        best, bi = 0.0, -1
        for i in range(i0 + 1, i1):
            d = abs((pts[i][0] - x0) * dy - (pts[i][1] - y0) * dx) / ln
            if d > best:
                best, bi = d, i
        if best > eps:
            return seg(i0, bi)[:-1] + seg(bi, i1)
        return [i0, i1]
    n = len(pts)
    if n <= 4:
        return pts
    half = n // 2
    idx = seg(0, half)[:-1] + seg(half, n - 1) + [n - 1]
    keep = sorted(set(idx))
    out = [pts[i] for i in keep]
    return out if len(out) >= 3 else pts[:3]


def fetch_buildings(endpoint, cachedir, reverse=False):
    s, w, n, e = BBOX
    seen, out = set(), []
    order = range(BTILES - 1, -1, -1) if reverse else range(BTILES)
    for i in order:
        for j in order:
            tb = (s + (n - s) * i / BTILES, w + (e - w) * j / BTILES, s + (n - s) * (i + 1) / BTILES, w + (e - w) * (j + 1) / BTILES)
            for k, piece in enumerate(BLD_PIECES):
                cache = os.path.join(cachedir, f"bld{k}-{i}-{j}.json")
                got = fetch_tile(endpoint, piece, tb, cache)
                for el in got:
                    if el["type"] == "way" and el["id"] not in seen:
                        seen.add(el["id"])
                        out.append(el)
    return out


def build_buildings(ways, out):
    s, w, n, e = BBOX
    kx, ky = 111320.0 * math.cos(math.radians((s + n) / 2)), 110574.0
    recs, skipped = [], {}
    for el in ways:
        g = el.get("geometry")
        tags = el.get("tags", {})
        if not g or len(g) < 4:
            continue
        pts = [((p["lon"] - w) * kx, (p["lat"] - s) * ky) for p in g]
        if pts[0] == pts[-1]:
            pts = pts[:-1]
        if len(pts) < 3:
            continue
        area, cx, cy, signed = area_centroid(pts)
        kind = classify(tags, area)
        if kind is None:
            skipped[tags.get("building", "?")] = skipped.get(tags.get("building", "?"), 0) + 1
            continue
        if area < 10 or not (0 <= cx < 65535 and 0 <= cy < 65535):
            continue
        if signed < 0:
            pts.reverse()
        pts = dp(pts + [pts[0]], 0.6)[:-1] if len(pts) > 4 else pts
        pts = pts[:255]
        if len(pts) < 3 or not all(0 <= x < 65535 and 0 <= y < 65535 for x, y in pts):
            continue
        h = min(255, max(2, int(round(height_m(tags) * 2))))
        recs.append((int(cx + 0.5), int(cy + 0.5), el["id"], kind, h, [(int(round(x)), int(round(y))) for x, y in pts]))
    recs.sort(key=lambda r: (r[1] // CELL, r[0] // CELL, r[1], r[0], r[2]))
    nv = sum(len(r[5]) for r in recs)
    W = max(r[0] for r in recs) + 1
    H = max(r[1] for r in recs) + 1
    head = struct.pack("<8i", 0x31444C42, 1, len(recs), nv, W, H, int(round(s * 1e6)), int(round(w * 1e6)))
    body = b"".join(struct.pack("<IHHBBB", r[2], r[0], r[1], r[3], r[4], len(r[5])) + b"".join(struct.pack("<HH", x, y) for x, y in r[5]) for r in recs)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(head + body)
    cnt = [0] * 4
    for r in recs:
        cnt[r[3]] += 1
    print(f"файл {out}: {len(head) + len(body)} байт, зданий {len(recs)}, вершин {nv}, жилых {cnt[0]}, работ {cnt[1]}, школ и садов {cnt[2]}, магазинов {cnt[3]}")
    print("  отброшено (вид building):", dict(sorted(skipped.items(), key=lambda kv: -kv[1])[:8]))
    print("© OpenStreetMap contributors, ODbL")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--endpoint", default=ENDPOINT)
    ap.add_argument("--from-cache", action="store_true", help="не ходить в сеть: собрать из кэша")
    ap.add_argument("--buildings", action="store_true", help="здания вместо дорог (Obx/Rsrc/Traffic/<имя>.bld)")
    ap.add_argument("--reverse", action="store_true", help="плитки с конца: второй запрос навстречу первому")
    ap.add_argument("--out", help="выходной файл (по умолчанию Obx/Rsrc/Traffic/kaluga.tmap)")
    a = ap.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    cachedir = os.path.join(root, ".work", "traffic-osm")
    out = a.out or os.path.join(root, "Obx", "Rsrc", "Traffic", "kaluga.tmap")
    if a.buildings:
        bout = a.out or os.path.join(root, "Obx", "Rsrc", "Traffic", "kaluga.bld")
        if a.from_cache:
            ways = []
            for k in range(len(BLD_PIECES)):
                for i in range(BTILES):
                    for j in range(BTILES):
                        fn = os.path.join(cachedir, f"bld{k}-{i}-{j}.json")
                        if os.path.exists(fn):
                            with open(fn, encoding="utf-8") as f:
                                ways += json.load(f)
            ways = list({el["id"]: el for el in ways}.values())
        else:
            ways = fetch_buildings(a.endpoint, cachedir, a.reverse)
        build_buildings(ways, bout)
        return
    if a.from_cache:
        ways, nodes = [], []
        for i in range(TILES):
            for j in range(TILES):
                for kind, dst in (("way", ways), ("node", nodes)):
                    fn = os.path.join(cachedir, f"{kind}-{i}-{j}.json")
                    if not os.path.exists(fn):
                        print("нет плитки", fn, file=sys.stderr)
                        continue
                    with open(fn, encoding="utf-8") as f:
                        dst += json.load(f)
        ways = list({el["id"]: el for el in ways}.values())
        nodes = list({el["id"]: el for el in nodes}.values())
    else:
        ways, nodes = fetch(a.endpoint, cachedir, a.reverse)
    build(ways, nodes, out)


if __name__ == "__main__":
    main()

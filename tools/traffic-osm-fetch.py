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


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--endpoint", default=ENDPOINT)
    ap.add_argument("--from-cache", action="store_true", help="не ходить в сеть: собрать из кэша")
    ap.add_argument("--reverse", action="store_true", help="плитки с конца: второй запрос навстречу первому")
    ap.add_argument("--out", help="выходной файл (по умолчанию Obx/Rsrc/Traffic/kaluga.tmap)")
    a = ap.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    cachedir = os.path.join(root, ".work", "traffic-osm")
    out = a.out or os.path.join(root, "Obx", "Rsrc", "Traffic", "kaluga.tmap")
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

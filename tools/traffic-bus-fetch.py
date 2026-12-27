#!/usr/bin/python3 -I
"""Автобусы и пешеходные тропы из OpenStreetMap для демо «Машины-акторы на дорогах» (ADR 0078; модули ObxTrafficBus, ObxTrafficPed).

  python3 -I tools/traffic-bus-fetch.py                  # автобусные маршруты и остановки Калуги -> Obx/Rsrc/Traffic/kaluga.bus
  python3 -I tools/traffic-bus-fetch.py --footways       # пешеходные пути (footway, path, pedestrian, steps) -> kaluga.ped
  python3 -I tools/traffic-bus-fetch.py --from-cache     # без сети: собрать из кэша `.work/traffic-osm/`
  python3 -I tools/traffic-bus-fetch.py --endpoint https://maps.mail.ru/osm/tools/overpass/api/interpreter

Автобусы. Запросы Overpass: отношения `relation[route=bus]` в рамке города (`out body`: теги, порядок членов) и узлы-члены
этих отношений (`node(r)`: координаты). Остановка маршрута — узел с ролью stop, stop_entry_only, stop_exit_only, stop_on_demand
(место остановки на дороге); у маршрута без этих ролей берутся узлы с ролью platform*. Узел вне рамки и повтор подряд идущего
узла отбрасываются; маршрут короче двух остановок отбрасывается. Каждое отношение — одно направление: путь туда и обратно —
два отношения (обратный проезд до первой остановки модель считает сама). Цвет — из тега colour (#rrggbb или имя из таблицы),
иначе из палитры по номеру маршрута. Интервал — тег interval (минуты, «hh:mm:ss» или «mm»), иначе 10, 15 или 20 минут по
хешу номера: интервалов в OpenStreetMap для Калуги нет (проверено 03.12.2026: 0 из 90 маршрутов), расписания у автобусов
в карте тоже нет — интервал принят.

Формат `Obx/Rsrc/Traffic/<имя>.bus` (little-endian, без указателей):
  заголовок 8 слов по 4 байта: магическое "BUS1" (0x31535542), версия 1, число маршрутов nl, число остановок в маршрутах ns,
    ширина и высота карты в метрах, два зарезервированных;
  затем nl записей маршрутов по 20 байт: первая остановка в общем списке (uint32), число остановок (uint16),
    интервал в минутах (uint8), флаги (uint8, 0), цвет r, g, b (uint8 x 3), зарезервирован (uint8), номер маршрута
    ASCII до 8 байт (добит нулями);
  затем ns записей остановок по 4 байта: x (uint16 м), y (uint16 м) — в порядке следования маршрута.
Проекция — как у tools/traffic-osm-fetch.py.

Пешеходные пути (режим --footways). Запрос плитками 6 x 6: way[highway=footway|path|pedestrian|steps] без footway=sidewalk и
footway=crossing (тротуары вдоль дороги и переходы пешеходный граф берёт из самих дорог: тротуар есть вдоль каждой улицы);
`out geom`. Узел пути — узел графа, если на нём сходятся два и более пути или это конец пути; ребро — отрезок между такими узлами,
его длина — длина ломаной. Узел пути ближе 40 м к перекрёстку дорожного графа (`.tmap`) связывается с ним ребром такой длины
(пешеход переходит с тропы на улицу). Формат `<имя>.ped` (little-endian): заголовок 8 слов: "PED1" (0x31444550), версия 1, число
узлов троп nf, число рёбер ne, ширина и высота карты в метрах, число перекрёстков дорожного графа nn (сверка с `.tmap`), 0;
nf записей узлов: x (uint16), y (uint16); ne записей рёбер по 12 байт: a (uint32), b (uint32), длина в дециметрах (uint16),
вид (uint8: 0 тропа, 1 ступени, 2 связь с дорогой), 0; конец ребра: если старший бит (0x80000000) снят — узел тропы, иначе —
перекрёсток дорожного графа с номером из младших 31 бит. Ребро ненаправленное.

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

BBOX = (54.44, 36.08, 54.60, 36.42)  # как у traffic-osm-fetch.py
TILES = 6
USER_AGENT = "active-bb-traffic-osm-fetch/1.0 (educational traffic demo)"
ENDPOINT = "https://maps.mail.ru/osm/tools/overpass/api/interpreter"
STOP_ROLES = ("stop", "stop_entry_only", "stop_exit_only", "stop_on_demand")
PLATFORM_ROLES = ("platform", "platform_entry_only", "platform_exit_only", "platform_on_demand")
PALETTE = [(220, 60, 50), (40, 120, 220), (40, 170, 90), (230, 160, 30), (150, 70, 200), (20, 170, 180),
           (230, 100, 160), (120, 150, 40), (200, 90, 20), (90, 90, 200)]
COLOURS = {"red": (220, 40, 40), "blue": (40, 90, 220), "green": (40, 160, 70), "yellow": (240, 210, 40),
           "orange": (240, 140, 30), "purple": (140, 60, 190), "brown": (140, 90, 50), "pink": (240, 130, 170),
           "black": (40, 40, 40), "white": (235, 235, 235), "gray": (140, 140, 140), "grey": (140, 140, 140)}
FOOT_RE = "^(footway|path|pedestrian|steps)$"
SNAP_M = 40.0


def post(endpoint, query):
    req = urllib.request.Request(endpoint, data=urllib.parse.urlencode({"data": query}).encode(),
                                 headers={"User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            doc = json.loads(r.read())
        if "runtime error" in doc.get("remark", ""):
            print("  неполный ответ:", doc["remark"], file=sys.stderr)
            return None
        return doc["elements"]
    except (urllib.error.URLError, ValueError, OSError) as ex:
        print(f"  отказ: {ex}", file=sys.stderr)
        return None


def cached(endpoint, query, cache, from_cache):
    if os.path.exists(cache):
        with open(cache, encoding="utf-8") as f:
            return json.load(f)
    if from_cache:
        raise SystemExit(f"нет кэша {cache}")
    for attempt in range(4):
        t0 = time.time()
        got = post(endpoint, query)
        time.sleep(2)
        if got is not None:
            print(f"  {os.path.basename(cache)}: {len(got)} элементов за {time.time() - t0:.0f} с", file=sys.stderr)
            os.makedirs(os.path.dirname(cache), exist_ok=True)
            with open(cache, "w", encoding="utf-8") as f:
                json.dump(got, f)
            return got
        time.sleep(15 * (attempt + 1))
    raise SystemExit("сервер не отдаёт данные; попробуйте позже")


def projection():
    s, w, n, e = BBOX
    kx, ky = 111320.0 * math.cos(math.radians((s + n) / 2)), 110574.0
    return (lambda lat, lon: ((lon - w) * kx, (lat - s) * ky)), int((e - w) * kx), int((n - s) * ky)


def parse_colour(v):
    if not v:
        return None
    v = v.strip().lower()
    if v in COLOURS:
        return COLOURS[v]
    if len(v) == 7 and v[0] == "#":
        try:
            return int(v[1:3], 16), int(v[3:5], 16), int(v[5:7], 16)
        except ValueError:
            return None
    return None


def parse_interval(v):
    if not v:
        return None
    try:
        if ":" in v:
            p = [int(x) for x in v.split(":")]
            return max(1, min(120, p[0] * 60 + p[1])) if len(p) >= 2 and p[0] < 3 else max(1, min(120, p[0]))
        return max(1, min(120, int(float(v))))
    except ValueError:
        return None


def ref_hash(ref):
    h = 2166136261
    for ch in ref.encode("utf-8"):
        h = ((h ^ ch) * 16777619) & 0xFFFFFFFF
    return h


def build_bus(rels, nodes, out):
    proj, mw, mh = projection()
    pos = {n["id"]: proj(n["lat"], n["lon"]) for n in nodes if "lat" in n}
    lines = []
    skipped = {"мало остановок": 0, "без номера": 0}
    for r in sorted(rels, key=lambda r: r["id"]):
        tags = r.get("tags", {})
        ref = tags.get("ref", "").strip()
        if not ref:
            skipped["без номера"] += 1
            continue
        mem = [m for m in r.get("members", []) if m["type"] == "node"]
        stops = [m["ref"] for m in mem if m.get("role") in STOP_ROLES]
        if not stops:
            stops = [m["ref"] for m in mem if m.get("role") in PLATFORM_ROLES]
        pts = []
        for nid in stops:
            p = pos.get(nid)
            if p is None or not (0 <= p[0] < mw and 0 <= p[1] < mh):
                continue
            q = (int(round(p[0])), int(round(p[1])))
            if pts and pts[-1] == q:
                continue
            pts.append(q)
        if len(pts) < 2:
            skipped["мало остановок"] += 1
            continue
        h = ref_hash(ref)
        col = parse_colour(tags.get("colour")) or PALETTE[h % len(PALETTE)]
        iv = parse_interval(tags.get("interval")) or (10, 15, 20)[(h >> 8) % 3]
        lines.append((ref, iv, col, pts))
    ns = sum(len(l[3]) for l in lines)
    head = struct.pack("<8I", 0x31535542, 1, len(lines), ns, mw, mh, 0, 0)
    recs, stp, first = b"", b"", 0
    for ref, iv, col, pts in lines:
        recs += struct.pack("<IHBBBBBB8s", first, len(pts), iv, 0, col[0], col[1], col[2], 0, ref.encode("ascii", "replace")[:8])
        stp += b"".join(struct.pack("<HH", x, y) for x, y in pts)
        first += len(pts)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(head + recs + stp)
    print(f"файл {out}: {len(head) + len(recs) + len(stp)} байт, маршрутов {len(lines)}, остановок в маршрутах {ns}, отброшено {skipped}")
    print("© OpenStreetMap contributors, ODbL")


def read_tmap(path):
    with open(path, "rb") as f:
        d = f.read()
    magic, ver, nn, ne, nb, w, h, nsig = struct.unpack_from("<8I", d, 0)
    assert magic == 0x31504D54
    pts = [struct.unpack_from("<HH", d, 32 + i * 6) for i in range(nn)]
    return nn, pts


def build_ped(ways, tmap, out):
    proj, mw, mh = projection()
    nn, road = read_tmap(tmap)
    cnt = {}
    for w in ways:
        g = w.get("geometry")
        nd = w.get("nodes")
        if not g or not nd or len(nd) != len(g):
            continue
        for k, nid in enumerate(nd):
            cnt[nid] = cnt.get(nid, 0) + (2 if k in (0, len(nd) - 1) else 1)
    idx, xy = {}, []
    edges = []
    for w in sorted(ways, key=lambda w: w["id"]):
        g, nd = w.get("geometry"), w.get("nodes")
        if not g or not nd or len(nd) != len(g):
            continue
        kind = 1 if w.get("tags", {}).get("highway") == "steps" else 0
        pts = [proj(p["lat"], p["lon"]) for p in g]
        a, acc = 0, 0.0
        for k in range(1, len(nd)):
            acc += math.dist(pts[k - 1], pts[k])
            if cnt[nd[k]] >= 2 or k == len(nd) - 1:
                ends = []
                for j in (a, k):
                    x, y = pts[j]
                    if not (0 <= x < mw and 0 <= y < mh):
                        ends = None
                        break
                    ends.append(nd[j])
                    if nd[j] not in idx:
                        idx[nd[j]] = len(xy)
                        xy.append((int(round(x)), int(round(y))))
                if ends and acc > 0.5 and ends[0] != ends[1]:
                    edges.append((idx[ends[0]], idx[ends[1]], min(65535, int(round(acc * 10))), kind))
                a, acc = k, 0.0
    # связь троп с перекрёстками дорог: сетка 64 м
    grid = {}
    for i, (x, y) in enumerate(road):
        grid.setdefault((x // 64, y // 64), []).append(i)
    nlink = 0
    for i, (x, y) in enumerate(xy):
        best, bd = -1, SNAP_M
        for gx in range(int(x // 64) - 1, int(x // 64) + 2):
            for gy in range(int(y // 64) - 1, int(y // 64) + 2):
                for r in grid.get((gx, gy), ()):
                    d = math.dist((x, y), road[r])
                    if d < bd or (d == bd and best >= 0 and r < best):
                        best, bd = r, d
        if best >= 0:
            edges.append((i, 0x80000000 | best, max(1, int(round(bd * 10))), 2))
            nlink += 1
    head = struct.pack("<8I", 0x31444550, 1, len(xy), len(edges), mw, mh, nn, 0)
    body = b"".join(struct.pack("<HH", x, y) for x, y in xy) + b"".join(struct.pack("<IIHBB", a, b, ln, kd, 0) for a, b, ln, kd in edges)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(head + body)
    print(f"файл {out}: {len(head) + len(body)} байт, узлов троп {len(xy)}, рёбер {len(edges)}, из них связей с дорогами {nlink}")
    print("© OpenStreetMap contributors, ODbL")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--endpoint", default=ENDPOINT)
    ap.add_argument("--from-cache", action="store_true", help="не ходить в сеть: собрать из кэша")
    ap.add_argument("--footways", action="store_true", help="пешеходные пути (kaluga.ped) вместо автобусов")
    ap.add_argument("--out", help="выходной файл")
    a = ap.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    cachedir = os.path.join(root, ".work", "traffic-osm")
    s, w, n, e = BBOX
    if not a.footways:
        b = f"({s:.6f},{w:.6f},{n:.6f},{e:.6f})"
        rels = cached(a.endpoint, f"[out:json][timeout:60];rel{b}[route=bus];out body;", os.path.join(cachedir, "bus-rels.json"), a.from_cache)
        nodes = cached(a.endpoint, f"[out:json][timeout:60];rel{b}[route=bus];node(r);out;", os.path.join(cachedir, "bus-nodes.json"), a.from_cache)
        build_bus(rels, nodes, a.out or os.path.join(root, "Obx", "Rsrc", "Traffic", "kaluga.bus"))
        return
    ways = []
    for i in range(TILES):
        for j in range(TILES):
            tb = (s + (n - s) * i / TILES, w + (e - w) * j / TILES, s + (n - s) * (i + 1) / TILES, w + (e - w) * (j + 1) / TILES)
            b = f"({tb[0]:.6f},{tb[1]:.6f},{tb[2]:.6f},{tb[3]:.6f})"
            q = (f'[out:json][timeout:60];way{b}[highway~"{FOOT_RE}"][footway!~"^(sidewalk|crossing)$"][access!~"^(private|no)$"];out geom;')
            ways += cached(a.endpoint, q, os.path.join(cachedir, f"foot-{i}-{j}.json"), a.from_cache)
    ways = list({el["id"]: el for el in ways}.values())
    build_ped(ways, os.path.join(root, "Obx", "Rsrc", "Traffic", "kaluga.tmap"), a.out or os.path.join(root, "Obx", "Rsrc", "Traffic", "kaluga.ped"))


if __name__ == "__main__":
    main()

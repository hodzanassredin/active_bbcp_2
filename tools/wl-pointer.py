#!/usr/bin/env python3
"""Виртуальный указатель для вложенного Wayland-сеанса (sway headless) без внешних библиотек.

Держит устройство zwlr_virtual_pointer_v1 всё время жизни процесса: у sway без устройства у сиденья нет
возможности «указатель», GTK не создаёт wl_pointer и мыши не видит (wlrctl создаёт устройство на одну
команду, перетаскивание им невозможно). Команды читаются построчно из stdin (или из файла-аргумента):

    move X Y        абсолютное положение в логических пикселях раскладки (extent задан --w/--h)
    down | up       кнопка 1 нажать / отпустить;  rdown | rup — кнопка 3
    click | rclick [X Y]  (перейти в X Y,) нажать и отпустить
    drag X1 Y1 X2 Y2   нажать в (X1,Y1), пройти шагами до (X2,Y2), отпустить
    scroll DY       колесо (DY>0 вниз), в «ступенях» по 15 единиц
    sleep S         пауза

    --fifo ПУТЬ: читать команды из именованного канала (создаётся; echo 'move 5 5' > ПУТЬ).

Строка `ready` в stdout — устройство создано.   WAYLAND_DISPLAY и XDG_RUNTIME_DIR берутся из окружения.
"""
import os, socket, struct, sys, time, select

W = H = 0
args = sys.argv[1:]
src = sys.stdin
while args:
    a = args.pop(0)
    if a == "--w": W = int(args.pop(0))
    elif a == "--h": H = int(args.pop(0))
    elif a == "--fifo":
        f = args.pop(0)
        if not os.path.exists(f): os.mkfifo(f)
        src = os.fdopen(os.open(f, os.O_RDWR), "r")    # O_RDWR: конец файла не приходит, пока жив процесс
    else: src = open(a)
if not (W and H):
    sys.exit("wl-pointer: нужны --w и --h (логический размер раскладки)")

path = os.path.join(os.environ["XDG_RUNTIME_DIR"], os.environ.get("WAYLAND_DISPLAY", "wayland-0"))
s = socket.socket(socket.AF_UNIX)
s.connect(path)
nid = [1]


def newid():
    nid[0] += 1
    return nid[0]


def msg(obj, op, payload=b""):
    s.sendall(struct.pack("<II", obj, ((8 + len(payload)) << 16) | op) + payload)


def string(v):
    b = v.encode() + b"\0"
    return struct.pack("<I", len(b)) + b + b"\0" * (-len(b) % 4)


def events():
    """Прочитать все накопившиеся события: список (объект, код, данные)."""
    out = []
    buf = b""
    while select.select([s], [], [], 0.3)[0]:
        d = s.recv(65536)
        if not d: break
        buf += d
    while len(buf) >= 8:
        o, w = struct.unpack("<II", buf[:8])
        sz = w >> 16
        if len(buf) < sz: break
        out.append((o, w & 0xFFFF, buf[8:sz])); buf = buf[sz:]
    return out


reg = newid(); msg(1, 1, struct.pack("<I", reg))
globs = {}
for o, op, d in events():
    if o == reg and op == 0:
        name, ln = struct.unpack("<II", d[:8])
        iface = d[8:8 + ln - 1].decode(); ver = struct.unpack("<I", d[8 + ((ln + 3) & ~3):][:4])[0]
        globs[iface] = (name, ver)


def bind(iface, ver):
    name, v = globs[iface]; ver = min(ver, v); i = newid()
    msg(reg, 0, struct.pack("<I", name) + string(iface) + struct.pack("<II", ver, i)); return i


seat = bind("wl_seat", 1)
mgr = bind("zwlr_virtual_pointer_manager_v1", 1)
vp = newid()
msg(mgr, 0, struct.pack("<II", seat, vp))     # create_virtual_pointer(seat, id)
t0 = time.time()


def ms():
    return int((time.time() - t0) * 1000) & 0x7FFFFFFF


def fx(v):
    return int(round(v * 256))


def motion(x, y):
    msg(vp, 1, struct.pack("<IIIII", ms(), int(x), int(y), W, H)); msg(vp, 4)


def button(code, state):
    msg(vp, 2, struct.pack("<III", ms(), code, state)); msg(vp, 4)


BTN = {"": 0x110, "r": 0x111}
print("ready", flush=True)
for line in src:
    p = line.split()
    if not p or p[0].startswith("#"): continue
    c = p[0]
    if c == "move": motion(int(p[1]), int(p[2]))
    elif c in ("down", "rdown"): button(BTN[c[:-4]], 1)
    elif c in ("up", "rup"): button(BTN[c[:-2]], 0)
    elif c in ("click", "rclick"):
        if len(p) >= 3: motion(int(p[1]), int(p[2])); time.sleep(0.1)
        b = BTN[c[:-5]]; button(b, 1); time.sleep(0.05); button(b, 0)
    elif c == "drag":
        x1, y1, x2, y2 = map(int, p[1:5]); motion(x1, y1); time.sleep(0.15); button(0x110, 1)
        for i in range(1, 11):
            time.sleep(0.05); motion(x1 + (x2 - x1) * i / 10, y1 + (y2 - y1) * i / 10)
        time.sleep(0.15); button(0x110, 0)
    elif c == "scroll":
        msg(vp, 3, struct.pack("<IIi", ms(), 0, fx(float(p[1]) * 15))); msg(vp, 4)
    elif c == "sleep": time.sleep(float(p[1]))
    time.sleep(0.05)
    s.setblocking(False)
    try: s.recv(65536)
    except BlockingIOError: pass
    s.setblocking(True)

#!/usr/bin/env python3
"""Внешняя проверка permessage-deflate (RFC 7692, ADR 0131) библиотекой websockets (zlib).

  ws-deflate-check.py client <порт>   — клиент websockets против нашего эхо-сервера Web_devWsEcho (WS_DEFLATE=6):
                                        размеры 0..1 МБ, текст и двоичные, фрагменты, параметры согласования
  ws-deflate-check.py server <порт>   — эхо-сервер websockets со сжатием: к нему идёт наш клиент (Web_devWsDeflateCli)

Печатает «PASS …» / «FAIL …», код выхода 0 — всё прошло."""
import asyncio, os, sys
import websockets
from websockets.extensions import permessage_deflate as pmd

fails = 0

def check(name, ok, info=""):
    global fails
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else " " + str(info)), flush=True)
    if not ok:
        fails += 1

def payload(n, kind):
    if kind == "text":
        return ("абвгд abc " * (n // 8 + 1))[:n] if n else ""
    if kind == "ascii":
        return "".join(chr(97 + (i * i // 5) % 11) for i in range(n))
    return bytes((i * 7 + i // 251) % 256 for i in range(n)) if kind == "bin" else os.urandom(n)

async def one_client(port, label, factory_args, sizes, expect_params=None):
    fac = pmd.ClientPerMessageDeflateFactory(**factory_args)
    try:
        async with websockets.connect(f"ws://127.0.0.1:{port}/", extensions=[fac], max_size=None, open_timeout=5) as ws:
            exts = [e.name for e in ws.extensions]
            check(f"{label}: расширение согласовано", exts == ["permessage-deflate"], exts)
            bad = None
            for n, kind in sizes:
                m = payload(n, kind)
                if kind == "text" and isinstance(m, str):
                    m = m.encode("utf-8")[:n].decode("utf-8", "ignore")
                await ws.send(m)
                r = await asyncio.wait_for(ws.recv(), 20)
                if r != m:
                    bad = (n, kind); break
            check(f"{label}: эхо {len(sizes)} сообщений совпало", bad is None, bad)
            # фрагментированное сообщение (RSV1 на первом кадре)
            parts = [payload(3000, "ascii"), payload(2000, "ascii"), payload(10, "ascii")]
            await ws.send(parts)
            r = await asyncio.wait_for(ws.recv(), 10)
            check(f"{label}: сжатое фрагментированное сообщение", r == "".join(parts))
            await ws.ping()
            await ws.close()
    except Exception as e:
        check(f"{label}: соединение", False, repr(e))

SIZES = [(0, "ascii"), (1, "ascii"), (5, "ascii"), (63, "ascii"), (64, "ascii"), (125, "ascii"), (126, "ascii"),
         (1000, "text"), (1000, "bin"), (65535, "ascii"), (65536, "bin"), (70000, "ascii"), (300000, "bin"),
         (1000000, "ascii"), (100000, "rand"), (4096, "bin")]

async def client_mode(port):
    await one_client(port, "по умолчанию", {}, SIZES)
    await one_client(port, "client_no_context_takeover", {"client_no_context_takeover": True}, SIZES)
    await one_client(port, "server_no_context_takeover", {"server_no_context_takeover": True}, SIZES)
    await one_client(port, "оба без контекста", {"server_no_context_takeover": True, "client_no_context_takeover": True}, SIZES)
    await one_client(port, "окна 9", {"server_max_window_bits": 9, "client_max_window_bits": 9}, SIZES)
    await one_client(port, "окна 12 и 15", {"server_max_window_bits": 12, "client_max_window_bits": 15}, SIZES)
    await one_client(port, "окно сервера 8", {"server_max_window_bits": 8}, SIZES)
    await one_client(port, "уровень 1", {"compress_settings": {"level": 1}}, SIZES)
    await one_client(port, "уровень 9, memLevel 9", {"compress_settings": {"level": 9, "memLevel": 9}}, SIZES)
    # несколько соединений одновременно
    await asyncio.gather(*[one_client(port, f"параллельно {i}", {}, SIZES[:12]) for i in range(4)])
    # без расширения: обычный обмен
    async with websockets.connect(f"ws://127.0.0.1:{port}/", extensions=[], compression=None, open_timeout=5) as ws:
        await ws.send("x" * 5000)
        check("без расширения: эхо", await ws.recv() == "x" * 5000 and ws.extensions == [])

async def echo(ws):
    try:
        async for m in ws:
            await ws.send(m)
    except Exception:
        pass

async def server_mode(port):
    # сжатие со значениями по умолчанию; клиент вправе просить параметры
    async with websockets.serve(echo, "127.0.0.1", port, extensions=[pmd.ServerPerMessageDeflateFactory()], max_size=None):
        print("ready", flush=True)
        await asyncio.sleep(float(os.environ.get("WS_CHECK_SECONDS", "120")))

if __name__ == "__main__":
    mode, port = sys.argv[1], int(sys.argv[2])
    if mode == "client":
        asyncio.run(client_mode(port))
        print("tests: failed %d" % fails)
        sys.exit(1 if fails else 0)
    asyncio.run(server_mode(port))

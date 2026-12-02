#!/usr/bin/env python3
"""N простаивающих WebSocket к эхо-серверу (Web_devWsEcho): время открытия, RSS сервера, задержка эха
на одном соединении при N удержанных.   ws-idle.py <порт> <pid сервера> <N> [N ...]
Адреса назначения 127.0.x.1, чтобы хватило портов (bind на порт 0 даёт квадратичный поиск порта); ulimit -n нужен >= N + 100."""
import socket, sys, time, struct, os, resource, selectors

port = int(sys.argv[1]); pid = int(sys.argv[2]); Ns = [int(x) for x in sys.argv[3:]]
REQ = (b"GET / HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
       b"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n")

def rss_mb():
    for l in open("/proc/%d/status" % pid):
        if l.startswith("VmRSS"): return int(l.split()[1]) / 1024

def frame(payload):
    return b"\x81" + bytes([0x80 | len(payload)]) + b"\1\2\3\4" + bytes(b ^ (1 + i % 4) for i, b in enumerate(payload))

def run(n):
    socks = []; t0 = time.time(); base = rss_mb()
    sel = selectors.DefaultSelector(); pending = 0; ok = 0
    for i in range(n):
        s = socket.socket()
        s.connect(("127.0.%d.1" % (1 + i // 20000), port)); s.sendall(REQ)	# разные адреса назначения: хватает портов
        socks.append(s)
        if i % 500 == 499:  # прочитать ответы пачками
            for x in socks[i - 499:i + 1]:
                x.settimeout(30); d = x.recv(4096)
                if d.startswith(b"HTTP/1.1 101"): ok += 1
    for x in socks[(n // 500) * 500:]:
        x.settimeout(30); d = x.recv(4096)
        if d.startswith(b"HTTP/1.1 101"): ok += 1
    t1 = time.time()
    time.sleep(2); held = rss_mb()
    probe = socks[0]; lat = []
    for k in range(2000):
        a = time.perf_counter(); probe.sendall(frame(b"ping" + bytes([48 + k % 10])))
        d = probe.recv(64)
        lat.append(time.perf_counter() - a)
    lat.sort()
    print("N=%d открыто=%d за %.1f с  RSS %.0f -> %.0f МБ (%.1f КБ/соед)  эхо p50 %.0f мкс p99 %.0f мкс" %
          (n, ok, t1 - t0, base, held, (held - base) * 1024 / max(ok, 1), lat[1000] * 1e6, lat[1980] * 1e6), flush=True)
    for x in socks: x.close()
    time.sleep(3)

for n in Ns: run(n)

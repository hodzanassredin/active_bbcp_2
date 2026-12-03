#!/usr/bin/env python3
"""N простаивающих HTTPS (или wss, --ws) соединений: время открытия, RSS сервера, задержка запроса на одном соединении.
   tls-idle.py <порт> <pid сервера> [--ws] <N> [N ...]
Адреса назначения 127.0.x.1 (как в ws-idle.py); рукопожатие TLS 1.3 на каждое соединение, затем один запрос и тишина."""
import socket, ssl, sys, time, resource

args = [a for a in sys.argv[1:] if a != "--ws"]; ws = "--ws" in sys.argv[1:]
port = int(args[0]); pid = int(args[1]); Ns = [int(x) for x in args[2:]]
if ws:
    REQ = (b"GET / HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
           b"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n")
else:
    REQ = b"GET /plaintext HTTP/1.1\r\nHost: localhost\r\n\r\n"
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT); ctx.check_hostname = False; ctx.verify_mode = ssl.CERT_NONE

def rss_mb():
    for l in open("/proc/%d/status" % pid):
        if l.startswith("VmRSS"): return int(l.split()[1]) / 1024

def run(n):
    socks = []; t0 = time.time(); base = rss_mb(); ok = 0; bad = 0
    for i in range(n):
        try:
            s = socket.create_connection(("127.0.%d.1" % (1 + i // 20000), port), timeout=30)
            t = ctx.wrap_socket(s, server_hostname="localhost"); t.sendall(REQ)
            d = t.recv(4096)
            if d.startswith(b"HTTP/1.1 101") or d.startswith(b"HTTP/1.1 200"): ok += 1
            else: bad += 1
            socks.append(t)
        except Exception as e:
            bad += 1
            if bad < 3: print("ошибка:", e, flush=True)
    t1 = time.time(); time.sleep(2); held = rss_mb()
    lat = []
    if not ws and socks:
        p = ctx.wrap_socket(socket.create_connection(("127.0.0.1", port), timeout=30), server_hostname="localhost")
        for k in range(2000):
            a = time.perf_counter(); p.sendall(REQ); p.recv(4096); lat.append(time.perf_counter() - a)
        lat.sort()
    print("N=%d открыто=%d ошибок=%d за %.1f с  RSS %.0f -> %.0f МБ (%.1f КБ/соед)  запрос p50 %s мкс p99 %s мкс" %
          (n, ok, bad, t1 - t0, base, held, (held - base) * 1024 / max(ok, 1),
           "%.0f" % (lat[1000] * 1e6) if lat else "-", "%.0f" % (lat[1980] * 1e6) if lat else "-"), flush=True)
    for x in socks:
        try: x.close()
        except Exception: pass
    time.sleep(3)

for n in Ns: run(n)

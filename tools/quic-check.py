#!/usr/bin/env python3
"""Внешняя сверка хвостов QUIC нашего сервера (Web_devH3Serve, ADR 0141) с независимой реализацией — aioquic без asyncio:
своя петля над QuicConnection и сокетами, чтобы менять свой адрес посреди соединения.

    quic-check.py <порт>

Проверяет: обновление ключей по просьбе aioquic (request_key_update) трижды подряд с запросами между ними; миграцию —
новый идентификатор сервера (change_connection_id) и новый свой порт, затем смену порта без смены идентификатора (как NAT),
после каждой — GET /big (1 МБ) побайтно; 0-RTT — второе соединение с тикетом первого: запрос GET уходит в ранних данных и
сервер их принимает (session_resumed, early_data_accepted). Код возврата 0 — всё прошло.
"""
import os
import select
import socket
import ssl
import sys
import time

from aioquic.h3.connection import H3_ALPN, H3Connection
from aioquic.h3.events import DataReceived, HeadersReceived
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.connection import QuicConnection
from aioquic.quic.events import HandshakeCompleted

fails = 0


def check(name, ok, info=""):
    global fails
    if ok:
        print("PASS " + name)
    else:
        fails += 1
        print("FAIL %s: %s" % (name, info))


class Client:
    def __init__(self, port, ticket=None, zero_rtt=False):
        self.addr = ("127.0.0.1", port)
        cfg = QuicConfiguration(is_client=True, alpn_protocols=H3_ALPN, verify_mode=ssl.CERT_NONE,
                                server_name="localhost")
        self.tickets = []
        if ticket is not None:
            cfg.session_ticket = ticket
        self.quic = QuicConnection(configuration=cfg, session_ticket_handler=self.tickets.append)
        self.h3 = H3Connection(self.quic)
        self.sock = self.new_sock()
        self.resp = {}
        self.done = False
        self.hs = None
        self.quic.connect(self.addr, now=time.time())
        self.early_sid = None
        if zero_rtt:
            # запрос до завершения рукопожатия — уходит 0-RTT
            self.early_sid = self.send("GET", "/hello")
        self.flush()

    @staticmethod
    def new_sock():
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("127.0.0.1", 0))
        s.setblocking(False)
        return s

    def flush(self):
        for data, addr in self.quic.datagrams_to_send(now=time.time()):
            self.sock.sendto(data, addr)

    def events(self):
        ev = self.quic.next_event()
        while ev is not None:
            if isinstance(ev, HandshakeCompleted):
                self.hs = ev
            for h in self.h3.handle_event(ev):
                sid = getattr(h, "stream_id", None)
                if sid in self.resp:
                    r = self.resp[sid]
                    if isinstance(h, HeadersReceived):
                        r["headers"] = dict(h.headers)
                    elif isinstance(h, DataReceived):
                        r["body"] += h.data
                    if getattr(h, "stream_ended", False):
                        r["done"] = True
            ev = self.quic.next_event()

    def step(self, timeout=0.05):
        t = self.quic.get_timer()
        wait = timeout if t is None else max(0, min(timeout, t - time.time()))
        r, _, _ = select.select([self.sock], [], [], wait)
        if r:
            while True:
                try:
                    data, addr = self.sock.recvfrom(65536)
                except BlockingIOError:
                    break
                self.quic.receive_datagram(data, addr, now=time.time())
        t = self.quic.get_timer()
        if t is not None and t <= time.time():
            self.quic.handle_timer(now=time.time())
        self.events()
        self.flush()

    def send(self, method, path):
        sid = self.quic.get_next_available_stream_id()
        self.resp[sid] = {"headers": {}, "body": b"", "done": False}
        self.h3.send_headers(stream_id=sid, headers=[
            (b":method", method.encode()), (b":scheme", b"https"), (b":authority", b"localhost"),
            (b":path", path.encode())], end_stream=True)
        return sid

    def wait(self, sid, limit=30):
        t0 = time.time()
        while not self.resp[sid]["done"] and time.time() - t0 < limit:
            self.step()
        return self.resp[sid]

    def get(self, path, limit=30):
        sid = self.send("GET", path)
        self.flush()
        return self.wait(sid, limit)

    def until(self, cond, limit=10):
        t0 = time.time()
        while not cond() and time.time() - t0 < limit:
            self.step()
        return cond()


BIG = bytes(i % 251 for i in range(1000000))


def main(port):
    c = Client(port)
    check("рукопожатие", c.until(lambda: c.hs is not None), "нет HandshakeCompleted")
    r = c.get("/hello")
    check("GET /hello", r["body"] == b"Hello h3", repr(r)[:200])
    for i in range(3):
        c.quic.request_key_update()
        r = c.get("/big")
        check("обновление ключей %d: GET /big 1 МБ" % (i + 1), r["body"] == BIG, "%d байт" % len(r["body"]))
    # миграция: новый идентификатор сервера и новый свой порт
    old = c.sock
    c.quic.change_connection_id()
    c.sock = Client.new_sock()
    old.close()
    r = c.get("/big")
    check("миграция с новым идентификатором: GET /big", r["body"] == BIG, "%d байт" % len(r["body"]))
    # смена порта без смены идентификатора (NAT)
    old = c.sock
    c.sock = Client.new_sock()
    old.close()
    r = c.get("/big")
    check("смена порта (NAT): GET /big", r["body"] == BIG, "%d байт" % len(r["body"]))
    r = c.get("/hello")
    check("после миграций: GET /hello", r["body"] == b"Hello h3", repr(r)[:200])
    if "--no-0rtt" not in sys.argv:
        c.until(lambda: len(c.tickets) > 0, 3)
        check("тикет получен", len(c.tickets) > 0, "нет NewSessionTicket")
        if c.tickets:
            t = c.tickets[-1]
            check("тикет разрешает 0-RTT (max_early_data_size 0xffffffff)", t.max_early_data_size == 0xffffffff,
                  str(t.max_early_data_size))
            c.quic.close(); c.flush()
            d = Client(port, ticket=t, zero_rtt=True)
            r = d.wait(d.early_sid)
            check("0-RTT: GET /hello в ранних данных", r["body"] == b"Hello h3", repr(r)[:200])
            check("0-RTT: сеанс возобновлён", d.hs is not None and d.hs.session_resumed, repr(d.hs))
            check("0-RTT: ранние данные приняты", d.hs is not None and d.hs.early_data_accepted, repr(d.hs))
            d.quic.close(); d.flush()
    print("tests: failed %d" % fails)
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main(int(sys.argv[1]))

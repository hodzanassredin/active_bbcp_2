#!/usr/bin/env python3
"""Внешняя сверка WebTransport по HTTP/3 нашего сервера (Web_devWtServe) с независимой реализацией — aioquic.

    wt-check.py <порт>

Проверяет: SETTINGS сервера и расширенный CONNECT :protocol=webtransport (черновик 02, как у aioquic), потоки, открытые
сервером (односторонний и двусторонний), эхо двустороннего потока клиента (60 КБ), эхо одностороннего потока клиента в новом
односторонним потоке сервера, датаграммы (эхо), отказ по пути, предел сессий на соединение (429), закрытие сессии концом
потока CONNECT. Код возврата 0 — всё прошло. Нужен aioquic (uv venv ~/.local/aioquic-venv; uv pip install aioquic).
"""
import asyncio
import os
import ssl
import sys
from typing import Dict, List

from aioquic.asyncio import QuicConnectionProtocol, connect
from aioquic.h3.connection import H3_ALPN, H3Connection
from aioquic.h3.events import DatagramReceived, HeadersReceived, WebTransportStreamDataReceived
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.events import QuicEvent


class WtClient(QuicConnectionProtocol):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self._http = H3Connection(self._quic, enable_webtransport=True)
        self.headers: Dict[int, dict] = {}
        self.wt: Dict[int, bytearray] = {}
        self.ended: Dict[int, bool] = {}
        self.datagrams: List[tuple] = []

    def quic_event_received(self, event: QuicEvent) -> None:
        for e in self._http.handle_event(event):
            if isinstance(e, HeadersReceived):
                self.headers[e.stream_id] = dict(e.headers)
            elif isinstance(e, WebTransportStreamDataReceived):
                self.wt.setdefault(e.stream_id, bytearray()).extend(e.data)
                if e.stream_ended:
                    self.ended[e.stream_id] = True
            elif isinstance(e, DatagramReceived):
                self.datagrams.append((e.stream_id, e.data))

    async def until(self, cond, what: str, timeout: float = 20.0):
        loop = asyncio.get_event_loop()
        t0 = loop.time()
        while not cond():
            if loop.time() - t0 > timeout:
                raise TimeoutError(what)
            await asyncio.sleep(0.02)

    def open_session(self, path: str) -> int:
        sid = self._quic.get_next_available_stream_id()
        self._http.send_headers(stream_id=sid, headers=[
            (b":method", b"CONNECT"), (b":protocol", b"webtransport"), (b":scheme", b"https"),
            (b":authority", b"localhost"), (b":path", path.encode()), (b"origin", b"https://localhost"),
            (b"sec-webtransport-http3-draft02", b"1"),
        ], end_stream=False)
        self.transmit()
        return sid

    def send(self, stream_id: int, data: bytes, end: bool) -> None:
        self._quic.send_stream_data(stream_id, data, end_stream=end)
        self.transmit()


fails = 0


def check(name: str, ok: bool, info: str = "") -> None:
    global fails
    if ok:
        print("PASS " + name)
    else:
        fails += 1
        print("FAIL %s: %s" % (name, info))


async def main(port: int) -> None:
    cfg = QuicConfiguration(is_client=True, alpn_protocols=H3_ALPN, verify_mode=ssl.CERT_NONE, max_datagram_frame_size=65536)
    async with connect("127.0.0.1", port, configuration=cfg, create_protocol=WtClient, wait_connected=True) as c:
        c: WtClient
        await c.until(lambda: c._http._settings_received, "SETTINGS сервера")
        s = c._http._received_settings
        check("SETTINGS: ENABLE_CONNECT_PROTOCOL, H3_DATAGRAM, ENABLE_WEBTRANSPORT",
              s.get(8) == 1 and s.get(0x33) == 1 and s.get(0x2b603742) == 1, repr(s))
        sid = c.open_session("/wt/echo")
        await c.until(lambda: sid in c.headers, "ответ на CONNECT")
        check("CONNECT :protocol=webtransport — 200, draft02", c.headers[sid].get(b":status") == b"200"
              and c.headers[sid].get(b"sec-webtransport-http3-draft") == b"draft02", repr(c.headers[sid]))
        # потоки, открытые сервером
        await c.until(lambda: any(i % 4 == 3 and c.ended.get(i) for i in c.wt) and any(i % 4 == 1 for i in c.wt), "потоки сервера")
        uni = [i for i in c.wt if i % 4 == 3]
        bidi = [i for i in c.wt if i % 4 == 1]
        check("односторонний поток сервера", bytes(c.wt[uni[0]]) == b"hello from server (uni)", repr(c.wt[uni[0]]))
        check("двусторонний поток сервера", bytes(c.wt[bidi[0]]) == b"hello from server (bidi)", repr(c.wt[bidi[0]]))
        seen = set(c.wt)
        # эхо двустороннего потока клиента
        data = os.urandom(60000)
        b = c._http.create_webtransport_stream(session_id=sid, is_unidirectional=False)
        c.send(b, data, True)
        await c.until(lambda: c.ended.get(b), "эхо двустороннего")
        check("эхо двустороннего потока 60 КБ", bytes(c.wt[b]) == data, "%d" % len(c.wt.get(b, b"")))
        # односторонний поток клиента — эхо в новом односторонним потоке сервера
        data2 = os.urandom(5000)
        u = c._http.create_webtransport_stream(session_id=sid, is_unidirectional=True)
        c.send(u, data2, True)
        await c.until(lambda: any(i % 4 == 3 and i not in seen and c.ended.get(i) for i in c.wt), "эхо одностороннего")
        echo = [i for i in c.wt if i % 4 == 3 and i not in seen][0]
        check("эхо одностороннего потока в потоке сервера", bytes(c.wt[echo]) == data2, "%d" % len(c.wt[echo]))
        # датаграммы
        for i in range(5):
            c._http.send_datagram(stream_id=sid, data=b"dgram-%d" % i)
        c.transmit()
        await c.until(lambda: len(c.datagrams) >= 5, "эхо датаграмм", 10)
        check("эхо датаграмм", sorted(d for _, d in c.datagrams)[:5] == [b"dgram-%d" % i for i in range(5)]
              and all(i == sid for i, _ in c.datagrams), repr(c.datagrams))
        # отказ по пути
        bad = c.open_session("/wt/other")
        await c.until(lambda: bad in c.headers, "ответ на отказ")
        check("отказ слушателя — 403", c.headers[bad].get(b":status") == b"403", repr(c.headers[bad]))
        # предел сессий на соединение (4): первая уже есть, ещё три, пятая — 429
        more = [c.open_session("/wt/echo") for _ in range(4)]
        await c.until(lambda: all(m in c.headers for m in more), "ответы на новые сессии")
        st = [c.headers[m].get(b":status") for m in more]
        check("предел сессий: три приняты, четвёртая новая — 429", st == [b"200", b"200", b"200", b"429"], repr(st))
        # закрытие сессии: конец потока CONNECT
        c._http.send_data(stream_id=sid, data=b"", end_stream=True)
        c.transmit()
        await asyncio.sleep(0.5)
        # после закрытия потоки сессии сброшены, новые в ней не принимаются: сервер жив для других сессий
        sid2 = more[0]
        b2 = c._http.create_webtransport_stream(session_id=sid2, is_unidirectional=False)
        c.send(b2, b"still alive", True)
        await c.until(lambda: c.ended.get(b2), "вторая сессия после закрытия первой")
        check("другая сессия работает после закрытия первой", bytes(c.wt[b2]) == b"still alive", repr(c.wt.get(b2)))


if __name__ == "__main__":
    asyncio.run(main(int(sys.argv[1])))
    print("tests: failed %d" % fails)
    sys.exit(1 if fails else 0)

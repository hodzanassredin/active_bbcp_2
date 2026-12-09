#!/usr/bin/env python3
"""Внешняя сверка HTTP/3 нашего сервера (Web_devH3Serve) с независимой реализацией QUIC/HTTP/3 — aioquic.

    h3-check.py <порт> [Retry]

Проверяет: рукопожатие TLS 1.3 по ALPN h3, GET, 404, POST с телом 300 КБ (эхо), загрузку 1 МБ (побайтно), несколько
запросов вместе одним соединением; потоки (ADR 0139): ответ /sse приходит частями до конца, тело /up 2 МБ идёт в обработчик
потоком (с content-length и без); всё это дважды — с QPACK aioquic по умолчанию (его таблица 0: наш кодировщик пишет только
статикой, его кодировщик пишет в нашу таблицу) и с таблицей 4096 без блокированных потоков у aioquic (наш кодировщик вставляет и ссылается, проверяется
по байтам потока кодировщика). ADR 0183: заключительное поле запроса доходит до обработчика /up (последний пустой Chunk),
приоритеты (поле priority и кадр PRIORITY_UPDATE: срочный /big кончается раньше менее срочного), в конце — GOAWAY (/drain:
начатый /sse доживает, GoAwayReceived, соединение закрыто H3_NO_ERROR; новое соединение сразу получает GOAWAY 0).
Код возврата 0 — всё прошло. Нужен aioquic (uv venv ~/.local/aioquic-venv;
uv pip install aioquic).
"""
import asyncio
import os
import ssl
import sys
import time

import pylsqpack
from aioquic.h3 import connection as h3c
from typing import Dict, List, Optional

from aioquic.asyncio import QuicConnectionProtocol, connect
from aioquic.h3.connection import H3_ALPN, H3Connection
from aioquic.buffer import encode_uint_var
from aioquic.h3.events import DataReceived, GoAwayReceived, H3Event, HeadersReceived
from aioquic.quic.events import ConnectionTerminated
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.events import QuicEvent


class CountingDecoder:
    """pylsqpack.Decoder, считающий байты нашего потока кодировщика."""

    def __init__(self, cap: int, blocked: int):
        self._d = pylsqpack.Decoder(cap, blocked, max_field_section_size=h3c.MAX_FIELD_SECTION_SIZE)
        self.encoder_bytes = 0

    def feed_encoder(self, data):
        self.encoder_bytes += len(data)
        return self._d.feed_encoder(data)

    def __getattr__(self, name):
        return getattr(self._d, name)


class DynH3(H3Connection):
    """H3Connection с динамической таблицей QPACK 4096 на своей стороне. Блокированных потоков 0: эта сборка aioquic не
    обрабатывает StreamBlocked из pylsqpack (рассчитана на таблицу 0), поэтому наш кодировщик ссылается только на
    подтверждённые записи."""

    def _get_local_settings(self):
        self._max_table_capacity = 4096
        self._blocked_streams = 0
        self._decoder = CountingDecoder(4096, 0)
        return super()._get_local_settings()


DYN = False


class H3Client(QuicConnectionProtocol):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self._http = DynH3(self._quic) if DYN else H3Connection(self._quic)
        self._waiters: Dict[int, asyncio.Future] = {}
        self._resp: Dict[int, dict] = {}
        self.goaway: Optional[int] = None
        self.closed: Optional[int] = None
        self.done_order: List[int] = []

    def quic_event_received(self, event: QuicEvent) -> None:
        if isinstance(event, ConnectionTerminated):
            self.closed = event.error_code
        for h3_event in self._http.handle_event(event):
            self._on_h3(h3_event)

    def _on_h3(self, event: H3Event) -> None:
        if isinstance(event, GoAwayReceived):
            self.goaway = event.stream_id
            return
        sid = getattr(event, "stream_id", None)
        if sid not in self._resp:
            return
        r = self._resp[sid]
        if isinstance(event, HeadersReceived):
            r["headers"] = dict(event.headers)
        elif isinstance(event, DataReceived):
            if event.data and "first" not in r:
                r["first"] = time.monotonic()
            r["body"] += event.data
        if getattr(event, "stream_ended", False):
            self.done_order.append(sid)
            self._waiters[sid].set_result(r)

    def start(self, method: str, path: str, body: bytes = b"", length: bool = True, extra=(), trailers=()) -> int:
        """Запрос без ожидания: номер потока; ответ — await self.wait(sid)."""
        sid = self._quic.get_next_available_stream_id()
        self._resp[sid] = {"headers": {}, "body": b""}
        self._waiters[sid] = asyncio.get_event_loop().create_future()
        headers = [
            (b":method", method.encode()),
            (b":scheme", b"https"),
            (b":authority", b"localhost"),
            (b":path", path.encode()),
        ]
        if body and length:
            headers.append((b"content-length", str(len(body)).encode()))
        headers += list(extra)
        self._http.send_headers(stream_id=sid, headers=headers, end_stream=not body and not trailers)
        if body:
            self._http.send_data(stream_id=sid, data=body, end_stream=not trailers)
        if trailers:
            self._http.send_headers(stream_id=sid, headers=list(trailers), end_stream=True)
        self.transmit()
        return sid

    async def wait(self, sid: int) -> dict:
        return await asyncio.wait_for(self._waiters[sid], 60)

    def priority_update(self, sid: int, value: bytes) -> None:
        """PRIORITY_UPDATE (RFC 9218, 7.2, тип 0xF0700) на нашем управляющем потоке."""
        payload = encode_uint_var(sid) + value
        frame = encode_uint_var(0xF0700) + encode_uint_var(len(payload)) + payload
        self._quic.send_stream_data(self._http._local_control_stream_id, frame)
        self.transmit()

    async def request(self, method: str, path: str, body: bytes = b"", length: bool = True) -> dict:
        sid = self._quic.get_next_available_stream_id()
        self._resp[sid] = {"headers": {}, "body": b""}
        self._waiters[sid] = asyncio.get_event_loop().create_future()
        headers = [
            (b":method", method.encode()),
            (b":scheme", b"https"),
            (b":authority", b"localhost"),
            (b":path", path.encode()),
        ]
        if body and length:
            headers.append((b"content-length", str(len(body)).encode()))
        self._http.send_headers(stream_id=sid, headers=headers, end_stream=not body)
        if body:
            self._http.send_data(stream_id=sid, data=body, end_stream=True)
        self.transmit()
        return await asyncio.wait_for(self._waiters[sid], 60)


fails = 0


def check(name: str, ok: bool, info: str = "") -> None:
    global fails
    if ok:
        print("PASS " + name)
    else:
        fails += 1
        print("FAIL %s: %s" % (name, info))


async def main(port: int) -> None:
    cfg = QuicConfiguration(is_client=True, alpn_protocols=H3_ALPN, verify_mode=ssl.CERT_NONE)
    async with connect("127.0.0.1", port, configuration=cfg, create_protocol=H3Client, wait_connected=True) as c:
        c: H3Client
        check("рукопожатие QUIC + TLS 1.3, ALPN h3", c._quic.tls.alpn_negotiated == "h3", str(c._quic.tls.alpn_negotiated))
        r = await c.request("GET", "/hello")
        check("GET /hello", r["headers"].get(b":status") == b"200" and r["body"] == b"Hello h3", repr(r))
        r = await c.request("GET", "/nothing")
        check("GET 404", r["headers"].get(b":status") == b"404", repr(r["headers"]))
        data = os.urandom(300000)
        r = await c.request("POST", "/echo", data)
        check("POST 300 КБ, эхо", r["headers"].get(b":status") == b"200" and r["body"] == data,
              "%s %d" % (r["headers"], len(r["body"])))
        r = await c.request("GET", "/big")
        exp = bytes(i % 251 for i in range(1000000))
        check("GET /big, 1 МБ", r["headers"].get(b":status") == b"200" and r["body"] == exp,
              "%s %d" % (r["headers"], len(r["body"])))
        rs = await asyncio.gather(*[c.request("GET", "/hello") for _ in range(8)])
        check("8 запросов вместе", all(x["body"] == b"Hello h3" for x in rs))
        t0 = time.monotonic()
        r = await c.request("GET", "/sse")
        t1 = time.monotonic()
        exp = b"".join(b"tick %d\n" % i for i in range(5))
        check("GET /sse: тело потоком", r["headers"].get(b":status") == b"200" and r["body"] == exp, repr(r))
        check("GET /sse: первый кусок задолго до конца", "first" in r and t1 - r["first"] > 0.5,
              "%.3f" % (t1 - r.get("first", t1)))
        data = os.urandom(2000000)
        r = await c.request("POST", "/up", data)
        check("POST /up 2 МБ потоком (content-length)", r["body"] == b"got 2000000", repr(r["body"]))
        r = await c.request("POST", "/up", data, length=False)
        check("POST /up 2 МБ потоком (без длины)", r["body"] == b"got 2000000", repr(r["body"]))
        r1 = await c.request("GET", "/hdr")
        r2 = await c.request("GET", "/hdr")
        check("GET /hdr дважды", r1["headers"].get(b"x-trace") == b"abcdefgh" and r2["headers"].get(b"x-trace") == b"abcdefgh"
              and r2["body"] == b"hdr", repr(r2))
        if DYN:
            n = c._http._decoder.encoder_bytes
            check("QPACK: наш кодировщик вставляет в таблицу aioquic", n > 20, str(n))
        # заключительное поле запроса (ADR 0183): обработчик /up видит его в последнем пустом Chunk
        data = os.urandom(5000)
        sid = c.start("POST", "/up", data, trailers=[(b"x-sum", b"abc")])
        r = await c.wait(sid)
        check("POST /up с заключительным полем (content-length)", r["body"] == b"got 5000 tr=abc", repr(r["body"]))
        sid = c.start("POST", "/up", data, length=False, trailers=[(b"x-sum", b"def")])
        r = await c.wait(sid)
        check("POST /up с заключительным полем (без длины)", r["body"] == b"got 5000 tr=def", repr(r["body"]))
        # приоритеты (RFC 9218): срочный /big идёт раньше менее срочного, начатого первым
        c.done_order.clear()
        a = c.start("GET", "/big", extra=[(b"priority", b"u=7")])
        b = c.start("GET", "/big", extra=[(b"priority", b"u=0")])
        await asyncio.gather(c.wait(a), c.wait(b))
        check("priority: u=0 раньше u=7", c.done_order == [b, a], "%r a=%d b=%d" % (c.done_order, a, b))
        c.done_order.clear()
        a = c.start("GET", "/big")
        b = c.start("GET", "/big", extra=[(b"priority", b"u=5")])
        c.priority_update(b, b"u=0")
        await asyncio.gather(c.wait(a), c.wait(b))
        check("PRIORITY_UPDATE: u=5 -> u=0 раньше u=3", c.done_order == [b, a], "%r a=%d b=%d" % (c.done_order, a, b))
        # HEAD здесь не проверяется: aioquic сверяет content-length с размером данных и для HEAD (RFC 9110, 9.3.2
        # это допускает) закрывает соединение H3_MESSAGE_ERROR; HEAD покрыт тестом Web_devH3.TestHead


async def drain(port: int) -> None:
    """GOAWAY (ADR 0183): /drain гасит сервер плавно — начатый /sse доживает, новое соединение сразу получает GOAWAY 0."""
    cfg = QuicConfiguration(is_client=True, alpn_protocols=H3_ALPN, verify_mode=ssl.CERT_NONE)
    async with connect("127.0.0.1", port, configuration=cfg, create_protocol=H3Client, wait_connected=True) as c:
        c: H3Client
        s = c.start("GET", "/sse")
        await asyncio.sleep(0.1)
        d = c.start("GET", "/drain")
        r = await c.wait(d)
        check("GET /drain", r["body"] == b"draining", repr(r))
        for _ in range(50):
            if c.goaway is not None:
                break
            await asyncio.sleep(0.02)
        check("GOAWAY получен, номер — следующий запрос", c.goaway == d + 4, repr(c.goaway))
        r = await c.wait(s)
        exp = b"".join(b"tick %d\n" % i for i in range(5))
        check("начатый /sse дожил после GOAWAY", r["body"] == exp, repr(r["body"]))
        for _ in range(100):
            if c.closed is not None:
                break
            await asyncio.sleep(0.02)
        check("соединение закрыто сервером: H3_NO_ERROR", c.closed == 0x100, repr(c.closed))
    async with connect("127.0.0.1", port, configuration=cfg, create_protocol=H3Client, wait_connected=True) as c:
        for _ in range(100):
            if c.goaway is not None:
                break
            await asyncio.sleep(0.02)
        check("новое соединение после /drain: GOAWAY 0", c.goaway == 0, repr(c.goaway))


if __name__ == "__main__":
    asyncio.run(main(int(sys.argv[1])))
    DYN = True
    print("-- aioquic с динамической таблицей QPACK 4096")
    asyncio.run(main(int(sys.argv[1])))
    if len(sys.argv) < 3:
        print("-- GOAWAY")
        asyncio.run(drain(int(sys.argv[1])))
    print("tests: failed %d" % fails)
    sys.exit(1 if fails else 0)

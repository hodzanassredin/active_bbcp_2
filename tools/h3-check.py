#!/usr/bin/env python3
"""Внешняя сверка HTTP/3 нашего сервера (Web_devH3Serve) с независимой реализацией QUIC/HTTP/3 — aioquic.

    h3-check.py <порт> [Retry]

Проверяет: рукопожатие TLS 1.3 по ALPN h3, GET, 404, POST с телом 300 КБ (эхо), загрузку 1 МБ (побайтно), несколько
запросов вместе одним соединением. Код возврата 0 — всё прошло. Нужен aioquic (uv venv ~/.local/aioquic-venv;
uv pip install aioquic).
"""
import asyncio
import os
import ssl
import sys
from typing import Dict, List, Optional

from aioquic.asyncio import QuicConnectionProtocol, connect
from aioquic.h3.connection import H3_ALPN, H3Connection
from aioquic.h3.events import DataReceived, H3Event, HeadersReceived
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.events import QuicEvent


class H3Client(QuicConnectionProtocol):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self._http = H3Connection(self._quic)
        self._waiters: Dict[int, asyncio.Future] = {}
        self._resp: Dict[int, dict] = {}

    def quic_event_received(self, event: QuicEvent) -> None:
        for h3_event in self._http.handle_event(event):
            self._on_h3(h3_event)

    def _on_h3(self, event: H3Event) -> None:
        sid = getattr(event, "stream_id", None)
        if sid not in self._resp:
            return
        r = self._resp[sid]
        if isinstance(event, HeadersReceived):
            r["headers"] = dict(event.headers)
        elif isinstance(event, DataReceived):
            r["body"] += event.data
        if getattr(event, "stream_ended", False):
            self._waiters[sid].set_result(r)

    async def request(self, method: str, path: str, body: bytes = b"") -> dict:
        sid = self._quic.get_next_available_stream_id()
        self._resp[sid] = {"headers": {}, "body": b""}
        self._waiters[sid] = asyncio.get_event_loop().create_future()
        headers = [
            (b":method", method.encode()),
            (b":scheme", b"https"),
            (b":authority", b"localhost"),
            (b":path", path.encode()),
        ]
        if body:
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
        # HEAD здесь не проверяется: aioquic сверяет content-length с размером данных и для HEAD (RFC 9110, 9.3.2
        # это допускает) закрывает соединение H3_MESSAGE_ERROR; HEAD покрыт тестом Web_devH3.TestHead


if __name__ == "__main__":
    asyncio.run(main(int(sys.argv[1])))
    print("tests: failed %d" % fails)
    sys.exit(1 if fails else 0)

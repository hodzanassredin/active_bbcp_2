# 0114. Хвосты HTTP/2: h2c, WebSocket поверх HTTP/2, клиент HTTP/2, GOAWAY, трейлеры и 1xx

Статус: принято (решения исполнителя 06.12.2026; ветка `h2tail`). Дополняет ADR 0106 (HTTP/2 в веб-сервере); его решения не менялись.

## Задача

ADR 0106 оставил хвосты: h2c, WebSocket по HTTP/2, клиент HTTP/2, мягкий GOAWAY, заключительные поля ответа (trailers) и ответы 1xx.

## Что сделано

1. **h2c** (`WebH2.EnableH2c(srv, upgrade, prior)`, по умолчанию выключен: открытый порт не должен менять поведение без решения хозяина).
   *Приглашение клиента*: первые 24 байта «PRI * HTTP/2.0 ...»; если пришло меньше 24 байт, ждём. *Upgrade*: `Upgrade: h2c`,
   `Connection` с `upgrade` и `http2-settings`, ровно один `HTTP2-Settings` (base64url, кратно 6 байт), HTTP/1.1. Неподходящий запрос
   идёт обработчиком как обычный. Запрос становится потоком 1, параметры клиента применяются без подтверждения.
2. **WebSocket по h2** (RFC 8441). Сервер объявляет `SETTINGS_ENABLE_CONNECT_PROTOCOL = 1`. CONNECT с `:protocol websocket`
   переписывается в GET с `upgrade: websocket` и постоянным `sec-websocket-key`; ответ 101 уходит как 200 без END_STREAM,
   `sec-websocket-accept` отбрасывается, дальше DATA — байты WebSocket. Другой `:protocol` — 501; CONNECT без `:protocol`,
   `:protocol` при другом методе, CONNECT с END_STREAM — RST_STREAM(PROTOCOL_ERROR). Не-WebSocket ответ на туннельный поток
   завершается RST_STREAM(NO_ERROR). Окна приёма туннеля возвращаются сразу, обратного давления на клиента нет.
3. **Клиент `WebH2Client`** (`Web/ModActive`): `Open(url, ...)` — https с ALPN h2 или h2c по приглашению, `OpenUpgrade` — по
   Upgrade, `Conn.Do/Get/Post` (много запросов по одному соединению), `OpenTunnel` и `Stream.Write/Read/Close` для WebSocket,
   окна обоих направлений, SETTINGS, PING, GOAWAY, RST_STREAM, CONTINUATION. Работает в задаче (`Tasks.InTask`).
4. **GOAWAY.** `Server.Stop` зовёт `H2Starter.Drain`: каждой сессии уходит GOAWAY с последним номером потока, новые потоки
   получают REFUSED_STREAM, соединение закрывается после завершения открытых потоков. Двухфазный GOAWAY (сначала 2^31-1) не делался.
5. **Заключительные поля и 1xx.** `Conn.AddTrailer` (HTTP/1.1 — chunked после нулевого куска; h2 — HEADERS с END_STREAM),
   `Conn.Interim(status)` (h2 — отдельные HEADERS; HTTP/1.0 не получает). `Reason` знает 102 и 103. Трейлеры запроса по-прежнему
   игнорируются.

## Проверка

`Web_devH2Tail` (22 теста по сырому TCP: приглашение, Upgrade, туннель, трейлеры, 1xx, GOAWAY), `Web_devH2Cli` (9 тестов клиента
против сервера) и клиент по TLS в `Web_devH2Tls`. Внешняя реализация: `tools/test-web-h2.sh` — `curl --http2-prior-knowledge`,
`curl --http2` по `http://` (Upgrade) и POST 300 КБ по Upgrade. WebSocket по h2 внешней реализацией не проверен: nghttp и python-h2 в
среде не установлены, curl 8.5.0 не умеет Extended CONNECT.

## Не сделано

Приоритеты потоков, динамическая таблица HPACK в кодировщике, трейлеры запроса, обратное давление туннеля, HTTP/3, обычный CONNECT.

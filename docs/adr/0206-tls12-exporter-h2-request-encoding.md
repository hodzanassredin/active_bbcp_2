# 0206. Экспортёр TLS 1.2 (RFC 5705); сжатие тела запроса в WebH2Client и повтор после 415

Статус: принято (ветка `qtail`, 09.12.2026; решения исполнителя без вопросов владельцу). Хвосты ADR 0203 и 0202
(разделы «Не сделано»).

## Решение

- **Экспортёр TLS 1.2 и ниже** — чистая функция `CryptoTLS.TLS12Exporter`: PRF набора (P_SHA256, P_SHA384 или
  MD5 xor SHA-1 TLS 1.0/1.1) от master_secret с меткой и seed = client_random + server_random [+ длина контекста uint16 +
  контекст]. `Connection.ExportKeyingMaterial` теперь работает и на TLS 1.2: входы (master_secret 48 байт, два random,
  имя PRF) запоминаются в `GenerateKeys` в маленьком блоке `Export12` (128 байт, раз на рукопожатие TLS 1.2; у TLS 1.3 —
  NIL), экспорт — только в состоянии Established. Буферы — на стеке; объект PRF создаётся на вызов, как при выводе
  ключей (не горячий путь).
- **Без контекста и пустой контекст** в TLS 1.2 различаются (RFC 5705, 4): `contextLen < 0` — контекста нет, `0` —
  пустой. В TLS 1.3 это одно и то же, отрицательная длина там значит пустой контекст. `Crypto_devTLSWeb` печатает
  экспорт без контекста (так делает `openssl -keymatexport`).
- **Экспортёр сессии WebTransport по HTTP/2 — не сделан намеренно.** `draft-ietf-webtrans-http2-16` (сверено
  09.12.2026) не определяет Session-Level Exporter; есть только у HTTP/3. Сделать «как у h3» — придумать протокол, сверять
  не с чем. Путь при появлении в черновике небольшой: `WebServer.StreamWrap.Export(s, …)` (в `WebTls` —
  `Stream.ses.ExportKeyingMaterial`), ссылка виртуального соединения потока h2 на соединение сессии (`WebH2.Session.Run`
  уже переносит так `EarlyData`) и `WebTransportH2.Sess.Export` с номером потока CONNECT. `Session.Export` на h2 по-прежнему
  FALSE.
- **`WebH2Client.reqEnc`/`reqMin`** — тот же путь, что `WebClient` (ADR 0202): тело не короче `reqMin` сжимается
  `WebEncoding` в буфер кодека соединения (тот же кодек потом распаковывает ответ — тело уходит раньше), поле
  `content-encoding`, `content-length` — длина сжатого; свой Content-Encoding в headers отключает сжатие.
- **Повтор после 415** (RFC 7694, 3) в обоих клиентах: ответ 415 на сжатое тело — один повтор того же запроса без сжатия
  (`WebClient.Do` — флаг `plain` в цикле перенаправлений, `WebH2Client.Do` — второй `Do1`). Сервер, не принимающий сжатых
  тел, тем самым стоит один лишний обмен на запрос; запоминать отказ сервера не стали — `reqEnc` выключен по умолчанию,
  включает его тот, кто знает сервер.

## Проверка

- `Crypto_devPRF.TestExporter12` (4 → 5 тестов): значения посчитаны независимо (hmac/hashlib Python) — SHA-256 без
  контекста, с пустым и с «abc», SHA-384, MD5 xor SHA-1; неверные длины. Порча `CryptoTLS.mutExp12NoCtxLen` (пустой
  контекст как отсутствующий) — красная. Красный на базе: функции не было.
- `tools/test-crypto-tls-web.sh`: наш сервер против `openssl s_client -tls1_2 -keymatexport` и наш клиент против
  `openssl s_server -tls1_2 -keymatexport` — значения совпадают (было FALSE → «none»); TLS 1.3 — как было.
- `Web_devH2Compress`: `TestRequestEncoding` (gzip, deflate, br, zstd — сервер распаковывает на потоке h2; короче `reqMin` —
  как есть), `TestRequestOwnEncoding`, `TestRequest415` (сервер отвечает 415 на Content-Encoding — второй запрос без
  сжатия, тело дошло). Ручные порчи «без повтора» и «без поля content-encoding» — красные.
- `Web_devCompress.TestClientRequest415` — то же для `WebClient` (на базе красный: 415 доходил до вызывающего).

## Не сделано

- Экспортёр сессии WebTransport по HTTP/2 — нет в черновике (см. выше).
- Внешней сверки сжатого тела запроса по h2 нет: python-сервер `test-web-brzstd.sh` — только HTTP/1.1; приём на нашем
  сервере h2 проверен в `Web_devH2Compress`, сами кодеки — внешне в ADR 0202.

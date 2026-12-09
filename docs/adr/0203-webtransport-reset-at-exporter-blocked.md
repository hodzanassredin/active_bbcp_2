# 0203. WebTransport: RESET_STREAM_AT, экспортёр TLS 1.3, капсулы *_BLOCKED (п.40)

Статус: принято (ветка `q40`, 09.12.2026; решения исполнителя без вопросов владельцу). Хвост ADR 0137 («Не сделано»),
пункт 40 очереди. Сделано самое нужное из пункта; остальное — в «Не сделано» с причиной.

## Решение

- **Экспортёр TLS 1.3 (RFC 8446, 7.5)** — `CryptoTLS.TLS13Exporter` (чистая функция) и `Connection.ExportKeyingMaterial`.
  `exporter_master_secret` («exp master», транскрипт до server Finished) выводится вместе с секретами приложения и живёт в
  блоке `Keys13` (32–48 байт на соединение TLS 1.3; ADR 0196 считал блок вне горячего пути — так и осталось). TLS 1.2
  (RFC 5705) не сделан: возвращается FALSE. `WebQuic.Conn.Export` — то же для QUIC.
- **Экспортёр сессии WebTransport** (draft-ietf-webtrans-http3, «Session-Level Exporter»): `WebTransport.Session.Export` —
  метод базы (по умолчанию FALSE), `WebH3Transport` даёт TLS-экспортёр с меткой `EXPORTER-WebTransport` и контекстом
  {номер сессии 8 байт, длина метки, метка, длина контекста, контекст}; буферы на стеке. HTTP/2 — FALSE (TLS-соединение
  WebServer до сессии не доходит).
- **RESET_STREAM_AT** (draft-ietf-quic-reliable-stream-reset) в `WebQuic`: `Config.resetAt` объявляет параметр
  `reset_stream_at` с номером 0x1D (как aioquic 1.9.3) и разрешает кадр 0x24; без объявления кадр — PROTOCOL_VIOLATION,
  надёжный размер больше конечного — FRAME_ENCODING_ERROR. Приём: данные до надёжного размера отдаются приложению
  (`Avail` ограничен), `Stream.Reset` — TRUE после них; повторный сброс не меняет код и только уменьшает размер.
  Отправка: `Conn.ResetStreamAt(id, code, rel)` — данные до `rel` шлются и повторяются и после сброса (кадр несёт неизменный
  конечный размер `max(отправлено, rel)`), поток закончен, когда подтверждены и кадр, и надёжная часть; повторный вызов
  только снижает `rel`, `ResetStream` после него — до 0. `Settled` ждёт надёжную часть. Новых выделений нет: поля потока.
- **WebTransport по HTTP/3 сбрасывает свои потоки RESET_STREAM_AT** с надёжным размером, равным заголовку потока (0x41/0x54
  и номер сессии; черновик 17, 4.4): вторая сторона узнаёт сессию сброшенного потока, даже если ни байта данных не ушло.
  `WebH3Transport.Config` и `WebQuicServer.StartExt` с расширением объявляют `reset_stream_at`. Без параметра у второй
  стороны — простой RESET_STREAM.
- **Капсулы *_BLOCKED по HTTP/2** (`WebTransportH2`, draft-ietf-webtrans-http2, 5.6): WT_DATA_BLOCKED, WT_STREAM_DATA_BLOCKED,
  WT_STREAMS_BLOCKED (bidi/uni) шлются, когда запись или открытие потока упёрлись в предел второй стороны, — по одной на
  значение предела (запоминается предел + 1 в поле сессии или потока). Приём по-прежнему игнорирует их.

## Проверка

- `Crypto_devTLS13.TestExporter`: `exporter_master_secret` по RFC 8448 и два значения экспортёра, посчитанные независимо
  (hmac/hashlib Python). Внешне — `tools/test-crypto-tls-web.sh`: наш сервер против `openssl s_client -keymatexport` и наш
  клиент против `openssl s_server -keymatexport` (набор AES-256/SHA-384) — значения совпадают.
- `Web_devQuic`: `TestResetStreamAt`, `…Loss` (потеря каждого седьмого пакета), `…NotNegotiated`, `…Lowered`; порчи
  `mutResetAtEarly`, `mutResetAtNoData` в `TestMutations`. При потере каждого третьего пакета обмен в памяти стоит на
  растущем PTO (так же долго, как `TestLossEvery3`, которому дан срок 1 200 000 мс) — сценарий взят с каждым седьмым.
- `Web_devH3Transport`: `TestResetBeforeData` (поток сброшен до отправки данных — сервер узнаёт поток и код; на простом
  RESET_STREAM красный), `TestResetBeforeDataMutation` (порча `mutResetAtNoData`), `TestSessionExporter`.
- `Web_devTransportH2.TestBlockedCapsules`; порча «без запоминания предела» и «без WT_DATA_BLOCKED» — красные.
- aioquic 1.9.3 (`tools/wt-check.py`, `reliable_stream_reset=True`): параметр сервера принят; сброс клиента с надёжным размером
  «заголовок + 20 000» из 30 000 — сервер отдаёт эхом ровно 20 000; сброс потока сервером до данных (`/wt/reset` в
  `Web_devWtServe`) — до StreamReset aioquic получает ровно заголовок с номером сессии, код 7 в пространстве HTTP/3.

## Не сделано

- Объединение сессий на соединение (pooling): предел `maxPerConn` уже есть, политика выбора соединения — у клиента, нашего
  клиента WebTransport вне тестов нет; низкая польза.
- Приоритеты потоков WebTransport: `WebQuic.SetPriority` есть (ADR 0183), черновик не задаёт сигнала на проводе — нечего
  сверять внешне; низкая польза.
- WebTransport-сервер по HTTP/2 для Chrome: Chrome не открывает WebTransport по h2 без своего пробного флага (ADR 0137),
  проверить нечем.
- Экспортёр TLS 1.2 (RFC 5705) и экспортёр сессии по HTTP/2 (нужен путь от `WebServer.Conn` к `CryptoTLS.Connection`).
- Коды ошибок h2 из черновика (TBD) — ждут номеров IANA.

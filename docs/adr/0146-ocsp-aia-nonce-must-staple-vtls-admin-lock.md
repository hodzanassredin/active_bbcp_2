# 0146. OCSP по AIA, nonce и must-staple; замок администратора VTls; разбор тикета без хранения

Статус: принято (решения исполнителя 08.12.2026; ветка `ocsp2`). Закрывает «Не сделано» ADR 0131 (запрос OCSP по AIA, nonce,
must-staple) и ADR 0134 (одновременные вызовы администратора), пункт 5 очереди в `docs/current-tasks.md`.

## Решения

1. **AIA и tls_feature в `CryptoX509`.** `Certificate.ocspUrl` — первый URI `id-ad-ocsp` из authorityInfoAccess (строка с 0X,
   NIL — нет); `Certificate.mustStaple` — tls_feature (RFC 7633) содержит status_request (5). Оба расширения теперь известны:
   критичные не делают сертификат непригодным.
2. **Запрос `MakeOcspRequest(leaf, issuer, nonce, nlen, out, len)`** — OCSPRequest с одним CertID на SHA-1 (как у openssl и в
   профиле RFC 5019) и, при nlen 1..32, расширением `id-pkix-ocsp-nonce`, значение — OCTET STRING с nonce (RFC 8954, как пишет
   openssl). Без выделений, буферы на стеке. Без nonce запрос байт в байт совпадает с `openssl ocsp -no_nonce -reqout`.
3. **Nonce ответа.** `ReadOcsp` разбирает `responseExtensions` (`Ocsp.nonce`); `CheckOcspNonce(o, nonce, nlen, strict)`: другой
   nonce — `ErrNonce` (13); ответ без nonce принимается, если не `strict` (ответчики с заранее подписанными ответами nonce не
   возвращают — RFC 5019, 4).
4. **Сервер сам берёт ответ: `CryptoOcspFetch`.** `Refresh(ctx, issuer, strict, ms, next, hasNext)`: лист — `Context.OwnChain()`
   (новый метод), издатель — параметр или следующий сертификат цепочки; запрос с nonce 16 байтов (Fortuna), POST HTTP/1.0 на URL
   из AIA (`Post`, только http — так работают ответчики OCSP, ответ подписан), проверка `CheckOcspNonce` + `CheckOcsp` (подпись,
   CertID, срок, good), затем `SetOcspResponse`. Неудача прежний ответ не трогает. `next` — nextUpdate: обновление по расписанию
   у вызывающего, своего таймера нет. Модуль в `Crypto` над `CryptoTLS` (слои: `Crypto` не импортирует `Web`), сеть — прямо
   `CommStreams` с ожиданием через `CryptoAosCommStreams.onWait`, предел времени `ms`. Выделяет память: запрос раз в часы, не
   горячий путь.
5. **Must-staple на клиенте TLS.** Клиент, просящий статус (`SetOcsp(1)`), отказывает сертификату с must-staple без
   OCSP-ответа (`bad_certificate`, `LastCertError` 300) — в TLS 1.3 (`CheckStaple`) и 1.2 (`StapleMissing`). Режим 0 по-прежнему
   не просит и не требует; режим 2 требует всегда. Порча `CryptoTLS.mutNoMustStaple` (12).
6. **Замок администратора `ActorVTls`.** У `Config` свой мьютекс (`ActorVOs.Mutex` полем записи, без выделения; нет нитей —
   без замка). Экспортируемые вызовы администратора (`AddIssuers`, `Rotate`, `RotatePem`, `Revoke`, `RevokeCrl`, `RevokeCrlFile`,
   `Rescan`, `RevokeFile`, `Signal`, `SetMaxDepth`) — обёртки над внутренними `Do*` под замком; внутренние зовут друг друга без
   замка (мьютекс не рекурсивный). Каналы замок не берут — читают списки, как в ADR 0134. Трап внутри вызова оставит замок
   взятым: следующий вызов администратора этого `Config` повиснет (вызовы администратора трапов не дают по построению).
   Порча `mutNoAdminLock` (14); тестовый крючок `testPause` (между поиском известного центра и вставкой в `AddIssuers`).
7. **Дефект разбора тикета без хранения (найден агентом QUIC, ADR 0145).** `r4` считал 32 бита выражением в INTEGER: при
   старшем бите — отрицательное число. Время выдачи тикета — `r4(hi) * 2^32 + r4(lo)`: при младшем слове ≥ 2^31 (половина
   каждых 49,7 суток часов) время уходило на 2^32 мс назад, тикет считался просроченным — возобновление по тикетам без
   хранения не работало. `r4` удалён, везде `U32` (по шагам в LONGINT); на `U32` переведены и прочие четыре места того же вида
   (возраст тикета, ageAdd, lifetime из NewSessionTicket — lifetime 0xffffffff раньше давал -1 и не обрезался до 7 дней).
   `max_early_data_size` уже читался `U32` (ADR 0145).

## Проверки

- Красные тесты: `Crypto_devTlsResume.TestStatelessHighIssued` красный на базе (часы с битом 31 младшего слова через
  `clockSkew`); `Actor_devVTls.TestProcAdminTwoThreads` — второй поток зовёт `AddIssuers` того же центра, пока первый внутри
  (`testPause`): с порчей 14 (поведение базы) центр удваивается — «expected 1, got 2»; `Crypto_devOcspAia` (9 тестов, API нового
  нет на базе): AIA и must-staple, запрос как у openssl, nonce, must-staple в TLS и порча 12, разбор URL и HTTP, `Refresh` без URL
  и без издателя.
- Внешняя сверка (`tools/test-tls-ocsp.sh`, openssl 3.5): наш сервер с листом, где AIA указывает на `openssl ocsp`, сам берёт
  ответ (nonce строго) — `s_client -status` видит `Cert Status: good` и `OCSP Nonce` ответчика; ответчик недоступен — отказ,
  рукопожатие идёт без ответа; наш клиент (режим 1) против `s_server` с листом must-staple: без `-status_file` — отказ, с ним —
  рукопожатие. Прежние 15 проверок скрипта зелёные.

## Не сделано

- Автообновление ответа сервера по таймеру (`Refresh` отдаёт `next`, расписание — у вызывающего); степлинг для центров цепочки
  (только лист); https-ответчики; GET-запрос (RFC 6960, A.1) — только POST.
- Подмена nonce ответчиком проверена только модульным тестом (`openssl ocsp` всегда возвращает верный nonce).
- Клиент TLS не запрашивает OCSP сам по AIA (решение о доверии — набор корней и степлинг).
- Детерминированный тест гонки поколения при сверке (ADR 0134) — по-прежнему нет.

## Источники

RFC 6960 (4.1.1, 4.4.1, A.1), RFC 8954, RFC 5019, RFC 7633, RFC 6066 (8), RFC 8446 (4.4.2.1, 4.6.1); ADR 0131, 0134, 0140, 0145.

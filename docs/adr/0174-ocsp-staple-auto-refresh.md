# 0174. Автообновление ответа OCSP сервера (степлинг) по таймеру `Services`

Статус: принято (решения исполнителя 08.12.2026; ветка `q29`). Закрывает «Не сделано» ADR 0146 («автообновление ответа
сервера по таймеру»), пункт 29 очереди в `docs/current-tasks.md`. Снятие таймера — по правилу ADR 0167.

## Решения

1. **Таймер — `Services.DoLater`, второго нет.** `CryptoOcspFetch.Stapler` — расширение `Services.Action`, как прочие
   таймеры `CryptoTLS` (`SessionCacheCleaner`, `SessionInvalidator`). Своего таймера у сервера TLS нет: `Crypto` не
   импортирует `Web`, а `WebServer` не ведёт контекст TLS по времени. Шаги идут там, где крутится цикл `Services`
   (главный цикл, `Services.actionHook.Step`).
2. **Интерфейс.** `New(ctx, issuer, strict, ms): Stapler` (не запущен, настройки по умолчанию), `s.Start` (первый запрос
   сразу в вызове — сервер выходит в работу уже со степлингом; итог — `lastRes`), `Start(...)` — то и другое,
   `s.Stop`, `s.Step` (один шаг; его зовёт `Do`, тесты — прямо). Настройки — поля: `share` (промилле оставшегося срока,
   500), `retryMin`/`retryMax` (с, 60/3600), `noNextSecs` (ответ без nextUpdate, 3600). Только чтение: `lastRes`,
   `refreshes`, `fails`, `expires`, `due`, `running`. `Refresh` не менялся: ручное расписание по `next` остаётся.
3. **Обновление заранее.** После удачи `refreshAt = now + (nextUpdate − now) × share / 1000` (по умолчанию — на середине
   срока, как советует RFC 5019, 6 — не ждать nextUpdate).
4. **Неудача.** Прежний ответ не трогается (`Refresh` его не снимает). Повтор через `retryMin`, дальше удвоение до
   `retryMax`; первая неудача серии берёт `retryMin` заново (смена настройки действует сразу).
5. **Просроченный не отдаётся.** Следующий шаг — `min(refreshAt, nextUpdate)`; в nextUpdate без нового ответа шаг снимает
   степлинг (`SetOcspResponse(…, 0)`) и сразу пробует снова. Клиенты с `SetOcsp(2)` тогда получают отказ рукопожатия,
   а не просроченный ответ. Снимается только ответ, поставленный этим `Stapler`.
6. **Часы.** Стена — переменная `CryptoOcspFetch.clock` (с от 1970-01-01, UTC, тот же источник, что `Dates.Now` у
   `CheckOcsp`); `Secs(dt)` переводит `DateTime`. Тесты подменяют `clock` и зовут `Step` — без реального ожидания.
   Очередь `Services` ставится в тиках `Services.Ticks() + (due − now) × resolution`.
7. **Снятие (ADR 0167).** `Stop` снимает действие (`Services.RemoveAction`) и выводит `Stapler` из списка модуля;
   `CLOSE` модуля останавливает все запущенные. Объект держит владелец сервера: при остановке сервера он зовёт `Stop`
   (`Crypto_devTLSWeb.Serve` — в конце). Поставленный ответ после `Stop` остаётся.
8. **Порчи** `CryptoOcspFetch.mutations`: `mutNoDrop` (1) — просроченный не снимается; `mutDropOnFail` (2) — неудача
   снимает прежний; `mutNoRemove` (3) — `Stop` не снимает действие; `mutNoEarly` (4) — обновление только в nextUpdate.
9. **Горячий путь** не тронут: шаг раз в минуты–часы, выделяет только `Fetch` (как раньше).

## Проверки

- `Crypto_devOcspAia` +5 тестов (красные на базе — API нет; подменные часы и ответчик): `TestAutoEarly` (шаг на середине
  срока, раньше — запроса нет, `share` 900), `TestAutoRetry` (недоступен — ответ остаётся, отступы 60/120/200, сброс после
  удачи), `TestAutoExpired` (nextUpdate — степлинга нет, клиент режима 2 отказывает; новый ответ возвращает степлинг),
  `TestAutoStop` (`Services.Actions(CryptoOcspFetch)` +1 после `Start`, обратно после `Stop`), `TestMutAuto`. Каждая порча
  делает красным свой тест: 1 → `TestAutoExpired`, 2 → `TestAutoRetry`/`TestAutoExpired`, 3 → `TestAutoStop`,
  4 → `TestAutoEarly`/`TestAutoRetry`.
- Внешняя сверка `tools/test-tls-ocsp.sh` (openssl 3.5, +5 проверок): `openssl ocsp -nmin 1`, `Serve` с
  `CRYPTO_TLS_OCSP_AUTO=500`; `s_client -status` — good сразу; на 36-й секунде другой thisUpdate (обновлено до nextUpdate);
  ответчик погашен — на 50-й прежний good; на 100-й (после nextUpdate) «no response sent»; журнал — 2 обновления,
  повторы после отказа, `Stop` в конце.

## Не сделано

- Степлинг центров цепочки, https-ответчики, GET (как в ADR 0146).
- Запрос блокирует цикл `Services` до `ms` (как `Refresh`); неблокирующий запрос — отдельная работа.
- `WebServer`/`WebQuicServer` сами `Stapler` не заводят: включает владелец контекста (одна строка); настройка в
  `WebServer` — по запросу.

## Источники

RFC 6960 (4.2.2.1 — thisUpdate/nextUpdate), RFC 5019 (6 — кэширование и обновление), RFC 6066 (8); ADR 0146, 0167, 0169.

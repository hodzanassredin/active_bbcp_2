# 0173. TLS-тесты в прогоне Windows (wine)

Статус: принято (решения исполнителя 08.12.2026; ветка `q12w`). Закрывает пункт 12 очереди «Не сделано» (`docs/current-tasks.md`):
тесты возобновления TLS (ADR 0128) и TLS-тесты Crypto не входили в `tools/tests-win.txt`, на Windows TLS не проверялся.

## Решения

1. **В `tools/tests-win.txt` (ядро active) добавлены** `Crypto_devTLS13` (7), `Crypto_devTlsPush` (8), `Crypto_devTlsResume` (32,
   PSK и 0-RTT), `Crypto_devOcsp` (15), `Crypto_devOcspAia` (13), `Crypto_devTlsMlDsa` (8), `Crypto_devTlsSlh` (5), `Web_devEarly` (5,
   425 на ранние данные) и `Actor_devVTls` (63, провод акторов на TLS). Модули Crypto собирает обход `@Win ... Crypto` (шаг 1
   `test-win64.sh`), в колонке зависимостей — только данные тестов (`Crypto_dev*Data`, `Crypto_devSlhCerts`) и для Web/Actor — цепочка
   с `WinOs` и `ActorVOs__Win`, как у соседних строк.
2. **Ограничений wine не найдено**: все девять модулей проходят под wine с тем же числом тестов, что на Linux; исключений нет.
3. **Наш дефект переносимости — `Actor_devVTls`**: тест читал порчи `VTLS_MUT`/`VNETTCP_MUT` через `LinLibc.getenv` и под Windows не
   собирался («symbol file of imported module not found», `Actor_dev/Mod/VTls.cp:17`). Теперь — `Os.hook.EnvInt`, как
   `Actor_devVPar`; ядро и TLS не менялись. Красный «тест» — сама сборка списка Windows до правки.

4. **`test-win64.sh --kernel std` падал на сборке `Crypto_devPRF`** (ещё до этой ветки): ядро бралось из `tools/tests.txt`, где у
   Crypto-тестов колонка пуста (оба ядра на Linux), а Crypto в std-обходе `@Win` не собирается. Теперь «active» в колонке 5
   `tests-win.txt` сильнее `tests.txt`.

## Не сделано

- QUIC и HTTP/3/3 (`Web_devQuic*`, `Web_devH3*`) в список Windows не включались — вне пункта 12.
- Порча `VTLS_MUT=5` (`mutNoExpiry`) на Linux не ловится `Actor_devVTls` (проверено 08.12.2026, `TestProcExpired*` зелёные). Чтение
  порч не виновато: `VTLS_MUT=2/3/6/11` через `Os.hook.EnvInt` краснят тест. Вероятно, просроченный сертификат отвергается раньше
  рукопожатия своей проверкой срока (ADR 0118), и `AllowOutdated` уже не на пути. Нужен отдельный пункт.

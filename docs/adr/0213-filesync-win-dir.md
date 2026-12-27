# ADR 0213: сброс каталога на Windows в `CryptoFileSync` и тест сброса под wine

Статус: принято (решения исполнителя 10.12.2026; ветка `wsync`). Хвосты раздела «Не сделано» ADR 0211: сброс каталога
на Windows (`FILE_FLAG_BACKUP_SEMANTICS`) и тест сброса в `tools/tests-win.txt`.

## Решение

- `CryptoFileSync.Hook.Dir` и фасад `CryptoFileSync.Dir` возвращают `BOOLEAN` и причину отказа `OUT err` (errno на Linux,
  `GetLastError` на Windows, `-1` — путь не построен или делегата нет). Раньше `Dir` ничего не возвращал.
- `CryptoFileSync__Win.Dir`: путь каталога из `WinFiles.Locator.path` в буфер на стеке, `CreateFileW(GENERIC_WRITE,
  OPEN_EXISTING, общий доступ, FILE_FLAG_BACKUP_SEMANTICS)` (без флага каталог не открывается), `FlushFileBuffers`,
  `CloseHandle`. Построение пути и открытие-сброс вынесены в `Path`/`Flush`, общие с `File`. Без выделений.
- `CryptoFileSync__Lin.Dir`: прежние `open`/`fsync`/`close`, теперь с результатом и errno (`__errno_location`).
- `CryptoSigState.FileStore.Save`: сброс каталога после `Rename` не удался — `Save` FALSE, причина в `dirErr`
  (имя уже новое, но запись каталога не стойкая — счётчик листьев не считается сохранённым, подписи нет). Счётчик
  `dirSyncs`, порча `mutNoDirSync`.
- `GENERIC_WRITE`, а не `FILE_WRITE_ATTRIBUTES`: `FlushFileBuffers` требует права записи на дескрипторе
  (документация Win32), а `GENERIC_WRITE` включает `FILE_WRITE_ATTRIBUTES`; одна функция `Flush` для файла и каталога.

## Тест

- Новый модуль `Crypto_devFileSync` (`TestSaveSyncs`, `TestDirSync`): два `Save` — `syncs` и `dirSyncs` +2,
  `sync := FALSE` — без сброса; сброс существующего каталога — TRUE, `err = 0`; несуществующего — FALSE, `err # 0`.
  Отдельно от `Crypto_devLMS`: под wine нужен только сброс, без долгих подписей LMS (в `tests.txt` 600 с на Linux).
  Каталог `UnitTmp` `Files` создаёт лениво — тест сначала пишет файл.
- `Crypto_devLMS.TestFileSync` проверяет и `dirSyncs`.
- Порча `mutNoDirSync` (по умолчанию включена) — `TestSaveSyncs` красный («каталог сброшен один раз»).
- Модуль добавлен в `tools/tests.txt` (оба ядра), `tools/test32.sh` и `tools/tests-win.txt` (win64).

## Рассмотренные варианты

- **Весь `Crypto_devLMS` в `tests-win.txt`.** Отвергнут: долгие подписи (H10, SP 800-208) под wine без пользы для
  сброса; сброс — свойство `CryptoFileSync`, его и проверяем.
- **Отказ сброса каталога не валит `Save`.** Отвергнут: после сбоя питания под основным именем мог остаться старый
  счётчик — повтор листа.

## Следствия

- `tools/accept.sh` (10.12.2026): все 10 шагов код 0; win64 под wine (ядро active) — 92 из 92, `Crypto_devFileSync`
  passed 2 (сброс каталога через `FILE_FLAG_BACKUP_SEMANTICS` под wine проходит); test32 обоих ядер и Linux — PASS.
- Под wine `FlushFileBuffers` каталога сводится к сбросу на хосте; на настоящей Windows не проверено (нет машины).
- Windows i386: `Crypto` в std-обходе `@Win` не собирается (ADR 0173) — тест там не гоняется.
- Попутно: `docs/traffic.md` — `Gl3dShader` в первой строке `go64` перед `Gl3dWin` (City0 импортирует его, ADR 0195).

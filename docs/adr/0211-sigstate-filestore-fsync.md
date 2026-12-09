# 0211. Сброс на диск в `CryptoSigState.FileStore` (fdatasync / FlushFileBuffers)

Статус: принято (решения исполнителя 10.12.2026; ветка `q57`). Пункт 57 очереди «Не сделано»: «fsync в `FileStore` (в этой
среде непереносим)», строка «Не сделано» раздела ADR 0102.

## Почему было «непереносим»

Речь о `CryptoSigState.FileStore` (счётчик листьев LMS/XMSS, ADR 0102), а не о `ActorVJournal.FileStore`: у журнала
`ActorVGrain` сброс уже есть — `FileLog.Append` зовёт `Os.hook.FSyncData` на каждую пачку, `FileStore.Sync`/`Compact` —
`FSync` (ADR 0048, 0085). Привязки libc ни при чём: `fsync`/`fdatasync` есть в `LinLibc` обеих разрядностей (Б8,
патч 0016), `FlushFileBuffers` — в `WinApi` и `WinOs`. Причина — слой:

- `CryptoSigState` пишет через `Files` BlackBox — абстракцию без дескриптора ОС и без «сбросить на диск»;
- `Os` с `FSync` есть только у ядра active (`System/ModActive`), а `Crypto` собирается и на std, и под Windows.

## Решение

- Фасад `CryptoFileSync` (Crypto/Mod/FileSync.cp) по образцу `CryptoOsRandom`: делегат подгружается по
  `Dialog.platform` и ставит себя `Set`. `File(loc, name)` — сбросить данные файла, `Dir(loc)` — записи каталога.
  Полный путь делегат берёт у `Locator` платформы (`LinFiles.Locator.path`, `WinFiles.Locator.path`), в буфер на стеке.
- `CryptoFileSync__Lin` (amd64 и i386): `open(O_RDONLY)`, `fdatasync`, `close`; каталог — `open`, `fsync`, `close`.
- `CryptoFileSync__Win`: `CreateFileW(GENERIC_WRITE, OPEN_EXISTING, общий доступ)`, `FlushFileBuffers`, `CloseHandle`;
  каталог не сбрасывается (на Windows не открывается как файл).
- `FileStore.Save`: запись во временный файл → `Register` → `Close` → **сброс временного файла** → `Rename` → сброс
  каталога. Сброс не удался — временный файл удаляется, `Save` возвращает FALSE (подписи нет: лист не выдаётся без
  стойкого счётчика). `CryptoSigState.sync := FALSE` выключает сброс (испытания, замеры); `syncs-` — счётчик сбросов;
  порча `mutNoSync`. Без делегата (`hook = NIL`, неизвестная платформа) — запись без сброса, как раньше.
- Попутно исправлен дефект `TempName`: строка временного имени не завершалась `0X`, за именем шёл мусор стека
  (в тесте — имя длиннее предела, `ENAMETOOLONG`, `Rename` не находил файл). Прежние тесты его не ловили: мусор там
  был одинаковым в `Delete`, `Register` и `Rename` одного вызова.
- Ядро и `Os` не тронуты; выделений в куче у сброса нет (`Save` как и раньше создаёт объект `Files.File`).

## Проверка

- `Crypto_devLMS.TestFileSync`: два `Save` — `syncs` +2; `sync := FALSE` — без сброса; сброс несуществующего файла —
  отказ; сброс основного файла после `Save` — успех (ловит и дефект `TempName`). Порчи: `mutNoSync` — красный;
  обнуление `syncs` после сброса — красный.
- Замер `Crypto_devLMS.BenchSave('<каталог>')`, 200 записей по 48 байт, ext4 на NVMe (Kingston SNV2S1000G), ×3:
  со сбросом 2040 / 2055 / 2175 мкс на запись, без сброса 85–105 мкс. Цена сброса (fdatasync файла + fsync каталога)
  ≈ 2 мс на запись счётчика.
- HDD (WD20EZAZ, `/dev/sda1`, NTFS) в этой среде не смонтирован, монтирование без пароля запрещено — не замерено.

## Рассмотренные варианты

- **Перенести `CryptoSigState` на `Os`.** Отвергнут: `Os` только у active, LMS/XMSS собираются и на std.
- **Добавить «Sync» в `Files.File`.** Отвергнут: правка общей платформы BlackBox (`System/Mod/Files.cp` и всех
  реализаций) ради одного модуля.
- **`fsync` основного файла после `Rename`.** Отвергнут: окно между `Rename` и сбросом оставляет под основным именем
  несброшенные данные; сброс до `Rename` — стандартный порядок (данные, затем имя).

## Следствия

- Подпись LMS/XMSS с файлом состояния стоит на ~2 мс дороже (NVMe); для замеров — `sync := FALSE`.
- Не сделано: замер на HDD; сброс каталога на Windows (`FILE_FLAG_BACKUP_SEMANTICS`); Windows i386 (`Crypto` в std-обходе
  `@Win` не собирается, ADR 0173).

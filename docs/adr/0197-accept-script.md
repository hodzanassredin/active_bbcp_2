# 0197. Приёмка одной командой: `tools/accept.sh` с Windows i386

Статус: принято. Дата: 09.12.2026. Ветка `q56` от `main-obx`. Пункт 56 очереди «Не сделано» (хвосты ADR 0153 и раздела 26.11 «Help → Examples»).

## Контекст

Правило приёмки (build64 + test, build32 + test32 обоих ядер, `test-win64 --kernel active --rebuild`) жило только текстом в
заданиях; `tools/test-win32.sh` (ADR 0153) в него не входил, и мир Windows i386 мог сломаться незаметно. Два других хвоста
пункта уже закрыты кодом до этой ветки: `tools/gui-world.sh` разбирает разметку .md (заголовки, жирный, курсив, код, списки,
таблицы) и делает ссылки `StdLinks` (`Dev_devOdc.Check` требует непустые ссылки в `Sys-Map.odc`), а `tools/build64.sh`
зовёт его сам при собранном `Obx` (ключ `--no-help` — без него).

## Решение

- `tools/accept.sh` — шаги приёмки по очереди, каждый под `tools/iso.sh` (свой `/tmp`): build64/test и build32/test32 ядер std и
  active, `test-win64.sh --kernel active --rebuild`, `test-win32.sh` (только std — для i386 Windows другого ядра нет). Шаги идут
  до конца и при провале; итог — таблица «код шаг последняя строка журнала», код 1 при любом провале. Журналы —
  `.work/logs/accept/NN-шаг.log` или `ACCEPT_LOGS`. `--list` печатает шаги.
- `tools/check-accept.sh` охраняет список: каждый обязательный шаг есть, сборка раньше прогона того же ядра. Красный без
  `accept.sh`; порчи: убрать шаг win32, заменить ядро шага test — обе ловятся.
- Первый прогон `accept.sh` поймал поломку: `test-win32` красный с ADR 0194 — `System_devHooks.TestProcDevLibrarianUnload`
  зовёт `DevLibrarian.EnableDevLib`, а мир i386 Windows `DevLibrarian` не собирал. `tools/test-win32.sh` теперь компилирует
  `DevLibrarian`; 5 из 5.
- Строки в `AGENTS.md` и `docs/building.md`.

## Не сделано

- Шаги последовательны (~час и больше); параллельный запуск std/active не сделан: оба пишут в общий префикс wine и `build/`.
- Проверка на настоящей Windows — как в ADR 0153 (ждёт среды).

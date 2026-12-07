# 0123. Пополнение ветки `fixes` для автора снимка (07.12.2026)

Статус: принято (решения исполнителя). Продолжает [0002](0002-fork-base-publication.md) и [0016](0016-snapshot-findings-left-to-author.md).

## Решение

В ветку `fixes` (поверх `ed84f9af`, по коммиту на правку, без расширений) добавлены:

- **А13** — `CLOSE` у `StdDebug`, `StdFilesBrowser`, `StdMenus`, `StdDocuments` снимает хук (опись ADR 0119, часть 1). Пример `DemoFixHooks`: красный на ветке до правки (`StdDebug`, `StdFilesBrowser`).
- **Б11** — `Kernel.PinMod` и закрепление модулей с обязательным хуком (ADR 0119, часть 2), оба ядра, 62 модуля. Как улучшение, а не ошибка: меняет поведение `UnloadMod`.
- **А6 для Windows** — `CommTCP__Win.WriteBytes` закрывает сокет на ошибке `send`; чтение кода, компилируется в мир Windows x64.
- А11, А12, Б10 уже были в ветке без патчей и записи в сводке: теперь патчи 0025–0033, строки в `docs/upstream/README.md`, письмо.

Патчи 0024–0039; серия 0001–0039 накладывается на чистый снимок и даёт дерево ветки.

## Не взято (класс В и прочее)

Горячая замена (ADR 0110, 0112, 0113, 0115, 0116, 0117): надгробия, `ModLive`, `TypeLive`, `AddUnloadGuard`, `StdLoader.ThisModAs`, веб — зависят от акторов и `Web`. Нити ОС и TLAB (ADR 0065) — расширение, из него взята только проверка потока (Б10). GTK4 HiDPI (`32caeb9a`) — нужны sway и Xephyr, на снимке не проверено. Выбор файлов `@sel` по суффиксу (`f670daa6`) — в снимке не проявляется.

## Проверка

На ветке: `tools/fix-examples.sh` amd64 и `--world32` — `ok=11`, `tools/fix-examples-win.sh` под wine — `all ok`, `check_mod64_layout.py`, `check_linux64.py`, `check_elf64.py` проходят; мир Windows x64 собран и слинкован. Не проверено: самосборка после изменений, `Win/Mod` (i386), `StdMenus` и `StdDocuments` в консоли, `CommTCP__Win` и `WinConsole` на Windows.

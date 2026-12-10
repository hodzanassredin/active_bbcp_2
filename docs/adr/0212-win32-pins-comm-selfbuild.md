# 0212. Windows i386 под wine: закреплённые Win*, CommTCP__Win, самосборка

Статус: принято (решения исполнителя 10.12.2026; ветка `q6`). Закрывает пункты 6 и 55 очереди «Не сделано»
(`docs/current-tasks.md`) в той части, что проверяется под wine (WoW64, префикс `.work/wine64`, wine 9.0).

## Контекст

ADR 0119 добавил `Kernel.PinMod(имя, причина)` в тела модулей `Win*`, но i386-вариант (`Win/Mod`) тогда не собирался
вовсе. ADR 0153 собрал консольный мир i386 (`tools/test-win32.sh`, 5 тестов), но из закреплённых модулей в нём были только
`WinFiles`, `WinConsole`, `WinDates`, `WinIntDialog`. `CommTCP__Win` на i386 и сборка компилятором i386 под Windows не
проверялись.

## Решения

1. **Закреплённые `Win*` i386 собираются**: `WinFiles64`, `WinGui`, `WinFonts`, `WinShowHook`, `WinPrinters`, `WinDialog`,
   `WinCFrames` (и их импорты `WinDlg`, `WinCtl`, `WinGdip`, `WinPorts`, `StdMenus`) компилируются строкой `Kernel.PinMod`
   без правок — дефекта компиляции нет, не хватало только сборки. `tools/test-win32.sh` собирает их всегда.
   `WinMechanisms`, `WinPictures` импортируют псевдомодуль `COM`, `WinWindows`, `WinBackends`, `WinInit` — через
   `WinMechanisms`; их собирает только `DevComCompiler`, которого в дереве нет (загрузочный компилятор не трогаем). Строки
   `PinMod` в них того же вида, что в собранных (`Kernel` в импорте) — проверено чтением, не компиляцией.
2. **Тест `System_devWinPins`** (только мир Windows i386, в `tools/tests.txt` не входит): каждый из 11 собираемых
   закреплённых `Win*` загружается, `Kernel.PinReason` — да, `UnloadMod` не выгружает. На базе красный (модулей нет в мире:
   «WinCFrames: загружен»); порча — снять `PinMod` из `WinFonts` — тест падает (выгрузка `WinFonts` ведёт к трапу:
   ровно та беда, от которой закрепление). Добавлен и `System_devPins` (3 теста, проходит).
3. **`CommTCP__Win` на i386**: `Comm_devFixes` (А6) в списке i386 с зависимостями `WinNet CommStreams CommTCP CommTCP__Win`.
   Красный сначала: без `CommTCP__Win` в мире `CommTCP` не находит хук (трап) — вариант грузится по имени
   (`Kernel.LoadMod("CommTCP__Win")`), обход его не берёт. Порча (не закрывать сокет на ошибке `send`) — тест красный
   («stream closed only at the write limit»).
4. **Самосборка под wine**: компилятор i386 (`DevCompiler`, `DevCP*486`) собирается в мир; после тестов копия мира
   (`build/BB32WIN-self`, исходники — ссылками на `*/Mod`) компилирует под wine тот же список модулей, что `dev0Linux`
   (`build/BB32WIN/self.cmds`, 144 модуля: System, Std, Text, Fig, Form, Unit, Win*, Cons*, Dev-компилятор, тесты), и каждый
   записанный `.ocf`/`.osf` сверяется с собранным на Linux побайтно. Метка времени компиляции — постоянная
   (`BB_COMPILE_TIME`, `DevCPE.CompileTime`) в обеих сборках; мир без файла `compile-time` пересобирается целиком. Порча
   (байт в `Win/Code/Gui.ocf` мира) — «BAD selfbuild».
5. `WinConsole` под wine: кириллица в консоли (`Unit_devCyr.TestFailRu`) уже проверялась (ADR 0153); закрепление
   `WinConsole` — в `System_devWinPins`.

Итог `test-win32`: 8 тестовых модулей (было 5) и самосборка.

## Не сделано — требует настоящей Windows или того, чего нет

- GUI i386 (`WinMechanisms`, `WinPictures`, `WinWindows`, `WinBackends`, `WinInit`): нужен COM-компилятор, не Windows;
  без него и GUI-мир i386 не собрать, и `PinMod` в этих пяти не скомпилировать.
- Поведение на настоящей Windows i386 (не WoW64 wine): консоль `conhost` (кодовая страница, `WriteConsoleW`), сокеты
  Winsock настоящего стека (RST, `WSAECONNRESET` на закрытом пире — wine транслирует в сокеты Linux), блокировка открытых
  файлов при самосборке (Windows не даёт перезаписать загруженный файл, wine даёт). Проверить — запуском того же
  `build/BB32WIN/blackbox-console.exe` и `self.cmds` на Windows.
- Ядро active на i386 (Tasks, Async) — вариантов нет (ADR 0153).

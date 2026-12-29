# Исправления и улучшения поверх снимка DIA261123

Ветка `fixes` идёт от снимка `f03eaab7` и содержит только правки исходного кода снимка: девятнадцать
исправлений ошибок (класс А), одиннадцать улучшений, не зависящих от расширений (класс Б), и пятнадцать
модулей-примеров `DemoFix*`. Расширений (задачи, свои стеки, акторы и прочее) здесь нет.

Каждая правка — отдельный коммит; в сообщении коммита записаны дефект, его проявление и суть
правки. Порядок — по важности внутри класса.

## 1. Сводная таблица

### Класс А — исправления ошибок

| № | Коммит | Файлы | Симптом | Как воспроизвести | Проверено |
|---|---|---|---|---|---|
| А1 | `c8c819df` | `Dev/Mod/CPCamd64.cp` | amd64: единственный локальный указатель при входе в процедуру не равен NIL (старшие 32 бита — мусор со стека) | `DemoFixPtrInit.Do` | прогоном: на снимке `FAILED`, на ветке `ok` |
| А2 | `9f84a04f` | `Dev/Mod/CPCamd64.cp`, `Dev/Mod/CPVamd64.cp` | amd64: у параметра `ARRAY OF ARRAY OF T` `LEN(a)` равен 0, индексация даёт трап 135, параметры после массива читаются со сдвигом | `DemoFixOpenArr.Do` | прогоном: на снимке `LEN(a) = 0`, `tail = 3` и трап; на ветке `3`, `77`, `24` |
| А3 | `15e7ee75` | `System/Mod64/Kernel.cp`, `System/Mod/Kernel.cp` | консоль: трап внутри `Kernel.Try` завершает процесс с кодом 1 | `DemoFixTryTrap.Do` | прогоном, amd64 и i386: на снимке процесс завершается, на ветке печатает `after Try: process is alive` |
| А4 | `65e00e8e` | `System/Mod64/Kernel.cp` | amd64: отчёт о трапе обрывается на первом кадре с `FP ≡ 4 (mod 8)` | `DemoFixOpenArr.Do`, скомпилированный `dev0Linux` (трап 135): длина цепочки в отчёте | прогоном: на снимке 2 строки цепочки, на ветке 19 |
| А5 | `1251df42` | `Lin/Mod64/Files.cp`, `Lin/Mod/Files.cp` | процесс молча берёт чужой временный файл `/tmp/odcNNNNN`: пишет в него и удаляет; два компилятора портят друг другу текст («MODULE expected») | `DemoFixTempFile.Do` при занятых именах `odc00000..odc99999` (см. 2.3) | прогоном, amd64 и i386: на снимке остаётся 99999 чужих файлов из 100000, на ветке 100000 |
| А6 | `0851061d`, `7647657d` | `Comm/Mod/TCP__Lin.cp`, `TCP__Fbsd.cp`, `TCP__Nbsd.cp`, `TCP__Obsd.cp` | запись в соединение, закрытое другой стороной: `written = 0`, `IsConnected` = TRUE, цикл записи не кончается | `DemoFixTcpWrite.Do` | Linux прогоном, amd64 и i386: на снимке «still connected after 200 writes», на ветке закрыт на 2-й записи; BSD — только компиляция i386; `CommTCP__Win` (`7647657d`) — чтение кода, компиляция в мир Windows x64 |
| А7 | `51e6b0c5` | `Comm/Mod/TCP__Lin.cp`, `Lin/Mod64/Libc.cp`, `Lin/Mod/Libc.cp` | сокет с номером от 1024: трап 135 в `FD_SET` из `Accept` и `IsConnected` | `DemoFixTcpManyFds.Do` (нужен `ulimit -n` больше 1200) | прогоном, amd64 и i386: на снимке трап, на ветке `ok` |
| А8 | `324dbc5f` | `Win/Mod64/Console.cp` | Windows x64: кириллица в выводе консоли заменяется знаками вопроса, вывод в канал идёт в OEM-кодировке | вывести строку с кириллицей из `blackbox-console.exe` в канал или файл | чтением кода; мир `@Win` компилируется и линкуется; под Windows и wine в этой ветке не запускалось |
| А9 | `bdbca16f` | `Dev/Mod/CPLamd64.cp` | amd64: 4-байтное значение из памяти, переданное по значению, читается командой `push m64` — 4 байта за ним; у поля в конце отображённой памяти трап 203 | `DemoFixPushInt.Do` | прогоном: на ветке до правки трап 203, после — `ok`; i386 — `ok` и до правки |
| А10 | `71bf4b6c` | `Dev/Mod/CPCamd64.cp` | amd64: вызов процедурной переменной `[ccall]` из элемента массива (`hs[k](...)`, `olds[k].sa_sigaction(...)`) идёт по мусорному адресу: регистр адреса затёрт аргументами | `DemoFixCCallVar.Do` | прогоном: на ветке до правки трап 203 `[ad = 00000004]`, после — четыре `ok`; i386 не затронут |
| А11 | `892f4265` | `Dev/Mod/CPCamd64.cp` | amd64: аргумент `SHORTREAL` процедуры `[ccall]` не попадает в xmm-регистр (`glTranslatef`, `glRotatef` не меняют матрицу, `glScalef(2,3,4)` даёт нулевую, `sqrtf`, `fmaf`, `ldexpf` — мусор); девятый и следующие вещественные аргументы идут в целые регистры, а не на стек; в вариадическую функцию (`snprintf`) `double` не доходит (AL = 0) | `DemoFixCFloat.Do` | прогоном на libm/libc: до правки на amd64 `FAILED` во всех строках с `SHORTREAL` и `snprintf`, после — 13 `ok`; откат правки снова красный; i386 — `ok` и до правки |
| А12 | `62801ac4` | `Dev/Mod/CPCamd64.cp` | Windows x64: вызов процедуры `[ms64]` (DLL или процедурная переменная) с `SHORTREAL`/`REAL` аргументом или результатом не компилируется — ошибка 200 в `Ms64PreCall` | `DemoFixCFloatWin` под wine 9.0: до правки ошибка компиляции 200, после — 18 строк `ok` (`tools/fix-examples-win.sh`); порча (без дубля в целый регистр; не тот xmm) — красная под wine, откат — зелёная |
| А13 | `8f0636b3` | `Std/Mod/Debug.cp`, `Std/Mod/FilesBrowser.cp`, `Std/Mod/Menus.cp`, `Std/Mod/MenuTool.cp`, `Std/Mod/Documents.cp` | выгрузка `StdDebug`, `StdFilesBrowser`, `StdMenus`, `StdDocuments` оставляет в чужих модулях хук, указывающий в освобождённый код (`Kernel.InstallTrapViewer`, `Dialog.SetStdGetHook`, каталог `StdMenuTool`, повторяющееся действие `Services`, `Documents.SetDir`); следующий трап или вызов хука исполняет освобождённую память | `DemoFixHooks.Do` | прогоном, amd64 и i386: до правки `FAILED: dangling hook` у `StdDebug` и `StdFilesBrowser`, после — `ok`; `StdMenus` и `StdDocuments` в консоли не грузятся или не ставят хук — только чтение кода |
| А14 | `cf0d5b32` | `System/Mod64/Kernel.cp` | amd64: `NEW`, для которого свежий блок кучи (новый кластер или рост закоммиченной части) больше запроса ровно на 16 байт, даёт трап 22 в `Kernel.NewBlock` («sliver»): `GetOldFreeBlock` такие блоки обходит, а блок из `MakeFreeMulticluster`/`MakeFreeMonocluster` не проверялся; в свежем процессе — `NEW(p, 262050)` | `DemoFixHeapSliver.Do` | прогоном (`tools/fix-examples.sh`): до правки трап 22 в `Kernel.NewBlock` ← `Kernel.NewArr`, после — `8 arrays of 262050: ok` |
| А15 | `90a024b0` | `Lin/Mod64/Files.cp`, `Lin/Mod64/Files64.cp`, `Lin/Mod/Files.cp`, `Lin/Mod/Files64.cp`, `Fbsd/Mod/Files.cp`, `Nbsd/Mod/Files.cp`, `Nbsd/Mod/Files64.cp`, `Obsd/Mod/Files.cp`, `Obsd/Mod/Files64.cp`, `Win/Mod/Files.cp`, `Win/Mod/Files64.cp`, `*/Mod*/PackedFiles.cp` (Lin, Fbsd, Nbsd, Obsd, Win, Win64) | `Reader.ReadBytes`/`Writer.WriteBytes` с `beg + len`, переносящимся через `MAX(INTEGER)` (`ReadBytes(x, 1, MAX(INTEGER))`): предусловие `ASSERT(beg + len <= LEN(x), 23)` проходит, `SYSTEM.MOVE` пишет данные файла за конец `x` — стек или куча разрушены | `DemoFixFilesBytes.Do` | прогоном, amd64 и i386: до правки «trap none, guard overwritten», после — трап 23, сторож цел; BSD и Windows (i386) — по аналогии, не компилировались |
| А16 | `a98ba2ac` | `Comm/Mod/TCP__Lin.cp`, `TCP__Fbsd.cp`, `TCP__Nbsd.cp`, `TCP__Obsd.cp`, `TCP__Win.cp` | `Stream.ReadBytes`/`WriteBytes` с `beg + len`, переносящимся через `MAX(INTEGER)`: `ASSERT(LEN(x) >= beg + len, 22)` проходит, `recv` кладёт пришедшие байты за конец `x` | `DemoFixTcpBytes.Do` | прогоном, amd64 и i386: до правки «trap none, read = 64, guard overwritten», после — трап 22, сторож цел; BSD и Windows — по аналогии, не компилировались |
| А17 | `0d1ce2c5` | `Comm/Mod/V24__Lin.cp`, `V24__Fbsd.cp`, `V24__Nbsd.cp`, `V24__Obsd.cp`, `V24__Win.cp` | `SendBytes`/`ReceiveBytes`: `beg < 0` не проверяется, `beg + len` переносится — `write`/`read` по `ADR(x) + beg` вне массива | `DemoFixV24Bytes.Do` (`/dev/ptmx`) | прогоном, amd64 и i386: до правки «trap none» у `SendBytes(x, -16, 16)` и `SendBytes(x, MAX(INTEGER), 1)`, после — трап 22; BSD и Windows — по аналогии, не компилировались |
| А18 | `a8980c7f` | `Lin/Mod/Gui.cp`, `Fbsd/Mod/Gui.cp`, `Nbsd/Mod/Gui.cp`, `Obsd/Mod/Gui.cp`, `Kernel.cp` (System, Lin, Fbsd, Nbsd, Obsd, Win), `Files.cp`/`Files64.cp` платформ | перевод `MIN(LONGINT)` в строку (`IntToString`, `Kernel.LInt`, `ErrLog.Int`): `x := -x` оставляет число отрицательным, цикл `x DIV 10` не доходит до 0 — трап 135 вместо `-9223372036854775808` | — (процедуры закрытые) | копией процедуры из `Lin/Mod64/Files.cp` в консоли amd64: до правки трап 135 в `IntToString`, после — `-9223372036854775808` и верные `MIN+1`, `-10`, `-17`, `0`, `MAX`; мир amd64 и i386 собирается |
| А19 | `87129cc6` | `Sql/Mod/DB.cp` | `LongToString` (значение `Dialog.Currency` в тексте запроса, `AddItem`) с `MIN(LONGINT)`: `x := -x` оставляет число отрицательным, цикл `x DIV 10` пишет за конец `d: ARRAY 24` — трап 135 вместо `-922337203685477.5808` | `DemoFixSqlLong.Do` (копия закрытой процедуры) | прогоном в консоли amd64: со старым телом трап 135 в `LongToString`, с новым — `ok` для `MIN`, `MIN+1`, `-10`, `-17`, `0`, `MAX` при scale 0 и 4; `SqlDB` компилируется |
| А20 | `99b4bd68` | `Check/Mod/Log.cp` | `CheckLog.Int` (закрытая `IntToString`) с `MIN(LONGINT)`: `x := -x` оставляет число отрицательным, цикл `x DIV 10` пишет за конец `b: Buffer` — трап 135 вместо ` -9223372036854775808` | `DemoFixCheckLogInt.Do` (копия закрытой процедуры) | прогоном в консоли amd64: со старым телом трап 135 в `IntToString`, с новым — `ok` для `MIN`, `MIN+1`, `-10`, `7`, `MAX`; `CheckLog` компилируется |
| А21 | `3a78ecbe` | `Std/Mod/Windows.cp`, `System/Mod/Windows.cp` | `StdSequencer.Undo` уменьшает `modLevel` только пока он > 0, а стек отмены переживает сохранение (`clearSeqOnSave = FALSE`): ввести символ, сохранить, Undo — окно чистое, хотя документ отличается от файла, и закрывается без вопроса (правка потеряна); Redo возвращает документ к файлу, но помечает его грязным. Правка: `modLevel` уходит ниже 0, `Dirty` = `modLevel # 0`; сброс стека Redo при `modLevel < 0` (новая операция, сценарий, `notUndoable`) делает точку сохранения недостижимой — окно остаётся грязным; пустой сценарий снимает только своё приращение; `SetDirty(TRUE)` не обнуляет отрицательный уровень | `DemoFixSeqUndoSave.Do` (оба секвенсора, `Windows` и `StdWindows`) | прогоном, amd64 (`tools/fix-examples.sh`) и i386: до правки 18 `FAILED` (по 9 в каждом модуле), после — `all ok`; найдено верификатором (oberon-solver, `BbfwSeq.UndoPastSave`/`RedoToSave`) |
| А22 | `5ec40c05` | `Text/Mod/Models.cp`, `System/Mod/Views.cp` | имя шрифта с символами выше 0FFX (широкое `lfFaceName` Windows, кириллическое имя) портится при записи: `TextModels.Attributes.Externalize` и `Views.WriteFont` пишут typeface через `WriteXString` — только младший байт. Правка как в `StdLinks.Target`: Latin-1 имя пишется прежним форматом (версия 0, байт в байт), широкое — версией 1 через `WriteString`; `Internalize`/`ReadFont` читают обе версии (старая система не прочтёт только файлы с широким именем) | `DemoFixWideFont.Do` (свой `Fonts.Directory`: консольный возвращает один шрифт) | прогоном, amd64 и i386: до правки `FAILED` у `'Шрифт'` в `ReadFont` и в `Attributes`, после — `all ok`, у Latin-1 имён формат записи совпадает со старым побайтно; найдено верификатором (oberon-solver, `tests/bbfw/store`) |
| А23 | `f632b53d` | `Lin/Mod/Kernel.cp`, `Lin/Mod64/Kernel.cp`, `Fbsd/Mod/Kernel.cp`, `Nbsd/Mod/Kernel.cp`, `Obsd/Mod/Kernel.cp` | заголовок отчёта о трапе не называет сигнал: глобальная `sig`, которую читает `PrintHeaderInfo`, нигде не присваивается — параметр `HandleTrap (sig: INTEGER; ...)` её заслоняет. Правка: параметр переименован в `signo`, `sig := signo` там же, где `SigToErr` ставит `err` (трап главной нити; `WorkerTrapped` и проба `IsReadable` глобальную не трогают); строка `PrintHeaderInfo` завершается `Ln`. `tools/fix-examples.sh` считает трапом строку `TRAP REPORT`, а не любое `TRAP` (строка `SIGILL: TRAP` теперь идёт в stderr при каждом трапе) | `DemoFixTrapSig.Do` (журнал ошибок `LinKernel` через `SetErr`, два SIGSEGV под `Kernel.Try`) | прогоном, amd64 и i386 (`tools/fix-examples.sh`, на i386 без `DemoFixPushReal`: не компилируется, ошибка 261, до правки так же): до правки `FAILED`, журнал пуст, после — `ok`; BSD-копии правлены так же, не собирались; найдено верификатором (oberon-solver) |
| А24 | `d76de708` | `Lin/Mod/Kernel.cp`, `Lin/Mod64/Kernel.cp`, `Fbsd/Mod/Kernel.cp`, `Nbsd/Mod/Kernel.cp`, `Obsd/Mod/Kernel.cp` | журнал ошибок `ErrString` (stdout консоли, отчёт о трапе) пишет `SHORT(str[i])` — младший байт: имя процедуры `TrapТест` в стеке трапа выходит как `Trap"5AB`. Правка: UTF-8, как `Utf.StringToUtf8`; буфер `max + 4`, сброс при `j >= max` — последовательность не режется | `DemoFixErrUtf8.Do` (та же консоль через `popen` `/proc/self/exe` с трапом в `TrapТест`, поиск байтов UTF-8 «Тест») | прогоном, amd64 и i386 (`tools/fix-examples.sh`, на i386 без `DemoFixPushReal`): до правки (amd64) `FAILED`, после — `ok`; BSD-копии правлены так же, не собирались; найдено верификатором (oberon-solver) |
| А25 | `ccba9851` | `Dev/Mod/CPM.cp` | `DevCPM.ValidGuid`: `(str[0] # "{") & (str[37] # "}")` отвергает строку, только если нет обеих скобок, `CAP(ch) > "Z"` пропускает буквы G..Z — неверный GUID в `COM.IID`/константе `GUID`/sysflag проходит без ошибки 165. Правка: `OR`, граница `"F"` | `DemoFixGuid.Do` (`ValidGuid` на верных и неверных строках) | прогоном, amd64 и i386: до правки (amd64) `FAILED`, после — `ok`; сквозная компиляция с ошибкой 165 не проверена: под Linux `COM` недоступен (модуль с `COM.IID` и верным GUID тоже не компилируется); найдено верификатором (oberon-solver) |
| А26 | `7a9ea2d8` | `Lin/Mod64/Kernel.cp` | `ReserveCrossBorder`: `crossBorder = 80000000H` — `INTEGER` (−2^31), подсказки `mmap` — `0FFFFFFFF7FFFF000H`/`0FFFFFFFF80000000H`, вне пространства пользователя; страница берётся в другом месте и снимается — резерва у 80000000H нет. Правка: `80000000L` (32-битные ядра верны как есть) | `DemoFixCrossBorder.Do` (`mprotect(PROT_NONE)` на страницах до и после 80000000H; i386 — `ok` без проверки) | прогоном, amd64: до правки `FAILED` (страница выше 80000000H свободна), после — `ok`; `strace`: `mmap(0x7ffff000) = 0x7ffff000`, `mmap(0x80000000) = 0x80000000`; найдено верификатором (oberon-solver) |
| А27 | `c102c0fa` | `Dev/Mod/CPS.cp` | десятичный `REAL`-литерал переводится арифметикой с плавающей точкой и округляется неверно: `1.0E308` → `7FE1CCF385EBC8A2` (нужно `…A0`), DBL_MIN `2.2250738585072014E-308` → денормал `000FFFFFFFFFFFFD`, `2.4703282292062328E-324` → 0, DBL_MAX `1.7976931348623157E308` — ошибка 203; цифры после тридцатой отбрасываются. Правка: точная арифметика (натуральные числа по основанию 10000H), округление к чётному с денормалами, 800 значащих цифр | `DemoFixRealLit.Do` (22 `REAL`- и 4 `SHORTREAL`-литерала против точного округления) | прогоном, amd64 и i386: до правки модуль не компилируется (DBL_MAX), из 20 литералов по отдельности 7 дают неверные биты и 2 отвергнуты; после — `ok`; самосборка стадий 3 и 4 с `BB_COMPILE_TIME` — 604 файла совпали, от прежнего компилятора отличается только `CPS.ocf`; `SHORTREAL` не исправлен: двойное округление через `REAL` (`1.000000059604644775390625000001` → `3F800000`, нужно `3F800001`), `3.4028235E38` — ошибка 203 (проверка диапазона в `DevCPB` по значению `REAL`) |
| А28 | `b1a0404a` | `Check/Mod/Charts.cp` | `CheckCharts.Logos.HandlePropMsg`, ветка `Controls.Prop`: `term = LEN(LogosStr)` = 64, `p.label[term] := 0X` оставляет 64 символа, `v.str := p.label$` (`ARRAY 64`) не вмещает их с 0X — трап 136 (string too long) на `Properties.SetMsg` с меткой из 64 и более символов. Правка: `term = LEN(LogosStr) - 1`, длинная метка обрезается до 63 символов | `DemoFixCheckChartsLabel.Do` (копия ветки: `Check` консоль не собирает) | прогоном, amd64 (`tools/fix-examples.sh`): до правки трап на метке из 64 символов, после — `ok` для 0, 10, 63, 64, 65, 100, 255; сам `CheckCharts`, собранный консолью, с вызовом `Views.HandlePropMsg` и меткой из 100 символов: до правки трап 136 в `HandlePropMsg`, после — `ok`; найдено верификатором (oberon-solver) |
| А29 | `ade3cbb6` | `Cons/Mod/Interp.cp`, `Lin/Mod/Console.cp` (и `Fbsd`, `Nbsd`, `Obsd`, `Win/Mod64`) | `ConsInterp.Call` принимает строку без 0AX/0DX за конец ввода: последняя строка скрипта без завершающего перевода строки (`fgets` отдаёт её без `'\n'`) молча не выполняется; строка длиннее буфера `ReadLn` (2047 байт) приходит куском без `'\n'` — интерпретатор останавливается, остаток ввода теряется без сообщения. Правка: `Call` выполняет непустую строку без завершителя (конец ввода — пустая строка); `ReadLn` дочитывает слишком длинную строку до `'\n'`, печатает `input line longer than 2047 bytes skipped` и отдаёт пустую строку (`Win/Mod64` — без сообщения; `Win/Mod` не менялся: там длинная строка по-прежнему даёт пустую строку и конец разбора) | `tools/fix-examples.sh`: `ConsInterpLastLine` (две команды, вторая без `'\n'`), `ConsInterpLongLine` (строка 3000+ байт, затем команда) | прогоном, amd64: до правки выполняется только первая команда, после длинной строки — ничего; после — обе команды, сообщение и `AFTER`; пустые строки и комментарии как прежде; `Win/Mod64/Console.cp` только скомпилирован (`DevCompiler64`), под wine не запускался; найдено при разборе ложного срабатывания верификатора (oberon-solver) на `Call0` |
| А30 | `5465c70e` | `Fbsd/Mod/Backends.cp`, `Nbsd/Mod/Backends.cp`, `Obsd/Mod/Backends.cp` | `ScrollHandler.Do`: пустая ветка `ELSE` у `CASE h.direction` оставляет `op` неинициализированным и передаёт его в `StdWindows.Wheel` (направление вне четырёх, например `GDK_SCROLL_SMOOTH`). Правка: `ELSE h.res := 0; RETURN`, как в `Lin/Mod/Backends.cp` | событие прокрутки GTK3 со smooth-направлением | компиляцией (`DevCompiler`, `@Fbsd`/`@Nbsd`/`@Obsd`); найдено верификатором (oberon-solver, прогон 13) |
| А31 | `0bca6ad1` | `Fig/Mod/Views.cp` | `GetBoundingBox`: если первый выбранный объект — фигура, `MIN/MAX` берутся от неинициализированных `l, t, r, b`; неверный прямоугольник перерисовки. Правка: габарит первой фигуры пишется прямо в `l, t, r, b` | выделить только фигуру и снять выделение | компиляцией (`DevCompiler64`); верификатор, прогон 13 |
| А32 | `445bb6f2` | `Std/Mod/Documents.cp` | `StdModel.UpdateScrollbars`: `updV`/`updH` не присвоены при скрытой полосе и читаются при `~recalc`. Правка: инициализация `FALSE` | окно с `noVScroll`, повторный вызов | компиляцией (`DevCompiler64`); верификатор, прогон 13 |
| А33 | `33bf4614` | `Text/Mod/Controllers.cp` | `OnlyWords`: `ch1` не присвоен, если цикл не выполнился (`ch = 0X`); последствий нет, чтение мусора. Правка: `ch1 := 0X` | — | компиляцией (`DevCompiler64`); верификатор, прогон 13 |
| А34 | `611a1b4a` | `Std/Mod/Windows.cp`, `System/Mod/Windows.cp` | `StdSequencer` после трапа внутри сценария (`nestLevel # 0`) или `op.Do` (`entryLevel # 0`): первый вызов секвенсора (`CanUndo` из охраны меню, `BeginScript`, `Do`…) делает `Reset`, который обнулял `modLevel` — документ с несохранёнными правками (до сценария или внутри него) становится чистым и закрывается без вопроса о сохранении. Правка: `Reset` по-прежнему сбрасывает стеки и уровни, но `modLevel` = 0 только если документ был чист и сценарий ничего не записал; иначе — недостижимое значение, как в `ClearRedo` (`MAX(INTEGER) DIV 2`); трап внутри `op.Do` считается правкой | `DemoFixSeqTrapDirty.Do` (оба секвенсора; трап — `HALT` внутри `Kernel.Try`, отчёты о трапе ожидаемы) | прогоном, amd64 (`tools/fix-examples.sh`, 29 ok) и i386: до правки 4 `FAILED` (по 2 в модуле: правка до сценария, правка в сценарии), после — `all ok`; чистый документ + пустой сценарий остаётся чистым |
| А35 | `cbb94fe3` | `Std/Mod/Folds.cp` | непарный сгиб (вторая половина удалена, вставлен или скопирован один сгиб) — трап NIL: `FlipNested` по левому сгибу читает за концом текста и берёт `fold.leftSide` при `fold = NIL` (охрана проверяла только `l # NIL`); `ExpandFolds(nested = FALSE)` (`ZoomIn`, `ExpandLabel`) по свёрнутому левому — `r.context` при `r = NIL`; `CollapseFolds` (`Collapse`, `ZoomOut`, `CollapseLabel`) по развёрнутому правому — `GetPair(l, ...)` при `l = NIL`. Правка: `FlipNested` по непарному сгибу ничего не делает, как `Flip`; проверки `NIL` в циклах | `DemoFixFolds.Do` (девять сценариев: шесть с непарным сгибом, три с парами) | прогоном, amd64 (консоль `build/BB64LIN`): до правки 6 `FAILED (trap)`, после — `all ok`; модель `FoldsSys` (oberon-solver, `examples/bbfw_system/Folds`): с правкой PROVED, двойник без правки — FAIL, TLC даёт след `DelMarker(2)` (правый сгиб пары удалён), `FlipNested(0)`, два шага цикла — трап |

### Класс Б — улучшения

| № | Коммит | Файлы | Что даёт | Проверено |
|---|---|---|---|---|
| Б1 | `e5e9bd25` | `Lin/Mod64/Kernel.cp`, `Lin/Mod/Kernel.cp` | `Kernel.Try` без двух системных вызовов `rt_sigprocmask` | сборка и самосборка; замер — в форке (обмен 1513–1557 → 827–900 нс) |
| Б2 | `c0261179` | `System/Mod64/Kernel.cp` | `NEW` не обходит списки финализаторов на каждое выделение | сборка и самосборка |
| Б3 | `145e2767` | `System/Mod64/Kernel.cp` | `InHeap` — двоичный поиск по кластерам | замер: 1 млн живых объектов, цикл `NEW` 32,3 с → 5,5 с, `Collect` 249 → 29 мс |
| Б4 | `9e72f3f1` | `System/Mod64/Kernel.cp` | свой список свободных блоков на размер до 512 байт | сборка и самосборка; замер — в форке (900–1600 → 750–950 нс на выделение) |
| Б5 | `6d323365` | `System/Mod64/Kernel.cp`, `System/Mod/Kernel.cp` | сборка мусора по росту кучи, а не при каждой нехватке блока | замер: 1 млн объектов, цикл `NEW` 5,3 с → 0,15 с; 3 млн — 52 с → 0,58 с |
| Б6 | `e7190a8c` | `System/Mod/Loop.cp`, оба `Kernel.cp` | простаивающее приложение не собирает мусор впустую | сборка; в GUI не запускалось |
| Б7 | `6f5622b0` | `Dev/Mod/CPE.cp`, `Dev/Mod/CPM.cp` | `--BB_COMPILE_TIME=...` — побайтно воспроизводимые `.ocf` | самосборка: 604 файла и `blackbox-console` двух стадий совпали побайтно |
| Б8 | `43eba5a8` | `Lin/Mod64/Libc.cp`, `Lin/Mod/Libc.cp` | привязки `fsync` и `fdatasync` | компиляция |
| Б9 | `05c0256d` | `Comm/Mod/TCP__Lin.cp` | очередь `listen` 128 вместо 5 | компиляция |
| Б10 | `06a11352` | `System/Mod64/Kernel.cp`, `System/Mod/Kernel.cp`, `Lin/Mod64/Kernel.cp`, `Lin/Mod/Kernel.cp` | Linux: `NEW` и сборка мусора на чужой нити ОС (pthread, обратный вызов C-библиотеки) — трап 124 до того, как куча тронута, а не порча; трап чужой нити — одна строка в stderr и выход с кодом 3 вместо отчёта главной нити | `DemoFixForeignNew.Do`: прогоном, amd64 и i386: до правки процесс гибнет по-разному (повторный трап, трап 137 или 22 в `NewBlock`, выход 1 или 2), после — строка `err=124` и код 3; цена — в пределах шума (2.5) |
| Б11 | `58c04736` | `System/Mod64/Kernel.cp`, `System/Mod/Kernel.cp` и 62 модуля `Std`, `Cons`, `Lin`, `Win`, `Mdi`, `System` | `Kernel.PinMod(имя, причина)`: модуль, чей хук обязателен для системы и снять его нечем (`Views`, `StdDialog`, `StdLoader`, `StdStdCFrames`, `StdWindows`, `Documents`, `Loop`, `Cons*`, `Lin*`, `Win*`), не выгружается: `UnloadMod` отказывает с причиной в журнале платформы и не зовёт `CLOSE` | `DemoFixHooks.Do` (`StdStdCFrames`) | прогоном, amd64 и i386: до правки две ссылки в освобождённый код, после — отказ выгрузки; мир Windows x64 компилируется и линкуется; `Win/Mod` (i386) не компилировались |
| Б12 | `83f8a6d3` | `Dev/Mod/CPLamd64.cp` | упрочнение А9: `GenPush` выбирает `push m64` по `ABS(Size[form]) >= 8` — у `Real64` `Size = -8`, и операнд `REAL` в памяти пошёл бы по 4-байтному пути (`mov r11d, m32`) с потерей старших 4 байт; сейчас таких вызовов нет | `DemoFixPushReal.Do`: прогоном, мир x64 собран дважды собой (302 модуля), 9 `ok`; `DemoFixPushInt` — `ok`, `DemoFixCFloat` — 13 `ok` |

Примеры — коммиты `8c5660e7`, `764d6779` (А9, А10), `6916c925` (Б10) `f656eab6` (А11), `62801ac4` (А12), `4789220b` (А13) и Б11, `cf0d5b32` (А14), А15–А17 и Б12 — в коммитах правок, модули `Demo/Mod/Fix*.cp`.

## 2. Как воспроизвести

### 2.1. Сборка

Мир x64 и консоль собираются способом снимка (`AGENTS.md`, «Build Linux x64»), линкуется консоль
с `LinIntInit`:

```sh
echo "DevLibrarian.EnableDevLib('build/BB64LIN', 'Mod64')
DevCompiler64.CompileSubs @Lin Lin System Std Cons Text Fig Form Dev Comm Obx Xhtml Sql Paket
DevLinker1.LinkElfExe64 'build/BB64LIN/blackbox-console' := Kernel+ LinKernel Files LinFiles StdLoader LinIntInit
DevLibrarian.DisableDevLib" | ./dev0Linux
```

Пример компилируется и запускается так (исходник виден из каталога установки по ссылке):

```sh
cd build/BB64LIN
mkdir -p Demo && ln -s ../../../Demo/Mod Demo/Mod
echo "DevLibrarian.EnableDevLib('.', 'Mod64')
DevCompiler64.CompileThis DemoFixTryTrap
DevLibrarian.DisableDevLib" | ./blackbox-console
echo "DemoFixTryTrap.Do" | ./blackbox-console
```

Одной командой: `tools/fix-examples.sh` собирает мир x64 и консоль (2.1), компилирует собранной консолью
все `Demo/Mod/Fix*.cp`, запускает каждый `DemoFix*.Do` и печатает ok/FAIL по примеру и общий итог (код выхода 0
только если все ok). А5 идёт в `unshare -rm` со своим `/tmp` (2.3) с проверкой счётчика 100000, А7 — с поднятым
`ulimit -n`; если это невозможно, пример пропускается с пометкой SKIP. Опции: `--world32` — мир i386 (2.4),
`--no-build` — взять готовую консоль. Б10 (`DemoFixForeignNew`) считается ok по коду выхода 3 и строке
`TRAP in non-main OS thread: sig=4 err=124 (NEW or collection outside the main OS thread) ...` в stderr.

### 2.2. Примеры А1, А2, А4, А9, А10 и А11 требуют компилятора из исходников

`dev0Linux` — упакованный бинарник с прежним компилятором. Правки А1, А2, А9, А10 и А11 меняют генератор amd64
(`DevCPCamd64`, `DevCPVamd64`, `DevCPLamd64`), поэтому:

- модуль, скомпилированный `dev0Linux`, показывает дефект и на ветке `fixes`;
- чтобы увидеть исправление, пример надо компилировать `DevCompiler64` внутри собранного
  `blackbox-console` (как в 2.1), а не `dev0Linux`;
- весь мир, собранный `dev0Linux`, по-прежнему содержит код с этими дефектами, пока `dev0Linux`
  не перепакован из исправленных исходников (сценария `pack-dev0-linux`, на который ссылается
  `AGENTS.md`, в снимке нет).

А4 наоборот удобно смотреть на примере `DemoFixOpenArr`, скомпилированном `dev0Linux`: он даёт
трап 135, и в отчёте видно длину цепочки вызовов.

### 2.3. Пример А5

Занять 100000 имён в общем `/tmp` нельзя, поэтому пример запускается в своём пространстве имён:

```sh
unshare -rm sh -c 'mount -t tmpfs tmpfs /tmp &&
	seq -f "/tmp/odc%05g" 0 99999 | xargs touch &&
	echo DemoFixTempFile.Do | ./blackbox-console; ls /tmp | grep -c "^odc.....$"'
```

Сам пример печатает `ok` в обоих случаях: дефект в том, что на снимке счётчик после прогона
равен 99999 — процесс записал свои данные в чужой файл и удалил его.

### 2.4. Самосборка

Мир x64 собирался трижды: `dev0Linux` → стадия 1; консоль стадии 1 → стадия 2; консоль стадии
2 → стадия 3 (каталог установки со ссылками `<Подсистема>/Mod` и `Mod64` на исходники,
`CompileSubs` тем же списком).

| Дерево | Стадии 2 и 3 | Стадии 3 и 4 с `BB_COMPILE_TIME` |
|---|---|---|
| снимок `f03eaab7` | 302 модуля, отличается только метка времени | параметра нет |
| ветка `fixes` | 302 модуля, отличается только метка времени | 604 файла и `blackbox-console` совпали побайтно |

После А9 и А10 (01.12.2026) самосборка повторена от мира прежней ветки: стадии 4 и 5 с
`BB_COMPILE_TIME` — 302 модуля и `blackbox-console` совпали побайтно; `check_mod64_layout.py`,
`check_linux64.py`, `check_elf64.py` проходят; примеры А1–А3, А9, А10 консолью последней стадии — `ok`.

Мир i386 (`DevCompiler.CompileSubs @Lin ...`, `DevLinker1.LinkElfExe Linux`) и мир Windows x64
(`CompileSubs @Win ... Mdi`, `LinkPeExe64`) на ветке компилируются и линкуются без ошибок;
примеры на i386 дают тот же результат, что на amd64.

После Б10 (01.12.2026) самосборка повторена: стадия 1 — `dev0Linux`, стадии 3 и 4 с `BB_COMPILE_TIME` —
604 файла `.ocf`/`.osf` и `blackbox-console` совпали побайтно; `check_mod64_layout.py`, `check_linux64.py`,
`check_elf64.py` проходят; `tools/fix-examples.sh` и `tools/fix-examples.sh --world32` — девять примеров ok.

После А11 (02.12.2026) самосборка повторена: стадия 1 — `dev0Linux` (`tools/fix-examples.sh`), стадии 2, 3 и 4 —
консоль предыдущей стадии, `CompileSubs @Lin Lin System Std Cons Text Fig Form Dev Comm Obx Xhtml Sql Paket`
и `LinkElfExe64` с `BB_COMPILE_TIME`: 624 файла `.ocf`/`.osf` и `blackbox-console` стадий 2, 3 и 4 совпали
побайтно; `check_mod64_layout.py`, `check_linux64.py`, `check_elf64.py` проходят; `tools/fix-examples.sh` и
`tools/fix-examples.sh --world32` — по десять примеров ok; `DemoFixCFloat` консолью стадии 4 — 13 `ok`.

### 2.5. Пример Б10 и цена проверки

`DemoFixForeignNew.Do` берёт `pthread_create` через `LinDl.dlsym` из `libc.so.6`; рабочая нить строит
список из миллиона `NEW`, главная в это время делает то же и зовёт `Kernel.Collect`. Вывод на ветке:

```
main thread NEW: ok
TRAP in non-main OS thread: sig=4 err=124 (NEW or collection outside the main OS thread) pc=0x… val=0x…. Exit 3.
```

и код выхода 3. До правки шесть запусков подряд (amd64) дали: четыре раза «Recursive trap at the same
PC … Aborting immediately» (код 2), трап 22 в `Kernel.NewBlock` из `NewRec` главной нити (код 1), трап
137 (stack overflow) на чужой нити, выход с кодом 1 без отчёта. Один и тот же код — разный исход: куча
портится гонкой.

Цена проверки — `DemoFixForeignNew.Cost`: 10 млн `NEW` малой записи, лучшая из 5 попыток, сборка
входит, время в пс на `NEW`. Минимумы серий: amd64 — до правки 43 800, после 44 500 (разброс серий
43 800–63 100 и 44 500–48 600); i386 — 21 600 и 22 500 (разброс 21 600–23 200 и 22 500–31 600).
Разница меньше разброса замера: проверка — одна загрузка `fs:[0]`/`gs:[0]` и сравнение.

### 2.6. А11: SHORTREAL и вещественные аргументы `[ccall]`

**Причина.** `SysVPreCall` (`Dev/Mod/CPCamd64.cp`) раскладывает 8-байтные слоты аргументов по регистрам System V:
в xmm шёл только слот, у которого `p.typ.form = Real64` (строка с `cls[slot] := 1`); `Real32` попадал в
ветку целых регистров. Число `SHORTREAL` лежит в младших 4 байтах слота (`fstp dword [rsp]`), xmm0..7 оставались
с мусором от предыдущего кода. Три соседних дефекта той же процедуры: вещественный после восьми xmm шёл в
`rdi..r9` вместо стека; перед вызовом было `xor eax, eax` (AL = 0), поэтому вариадическая функция не сохраняла
xmm и `snprintf("%f", x)` печатал нули; слот дальше 127 байт (16-й и далее) читался с `disp8`.

**Исправление.** `Real32` и `Real64` — в xmm (`movss` / `movsd`); после восьми — на стек; `mov eax, <число xmm>`
(при нуле осталось `xor eax, eax`); `RegDisp` берёт `disp32`, когда слот дальше 127 байт. Код вызовов без вещественных
аргументов не изменился. Возврат `SHORTREAL` из xmm0 (`movss` + `fld dword`) и i386 (`cdecl`, float на стеке 4 байта)
были верны, правки не потребовали.

**Проверка.** `DemoFixCFloat.Do` на libm и libc: `sqrtf`, `fabsf`, `fmaxf`, `fmaf` (три `SHORTREAL`), `ldexpf(float, int)`,
`jnf(int, float)`, контроль `pow` и `ldexp` (`REAL`), `snprintf` с десятью `REAL` и с `%d %f %d`. Числа
печатаются без дробной части: консоль работает в локали с запятой, и `snprintf` печатал бы `1,0`.
До правки (amd64): `sqrtf(2.25) = 0.0`, остальные `SHORTREAL`-строки и обе `snprintf` — `FAILED`, контроль `REAL` — `ok`;
после — все 13 строк `ok`; откат правки (`git apply -R`) возвращает красный. Пересборка `dev0Linux` для проверки
не нужна: пример компилируется консолью из исходников (2.2); код, собранный `dev0Linux`, содержит прежний
генератор, пока `dev0Linux` не перепакован из исходников.

### 2.7. А12: вещественные аргументы и результат `[ms64]` (Windows x64)

**Симптом.** `PROCEDURE [ms64] sqrtf* (x: SHORTREAL): SHORTREAL` в модуле-привязке к DLL (`MODULE X ["ucrtbase.dll"]`)
не компилируется: «not yet implemented» (ошибка 200) на первом вызове. Так в Windows-мире вызывается DLL;
`[ccall]` остаётся System V (`Dev/Docu/Compiler64-Windows-ABI.md`), поэтому правка — в `Ms64PreCall`, а не в `SysVPreCall`.

**Причина.** `Ms64PreCall` (`Dev/Mod/CPCamd64.cp`) отвергал любой параметр и результат `Real32`/`Real64`; правил
Microsoft x64 для вещественных в нём не было.

**Исправление** (правила — Microsoft, «x64 calling convention»,
https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention): позиции 0..3 — rcx/rdx/r8/r9 для целых и
xmm0..xmm3 для вещественных **по номеру позиции** (`movss` для `SHORTREAL`, `movsd` для `REAL`); вещественный в
позиции 0..3 дополнительно копируется в целый регистр той же позиции (правило для вариадических и
непрототипированных функций; для прототипированной дубль безвреден); аргументы после четвёртого — на стек по 8 байт
над 32 байтами теневого пространства (так уже было для целых); результат `SHORTREAL`/`REAL` — xmm0, затем в стек x87
(тем же кодом, что и для Linux, в `Call`; для вызова через процедурную переменную `[ms64]` признак вызова внешней
процедуры раньше не ставился — теперь ставится). `SysVPreCall`, целые аргументы и код вызовов без вещественных
не менялись: `tools/fix-examples.sh` и `--world32` — по десять `ok`.

**Проверка.** `Demo/Mod/FixCFloatWin.cp` (+ привязки `FixCFloatWinUcrt.cp` к ucrtbase.dll и `FixCFloatWinCrt.cp` к
msvcrt.dll), запуск — `tools/fix-examples-win.sh`: консоль x64 из исходников ветки собирает модули Windows
(`DevCompiler64.CompileThis Kernel WinApi WinOle WinNtdll WinTrace WinKernel Demo…`), `LinkPeExe64` даёт `test.exe`
(консольное приложение поверх `WinKernel`, как `Check/Mod/Win*64.cp`), wine 9.0 (Ubuntu 9.0~repack-4build3, свой
префикс `.work/wineprefix`, `WINEDEBUG=-all`, без экрана) запускает его. Строки: `sqrtf`, `powf`, `fmaxf` (порядок
двух), `fmaf` (три `SHORTREAL`), `scalbnf(float, int)`, `_jn(int, double)` (double в xmm1, а не xmm0), `pow`, `ldexp`,
`fma` (три `REAL`), `frexpf(float, VAR int)`, `_snprintf` (вариадическая) с одним `REAL` в позиции 3, с десятью `REAL`
(стек) и с `%d %f %d %f`. В wine нет `fabsf`, `ldexpf`, `snprintf`, `fmaxf` и `fmaf` в msvcrt.dll, `fabsf`/`ldexpf`/
`snprintf` нет и в его ucrtbase.dll: взяты те, что есть; смесь `(int, float, int, double)` в прототипированной
функции без собственного C-модуля (mingw-gcc нет) не нашлась, смесь проверена вариадической `_snprintf`.
До правки: ошибка компиляции 200 в строке первого вызова (`FixCFloatWin.cp:57`), exe не строится. После: 18 строк
`ok`, `all ok`, код выхода 0. Порча 1 — вещественное не дублируется в целый регистр: обе `_snprintf` дают
`FAILED` (`"0.0"` вместо `1.5`, `0 2 3 …`), остальное `ok`. Порча 2 — xmm берётся по сдвинутому номеру (`(i+1) MOD 4`):
`FAILED` в двенадцати строках (`powf`, `fmaf`, `_jn`, `pow`, `ldexp`, `frexpf` …). Откат — снова все `ok`.
Самосборка Linux: стадия 1 — `dev0Linux`, стадии 2, 3, 4 — консоль предыдущей стадии, `CompileSubs @Lin …` и
`LinkElfExe64` с `BB_COMPILE_TIME`: 604 файла `.ocf`/`.osf` и `blackbox-console` стадий 2, 3, 4 совпали побайтно;
`check_mod64_layout.py`, `check_linux64.py`, `Dev/Test/check_elf64.py` проходят. Мир Windows x64
(`CompileSubs @Win Win System … Mdi`, `LinkPeExe64 blackbox.exe`) компилируется и линкуется без ошибок.
`tools/fix-examples.sh` пропускает `Fix*Win*.cp`: Windows-примеры идут через `tools/fix-examples-win.sh`.

## 3. Что не проверено и что замечено

- **А23: строка сигнала в stderr.** `PrintHeaderInfo` пишет через журнал ошибок платформы (stderr), а не в буфер отчёта: строка `SIGSEGV`/`SIGILL: TRAP` печатается отдельно от отчёта и при каждом трапе, в том числе пойманном `Kernel.Try`, где сам отчёт не печатается. До А23 этого не было только потому, что `sig` была 0.
- **А13: `StdMenus` и `StdDocuments`.** В консоли `StdMenus` не грузится (нужны окна оболочки), а `StdDocuments` ставит каталог
  только командой `Install`; их `CLOSE` проверен чтением кода и компиляцией. Общий случай — действия `Services.DoLater`,
  оставшиеся в очереди после выгрузки модуля (разовые у `StdDocuments`, `StdFolds`, `StdWindows` и др.), не закрыт: нужен
  механизм «снять действия модуля при выгрузке». `DevLibrarian.SetLib` (`Librarian.SetLib` объектом своего типа) не тронут.
- **Б11.** Модуль закреплён навсегда: перезагрузка закреплённого модуля хоста — только перезапуском процесса. Таблица на 64 места
  в ядре; `Win/Mod` (i386) правились той же строкой, но `dev0Linux` их не собирает — не компилировались. Новый модуль,
  ставящий хук без `CLOSE`, надо дописать вызовом `Kernel.PinMod` или снятием в `CLOSE`.
- **А6 для Windows (`CommTCP__Win`)**: запуска не было (сокетов Windows под wine пример не проверял), только компиляция.

- **А8 (WinConsole)** не запускался: нет Windows, префикс wine не создавался. В форке правка
  проверена под wine тестом вывода кириллицы.
- **А6 для BSD**: три варианта `CommTCP__*bsd` компилируются для i386, запуска не было.
- **Б1, Б2, Б4, Б6, Б8, Б9** проверены сборкой и самосборкой; отдельного замера на ветке нет,
  числа для Б1 и Б4 взяты из форка.
- **Зависимости коммитов.** Каждый коммит, кроме трёх, накладывается на снимок отдельно от
  остальных (проверено `git apply --check` каждого патча на чистом снимке). Исключение — правки
  распределителя в `System/Mod64/Kernel.cp`, которые соседствуют текстом: Б4 накладывается после
  Б2 и Б3, Б5 — после Б4, Б6 — после Б5. По смыслу они независимы.
- **Собственные проверки снимка** (`Dev/Test`, `Lin/Test`), запущенные без экрана:
  `check_mod64_layout.py`, `check_linux64.py`, `check_elf64.py` проходят на снимке и на ветке.
  `Lin/Test/check_signals.py` падает одинаково на снимке и на ветке: i386 выходит с кодом 1 после
  строки `signals: traps`, amd64 даёт трап 137 (stack overflow) после `signals: SIGURG`. Причина не
  разбиралась; прогон шёл в пространстве имён `unshare -rm` со своим `/tmp`.
- **Стадия 1 и стадия 2 различаются** в 31 файле подсистемы `Lin` (модули-привязки `Gtk4*`,
  `X11`, `Fenv`, `Cairo*` и их клиенты), и на снимке, и на ветке: компилятор внутри `dev0Linux`
  и компилятор из исходников дают для них разный код. Стадии 2 и 3 совпадают. Причина не
  разбиралась.
- **После А3** отчёт о трапе, пойманном `Kernel.Try`, в консоль не печатается: его печатала
  `FatalError`. Если отчёт нужен, его можно вывести через `platform.String(blog.buf^)`.
- **Б10 на BSD не включена.** `Fbsd`, `Nbsd`, `Obsd` — свои `Kernel.cp` (i386), `SetThreadCheck` они не
  зовут, проверка там выключена, поведение прежнее. Годится ли на BSD `gs:[0]`/`fs:[0]` как
  признак нити (в libthr FreeBSD там, по-видимому, указатель TCB самой нити), не проверено ни по
  исходникам libthr, ни запуском; NetBSD и OpenBSD не смотрелись, поэтому включение оставлено
  до проверки на месте. Windows не тронута (`threadCheck = FALSE`).
- **Б10: сигналы на чужой нити.** SIGINT, SIGTERM, SIGPIPE, пришедшие на не главную нить, ядро теперь
  пропускает; нить, созданная ради обратных вызовов, должна блокировать их сама, иначе Ctrl-C на ней
  теряется.

- **А11 → А12: Windows x64.** Закрыто А12 для стороны вызывающего (2.7). Не проверено: настоящая Windows (только wine 9.0
  — wine читает те же регистры по тем же правилам, но проверка вызовов в wine не доказывает поведение системных DLL
  Windows, например `ucrtbase.dll` с `fabsf`/`ldexpf`/`snprintf`); сторона вызываемого — `Ms64Entry` по-прежнему
  отвергает вещественные параметры и результат (ошибка 200): обратный вызов `[ms64]` с `SHORTREAL`/`REAL` от Windows
  не поддержан; `SHORTREAL` в структурах по значению; вызов `[ms64]` с вещественным аргументом дальше четвёртой позиции
  без вариадической функции (путь стека для `REAL` проверен десятью аргументами `_snprintf`, для `SHORTREAL` на стеке — нет:
  в wine нет подходящей функции); float в слоте стека лежит в младших четырёх байтах слота 8 байт (как требует Microsoft).
- **А11: сторона вызываемого.** Проверен вызов C-функций из CP. `[ccall]`-процедура, написанная на CP и принимающая
  `SHORTREAL`/`REAL` от C (обратные вызовы), не проверялась. Не проверены также `SHORTREAL` в записях по значению
  (структуры C с float), `SHORTREAL` в слотах за шестьдесят четвёртым (классификатор останавливается на 64 слотах) и
  вызов с девятым `SHORTREAL` на стек (путь общий с `REAL`, проверен десятью `REAL`).
# 0070. Два ядра в одном дереве: std и active, выбор при сборке

Статус: принято; шаги 1 и 2 сделаны (механизм; разделение тел ядер). Дата: 02.12.2026.

## Задача

Ядро BlackBox правится двумя разными целями. Одной нужен оригинальный BlackBox с исправлениями ветки `fixes` (github/fixes:
FIXES.md) — то, что можно предложить апстриму и поставить без расширений. Другой нужно наше ядро Active — задачи со своим
стеком, сканирование спящих стеков, контекст `Try` на стеке, запрет выгрузки занятого модуля (docs/kernel-hooks-study.md на ветке
`hooks-study`, группа A: 848 добавленных строк в пяти файлах ядра) и многонитевая куча на ветке `mtobx`. Одно ядро на обе цели
значит, что любая правка исправлений тащит расширения, а расширения мешают отправить исправления апстриму.

Владелец 02.12.2026 решил: в одном дереве два ядра — оригинальное (апстрим плюс исправления из `github/fixes`) и наше Active; выбор
при сборке; две установки рядом; переключение при запуске. Тела ядер этой записью не меняются: файлы `Kernel.cp` правит параллельно
ветка `mtobx`, поэтому шаг 1 — только механизм выбора, проверка и сверка интерфейсов.

## Решение

**Раскладка каталогов.** Вариант ядра — каталог-вариант внутри подсистемы по образцу `Mod64`; имя модуля не меняется
(`Kernel`, `LinKernel`):

| Мир | std | active |
|---|---|---|
| i386, System | `System/Mod/Kernel.cp` | `System/ModActive/Kernel.cp` |
| amd64, System | `System/Mod64/Kernel.cp` | `System/Mod64Active/Kernel.cp` |
| i386, Linux | `Lin/Mod/Kernel.cp` | `Lin/ModActive/Kernel.cp` |
| amd64, Linux | `Lin/Mod64/Kernel.cp` | `Lin/Mod64Active/Kernel.cp` |
| amd64, Windows | `Win/Mod64/Kernel.cp` | `Win/Mod64Active/Kernel.cp` |

Не только ядро: любой модуль может иметь вариант active (так сделана проба `System_devVariantProbe`).

**Порядок поиска исходника** модуля задаёт цепочка вариантов. amd64 active: `Mod64Active`, затем `Mod64`, затем `Mod`; i386 active:
`ModActive`, затем `Mod`; std — как раньше (`Mod64`, затем `Mod` для amd64; `Mod` для i386). Первый каталог, где есть `<Имя>.cp` или
`.odc`, выигрывает.

**Механизм — одна правка `DevLibrarian`** (Dev/Mod/Librarian.cp, `GetSpec`, категория `"Mod"`). До правки фильтр
`DevLibrarian.EnableDevLib(dir, filter)` был одним именем каталога: исходник брался из `<Sub>/<filter>`, иначе из `<Sub>/Mod`. Это
давало ровно один слой поверх `Mod` и не позволяло выразить `Mod64Active` → `Mod64` → `Mod`. Теперь фильтр — список каталогов через
двоеточие (`'Mod64Active:Mod64'`); порядок — слева направо, затем `<Sub>/Mod`. Фильтр без двоеточия ведёт себя как раньше (первый и
единственный элемент, затем `Mod`), так что все прежние вызовы (`'Mod'`, `'Mod64'`) работают без изменений. Больше ничего в Dev не
менялось: компилятор и обход подсистем (`CompileSubs`) берут исходник через `Librarian.lib.GetSpec`, а список модулей подсистемы
строится по `<Sub>/Mod`, где имя ядра есть всегда. Доказательство, что хватает одной правки: проба `System_devVariantProbe` и сборка
двух установок (раздел «Проверка»).

Компилятор и `dev0Linux` общие: язык не расширен. Правка `Librarian.cp` попадает в `Dev/Code` проходом `tools/bootstrap.sh`
(`tools/worktree.sh` его запускает); упакованный в `dev0Linux` `DevLibrarian` — прежний и работает с фильтрами без двоеточия, поэтому
на шаге 1 `dev0Linux` не перепаковывали. На шаге 2 он перепакован (`tools/pack-dev0-linux.sh`: проходы B и C совпали, D совпал с B побайтно,
sha256 `2b5835ae…085ec5`): цепочка вариантов работает и без `Dev/Code`. `tools/env.sh` по-прежнему требует свежий `Dev/Code` для active — защита от
старого компилятора в ветках, не перебазированных на этот коммит.

**Сборка и запуск.** Выбор — ключ `--kernel std|active` (по умолчанию `std`), его читает `tools/env.sh` и вырезает из аргументов,
поэтому он действует у `build64.sh`, `build32.sh`, `go64.sh`, `compile32.sh`, `test.sh`, `test32.sh`, `unit.sh`, `run64.sh` и
остальных сценариев, подключающих `env.sh`; то же — переменная `BB_KERNEL=active`; `--active` — короткая форма.

| | std (по умолчанию) | active |
|---|---|---|
| amd64, установка | `.work/BB64LIN` | `.work/BB64LIN-active` |
| i386, установка | `build/BB32LIN` | `build/BB32LIN-active` |
| фильтры | `Mod64`, `Mod` | `Mod64Active:Mod64`, `ModActive:Mod` |

`BB64INSTALL` и `BB32INSTALL` по-прежнему перекрывают каталоги. Запуск: `tools/run64.sh --active` (консоль), `tools/run64.sh --gui
--active` (окно `blackbox` из установки active). Установки независимы: свои `Code`/`Sym` и свои исполняемые файлы (ядро линкуется
в `blackbox` и `blackbox-console`); переключение при запуске — выбор установки.

**Совместимость.** Интерфейс `Kernel` и `LinKernel` варианта active — надмножество std: те же экспортируемые объекты с теми же
отпечатками, плюс добавленное. Модуль, собранный против std, загружается и на active. Обратное неверно: модуль, использующий добавленные
экспорты, на std не загрузится — при загрузке `Kernel` без нужного экспорта получится обычная ошибка загрузчика
(`objNotFound`; на этом шаге не воспроизводилось: активного ядра с лишними экспортами ещё нет), а модуль, собранный только в active, — «code file for X not found», когда в std-установке нет его `.ocf`
(проверено: `System_devNoSuchMod.Show` → `command error: code file for System_devNoSuchMod not found`). Подсистемы только для active:
всё, что импортирует `Tasks`, `Taskarch` или `Monitors` (по грубому счёту импортов: `Async`, большая часть `Demo`, часть `Actor`, `Kv`,
`Raft`, примеры `Obx` на задачах и каналах); точный список строит шаг 2. Не зависят от ядра Active: `Cas`, `Crypto`, `Gl3d`, `Unit`,
`Std`, `Dev` и прочие.

**Сверка интерфейсов — `tools/check-kernel-superset.sh [--world 64|32]`.** Компилятор уже сверяет новый символьный файл со старым:
отпечаток каждого экспортируемого объекта лежит в `.osf`, а перекомпиляция поверх готового `.osf` печатает «is no longer in symbol
file» (экспорт пропал), «is redefined» (отпечаток изменился), «is new in symbol file» (добавлено). Сценарий копирует установку std во
временный каталог, компилирует туда `Kernel` и `LinKernel` из вариантов active и читает журнал. Красный — если есть «no longer» или
«redefined»; «new» допустимо. Пока оба ядра — один файл, сверка зелёная без замечаний; при убранном экспорте `Time` в копии
дерева — красная («Time is no longer in symbol file»). Браузер интерфейса (`DevBrowser`) отпечатков не показывает, а свой разбор
`.osf` дублировал бы компилятор — поэтому выбран журнал компилятора.

**Проверка механизма — `tools/test-kernel-variants.sh [--world 64|32|all]`.** Модуль `System_devVariantProbe` лежит в `System_dev/Mod`
(печатает `variant: std`), `System_dev/Mod64Active` и `System_dev/ModActive` (печатают `variant: active`). Сценарий собирает обе
установки, компилирует пробу в каждую, запускает и требует своё значение; затем запускает сверку интерфейсов на дереве как есть (зелёная)
и на копии с убранным экспортом `Time` (красная).

**Тесты.** `tools/test.sh` и `tools/test32.sh` принимают `--kernel`; без ключа — std, как раньше.

## Рассмотренные варианты

- **Один фильтр без цепочки: `Mod64Active` с откатом сразу на `Mod`.** Не годится: у amd64 active промежуточный слой `Mod64` держит
  почти всё (`Taskarch`, `Int64`, `Files64`, …), откат на `Mod` подставил бы i386-версии.
- **Копия дерева или наложение каталогов скриптом сборки.** Дерево удваивается или собирается из ссылок в каждом сценарии, а
  `CompileSubs` и браузер исходников всё равно ищут через `Librarian`. Правка одной процедуры проще и обратно совместима.
- **Две ветки в git (std и active) вместо двух каталогов.** Нельзя собрать обе установки из одного чекаута и сверить интерфейсы;
  параллельные ветки расходятся на каждой правке общих модулей.
- **Переименовать модуль (`KernelActive`).** Ломает импорты `Kernel` во всех модулях; имя остаётся.
- **Свой разбор `.osf` для сверки.** Повторяет компилятор и расходится с ним при изменении формата.

## Следствия

- Шаг 1 не меняет ни одного файла ядра: `Mod*Active/Kernel.cp` нет, оба мира собираются из одного исходника, сверка зелёная.
- Прежние сценарии и `tools/worktree.sh` работают без изменений: по умолчанию std, пути прежние. `tools/test-win64.sh` берёт те же
  фильтры и каталог `build/BB64WIN-active` для active (не прогонялся: нужен wine).
- `tools/gui-world.sh` при active копирует тексты `Mod*Active` последними, поверх одноимённых.
- Эквивалентные вызовы в сценариях Windows и в `tools/fix-examples-win.sh` ещё на `Mod64` без цепочки.

**Шаг 2 — разделение (план).** std = ядро из `fixes` (оригинальное тело `Kernel.cp` плюс исправления), active = нынешнее `main-obx` плюс
`mtobx` (многонитевая куча). Порядок: (1) после влития `mtobx` перенести тела: `Kernel.cp` из `main-obx` в `Mod*Active`, в `Mod*` —
`github/fixes`; (2) выписать список подсистем только для active и не собирать их в std (в `DEFAULT_SUBSYSTEMS` и в списки
`build64.sh`/`build32.sh` по ключу ядра); (3) прогнать `tools/check-kernel-superset.sh` — интерфейс active обязан остаться надмножеством;
(4) разнести тесты: `tools/tests.txt` и `test32.sh` получают столбец «ядро» — модули только для active не гоняются на std;
(5) CI — две установки; (6) перепаковать `dev0Linux` (`tools/pack-dev0-linux.sh`).

**Крючки в основном ядре на будущее** (по разбору docs/kernel-hooks-study.md; цель — оставить в std минимум, который даёт активному
ядру запускаться расширением, а не подменой). Пять крючков:

1. `StackHooks` — `CurrentTop`, `ScanSleeping`, `ModuleBusy`, `OwnsPC` плюс `ScanRange`: сборщик видит спящие стеки, выгрузка модуля
   проверяет кадры задач;
2. `GetTrapState` / `SetTrapState` — решение о фатальности трапа на стеке задачи (при этом `tryCount` привязать к признаку стека
   задачи, а не отменять фатальность трапа на главном стеке);
3. `Platform.GetTryContext` / `SetTryContext` / `TryShared` — контекст `Try` на стеке.

Когда крючки лягут в `Mod*` ядро-std, `Tasks` можно будет ставить расширением на оригинальное ядро, а `Mod*Active` сократится до
многонитевой кучи и прочего, чего крючками не сделать. BSD (`Fbsd`, `Obsd`, `Nbsd`) — потом: наследуют пустые методы платформы, для
каждой системы около 30 строк по образцу `LinKernel`.

## Не установлено

- Запуск на Windows (`Win/Mod64Active`) и сборка Windows для active не проверялись.
- Список подсистем только для active получен грубым счётом импортов, не разбором компилятором.

## Источники

- Dev/Mod/Librarian.cp (`GetSpec`), Dev/Mod/CPT.cp (`FPrintErr`, `Export`), tools/env.sh (`set_kernel`).
- tools/test-kernel-variants.sh, tools/check-kernel-superset.sh, System_dev/Mod/VariantProbe.cp.
- docs/kernel-hooks-study.md (ветка `hooks-study`), FIXES.md (ветка `fixes`).
- Решение владельца 02.12.2026.

## Шаг 2: разделение (сделано 02.12.2026)

**Тела.** std — ядро из `github/fixes` (ed84f9af): `System/Mod/Kernel.cp`, `System/Mod64/Kernel.cp`, `Lin/Mod/Kernel.cp`,
`Lin/Mod64/Kernel.cp`, `Win/Mod64/Kernel.cp` взяты оттуда без изменений. active — прежние тела `main-obx` (с многонитевой кучей, ADR 0065)
в `Mod*Active/Kernel.cp` (git mv — история сохранена). Интерфейс active остаётся надмножеством std: `tools/check-kernel-superset.sh`
зелёный в обоих мирах.

**Только для active — только цепочкой поиска (решение владельца 02.12.2026, список `ACTIVE_ONLY_SUBS` убран).** Правило для любой подсистемы
(пример — `Crypto`): общее лежит в `<Sub>/Mod`, версия модуля для active — в `<Sub>/ModActive` (переносимая) или `<Sub>/Mod64Active`
(только amd64) и заслоняет **только этот модуль**; остальные берутся из `Mod`. Модуль, которого в `Mod` нет, видит только active.
Подсистема целиком только для active — это подсистема, у которой `Mod` нет вовсе: `Async`, `Robust`, `Kv`, `Actor`, `Raft`, `Demo` и
примеры `Obx` на задачах и акторах (`Obx/Mod64Active`), `Gl3d/ModActive/City0Gui.cp`. Деление на переносимое и amd64 сохранено:
бывшее `Mod` → `ModActive`, бывшее `Mod64` → `Mod64Active`. Исключение — модули Windows (`AsyncWinSock`,
`DemoFixCFloatWin*`) и общие демо без задач (`DemoMD5`, `DemoParameters`, `DemoExternalVariable`): они в `Mod64` — на Linux их по-прежнему не собирают
обходом, на Windows находят по имени. System: `System/ModActive/{Tasks,Taskarch,Poller}.cp`, `System/Mod64Active/Taskarch.cp`; Lin:
`Lin/ModActive/{Pace,Console,Init}.cp`, `Lin/Mod64Active/{Native,Threads}.cp` (`Console` и `Init` — версии, которые зовут `Poller` и `LinPace`;
в `Lin/Mod/` лежат одноимённые файлы из fixes и заслонены только на active). Остальные общие модули (`Files`, `Services`, `Loop`, `Libc`, ...)
остались одним файлом.

**Перечень модулей подсистемы при сборке.** До этого `CompileSubs` строил его только по `<Sub>/Mod`; модуль, которого там нет, и целая
подсистема в `ModActive` были бы невидимы. Теперь `DevLibrarian.ActiveDir(i, dir)` отдаёт каталоги цепочки, имя которых оканчивается на
`Active`, а `DevCompiler`/`DevCompiler64` (`MakeSubsystem`) обходят `<Sub>/Mod` и затем эти каталоги: перечень — их объединение, модуль,
найденный дважды, собирается один раз, исходник выбирает цепочка (`GetSpec`). Обычный `Mod64` по-прежнему не обходится (как раньше: модули
только из него — Windows-файлы, `Kernel64` — собираются по имени). Следствие для скриптов: `build64.sh` и `build32.sh` зовут один `CompileSubs` на все
подсистемы (порядок по импортам даёт сам обход), без списков и особых случаев; std получает пустые `Async`, `Actor` и т. д. Проверка правила —
подсистема-проба `Kprobe_dev` (`Mod/A.cp`, `ModActive/A.cp`, `ModActive/B.cp`) в `tools/test-kernel-variants.sh`: std видит `A` из `Mod` и не видит `B`, active
видит обе active-версии. Правка Dev требует перепаковки `dev0Linux` (сделана: B=C=D).

**Защита от старых `.ocf`.** Полная сборка (`build64.sh` без списка подсистем, `build32.sh` всегда) начинает с чистой установки: `.ocf` и
`.osf` подсистем, которых это ядро не видит, не переживают пересборку, и std поверх старой active-установки не даёт ложного зелёного.
Частичная сборка (`build64.sh System Lin`) по-прежнему идёт поверх готовой.

**Цепочка amd64 уточнена: `Mod64Active:ModActive:Mod64:Mod`.** Переносимые модули только для active (Tasks, Poller, Pace) лежат в
`ModActive` и должны быть видны и амд64-сборке; поэтому `ModActive` стоит перед `Mod64`. Опасность — i386-файл из `ModActive`, у которого есть
amd64-пара в `Mod64`, заслонил бы её: `tools/test-kernel-variants.sh` проверяет, что у каждого такого файла есть пара в `Mod64Active`
(сейчас это только `Kernel.cp`). Для i386-компиляции переносимых модулей `Mod64` фильтр active — `Mod64Active:Mod64` (`MOD64P_FILTER`),
иначе `LinThreads` и `LinNative` не находятся.

**Тесты.** `tools/tests.txt` получил шестую колонку «ядро»: `active` — модуль гоняется только на active (все `Async_dev*`, `Actor_dev*`,
`Raft_dev*`, `Kv_dev*`, `Demo_dev*`, тесты задач и ядра `System_dev*`, примеры `Obx` на задачах и акторах). `tools/test.sh` и
`tools/test32.sh` пропускают такие модули на std; `test32.sh` не компилирует для std служебные модули задач. На std остаются: `Unit`, `Check`,
`Dev_dev*` (компилятор), `Lin_devFiles`, `Cas`, `Crypto`, `System_devInt64`. Прогоны с нуля (`build64.sh --clean`, `build32.sh --clean`):
std 38 из 38 (amd64) и 35 этапов (i386), active — см. отчёт ветки. Стоит помнить: std-установка поверх старой active-установки без
`--clean` даёт ложные зелёные (старые `.ocf` подсистем Actor остаются на диске); прогон std — всегда на чистой установке.

**Сверка интерфейсов после разделения.** Зелёная в обоих мирах с одним исключением: тип `Kernel.Platform` («is redefined»). Это расширяемая запись,
которую наследуют только модули платформы (`LinKernel`, `WinKernel`); active добавил ей методы (память стека, контекст `Try`), отпечаток
типа изменился. Модуль платформы всегда идёт в паре с ядром своего варианта, клиентов `Platform` нет, поэтому `tools/check-kernel-superset.sh`
допускает `redefined` только для имён из `KERNEL_SUPERSET_ALLOW` (по умолчанию `Platform`); любое иное изменение, пропавший экспорт — красное.
Остальное — 21 новый экспорт active (`Stack`, `StackDesc`, `StackOf`, `SwitchSave`, `SwitchRestore`, `Threads`, ...), допустимо.

**Не сделано / открыто.** Windows — см. раздел «Windows» ниже. Крючки в основном ядре (раздел выше) — следующий шаг: их появление в std позволит ставить `Tasks` расширением. BSD — потом.

## Windows (сделано 02.12.2026)

**Раскладка.** Те же правила, что у Linux. Цепочка поиска std — `Mod64`; active — `Mod64Active:ModActive:Mod64` (и затем `Mod`, как всегда):
`ACTIVE_MOD64_FILTER` в `tools/env.sh` одна на Linux и Windows. Ядро: `Win/Mod64/Kernel.cp` (модуль `WinKernel`, из fixes) — std,
`Win/Mod64Active/Kernel.cp` — active. `Kernel` — общий с Linux: `System/Mod64/Kernel.cp` и `System/Mod64Active/Kernel.cp`.
Windows-особые модули, зависящие от задач (`Tasks`), — только для active:

| Было | Стало | Заметка |
|---|---|---|
| `Async/Mod64/WorkWin.cp` (`AsyncWorkWin`) | `Win/Mod64Active/AsyncWork.cp` (**`WinAsyncWork`**) | пул нитей `CreateThread`; делегат фасада `AsyncWork` (`Dialog.Call("WinAsyncWork.Install")`) |
| `System_dev/Mod64/WinTasks.cp` | `System_dev/Mod64Active/WinTasks.cp` | тест задач на Windows |
| `Async_dev/Mod64/WinWorkers.cp` | `Async_dev/Mod64Active/WinWorkers.cp` | тест пула нитей |

Остались там, где были: `Async/Mod64/WinSock.cp` (`AsyncWinSock`; задач не касается), `Demo/Mod64/FixCFloatWin*.cp` и общие демо.

Почему `WinAsyncWork` лежит в `Win`, а не в `Async/Mod64Active`: обход `CompileSubs` берёт модули всех каталогов цепочки, оканчивающихся на
`Active`. Linux-сборка зовёт `CompileSubs Async` и подхватила бы Windows-модуль, который не собирается без `WinApi` (проверено: «symbol file of
imported module not found» на `AsyncWorkWin`). Подсистема `Win` на Linux не собирается вовсе, так что модуль там невидим. Цена — имя
`WinAsyncWork` вместо `AsyncWorkWin`: файл `Win/Mod64Active/AsyncWork.cp` ищется по имени модуля (подсистема `Win`, остаток `AsyncWork`).
Остальные Windows-подсистемы (`Mdi` и т. п.) задач не используют.

**Установки.** std — `build/BB64WIN`, active — `build/BB64WIN-active`; выбор `--kernel std|active` у `tools/test-win64.sh` и `tools/fix-examples-win.sh`
(`env.sh` отдаёт цепочку). Состав `@Win`-обхода: std — `Win System Std Cons Text Fig Form Dev Comm Cas Obx Xhtml Sql Paket`;
active — то же без `Obx` (его `Mod64Active` — примеры на акторах, подсистем `Actor` и `Async` в Windows-обходе нет: `Async` целиком собрать нельзя,
в нём `AsyncWorkLin`). Перед обходом `Win` active собирает `AsyncWork` и `AsyncWinSock` вызовом `CompileThis` (с импортами до `Dialog`):
`WinAsyncWork` импортирует их, а обход `Win` идёт раньше `Async`.

**Тесты.** `tools/tests-win.txt`: `<модуль>|<marks>|<итог>|<модули для компиляции>|<ядро>`; колонка «ядро» берётся из `tools/tests.txt`, если модуль там есть
(`Async_devStm` — active), иначе из пятой колонки файла (`System_devWinTasks`, `Async_devWinWorkers` — active). std: `Unit_devMain`, `Dev_devOpenArr`,
`Dev_devPtrInit`; active — они же и `System_devWinTasks`, `Async_devWinWorkers`, `Async_devStm`. Прогон под wine с нуля (`build/BB64WIN*` стёрты): std 3 из 3,
active 6 из 6. База до правок (чистый da800981, `tools/test-win64.sh` как есть, и std, и `--active`): 0 из 6 — после разделения `Tasks`, `Taskarch` и
`Async` лежат в `*Active`, и сценарий их не находил («file Taskarch.odc not found»; `--active`: ошибка `ObxActor0` в обходе `Obx`).

**Сверка интерфейсов.** `tools/check-kernel-superset.sh --world win` копирует `build/BB64WIN` (std), компилирует в копию `Kernel` и `WinKernel` из цепочки
active и применяет то же правило (`Platform` — допустимое исключение): зелёная, 19 новых экспортов. Проба механизма `tools/test-kernel-variants.sh` Windows не
охватывает (нужна установка под wine); сверка — отдельным вызовом.

**Не сделано.** GUI-приложения Windows (`blackbox.exe`, `blackboxMDI.exe`) под wine для active не собирались и не запускались — прогоны консольные.
Примеры `Obx` на задачах и акторах в Windows-мире active не собираются (нужен Windows-обход `Actor`/`Async` без модулей Linux).

## Дополнение: три разреза выбора файлов и точное правило `@sel` (02.12.2026)

Файл модуля выбирается по трём независимым разрезам, у каждого свой механизм (решение владельца 02.12.2026, «минимальный вариант»):

| Разрез | Механизм | Пример |
|---|---|---|
| платформа ОС | суффикс `__<Платформа>` в имени и ключ `@<Платформа>` при `CompileSubs` | `Chmod__Lin.cp`, `TCP__Win.cp`; `@Lin`, `@Win`, `@Fbsd`, `@Nbsd`, `@Obsd` |
| битность | каталоги `Mod` / `Mod64` | `Lin/Mod64/Kernel.cp` |
| тип ядра | каталоги-варианты `ModActive` / `Mod64Active` (цепочка фильтра `DevLibrarian`) | `System/Mod64Active/Kernel.cp` |

**Правило `@sel` (`Dev/Mod/Compiler.cp` и `Compiler64.cp`, `MakeSubsystemDir` → `Selected`).** Имя файла без `__` берётся при любом `sel`.
Имя `<Модуль>__<суффикс>` берётся, только если суффикс (всё после первого `__`) РАВЕН `sel`. Прежнее правило брало файл, суффикс которого
лишь НАЧИНАЛСЯ с `sel` (`Strings.Find(..., select, pos + 2) = pos + 2`): `@Lin` брал `<Модуль>__LinActive`, `@Win` — `<Модуль>__WinActive`,
то есть варианты ядра, закодированные в суффиксе, протекали в обход платформы; из-за этого в ветке `win2k` пришлось переименовать
`AsyncWorkWin` в `WinAsyncWork`. Суффикс платформы теперь не должен быть началом другого суффикса и не обязан избегать общих префиксов.
Выбор по `sel` касается только платформенного суффикса; тип ядра суффиксом не кодируется — для него каталоги-варианты.
`DevLibrarian.GetSpec` суффиксов `__` не разбирает (имя модуля берётся целиком), правки там не нужно.
Тест: `Dev_devSelect` (`tools/tests.txt`), красный на прежнем правиле (`Win` брал `WinActive`).
`Selected` экспортирован из `DevCompiler` и `DevCompiler64`; в мире amd64 `DevCompiler` — заглушка, тест идёт через `DevCompiler64`.

**Crypto.** Пакет `Crypto` есть только в `main-obx` (в `main` его нет); файлов под разные ядра в нём нет (разрез битности — `Crypto/Mod64/Arch.cp`
рядом с `Crypto/Mod/Arch.cp`), поэтому крючки (`SetHooks`) не вводились.

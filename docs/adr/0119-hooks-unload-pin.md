# 0119. Хуки без CLOSE: снятие в CLOSE или закрепление модуля (`Kernel.PinMod`)

Статус: принято (решения исполнителя по поручению владельца от 06.12.2026; ветка `hooks`). Закрывает опись ADR 0116
(пункт 1 очереди «Статус плана на 06.12»). Ядра: все четыре (`System/Mod`, `Mod64`, `ModActive`, `Mod64Active`).

## Контекст

`Kernel.UnloadMod` зовёт `CLOSE` только при `refcnt = 0` и ничего не знает о том, что модуль поставил в чужих модулях.
Модуль, который в теле положил в чужую переменную процедуру или объект-хук своего типа и не снял их в `CLOSE`, после
выгрузки оставляет там указатель в освобождённый код (процедурная переменная) или объект с описателем выгруженного
модуля (надгробие держится, код — нет). Для `Web*` это закрыл ADR 0116 (сторож выгрузки). Остальные модули фреймворка
и хоста — `Views`, `Std*`, `Lin*`, `Win*` — оставались: опись 0116 только перечислила их.

Выгрузка такого модуля случается, когда его никто не импортирует (`refcnt = 0`): листья оболочки (`StdDebug`,
`StdFilesBrowser`, `StdMenus`), модули хоста, загруженные по имени, горячая замена хоста или оболочки.

## Решения

Каждый модуль описи — одно из двух:

1. **Хук снимается в CLOSE** — когда без хука система работает (хук необязателен или есть значение по умолчанию):
   - `StdDebug`: `Kernel.InstallTrapViewer(NIL)` (прежнего обработчика ядро не отдаёт, по умолчанию `NIL`);
   - `StdFilesBrowser`: `Dialog.SetStdGetHook(NIL)` (прежнего хука `Dialog` не отдаёт; без хука отвечает трап 100 — не
     вызов выгруженного кода);
   - `StdMenus`: `Install` (команда, не тело) ставит каталог в `StdMenuTool` и **повторяющееся** действие `Services`
     (`Do` ставит себя заново каждый тик — после выгрузки звало бы освобождённый код вечно). CLOSE снимает действие
     (`Services.RemoveAction`) и каталог (новая `StdMenuTool.UnsetDir(d)`: снимает, только если текущий каталог — `d`;
     `SetDir` не принимает `NIL`, а прежнего каталога нет);
   - `StdDocuments`: CLOSE зовёт `Uninstall` (возвращает `Documents.stdDir`, как и в команде).
2. **Модуль закрепляется** — когда хук обязателен для работы системы и вернуть прежний нечем (загрузчик, хуки диалогов,
   каталоги файлов и шрифтов, платформа ядра, оболочка окон). Новая процедура ядра
   `Kernel.PinMod(name, why)` — вызов из тела: `UnloadMod` отказывает в выгрузке при `refcnt = 0` (раньше любой
   проверки и без вызова CLOSE) и печатает `Kernel.UnloadMod: module is pinned, not unloaded: <имя>: <что висит>`.
   `Kernel.PinReason(mod, why)` — закреплён ли модуль и причина. Таблица — 64 места в самом ядре, без выделений и
   без модуля-посредника: `StdLoader` и `LinKernel` скомпонованы в исполняемый файл и импортировать новый модуль не
   могут. Вместо `Kernel.AddUnloadGuard` (8 мест, только active) — потому что модули `Std*`, `Lin*`, `Win*` общие для
   обоих ядер, а сторож есть лишь у active.

Закреплены (тело модуля): `Views`, `StdDialog`, `StdLoader`, `StdStdCFrames`, `StdColorDialog`, `StdInterpreter`,
`StdWindows`, `Documents`, `Loop`, `ConsFonts`, `ConsLog`, `ConsWindows`, `MdiShowHook`; хост — `LinDates`, `LinDialog`,
`LinIntDialog`, `LinFiles`, `LinFiles64`, `LinFonts`, `LinGui`, `LinInit`, `LinKernel`, `LinLang`, `LinPorts`,
`LinMechanisms`, `LinRegistry`; `WinDates`, `WinDialog`, `WinIntDialog`, `WinFiles`, `WinFiles64`, `WinFonts`, `WinGui`,
`WinInit`, `WinBackends`, `WinWindows`, `WinCFrames`, `WinMechanisms`, `WinPictures`, `WinPrinters`, `WinConsole`,
`WinShowHook`. Все варианты исходников модуля (`Mod`, `Mod64`, `Mod64Active`, `ModActive`).

Закрепление не мешает завершению процесса: `Kernel.Cleanup` зовёт CLOSE всех модулей независимо от закрепления, а CLOSE
закреплённых нет. Модуль, который импортирует закреплённый, выгружается как раньше (его выгрузка уменьшает `refcnt`
закреплённого, но тот остаётся).

## Дополнение к описи (хуки из команд и `Services.DoLater` вне тела)

Скрипт по всем `Mod*` (вызовы `Set*`/`Install*`/`Register*`/`DoLater`/`PushTrapCleaner` чужих модулей из любой
процедуры, не только из тела; `tools`-скрипта в репозитории нет, разовая проверка 06.12.2026).

**Команды и процедуры, ставящие хук:**

| Модуль | Процедура | Что ставит | Итог |
|---|---|---|---|
| `StdMenus` | `Install` | каталог `StdMenuTool`, повторяющееся действие | CLOSE снимает оба |
| `StdDocuments` | `Install` | каталог `Documents.SetDir` | CLOSE зовёт `Uninstall` |
| `StdDialog` | `SetViewHook` | `Views.SetViewHook` | закреплён |
| `ConsLog` | `Open` (и тело) | `Log.SetHook`, `Dialog.SetShowHook` | закреплён |
| `WinCFrames` | `Install` (из тела) | `StdCFrames.SetDir` | закреплён |
| `LinFonts` | `InstallDir` (и тело) | `Fonts.SetDir` | закреплён |
| `Loop` | `Start` | `Kernel.InstallCleaner` | закреплён |
| `StdConfig` | `SetupWorkspace` | зовёт `StdWindows.SetBackendDir` с каталогом `WinBackends` | свой код не ставит; каталог — закреплённого `WinBackends` |
| `DevLibrarian` | `NewLibrarian` | `Librarian.SetLib` (объект своего типа) | **не сделано**: правка `Dev/Mod` требует пересборки `dev0Linux` |
| `DevDebug`, `StdDebug` | `Do` | `Kernel.SetTrapGuard` | флаг, кода нет |

`Kernel.PushTrapCleaner` (`Controllers.SetCurrentPath`, `Stores.BeginCloning`, `Documents.Print`, `Services.Exec`,
`DevCommanders.Execute`, `StdLinks.CallCmd`, `WinCFrames.HandleMouse`) ставится на время вызова и снимается на выходе из
него; висячим становится только при трапе в самой выгружаемой процедуре — отдельного случая нет.

**Действия `Services.DoLater` вне тела** (по модулям; при выгрузке модуля с ожидающим действием тик вызывает освобождённый
код): разовые — `DevHeapSpy`, `DevInspector.Do`, `LinDialog.RunExternalAndCallback`, `LinFileDrops.Do`,
`OleClient.OnUIDeactivate`, `PaketHttp.Send/Do`, `SqlDB.NotifyLater/Do/Put`, `StdDocuments.HandleCtrlMsg`,
`StdFolds.Do/InitMod`, `StdGrids.*`, `StdScrollers.*`, `StdStdCFrames.*`, `StdTabFrames.UpdateFrame`, `StdWindows.Do`,
`WinBackends.Do`, `StdDebug.Trap`, `DevDebug.Trap`; **повторяющиеся** (действие ставит себя заново) — `Controllers`
(опрос, `tickInterval`), `Windows` (`wait`/`check`), `Controls`, `Clocks`, `Folds`, `Grids`, `StdCFrames`, `Tables`,
`DevInspector`, `StdWindows`, `StdMenus` (закрыт). Это отдельный класс: не хук в чужом модуле, а очередь `Services`.
**Не сделано**: общий механизм — `Services` снимает действия модуля при его выгрузке (`UnloadMod` зовёт хук по модулю).
Закрыт только повторяющийся `StdMenus`. Большинство этих модулей закреплены или имеют импортёров.

## Порча и тесты

Порча: модуль без CLOSE выгружен — слово в переменных другого модуля указывает в освобождённый код, глобальный указатель
чужого модуля ведёт на объект с описателем выгруженного модуля.

- `System_devHooks` (2, proc, оба ядра): загружает `StdDebug` и `StdFilesBrowser` по имени, выгружает, обходит
  переменные всех загруженных модулей (слова в диапазоне кода выгруженного, глобальные указатели на объекты с типом
  выгруженного модуля). Красный на базе до правки (оба: `выгрузка не оставила висячего хука`), зелёный после.
  `StdMenus` в консоли не грузится (нужны `StdCFrames` оболочки) — его CLOSE проверяется описью и ревью, не выгрузкой.
- `System_devPins` (3, proc, оба ядра и wine): `Kernel.PinMod` — закреплённая мишень остаётся загруженной, её CLOSE не
  звался, причина доступна; положительный контроль — без закрепления выгружается, CLOSE отработал;
  `TestProcInventory` — каждый загруженный в этом мире модуль из описи либо имеет CLOSE, либо закреплён (Win-модули — в
  прогоне под wine, Lin — в Linux). Новый символ `Kernel.PinMod` в тесте — на базе это ошибка компиляции, не
  поведение (честно отмечено; поведенческий красный дают `System_devHooks`).

## Не сделано

- Общий механизм для действий `Services.DoLater` модуля при выгрузке (см. выше).
- `DevLibrarian.SetLib` (правка `Dev/Mod` — отдельным шагом с `tools/pack-dev0-linux.sh`).
- `Win/Mod` (i386) собираются только `Win/Mod64*`-цепочками тестов: правки i386-вариантов `Win*` той же строкой
  `Kernel.PinMod` не компилировались (`dev0Linux` не собирает Windows i386).
- Выгрузка `StdMenus` в тесте (консоль не грузит модуль); `StdStdCFrames`, `StdWindows` и др. закреплены, а не сняты:
  вернуть прежний нечем.
- Закрепление не отменяется; перезагрузка закреплённого модуля хоста — только перезапуском процесса.

## Последствия

- Модуль, ставящий хук в теле, обязан либо снять его в CLOSE, либо закрепить себя; `System_devPins.TestProcInventory`
  ловит загруженный модуль из описи без того и другого (новый модуль — дописать в список теста).
- `Kernel` получил `PinMod` и `PinReason` (все четыре ядра; сверка интерфейсов — `tools/check-kernel-superset.sh`).

# 0093. Общий модуль `Os` ниже всех подсистем: часы, окружение, процессы, файлы, TCP

Статус: принято (решение владельца от 04.12.2026; ветка `os`). Имена делегатов `LinOs`/`WinOs` и перенос `LinThreads`/`LinNative` в `Lin/ModActive` (п. 5, 6) владелец согласовал 04.12.2026. Продолжает ADR 0085 (Windows x64 на новом ядре).

## Задача

После ADR 0085 платформенный код ядра active жил в двух фасадах: `WebOs` (Web: время, `TCP_NODELAY`, файлы для
`WebStatic`) и `ActorVOs` (акторы: память, нити, замки, откат после трапа и заодно часы, окружение, процессы, файлы
журнала, TCP). Kv, Obx, Async и тесты брали часы и файлы из `ActorVOs`, хотя акторы им не нужны; веб держал свою
копию тех же вызовов. Владелец решил вынести общее в один модуль ниже всех подсистем.

## Решение

1. **`Os` — фасад в `System/ModActive/Os.cp`** (только ядро active, как `Tasks` и `Poller`). Тот же приём, что у
   `ActorVOs` и `CommTCP`: абстрактная запись `Os.Hook`, делегат грузится телом модуля по `Dialog.platform` и ставит себя
   через `Set`; вызов — `Os.hook.X(...)`, без выделений в куче (кроме `ProcLaunch`).
2. **В `Os` — общие процедуры (38 методов):** часы (`Time` в секундах, `NowMs`, `NowNs`, `SleepUs`); окружение и
   процесс (`RssKb`, `EnvInt`, `EnvStr`, `TempDir`, `SelfExe`); процессы (`ProcLaunch`, `ProcAlive`, `ProcKill`); файлы с
   позицией (`MakeDir`, `FOpen`, `FOpenRead`, `FClose`, `FWriteAt`, `FReadAt`, `FLength`, `FSync`, `FSyncData`,
   `FSyncDir`, `FRename`, `FRemove`); файлы подряд с путём UTF-8 для `WebStatic` (`Stat`, `Open`, `Create`, `Seek`,
   `Read`, `Write`); TCP (`NoDelay`, `NetListen`, `NetConnect`, `NetAccept`, `NetSend`, `NetRecv`, `NetClose`,
   `NetPoll`, тип `PollItem`, `evIn`/`evOut`).
3. **В `ActorVOs` остаются** память вне кучи (`Map`, `Unmap`), нити (`Start`, `Join`, `Yield`, `BlockSignals`), замок и
   условная переменная, откат после трапа (`Guard`, `Unwind`, `SetTrap`). Модули, которым нужно и то и другое, импортируют
   `VOs := ActorVOs, Os`.
4. **`WebOs` удалён.** Его `Close` слит с `FClose` (тот же `close`/`CloseHandle`, `FClose` ещё пропускает `fd < 0`),
   `MakeDir` с путём `SHORTCHAR` — с `MakeDir` с путём `CHAR` (путь переводится в UTF-8 внутри). Остальные вызовы
   перенесены как были.
5. **Делегаты — `LinOs` и `WinOs`, а не `Os__Lin` и `Os__Win`.** Имя модуля делит на подсистему и файл
   `Librarian.SplitName` (и `DevLibrarian`, и загрузчик): `Os__Lin` дало бы подсистему `Os__` и файл `Lin`; у
   однословного модуля `System` вариант с `__` невозможен без правки загрузчика в упакованном `dev0Linux`. Поэтому
   делегат — модуль платформенной подсистемы, как `LinKernel`/`WinKernel`:
   - `Lin/Mod64Active/Os.cp` — amd64 (`stat`, `time_t` = `LONGINT`);
   - `Lin/ModActive/Os.cp` — i386 (`__xstat64`, `time_t` = `INTEGER`; на amd64 его заслоняет `Mod64Active`);
   - `Win/Mod64Active/Os.cp` — Windows x64.
6. **`LinThreads` и `LinNative` переехали из `Lin/Mod64Active` в `Lin/ModActive`.** Они переносимые (импортируют только
   `SYSTEM`) и нужны `LinOs`, который на i386 компилируется обходом подсистемы Lin. Раньше `build32.sh` собирал их
   отдельным `CompileThis` с фильтром `Mod64` между двумя половинами `CompileSubs`; теперь мир i386 — один `CompileSubs`.

## Проверки

Поведение не меняется. Проверки `Actor_devVOs` про часы, окружение, файлы, процессы и TCP перенесены вместе с процедурами
в `System_devOs` (`System_dev/ModActive/Os.cp`); добавлены проверки файлов подряд (`Stat`/`Open`/`Seek`/`Read`/`Create`/
`Write`, `Time`) и `NoDelay`, которые раньше шли только через `Web_devServer`. `System_devOs` — в `tools/tests.txt`,
`tools/tests-win.txt` и в общем списке `tools/test32.sh` (вариант i386 `LinOs`).

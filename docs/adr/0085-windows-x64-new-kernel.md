# 0085. Windows x64: нити, акторы ActorV, журнал и энтропия на новом ядре

Статус: принято, в работе (части: ядро и нити, ActorV и журнал, сеть ActorVNetTcp, Crypto — готовы и проверены под wine 9.0; Web, Kv, Obx, Gl3d, Pace — нет).
Дата: 03.12.2026. Ветка `win` от `main-obx` (23bc6868). Решение владельца 03.12: новое ядро и наработки `main-obx` работают на Windows.

## Задача

До 03.12 под Windows собирались только `Win System Std Cons Text Fig Form Dev Comm Cas Xhtml Sql Paket` и задачи (`WinTasks`,
`WinAsyncWork`): подсистемы `Actor`, `Crypto`, `Kv`, `Web`, `Obx`, `Gl3d` и многонитевая куча ADR 0065 в Windows-мир не входили.
Причины в коде: `Kernel.ThreadReg` читает `fs:[0]` (TCB Linux), остановка нитей для сборщика идёт сигналом (`hookSignal`),
`ActorV` зовёт `LinThreads`, `LinLibc.mmap`, `sigsetjmp`, журнал — `open/lseek64/fsync`, энтропия — `/dev/urandom`.
Нужно было решить, где проходит граница платформы и как остановить нить без сигнала.

## Решение

- **Платформа — суффикс модуля, нить — приём CommTCP.** Фасад без платформенного кода и делегаты `__Lin`/`__Win`, которые
  фасад подгружает телом модуля по `Dialog.platform` и которые ставят себя вызовом `Set`. `ActorVOs` (`Actor/ModActive/VOs*.cp`):
  память вне кучи, нити, мьютекс и условная переменная, часы, окружение, файлы журнала, откат после трапа нити (`Guard`/`Unwind`/`SetTrap`).
  `CryptoOsRandom` (`Crypto/Mod/OsRandom*.cp`): `/dev/urandom` и `BCryptGenRandom`. Вызовы через `hook` (метод абстрактной записи): ни выделений,
  ни лишнего кода в горячем пути `ActorV`.
- **Ядро: нить опознаётся по TEB.** `Kernel.ThreadReg` — `gs:[30h]` при `winThreads`, иначе `fs:[0]`; `WinKernel` включает проверку
  нити и хуки при загрузке. Единственный новый экспорт — `Kernel.WinThreads(suspend, resume)`.
- **Остановка нити для сборщика на Windows — `SuspendThread` и `GetThreadContext`** вместо сигнала. Регистры нити копируются в запись реестра
  `thr[i].regs` и просматриваются сборщиком как корни (`ScanStack`), вершина стека — `Rsp` из контекста. Нить в выдаче из запаса (`busy`) возобновляется,
  остановка откладывается (`pending`) и выполняется нитью в конце выдачи (`StopSelf` -> `WinKernel.SignalThread`: свой контекст на стек, затем `Kernel.ThreadStopped`),
  как на Linux. `StartWorld` возобновляет приостановленные нити (`ResumeThread`).
- **Откат после трапа в `Receive` на рабочей нити (ADR 0079, надзор):** `Guard` снимает контекст `RtlCaptureContext`, векторный обработчик исключений `AddVectoredExceptionHandler`
  копирует снятый контекст в контекст исключения и возвращает `EXCEPTION_CONTINUE_EXECUTION` — тот же приём, что `WinKernel.WkRun/Catch`; прыжка из обработчика нет. Обрабатываются
  коды AV, недопустимая инструкция, деление на ноль (целое и вещественное), вещественные исключения; `Unwind` на Windows возвращается, поэтому вызывающий выходит сразу.
- **Файлы журнала:** `CreateFileW` с общим доступом и удалением, `SetFilePointerEx` + `WriteFile/ReadFile`, `FlushFileBuffers` (и `fsync`, и `fdatasync`), rename — `MoveFileExW`
  со сквозной записью (каталог не сбрасывается). Windows не заменяет открытый файл, поэтому `Compact` и `Rewrite` в `ActorVJournal` закрывают старый дескриптор на время rename и открывают заново
  (на Linux поведение то же).
- `WinNative` (`Win/Mod64Active/Native.cp`) — объявления kernel32, которых нет в `WinApi` (`OpenThread`, `SwitchToThread`, `CONDITION_VARIABLE`, файлы); `WinBCrypt` — `BCryptGenRandom`.

## Рассмотренные варианты

- **Два файла `V.cp` в `Lin/` и `Win/`.** Отвергнут: 3168 строк дублируются, правка исполнителя вносится дважды (довод ADR 0008 против двух ядер).
- **Остановка нити внедрением кода (подмена `Rip` на заглушку, как сигнал).** Отвергнут: нужна ассемблерная заглушка с сохранением всех регистров на стеке остановленной нити; приостановка со снятием контекста проще и
  проверяется под wine.
- **Копировать контекст остановленной нити на её стек ниже `Rsp`.** Отвергнут: страницы ниже `Rsp` могут быть сторожевой страницей стека, запись из чужой нити её сдвинет; регистры лежат в реестре ядра.
- **Откат только остановкой нити без продолжения.** Не понадобился: полный откат (`RtlCaptureContext` + контекст в обработчике) работает под wine, тесты надзора `Actor_devVPar` зелёные.

## Следствия

- `tools/test-win64.sh --kernel active` (15 модулей): `System_devWinThreadHeap` (новый; нити CreateThread делают NEW, главная нить собирает, 2/4/8 нитей, приход и уход нитей), `Actor_devV`, `VSup`, `VGrain`,
  `VPar` (нити, крадёт работу, надзор по трапу в `Receive`), `VJournal` (файловый журнал и хранилище), `Crypto_devOsRandom` (новый), `Crypto_devPRF`; в сборку Windows добавлена подсистема `Crypto`.
  Тесты `Actor_dev*` и `Stress` больше не импортируют `LinLibc`/`LinThreads` (переменные окружения, часы, сон — через `ActorVOs`).
- `BCryptGenRandom` под wine 9.0 при куске 64 КБ возвращает 0 и оставляет буфер нулевым; делегат берёт куски по 4 КБ (тест `Crypto_devOsRandom.TestBigChunk` был красным на 64 КБ).
- `tools/test-kernel-variants.sh` читает только первые 20 сообщений компилятора о символьном файле; «Time is no longer» должно попасть в них. Новые экспорты `Kernel` с именем меньше `Time` по алфавиту
  вытеснили бы его (проверка зеленела бы вхолостую): новое имя — после `Time` (`WinThreads`). Лимит 20 — свойство `Compiler`, не гейта.
- `ThreadReg` теперь процедура с проверкой `winThreads`, а не встроенная вставка: на горячем пути `NEW` в многонитевом режиме добавляется вызов и сравнение (замер — в «Не установлено»).
- GUI Windows (окно, GL, звук) и `Pace` на Windows не сделаны; `Web`, `Kv`, `Obx` под Windows не собирались.

## Сеть (03.12.2026)

`ActorVOs` получил TCP без ожидания: `NetListen`, `NetConnect`, `NetAccept`, `NetSend`, `NetRecv`, `NetClose`, `NetPoll` (IPv4, адрес — четыре байта в порядке сети в `INTEGER`, `PollItem` с `evIn`/`evOut`). Linux: `LinNet` и `poll`; Windows: `WinSock` (`WS2_32.dll`, `WSAPoll`, сокеты неблокирующие через `ioctlsocket`). `ActorVNetTcp` не знает ОС, адрес разбирает сам. Проверки: `Actor_devVOs` (9: память, нити, замок, условная переменная, трап, часы, файлы, TCP) и `Actor_devVNetTcp` (кадр между двумя проводами в одном процессе, обрыв) — зелёные на Linux и под wine.

## Web на Windows: решение владельца 03.12.2026 и разбор

Windows-сервер под нагрузкой не нужен, делаем проще: порт завершения (IOCP) не делаем. `Poller` на Windows — хук на `WSAPoll`, только сокеты; файлы `WebStatic` читаются синхронно. Что для этого нужно (не сделано, порядок работ):
1. Хук `Poller` для Windows: активный `Win/Mod64Active/Console.cp` (поверх `Win/Mod64/Console.cp`, как `Lin/ModActive/Console.cp`) ставит его через `Poller.SetHook`; реестр записей фиксированного размера, `Wait` — `WSAPoll` (без сокетов — `Sleep`), одноразовая регистрация, как у Linux-хука.
2. `CommTCP__Win`: `Stream.Handle` и `Listener.Handle` на Windows не реализованы (их читает `WebServer` как дескриптор для `Poller`); проверить `CommTCP__Win` на x64 под wine (`Comm_devFixes` в `tests-win.txt` нет).
3. Фасад `WebOs` с делегатами `__Lin`/`__Win` для того, что `Server` и `Static` берут из Libc: `time`, `TCP_NODELAY`, `stat` (размер, время, каталог), `open`, `lseek`, `read`, `close`.
4. Тесты `Web_dev*` берут `LinLibc` напрямую: перевести на `WebOs`/`ActorVOs`, затем добавить в `tests-win.txt`.
5. `WebClient` и `WebTls` — после п. 1–4 (`AsyncIO`, `Tasks`).

## Замер ThreadReg (03.12.2026, Linux, ядро active)

`System_devThreadRegBench`: 3 млн `NEW` малой записи при `Kernel.SetThreadCheck(TRUE)` (там `ThreadReg` зовётся на каждом `NEW`), лучший из 5 кругов, три прогона вперемешку. Процедура с проверкой `winThreads`: 65, 62, 80 нс; прежняя прямая вставка `fs:[0]`: 83, 137, 53 нс. Разброс прогонов (53–137 нс) больше разницы: заметной цены нет. Без проверки нити (`threadCheck` выключена) `ThreadReg` на `NEW` не зовётся совсем.

## Не установлено

- Работа на настоящей Windows (проверено только под wine 9.0); таймер `Sleep` на Windows даёт 1–15 мс вместо `usleep(100)`: пауза парковки нити длиннее, `timeBeginPeriod` не вызывается.
- `GetProcessMemoryInfo`: `RssKb` на Windows возвращает 0.

## Источники

- ADR 0008, 0047, 0065, 0070, 0079; `Win/Mod64Active/Kernel.cp` (`WkRun`, `Catch`); `System/Mod64Active/Kernel.cp` (`StopThread`, `WinThreads`).
- Прогоны 03.12.2026: `tools/test-win64.sh --kernel active --rebuild` — 15 из 15 под wine 9.0; после сети (`ActorVOs` Net, `WinSock`, `Actor_devVOs`, `Actor_devVNetTcp`) — 17 из 17.

# 0085. Windows x64: нити, акторы ActorV, журнал и энтропия на новом ядре

Статус: принято, в работе (части: ядро и нити, ActorV и журнал, сеть ActorVNetTcp, Crypto, Web целиком (Poller на WSAPoll, WebOs, статические файлы, клиент, TLS, WebSocket) и Kv, данные и часы Obx (Traffic, City) — готовы и проверены под wine 9.0; расчёт звука Gl3d — готовы и проверены под wine 9.0; Ants, окно и устройство звука Gl3d, Pace — нет).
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

Windows-сервер под нагрузкой не нужен, делаем проще: порт завершения (IOCP) не делаем. `Poller` на Windows — хук на `WSAPoll`, только сокеты; файлы `WebStatic` читаются синхронно. Порядок работ и итог (04.12.2026, пункты 1–4 сделаны, под wine 9.0 `Web_devHttp` 11, `Web_devServer` 17, `Web_devSse` 4 теста зелёные):
1. **Хук `Poller` для Windows — сделан.** Активный `Win/Mod64Active/Console.cp` (`WinConsole`, поверх `Win/Mod64/Console.cp`, как `Lin/ModActive/Console.cp`) ставит его через `Poller.SetHook`. Реестр — массив из 4096 записей фиксированного размера со списком свободных; регистрация одноразовая; заполненный реестр или дескриптор < 0 — немедленный `Ready` (ожидающий повторит действие и увидит ошибку сам). `Wait` — `WSAPoll` по всем занятым записям; без записей `Sleep` (`WSAPoll` с нулём сокетов на Windows отказывает). События `WSAPoll` (`POLLRDNORM|POLLRDBAND`, `POLLWRNORM`, `POLLERR|POLLNVAL`, `POLLHUP`) переводятся в `Poller.In/Out/Err/Hup`. stdin опрашивается срезами по 10 мс вместе с сокетами: канал — `PeekNamedPipe` (обрыв канала — конец ввода, объявляется один раз), консоль — `WaitForSingleObject`, файл — всегда готов. `Console.WaitInput` теперь идёт через `Poller.WaitConsole` (раньше на Windows возвращал TRUE сразу и главный цикл блокировался в `ReadLn`). Модуль зовёт `WSAStartup` сам (счётчик ссылок, другие модули зовут его же).
2. **`CommTCP__Win` — сделан.** `Stream.Handle` и `Listener.Handle` возвращают значение сокета (на Windows сокет — 32 значащих бита, `INVALID_SOCKET` даёт -1). Красный тест на Windows нашёл ещё одно расхождение: `WriteBytes` не закрывал поток на `WSAECONNRESET`/`WSAECONNABORTED`, как Linux-вариант после исправления А6 (`FIXES.md`); цикл «пока соединено — пиши» не кончался (`Comm_devFixes.TestProcWriteToClosedPeer`, 3,4 с и провал). Исправлено так же, как в `CommTCP__Lin`. `Comm_devFixes` разделён: А6 — платформенно-независимый `Comm_devFixes` (в `tests-win.txt`), А7 (сокет с номером от 1024; про `fd_set` Linux, открывает `/dev/null` через `LinLibc`) — `Comm_devFixesLin` (только Linux).
3. **Фасад `WebOs` — сделан** (`Web/ModActive/Os.cp`, `Os__Lin.cp`, `Os__Win.cp`; та же схема, что `ActorVOs`: делегат подгружается телом фасада по `Dialog.platform`): `Time`, `NoDelay`, `Stat` (вид, размер, время), `Open`, `Seek`, `Read`, `Close`, а для подготовки каталогов тестов `MakeDir`, `Create`, `Write`. Windows-делегат: `CreateFileW`, `ReadFile`, `SetFilePointerEx`, `GetFileAttributesExW`, `CreateDirectoryW`, `GetSystemTimeAsFileTime`, `setsockopt(TCP_NODELAY)`; путь UTF-8 переводится в UTF-16; дескриптор — значение `HANDLE` (32 значащих бита). `WebServer` и `WebStatic` больше не импортируют `LinLibc`/`LinNet`. Литералы шире 32 бит компилятор не берёт («number too large»): 2^32 и разность эпох собираются в `Init` делегата.
4. **Тесты `Web_dev*` — сделаны** для `Http`, `Server`, `Sse`: `Web_devServer` пишет файлы через `WebOs`, а не `LinLibc`; три теста добавлены в `tools/tests-win.txt`. `Web_dev*`, которые остались на Linux (`Bench`, `WsEcho`, `Scale`) — программы, а не тесты.
5. **`WebClient`, `WebTls`, `Ws*` — сделаны** (04.12.2026): правок кода не понадобилось (`AsyncIO`, `Tasks`, `Poller`, `CommStreams` платформенно-независимы). Под wine зелёные `Web_devClient` 10, `Web_devWs` 9, `Web_devWsServer` 11, `Web_devWsClient` 6, `Web_devWsTls` 3 (TLS 1.3 поверх `CommTCP__Win`), `Web_devWsActor` 1; `tools/test-win64.sh --kernel active` — 27 из 27.

Ловушка имени файла: модуль `WinSock` лежал в `Win/Mod64Active/WinSock.cp`, а компилятор ищет исходник импортируемого модуля по имени без префикса подсистемы (`Sock.cp`). `WinConsole` теперь импортирует `WinSock`, а сборка `CompileSubs` берёт `Console` раньше его, поэтому «sourcefile for WinSock not found». Файл переименован в `Sock.cp` (как `Native.cp` и `BCrypt.cp`). Модуль подсистемы `System` (`Poller`), который импортирует `WinConsole`, собирается в начале (`PRE` в `tools/test-win64.sh`).

## Kv на Windows (04.12.2026)

`KvLin` (`Kv/ModActive/Lin.cp`) переписан на файлы `ActorVOs` (`FOpen`, `FReadAt`, `FWriteAt`, `FLength`, `FSync`, `FClose`, `FRemove`) по образцу `ActorVJournal`: `libc` в нём больше нет, платформу даёт делегат. Поведение на Linux прежнее (права 0600, `fsync`); имя модуля историческое. Под wine 9.0 зелёные `Kv_devBasic` 12, `Kv_devTree` 7, `Kv_devCrash` 2, `Kv_devTasks` 5. Тесты пишут в `/tmp/kv-test.db`: под wine это `Z:\tmp`, на настоящей Windows каталога `\tmp` может не быть (не проверено).

## Obx на акторах: данные, время, окружение (04.12.2026)

Новый `ObxFile` (`Obx/Mod64Active/File.cp`): чтение подряд и запись файла данных через `ActorVOs`, плюс поиск файла от каталога процесса и от корня репозитория на два каталога выше. Модули `ObxTrafficMap/Bld/Dem/Lc/Bus/Ped` и `ObxCityMap` читают данные (карты, графы, здания) и пишут таблицу загрузки через него, а не через `LinLibc`; `ObxAntsNode` берёт время (`NowMs`) и чтение файла из `ActorVOs`/`ObxFile`. В `ActorVOs` добавлены `FOpenRead` (без создания файла), `TempDir` (Linux — `TMPDIR` или `/tmp`, Windows — `GetTempPathW`) и `EnvStr`; тесты `Obx_dev*` берут переменные окружения, часы, `FRemove` и `RssKb` оттуда же (на Windows `RssKb` возвращает 0). Тесты Kv и `Web_devServer` пишут во временный каталог ОС, а не в `/tmp`. Под wine 9.0 зелёные `Obx_devCity` 12, `Obx_devCityMap` 12, `Obx_devTraffic` 27, `Obx_devTrafficCity` 7.

Не перенесено: старое поколение акторов (`ActorCore`, `ActorGrain`, `ActorNet*`) и всё, что на нём стоит (`ObxAnts`, `ObxAntsNode`, `ObxAntsView`, кластер, Raft), на Windows не переносится и будет удалено (решение владельца 03.12; удаляет другой агент). Демо муравьёв перепишут на новое ядро (`ActorVGrain`, `ActorVNet`). Раздел процессов `ActorVOs` (`ProcLaunch`, `ProcAlive`, `ProcKill`, `SelfExe`, `MakeDir`) сделан для узлов-процессов нового демо на обеих ОС; см. раздел «Процессы». `Obx_devLifeSnap`, `Obx_devLifeNet` ещё берут `LinLibc` напрямую — не проверено.

## Процессы в ActorVOs (04.12.2026)

`ActorVOs.hook.ProcLaunch(exe, args, cmd, log, pid)` запускает программу отдельным процессом: `args` — по строке на аргумент (0AX), `cmd` — текст, который процесс читает со stdin (после него конец файла), `log` — файл дописывания stdout и stderr. `ProcAlive(pid)`, `ProcKill(pid)` (SIGKILL, `TerminateProcess`), `SelfExe` (`/proc/self/exe`, `GetModuleFileNameW`), `MakeDir`. Linux — `fork`, `pipe`, `execv` (код перенесён из `AsyncComputon.Launch`, он теперь зовёт `ActorVOs`; `ForkExec` остаётся для `SpawnPipe`). Windows — `CreateProcessW` со своим каналом на stdin (`CreatePipe` 64 КБ, запись и закрытие после старта) и дескрипторами stdout/stderr на `log` (`FILE_APPEND_DATA`); командная строка собирается по правилам `CommandLineToArgvW` (кавычки, обратные косые), а `Dialog.GetPar` на Windows читает `--KEY=VAL` из неё же. Тест — `Actor_devVOs` (запуск, параметры, конец файла на stdin, `ProcKill`).

## 3D, звук, Pace (04.12.2026)

- **Звук: расчёт — проверен.** `Gl3dAudioSynth` (чистый `Math`, без устройства) собирается и проходит `Gl3d_devAudio` (16 тестов) под wine 9.0, тест в `tests-win.txt`.
- **Не сделано, не проверено:** окно и звук Gl3d. `Gl3dSdl` — привязка к `libSDL2-2.0.so.0` с вызовами `[ccall]` (SysV), только Linux; для Windows нужна привязка к `SDL2.dll` с `[ms64]` либо отдельная привязка к OpenGL Windows (`Win/Mod64/GL.cp` есть). `Gl3dAudio` и `Gl3dWin` стоят на `Gl3dSdl`. Под wine без экрана окно и устройство звука проверить нельзя.
- **Pace — не сделан.** `LinPace.Iterate` ждёт событие GTK до срока `Services.NextDeadline` (ADR 0069). Главный цикл Windows (`Win/Mod64/Init.cp`) — `GetMessageW` и `SetTimer(idlePeriod)`: тот же приём одноразового таймера на оставшиеся мс (или `MsgWaitForMultipleObjects` со сроком) даст ту же точность. Нужен GUI Windows для проверки.

## Последний шаг переноса: оценка дублирования платформенных прослоек (решение владельца 03.12.2026)

`WebOs` — отдельная прослойка (решение владельца), как `ActorVOs`. Замер (строки процедур-методов делегатов, 04.12.2026):

| Прослойка | Делегат Linux | Делегат Windows |
|---|---|---|
| `ActorVOs` всего | 46 методов, 359 строк | 46 методов, 365 строк |
| из них файлы, `TempDir`, `MakeDir` | 13 методов, 90 строк | 13 методов, 83 строки |
| из них сеть (`Net*`) | 7 методов, 63 строки | 7 методов, 72 строки |
| из них время, окружение, `RssKb` | 5 методов, 55 строк | 5 методов, 38 строк |
| из них процессы (`Proc*`, `SelfExe`) | 4 метода, 60 строк | 4 метода, 77 строк |
| `WebOs` | 10 методов, 56 строк | 10 методов, 67 строк |

- **Дублирование `WebOs` с `ActorVOs`:** 8 из 10 методов на платформу (`Time`, `NoDelay`, `Open`, `Seek`, `Read`, `Close`, `Create`, `Write`) — то же, что `ActorVOs.NowMs`, `Net*` (`TCP_NODELAY`), `FOpenRead`, `FReadAt`, `FClose`, `FOpen`, `FWriteAt`; 41 строка Linux и 51 строка Windows, всего 92 из 123. Свой у `WebOs` только `Stat` и `MakeDir` (31 строка) и перевод пути UTF-8 в UTF-16.
- **`KvLin` и `ObxFile`** платформенного кода не содержат (84 и 81 строка поверх `ActorVOs`), дублирования нет. Но `Kv`, `Obx` и `Web` зависят от подсистемы `Actor` только ради файлов и времени.
- **Предложение (решение за владельцем):** общая прослойка ОС ниже `Actor`, `Kv`, `Web`, `Obx` — `Os` (`System/ModActive/Os.cp`, `Os__Lin.cp`, `Os__Win.cp`) с файлами, `TempDir`, временем, окружением, сетью и `Stat`/`MakeDir`: переносятся 29 методов на платформу (268 строк Linux и 270 Windows, новых нет), добавляется `Stat`. `ActorVOs` остаётся с памятью, нитями, замком, условной переменной, `Guard`/`Unwind` (17 методов, около 90 строк на платформу) и зовёт `Os` для остального; `WebOs` исчезает (остаются 2 новых метода `Os`), `KvLin`, `ObxFile`, `Web*`, тесты импортируют `Os`. Процессы: свой остаток дублирования — `AsyncComputon.ForkExec` (около 20 строк `fork`/`dup2`/`execv` для `SpawnPipe`) повторяет ветку `ProcLaunch` Linux; убирается, когда `SpawnPipe` перейдёт на `Os`. Выигрыш: минус 92 дублирующих строки и обратная зависимость `Kv`/`Web`/`Obx` от `Actor` уходит; цена: переименование импортов в десятке модулей и тестах и один проход тестов под wine. Фасад `Dialog.platform` и `Kernel.LoadMod` остаются теми же. До решения владельца прослойки не сливаются.

## Замер ThreadReg (03.12.2026, Linux, ядро active)

`System_devThreadRegBench`: 3 млн `NEW` малой записи при `Kernel.SetThreadCheck(TRUE)` (там `ThreadReg` зовётся на каждом `NEW`), лучший из 5 кругов, три прогона вперемешку. Процедура с проверкой `winThreads`: 65, 62, 80 нс; прежняя прямая вставка `fs:[0]`: 83, 137, 53 нс. Разброс прогонов (53–137 нс) больше разницы: заметной цены нет. Без проверки нити (`threadCheck` выключена) `ThreadReg` на `NEW` не зовётся совсем.

## Не установлено

- Работа на настоящей Windows (проверено только под wine 9.0); таймер `Sleep` на Windows даёт 1–15 мс вместо `usleep(100)`: пауза парковки нити длиннее, `timeBeginPeriod` не вызывается.
- `GetProcessMemoryInfo`: `RssKb` на Windows возвращает 0.

## Источники

- ADR 0008, 0047, 0065, 0070, 0079; `Win/Mod64Active/Kernel.cp` (`WkRun`, `Catch`); `System/Mod64Active/Kernel.cp` (`StopThread`, `WinThreads`).
- Прогоны 03.12.2026: `tools/test-win64.sh --kernel active --rebuild` — 15 из 15 под wine 9.0; после сети (`ActorVOs` Net, `WinSock`, `Actor_devVOs`, `Actor_devVNetTcp`) — 17 из 17.

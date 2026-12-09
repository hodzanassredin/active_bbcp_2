# Отладка BlackBox через gdb

Когда нужен gdb, а не отчёт о трапе (`TRAP REPORT`) и не `DevDebug`: процесс завис или упал вне трапа BB (в ядре,
в libc, в рабочей нити без отчёта), нужен стек всех нитей, нужен core-файл «после смерти». Для обычного трапа
хватает отчёта BB: он уже содержит модули, процедуры и позиции в исходнике. Всё ниже проверено на деле:
Ubuntu 24.04, gdb 15.1, ядро `active`, amd64 и i386 (`tools/gdb-probe.sh`, `tools/gdb-probe.sh --world 32`, 03.12.2026). Скрипт
`bb.py` сам выбирает таблицу смещений записи модуля по архитектуре процесса или core.

## 1. Что видит gdb, а что нет

`blackbox-console` и `blackbox` — статические не-PIE исполняемые файлы **без символов**: внутри только загрузчик
и ядро. Модули BlackBox (`.ocf`) загрузчик кладёт в `mmap`-арену (адреса вида `0x40…`, на amd64 это первые
гигабайты выше исполняемого файла). У этих адресов для gdb нет ни имён, ни строк: он покажет `?? ()`.
Эти сведения хранятся в самой памяти процесса — список модулей `Kernel.modList` и «ссылки» модуля (имена процедур и
позиции в исходнике). Их читает скрипт `tools/gdb/bb.py` тем же способом, что `Kernel.GetRefFrame`.

## 2. Запуск под gdb

Установка (`INSTALL`) — каталог, откуда процесс ищет `<Подсистема>/Code`: `.work/BB64LIN` (std) или
`.work/BB64LIN-active` (ядро active). Запускать надо **из него** и с `LD_LIBRARY_PATH`:

```sh
cd .work/BB64LIN-active
echo 'Actor_devGdbProbe.Halt' > /tmp/cmd.txt          # что выполнить консоли BB
LD_LIBRARY_PATH=$PWD gdb -q \
    -ex 'handle SIGINT SIGPIPE SIGTERM nostop noprint pass' \
    -ex 'handle SIGSEGV SIGFPE SIGBUS SIGILL stop print pass' \
    -ex 'source ../../tools/gdb/bb.py' \
    -ex 'run < /tmp/cmd.txt' \
    --args ./blackbox-console
```

Оконный `./blackbox` запускается так же (`--args ./blackbox`), без `< файл`.

Первый `handle` gdb переспрашивает («SIGINT is used by the debugger»): в пакетном режиме он отвечает сам,
интерактивно — `y`.

## 3. Сигналы BlackBox

BB сам ловит сигналы и превращает их в трапы; gdb по умолчанию перехватывает их первым и останавливает процесс на
каждом. Что чем является:

| Сигнал | Что значит в BB | Номер трапа |
|---|---|---|
| `SIGSEGV` | чтение/запись по NIL или чужому адресу | 203 («illegal memory read», проверено `Nil`) |
| `SIGFPE` | деление на ноль | 139 (проверено `Div`) |
| `SIGILL` | `HALT(n)`, `ASSERT`, индекс, type guard — компилятор ставит недопустимую инструкцию с номером трапа | байт после `8D F0` в `pc` |
| `SIGBUS` | обращение к неотображённой странице (BB ловит, пробы нет) | |
| `SIGINT`, `SIGPIPE` | прерывание, обрыв канала (не ошибка кода) | 200 (SIGINT) |
| `SIGTERM` | завершение: флаг `Kernel.termSignal`, циклы выходят, CLOSE модулей, выход 143; второй SIGTERM — выход сразу; отчёта трапа нет (ADR 0190) | — |

**Два режима.**

1. *Сквозной* — gdb пропускает сигналы, трапы разбирает сам BB (отчёт `TRAP REPORT` в консоли, `DevDebug` в окне),
   процесс продолжает жить. Так отлаживают всё остальное:
   `handle SIGSEGV SIGFPE SIGILL SIGBUS SIGINT SIGPIPE SIGTERM nostop noprint pass`.
2. *Остановка на трапе* — как в примере выше: gdb останавливается на первом `SIGSEGV`/`SIGILL`, и вы смотрите
   стек и память «в момент трапа», до того как BB что-либо размотал. Продолжить: `continue` — сигнал уйдёт в BB.
   Если стоит остановка на `SIGILL`, а вы отлаживаете код с множеством штатных трапов (тесты на `HALT`), каждый
   такой трап остановит gdb; тогда оставьте сквозной режим и ставьте точку остановки на нужный адрес.

`SIGINT` gdb использует сам (Ctrl-C останавливает процесс), поэтому в обоих режимах он `nostop noprint pass`
лишь для сигналов, которые шлёт не человек: прервать зависший процесс можно из другого окна `kill -INT <pid>`
или Ctrl-C в gdb.

Номер трапа по сигналу `SIGILL`: `bb-trapno` (раздел 4).

## 4. Скрипт tools/gdb/bb.py

`source tools/gdb/bb.py` (путь можно положить в `~/.gdbinit`). Команды:

| Команда | Что делает |
|---|---|
| `bb-load [адрес]` | читает список модулей (адрес переменной `Kernel.modList`; без аргумента находит сам, сканируя нижние страницы). Перечитать после загрузки новых модулей |
| `bb-modules [часть]` | карта модулей: имя, код `a..b`, данные, ссылки |
| `bb-where <выражение>` | адрес -> `Модуль.Процедура+смещение [@позиция файл:строка]`; `bb-where $pc` |
| `bb-bt [N]` | стек текущей нити по цепочке `rbp` (на i386 `ebp`) с именами и строками; не-BB кадры (libc, `start_thread`) подписывает именем gdb |
| `bb-threads` | все нити: где стоит каждая (процедура BB или функция libc) — стек BB-части на нить |
| `bb-trapno` | номер трапа `SIGILL` в текущем `pc`: `HALT(77)` -> 77 |

Пример (трап `HALT(77)`, `Actor_devGdbProbe.Halt`, значения с настоящего прогона):

```
Program received signal SIGILL, Illegal instruction.
(gdb) bb-trapno
номер трапа: 77
(gdb) bb-bt 4
#0  0x0000000040168046 Actor_devGdbProbe.Deep2+0x45 [@=1111 Actor_dev/Mod/GdbProbe.cp:28]
#1  0x00000000401680ac Actor_devGdbProbe.Deep1+0x9 [@=1236 Actor_dev/Mod/GdbProbe.cp:36]
#2  0x00000000401680f6 Actor_devGdbProbe.Go+0x42 [@=1394 Actor_dev/Mod/GdbProbe.cp:43]
#3  0x000000004016812a Actor_devGdbProbe.Halt+0xf [@=1472 Actor_dev/Mod/GdbProbe.cp:47]
```

`@=` — позиция в исходнике, ровно как в отчёте BB (`[@=1236]`), строка считается по файлу из репозитория
(корень — `BB_ROOT` или каталог выше `tools/gdb/bb.py`). Строки совпадают с исходником, только если файл не менялся с
момента сборки модуля; иначе верьте `@=`.

### Карта модулей без gdb

`DevModMap.Print` печатает ту же карту из самого BB — для случая, когда gdb подключается позже или нужен адрес
`modList` вручную (`bb-load 0x589240`):

```
echo 'DevModMap.Print' | tools/run64.sh
bbmap 1 64
modlist 0x0000000000589240
layout next=0 refcnt=12 csize=64 dsize=68 code=80 data=88 refs=96 name=152
module DevModMap rec=0x… code=0x…..0x… data=0x…..0x… refs=0x…
```

На i386 строка `layout` другая (`next=0 refcnt=8 csize=52 dsize=56 code=64 data=68 refs=72 name=100`, указатель 4 байта,
слот дескриптора в ссылках 4), а `modList` — в `.data` по адресу вида `0x08…`; цепочка модулей заканчивается `Utf`, а не `Kernel`.
Строка `layout` — смещения полей записи `Kernel.Module`: если ядро изменит запись, меняется и таблица смещений в
начале `bb.py`, а `tools/gdb-probe.sh` покраснеет. Адрес `modList` в статическом ядре один и тот же при каждом
запуске, но меняется с пересборкой ядра.

## 5. Нити исполнителя акторов

Исполнитель на нитях (ADR 0079, `ActorV.StartWorkers(n)`) — обычные нити pthread: нить 1 — главная, остальные —
рабочие `ActorV.WorkerMain`. Трап внутри актора на рабочей нити ловит `OnWorkerTrap` + `siglongjmp`.

```
Actor_devGdbProbe.Workers            # две рабочие нити, актор падает в Crash через HALT(78)
(gdb) info threads                   # нить 3 — на SIGILL
(gdb) bb-where $pc
Actor_devGdbProbe.Crash+0x5 [@=1594 Actor_dev/Mod/GdbProbe.cp:53]
(gdb) bb-bt 6
#0  … Actor_devGdbProbe.Crash+0x5            [GdbProbe.cp:53]
#1  … Actor_devGdbProbe.Echo.Receive+0x2e    [GdbProbe.cp:59]
#2  … ActorV.Deliver+0x26                    [Actor/ModActive/V.cp:2400]
#3  … ActorV.ProcessPar+0x3d0                [Actor/ModActive/V.cp:2696]
#4  … ActorV.WorkerMain+0x25e                [Actor/ModActive/V.cp:2807]
#5  … start_thread
(gdb) bb-threads                     # стек каждой нити: простаивающая нить — ActorV.WorkerMain -> sched_yield
```

Для списка живых акторов, ящиков, писем и графа «кто кому пишет» gdb не нужен: это окна и команды
`ActorVDebugView` (руководство, раздел 4). gdb нужен, когда сам исполнитель завис, а BB уже не отвечает.

## 6. Core-файл

BB перехватывает `SIGSEGV`/`SIGILL`/`SIGFPE`, поэтому процесс «умирает» редко: только если упал сам обработчик,
в `abort()` libc, `SIGKILL` от OOM-killer или сигнал в нити, где обработчик не успел. Два способа получить core:

1. **Снять с живого процесса** (всегда доступно): в gdb `gcore /путь/bb.core`, либо снаружи `gcore <pid>` (из пакета
   gdb) — процесс продолжает жить.
2. **Посмертный core**: `ulimit -c unlimited` в оболочке, где запускается BB. На Ubuntu core забирает
   `systemd-coredump`/`apport` (`cat /proc/sys/kernel/core_pattern` — `|/usr/lib/systemd/systemd-coredump …`):
   файла в текущем каталоге не будет; смотрите `coredumpctl list`, `coredumpctl dump <pid> -o bb.core`, или
   `coredumpctl gdb <pid>`. Чтобы core появлялся рядом, перенаправьте шаблон:
   `sudo sysctl kernel.core_pattern=core.%e.%p` (меняет систему целиком — вернуть после отладки).

Открыть: `cd .work/BB64LIN-active && gdb -q -ex 'source ../../tools/gdb/bb.py' ./blackbox-console /путь/bb.core`,
далее `thread 1`, `bb-bt`, `bb-threads`. Модули BB лежат в `mmap`-арене и входят в core (проверено на core, снятом
`gcore`: `bb-load` находит список сканированием, имена и строки те же, что на живом процессе). Исполняемый файл
должен быть тем же, что породил core, и `blackbox-console` не должен быть пересобран.

## 7. Ограничения

- Раскладка `Module` зашита в `bb.py` двумя таблицами (amd64, i386); третья архитектура — новая строка в `LAYOUTS`.
- Цепочка по `rbp`: если трап случился в ядре/libc без кадра BB выше или `rbp` занят чужим кодом, стек обрывается;
  тогда `x/32gx $rsp` (i386: `x/32wx $esp`) и `bb-where` по подозрительным адресам вручную.
- Кадры BB выровнены на 4 байта, не на 8: не проверяйте `rbp % 8`.
- Позиции и строки верны, пока исходник не менялся с момента сборки модуля; выгруженный модуль помечается
  `<unloaded>`.

## 8. Проверка и порча

`tools/gdb-probe.sh` (amd64) и `tools/gdb-probe.sh --world 32` (i386, `build/BB32LIN-active`) — проверка на деле: запускает `blackbox-console` под gdb с пробами `Actor_devGdbProbe`
(`Nil`, `Halt`, `Div`, `Spin`, `Workers`; модуль — `Actor_dev/Mod/GdbProbe.cp`), останавливается на трапе и сверяет
имена процедур, строки, номер трапа, нити и стек из снятого core. Порча таблицы смещений в `bb.py` краснит
проверку (проверено: смещение имени 152->153).

# DevProfiler__Lin: выборочный профилировщик Linux

[Исходник](../../Mod/Profiler__Lin.cp) · [Команды профилировщика](Profiler.md) · решение — `docs/adr/0082-linux-sampling-profiler.md`

Платформенная реализация `DevProfiler.ProfilerHook` для Linux (amd64 и i386, один исходник). Загружается из `DevProfiler` на Linux сам; `DevProfiler.Start/Stop/ShowProfile`
работают как на Windows. Дополнительно — стек вызовов, учёт нитей ОС и свёрнутые стеки для flamegraph.

## Как это устроено

`StartRecording` ставит обработчик SIGPROF и таймер `setitimer(ITIMER_PROF)`: сигнал приходит по процессорному времени всего процесса, ядро доставляет его нити, которая тикала, —
поэтому выборки идут на всех нитях ОС (рабочие нити `ActorV` тоже). Обработчик берёт из `ucontext` pc, указатель кадра и стека, ищет процедуру (`DevProfiler.Find`) и идёт по цепочке кадров
(`[fp]` — кадр вызывающего, `[fp + SIZE(ADDRESS)]` — адрес возврата), пока адрес возврата лежит в профилируемом модуле. Обработчик ничего не выделяет, адресов не пробует.
Выборка, застигшая другой обработчик (две нити сразу), отбрасывается и идёт в `Lost`. Частота ограничена тиком ядра: период 1 мс при `CONFIG_HZ=1000`, при меньшем периоде выборок не больше.

## Интерфейс

- `SetPeriod(us)` — период, мкс процессорного времени (по умолчанию 1000, не меньше 100); действует со следующего `Start`. `Period()`.
- `Lost()` — выборок отброшено из-за одновременных обработчиков. `Threads()` — нитей ОС с выборками; `ThreadSamples(i)` — выборок на `i`-й нити.
- `WriteFolded(path, res)` — строки `Mod.Proc;Mod.Proc N` (корень слева) в файл; `res = 0` — записано. После `Stop`, до `DevProfiler.Reset`.
- `Begin`, `End` — команды консоли вокруг любых команд. Окружение: `BBPROF_OUT` (файл, по умолчанию `prof.folded`), `BBPROF_US`, `BBPROF_DEPTH` (глубина, по умолчанию 24), `BBPROF_LOAD`
  (модули через пробел: загружаются до `Start`, потому что профилируются только загруженные к нему). `End` печатает `PROF samples …` и выборки по нитям.
- `mutations` — порчи для тестов (`PROF_MUT`, `tools/prof-mut.sh`).

В `DevProfiler`: `SetStackDepth(n)` (0 — только плоский профиль; действует со следующего `Start`), `StackCount()`, `StacksLost()`, `Samples(in, out)`, `Procs()`, `Stack(i, line, count)`.

## Использование

```sh
tools/profile.sh --kernel active -l 'ActorV Actor_devVProfBench' -o /tmp/p.folded 'Actor_devVProfBench.Run'
flamegraph.pl /tmp/p.folded > /tmp/p.svg       # или inferno-flamegraph
```

Из программы:

```
DevProfiler.SetModuleList("ActorV MyMod"); DevProfiler.SetStackDepth(16); DevProfiler.Start;
Work; DevProfiler.Stop; DevProfiler__Lin.WriteFolded("/tmp/p.folded", res); DevProfiler.Reset;
```

## Ограничения

- ITIMER_PROF считает процессорное время: нить, спящая в ожидании, не даёт выборок.
- Цепочка кадров обрывается на первом кадре вне профилируемых модулей (вход в C, `WorkerMain`). Выборка в самой первой инструкции процедуры (до сохранения `fp`) теряет один кадр.
- Выборка вне профилируемых модулей идёт в «прочее» без стека.
- Ожидания `usleep`/`cond_wait` могут вернуться раньше срока (сигнал); обработчик с `SA_RESTART`.
- Старый путь без Oberon-обработчика — `tools/prof.sh` (`LD_PRELOAD`).

# 0190. SIGTERM — штатный выход BlackBox: флаг, CLOSE модулей, код 143 (а не трап с номером 0)

Статус: принято (вариант «б» — решение владельца). Дата: 09.12.2026. Ветка `ctrap` от `main-obx` (`5467c5a0`). Хвост ADR 0170
(«Не сделано»: трап консольного `Gl3dTraffic.Run` в `Ground`/`GroundAt`).

## Дефект

ADR 0170: `echo Gl3dTraffic.Run | blackbox-console --CARS=20000 --THREADS=8` (и `THREADS=0`, SDL offscreen и окно X11 на NVIDIA)
печатает отчёт трапа с номером 0 в рисовании — `Gl3dTraffic.Ground`/`ObxTrafficDem.GroundAt` под `Ribbon`/`FillDynamic`/`Draw`,
на `5b13db35` — «caller outside BB». Гипотезы: асинхронный сигнал драйвера GL (ADR 0170); контекст EGL не текущий в `Draw` (как ADR 0156).

## Причина (измерено)

Трап — **SIGTERM от `timeout`**, которым запускали консоль (`timeout 15 ./blackbox-console ...`, сигнал по умолчанию TERM).
`LinKernel.InstallSignals` ставит на SIGTERM общий `HandleTrap`; в `SigToErr` ветки для SIGTERM нет, `err` остаётся 0, и
`Kernel.HandleTrap` печатает отчёт трапа «0» там, где сигнал застал главную нить: у трафика почти всегда рисование (`Ground` зовут
сотни тысяч раз на кадр), в ожидании ввода — `Poller.WaitConsole`/libc («caller outside BB»). Команда обрывается, процесс живёт
дальше (поэтому и окно `blackbox` из ADR 0156 не закрывалось по SIGTERM).

| Запуск (код `5467c5a0`) | Итог |
|---|---|
| `timeout -s KILL 25…150`, offscreen и X11, `THREADS` 0 и 8, 5 000–200 000 машин | трапа нет ни разу; кадры идут (временный счётчик: 3 400 кадров за 20 с) |
| `timeout 12` (TERM), offscreen, 20 000 машин, 8 нитей | отчёт трапа «0» в `Gl3dTraffic.Ribbon` ← `FillDynamic` ← `Draw` в момент сигнала |
| консоль ждёт команду, `kill -TERM` | отчёт трапа «0» в `Poller.WaitConsole`/libc, выход 1 (std — то же) |

В журнале агента ADR 0170 все трапы — под `timeout 15/20` без `-s KILL`. Контекст EGL и драйвер ни при чём.

## Решение

Ядро почти не трогается (правило владельца; ADR 0167 — Вирт):

- **Ядро.** Универсальный `Kernel`: переменная `termSignal*` и в `Quit` — `exitCode` 0 при `termSignal` становится 143
  (128 + SIGTERM). `LinKernel.HandleTrap` (четыре ядра Linux): SIGTERM на главной нити — `Kernel.termSignal := TRUE` и возврат;
  обработчик async-signal-safe: без выделений, без вывода, без `siglongjmp`. Рабочие нити SIGTERM блокируют и пропускают (Б10).
- **Кто замечает флаг.** `ConsInterp.Run` (консоль: опрос ввода раз в 100 мс) — выходит из цикла и пишет
  «SIGTERM: CLOSE and exit 143»; `LinIntInit` зовёт `Kernel.Quit(0)` → CLOSE модулей, код 143. `Loop.Loop` (GUI) —
  `exit := Guard() OR Kernel.termSignal`, дальше `LinInit` → `Kernel.Quit(0)`. `Gl3dWin.Poll` — `quit := TRUE` (как F10):
  `Gl3dTraffic.RunWith` закрывает окно, останавливает нити и возвращается в консольный цикл.
- **Запасной путь — пакетная команда, которая флаг не опрашивает** (долгий расчёт, цикл без `Services`): первый SIGTERM
  лишь ставит флаг (команда может проверить `Kernel.termSignal` в своей точке опроса); второй SIGTERM не раньше 0,5 с после
  первого — `exit_group(143)` сразу, без CLOSE (кодовая процедура `ExitTerm` в `LinKernel`). Порог нужен: GNU `timeout` шлёт TERM
  дважды подряд (ребёнку и его группе процессов) — без порога «второй» сигнал приходил через микросекунды, и `Gl3dTraffic.Run`
  выходил без CLOSE (замечено прогоном `test-sigterm.sh`). Время — `Kernel.Time` (`clock_gettime`, async-signal-safe).

Отвергнуто: (а) выход прямо из обработчика (`exit_group` без CLOSE) — первый вариант этой ветки, владелец выбрал (б); вызов
`Kernel.Quit` из обработчика — терминаторы внутри кучи, libc или драйвера GL; снять обработчик SIGTERM — молчаливая смерть без CLOSE;
«чинить» Gl3d (Bind/Release, маски FPU) — дефекта там нет.

## Тест

`tools/test-sigterm.sh [--kernel std|active] [--no-traffic]`, модуль-помощник `Lin_devSigTerm` (CLOSE печатает метку):
- idle — консоль ждёт команду, один SIGTERM: выход за 5 с, код 143, метка CLOSE, без `TRAP REPORT`;
- poll — команда опрашивает флаг: то же;
- spin — команда флаг не опрашивает: после первого SIGTERM жива, второй — 143, без трапа;
- порча `ConsInterp.mutNoTermFlag` (цикл не видит флаг) — проверка idle красная («жива через 5 с»); только на ядре active:
  в консоли std (`LinConsole` без `Poller`) прерванное сигналом чтение само даёт «конец ввода», цикл выходит и без флага
  (до правки так же), а код 143 и CLOSE даёт `Kernel.Quit` по флагу;
- (active) `Gl3dTraffic.Run`, 20 000 машин, 8 нитей, SDL offscreen под `timeout 8`: «рабочих нитей 8», метка CLOSE, без трапа,
  выход сам до `-k` (код timeout 124).

На базе красный: отчёт трапа «0» и выход 1 (idle), трап в рисовании (traffic); `Lin_devSigTerm` на базе не собирается
(`Kernel.termSignal`). GUI: `blackbox` в Xephyr, один `kill -TERM` — выход 143 без трапа (вручную).

## Последствия

- `blackbox` (GUI) закрывается по SIGTERM (ADR 0156, «Не сделано») — с CLOSE модулей.
- Скрипты с `timeout` без `-s KILL` получают штатный выход и код 124 от `timeout`, а не отчёт трапа.

## Не сделано

- Windows: `CTRL_CLOSE_EVENT`/`CTRL_C_EVENT` консоли не ставят `termSignal` (обработчик `SetConsoleCtrlHandler` не трогался);
  переменная есть и в Windows-сборке, но её никто не ставит.
- `test-sigterm.sh` — отдельный скрипт, не входит в `tools/test.sh`; i386 — вручную.

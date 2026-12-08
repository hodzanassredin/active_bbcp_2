# 0170. 3D-трафик: шаг на нитях без выделений под тестом с порчей; нити в консольном `Gl3dTraffic.Run`

Статус: принято. Дата: 08.12.2026. Ветка `q52` от `main-obx` (`1aed6e56`). Пункт 52 очереди `docs/current-tasks.md`; хвосты ADR 0138, 0148.

## Задача

(а) ADR 0138 видел 1–2 выделения кучи на кадр при шаге мира на нитях. (б) Консольная `Gl3dTraffic.Run` не брала числа нитей:
нити — только `RunWith(машин, нитей)` (ADR 0148) и окно `Gl3dTrafficGui --THREADS`.

## Что найдено

- Выделений на нитях на `main-obx` уже нет: источник (трап исполнителя-действия после `StartWorkers`) убран в ADR 0148. Замер «до»
  (`1aed6e56`): `tools/test-traffic3d.sh Fast60`, `CARS=20000 THREADS=8` — выделений куча/кадр 0,0 (409 кадров); тест
  `TestNoAllocsPerStepOnThreads` — 0 за 100 шагов на 2 нитях. Но тест был зелёным и на базе 0148 и не проверял, что
  `Kernel.AllocCount` вообще видит выделения рабочих нитей: «0» мог значить «счётчик не видит нитей».

## Решение

- Порча `ObxTraffic.mutAllocStep` (4): шаг машины на нити (`Car.Receive`, `parSteps`) делает одно `NEW` (отдельная процедура
  `AllocJunk` — у `Receive` не появляется указатель на стеке и обнуление его на каждое письмо).
- `Gl3d_devTraffic.TestNoAllocsPerStepOnThreads`: 20 000 машин, 300 шагов из `Sim` на 2 и на 8 нитях, без автобусов и с
  автобусами — 0 выделений. `TestAllocOnThreadsIsCounted`: с порчей на 8 нитях за 20 шагов выделений не меньше 20.
- `Gl3dTraffic.Par(key, def)` — целый параметр командной строки (`Dialog.GetPar`); `Gl3dTrafficGui.GetInt` зовёт его (один разбор).
  `Gl3dTraffic.Run` = `RunWith(Par("CARS", 5000), Par("THREADS", 0))`; `RunWith` пишет в Log «рабочих нитей N» (`ActorV.Workers()`)
  или отказ — как `Gl3dTrafficGui.Started`.

## Проверка

- С порчей в основном тесте: `expected 0, got 3493957` (300 шагов × 20 000 машин на 8 нитях с автобусами) — красный.
- Хеш мира при 1, 2, 8 нитях один — `TestSimSameHashAnyThreads`, `TestResidentsSameHashAnyThreads`, `TestWindowResidentsThreads` (зелёные).
- «После»: `Fast60` 20 000 машин, 8 нитей — 0,0 выделений/кадр (396 кадров, 49,4 кадр/с при load 10–11); 100 000 машин — 0,0 (309 кадров).
- Консоль: `echo Gl3dTraffic.Run | blackbox-console --CARS=20000 --THREADS=8` — «Gl3dTraffic: рабочих нитей 8».

## Не сделано

- Консольная `Gl3dTraffic.Run`/`RunWith` на этой машине (X11 NVIDIA и SDL offscreen) ловит трап с кодом 0 в рисовании
  (`Ground`/`GroundAt`, на `5b13db35` — «caller outside BB») и при `THREADS=0`, и на базе ADR 0148: не от этой правки; похоже на
  асинхронный сигнал драйвера GL в консольном процессе (в GUI-процессе обработчики ставятся после GTK). Не разобрано.
- Выделения с жителями (0,2–0,4 на кадр, граница часа `ObxTrafficCity`) — не `ObxTraffic` и не нити, не трогались.

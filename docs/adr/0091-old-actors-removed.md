# 0091. Старое поколение акторов удаляется

Статус: принято (решение владельца от 03.12.2026; ветка `vtask`). Удаление — последний этап, отдельным вливанием.

## Задача

В форке два ядра акторов. Новое — `ActorV`, `ActorVGrain`, `ActorVNet` (ADR 0045–0050, 0079; `docs/vactors-plan.md`;
`Actor/Docu/ru/Actors.md` §17–18): письма без выделений, зёрна без указателей, нити ОС. Старое — `ActorCore`,
`ActorGrain`, `ActorNet` и всё на них (письмо — объект кучи, исполнитель — задачи `Tasks`). Две реализации одного
смысла: каждое исправление делается дважды, примеры и документы смешивают их.

## Решение

1. Единственное ядро акторов — новое. Старое **не помечается устаревшим, а удаляется** — после того, как всё нужное
   переписано (этапы ниже). До удаления старое не правится, кроме поломок сборки.
2. Последовательный стиль (код актора ждёт посреди обработки) остаётся через «актор-задачу» нового ядра
   (`ActorVTask`: задача `Tasks` со своим стеком и ящиком-ячейкой `ActorV`; `Wait`, `Ask`, `Tell`).
3. Развязки, без которых удаление ломает новое (находки инвентаризации):
   - `ActorVNet` импортирует `ActorCore` (тип `Name`), `ActorGrain` (`Follow`, состав кластера) и `ActorHash`
     (`Weight`, рандеву-хеш). `ActorHash` переносится в независимый модуль (без `ActorCore`; `nameLen` — константа),
     `Follow` и состав — на собственную службу состава `ActorVNet`.
   - `Actor_devStress` (`Now`, `Rand`, `RssKb`, `SetSeed`) нужен шести тестам нового ядра (`VPar`, `VStress`, `VGrainPar`,
     `VGrainLog`, `VGrainStress`, `VAntsStress`): помощники — в отдельный `Actor_devVStressUtil`; старые режимы Stress
     уходят.
   - Мост `WebWsActor` (+ `Web_devWsActor`) переписывается на `ActorV` (письмо без указателей).
4. Что переписывается на новое ядро: муравьи кластера (`ObxAnts`, `ObxAntsNode`, `ObxAntsView`, `Obx_devAnts`,
   `Obx_devAntsGui`, `tools/test-ants*.sh`) — на `ActorVGrain`/`ActorVNet`, как `Actor_devVAnts` (муравей — зерно);
   Raft-акторы (`RaftNode`, `RaftMembership`, `RaftJournal`, `RaftGrainMembership`, `Raft_dev*`) — решение
   отдельное: либо переписать, либо удалить вместе со старым (чистые `RaftCore`, `RaftSm`, `RaftStorage`,
   `RaftKvStorage`, `Raft_devSim`, `Raft_devBench` остаются).
5. Что удаляется целиком: см. список в `docs/current-tasks.md` («Инвентаризация старого поколения акторов, 03.12.2026»):
   модули `Actor/ModActive` (Core, Sup, Run, Grain, Net, NetMem, Sim, NetTcp, NetTls, Event, Reliable, Router, Persist,
   Codec, Hash-прежняя), их тесты `Actor_dev`, примеры `Obx` Actor0–11, строки `tools/tests*.txt`, скрипты
   `stress-actors.sh`, `test-cluster.sh`, документы (`Actors.md` §1–16, `Cluster.md`, `Obx/Docu/Actor*.md`,
   ADR остаются, статус — «заменено 0091»).

## Порядок

1. `ActorVTask` (интерфейс согласует владелец) — реализация, тесты, 64/32 бита, wine.
2. Развязки п. 3, муравьи на новом ядре (процессы узлов — `ActorVOs`, раздел процессов).
3. Удаление: отдельное вливание, полный прогон (`build64`, `test.sh`, `test32`, `test-kernel-variants`, `test-win64`).

## Последствия

- Минус: примеры `Obx/Actor*` и главы `Actors.md` §1–16 исчезают; кто читал — переходит на §17–18.
- Плюс: одно ядро, один набор тестов, нет двух `Tell`.
- Риск: `ActorJournal`, `ActorCodec`, `ActorFileJournal`, `ActorKvJournal` нужны новому (`ActorVJournal`) — остаются;
  `ActorCodec` и `ActorPersist` проверить поштучно при удалении (граф импортов, `tools/tests.txt`).

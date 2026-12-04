# 0091. Старое поколение акторов удаляется

Статус: принято (решение владельца от 03.12.2026; ветка `vtask`); выполнено 04.12.2026 (ветка `vremove`).

## Задача

В форке два ядра акторов. Новое — `ActorV`, `ActorVGrain`, `ActorVNet` (ADR 0045–0050, 0079; `docs/vactors-plan.md`;
`Actor/Docu/ru/Actors.md` §17–18): письма без выделений, зёрна без указателей, нити ОС. Старое — `ActorCore`,
`ActorGrain`, `ActorNet` и всё на них (письмо — объект кучи, исполнитель — задачи `Tasks`). Две реализации одного
смысла: каждое исправление делается дважды, примеры и документы смешивают их.

## Решение

1. Единственное ядро акторов — новое. Старое **не помечается устаревшим, а удаляется** — после того, как всё нужное
   переписано (этапы ниже). До удаления старое не правится, кроме поломок сборки.
2. Последовательный стиль (код актора ждёт посреди обработки) остаётся через «актор-задачу» нового ядра
   (интерфейс согласован владельцем 03.12.2026; `ActorVTask`: задача `Tasks` со своим стеком и ящиком-ячейкой `ActorV`; `Wait`, `Ask`, `Tell`).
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
   Raft-акторы (`RaftNode`, `RaftMembership`, `RaftJournal`, `RaftGrainMembership`, `Raft_dev*`) — решение владельца
   03.12.2026: переписать акторную обвязку на новое ядро (узел Raft — актор `ActorV`, состав кластера для `ActorVNet`
   даёт Raft; это же разрывает зависимость `ActorVNet` от `ActorGrain`/`ActorCore`/`ActorHash`). Чистое ядро Raft
   (`RaftCore`, `RaftSm`, `RaftStorage`, `RaftKvStorage`, `Raft_devSim`, `Raft_devBench`) не трогается.
5. Что удаляется целиком: см. список в `docs/current-tasks.md` («Инвентаризация старого поколения акторов, 03.12.2026»):
   модули `Actor/ModActive` (Core, Sup, Run, Grain, Net, NetMem, Sim, NetTcp, NetTls, Event, Reliable, Router, Persist,
   Codec, Hash-прежняя), их тесты `Actor_dev`, примеры `Obx` Actor0–11, строки `tools/tests*.txt`, скрипты
   `stress-actors.sh`, `test-cluster.sh`, документы (`Actors.md` §1–16, `Cluster.md`, `Obx/Docu/Actor*.md`,
   ADR остаются, статус — «заменено 0091»).

## Порядок

1. `ActorVTask` — реализация, тесты, 64/32 бита, wine.
2. Развязка нового ядра от старого: помощники `Actor_devStress`, тип имени и `Weight` из `ActorCore`/`ActorHash`,
   `WebWsActor` на `ActorV`. Сделано 03.12.2026 (`ActorVHash`, `Actor_devVStressUtil`; `Follow` убран, Raft-состав — этап 3).
3. Raft на новом ядре (узел-актор, состав для `ActorVNet`). Сделано (ADR 0096).
4. Муравьи на `ActorVGrain`/`ActorVNet` (процессы узлов — `Os`, ADR 0093). Сделано 04.12.2026 (ветка `vants`, ADR 0095).
5. Удаление: отдельное вливание, полный прогон (`build64`, `test.sh`, `test32`, `test-kernel-variants`, `test-win64`). Сделано 04.12.2026 (ветка `vremove`).

## Последствия

- Минус: примеры `Obx/Actor*` и главы `Actors.md` §1–16 исчезают; кто читал — переходит на §17–18.
- Плюс: одно ядро, один набор тестов, нет двух `Tell`.
- Риск: `ActorJournal`, `ActorCodec`, `ActorFileJournal`, `ActorKvJournal` нужны новому (`ActorVJournal`) — остаются;
  `ActorCodec` и `ActorPersist` проверить поштучно при удалении (граф импортов, `tools/tests.txt`).
- Итог удаления (04.12.2026): `ActorCodec` и `ActorPersist` удалены — их импортировало только удалённое;
  `ActorJournal`, `ActorFileJournal`, `ActorKvJournal` остались. Вместе со старым поколением удалены Raft-обвязка
  `RaftNode`, `RaftJournal`, `RaftMembership`, `RaftGrainMembership`, примеры `ObxActor0..11`, `ObxCluster`,
  `ObxRaft0/1` и сценарий `tools/test-cluster.sh`; Raft на новом ядре — ADR 0096.

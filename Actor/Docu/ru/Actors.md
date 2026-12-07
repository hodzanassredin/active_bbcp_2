# Акторы

Подсистема `Actor` строит программу из объектов, которые обмениваются сообщениями и не делят
состояние. Каждый актор меняет своё состояние только сам, в обработчике письма; письма ждут в его
ящике и разбираются по одному, поэтому между проверкой и изменением состояния чужого вмешательства
нет. Трап обработчика не губит программу: его ловит родитель актора и решает, продолжить,
перезапустить или остановить отказавшего. Задачи, мониторы и точки переключения определены в
`Docu/CP-Lang.md` и `Docu/ru/Tasks.md`, сообщения и каналы — в `Docu/ru/Async.md`.

Ядро подсистемы — четыре модуля. `ActorV` — местные акторы: ящики, надзор, наблюдение, запросы и
таймеры; письма и ящики живут вне кучи, и на горячем пути нет ни одного выделения памяти.
`ActorVGrain` — виртуальные акторы поверх `ActorV`: адрес — вид и ключ, актор поднимается при первом
письме и выгружается при простое, а состояние живёт в журнале. `ActorVNet` разносит те же акторы по
узлам кластера. `ActorVTask` даёт последовательный стиль: код актора ждёт письма и ответы посреди
обработки и читается сверху вниз.

Порядок глав. Раздел 1 описывает ядро `ActorV` и актор-задачу `ActorVTask`, раздел 2 — виртуальные
акторы, журнал пачками, сеть и напоминания. Раздел 3 — потоки поверх акторов, раздел 4 — отладчик
акторов. Раздел 5 — плотные акторы `ActorDense` для сотен миллионов однотипных акторов. Раздел 6 —
справочник журналов событий `ActorJournal`, `ActorFileJournal` и `ActorKvJournal`, на которых стоят
состояния виртуальных акторов.
Подсистема собирается для AMD64 и i386, как и `Async`.

## 1. Ядро местных акторов без выделений

Интерфейс `ActorV` одобрен владельцем 03.12.2026 (план —
`docs/vactors-plan.md`, решение — ADR 0045, замеры — `docs/measurements.md`, раздел 23).

`ActorV` — шаг от плотных акторов к полному ядру: у каждого актора свой ящик, письмо — запись
пользователя любого типа без указателей, есть надзор, наблюдение, запрос без ожидания и таймеры, а
на горячем пути нет ни одного объекта кучи.

- *Письмо* — расширение `ActorV.Msg` без указателей. `Tell(to, m)` копирует байты записи в *блок*
  из пула вне кучи (классы 64 … 4096 байт); `Receive` получает `IN m: Msg` прямо в блоке, тип
  узнаётся охраной `WITH`. Тип письма проверяется при первом письме (или заранее `RegisterMsg`):
  указатель — `hasPointers`; раскладка на i386 и amd64 расходится — `notPortable`; больше
  `maxMsg` — `tooBig`. Поле от 8 байт (`LONGINT`, `REAL`, `Ref`, строка от 8 байт) должно стоять на
  смещении, кратном 8, иначе amd64 и i386 разложат запись по-разному. Заполнители обнуляются.
- *Использованная длина*: переменная часть письма — последним полем; строка `ARRAY OF CHAR`
  копируется до `0X`, для другой части запись даёт метод `Used`.
- *Ящик* — цепочка блоков у ячейки актора; служебные письма (`Started`, `Stopping`, `Terminated`)
  — во второй цепочке и разбираются раньше. `Stash(m)` откладывает текущее письмо, `Unstash`
  возвращает отложенные в начало ящика. `SetCapacity` ставит предел: полный ящик — отказ `Tell`
  (`mailboxFull`, счётчик `full`).
- *Адрес* `Ref` — четыре числа (узел, вид, ячейка, поколение); имена — в местном каталоге
  (`Register`, `Lookup`).
- *Вид* (`RegisterKind`) хранит состояния без указателей вне кучи, с указателями — в массивах кучи
  того же типа: выбор по описателю типа. `SpawnWith` передаёт запись-аргумент (приходит письмом
  после `Started`) и, для вида с указателями, объект владельца в `State.Init`.
- *Надзор*: трап в `Receive` — письмо потеряно, решает стратегия родителя (`SetStrategy`:
  `resume`, `restart`, `stop`, `escalate`) или корня (`SetRootStrategy`); перезапуск обнуляет
  состояние и снова шлёт `Started` и аргумент. `Watch` даёт `Terminated`, остановка родителя
  останавливает детей.
- *Запрос без ожидания* `Request(to, m, ms, id)` из `Receive`: ответ (`Reply`) — обычное письмо с
  `RequestId = id`, по сроку — `Timeout(id)`. *Таймер* `After(to, ms, m, id)`, отмена `Cancel(id)`.
- *Исполнитель* — `Run(max)` (не больше `quantum` писем одному актору подряд) или действие
  `Services` после `Attach`.
- *Пачка главной нити* (режим рабочих нитей `StartWorkers`, ADR 0079 и 0094). Между `BeginBatch` и
  `EndBatch` письма главной нити ложатся в ящики сразу, а акторы, которых они делают готовыми, ждут в
  пачке и встают в очереди рабочих нитей одним заходом. Поэтому строки кеша ячеек не переходят между
  ядрами на каждое письмо. Пачку публикуют `EndBatch` внешнего уровня, `Flush`, полная пачка (4096
  акторов) и ожидание главной нити: `Quiesce`, `Drain`, `Claim` занятого актора, `Yield`, занятый замок.
  До публикации `Tell` уже вернул `TRUE`, письмо в пути (`InFlight`), но не разобрано; `Batched` — число
  акторов в пачке. Вне режима нитей и не с главной нити вызовы ничего не делают.

```
MODULE ObxActor13;
	IMPORT Console, Strings, ActorV;

	TYPE
		Count = RECORD (ActorV.Msg) n: INTEGER END;
		Total = RECORD (ActorV.Msg) n: INTEGER END;
		Hello = RECORD (ActorV.Msg) from: ActorV.Ref; text: ARRAY 32 OF CHAR END;

		Counter = RECORD (ActorV.State) sum: INTEGER END;

	VAR
		counters: ActorV.Kind;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (VAR c: Counter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR t: Total;
	BEGIN
		WITH m: ActorV.Started DO Console.WriteStr("started"); Console.WriteLn
		| m: Count DO
			INC(c.sum, m.n);
			IF ActorV.RequestId(m) # 0 THEN t.n := c.sum; IF ActorV.Reply(t) THEN END END
		| m: Hello DO Console.WriteStr("hello: "); Console.WriteStr(m.text); Console.WriteLn
		| m: ActorV.Stopping DO Say("stopping, sum = ", c.sum)
		ELSE
		END
	END Receive;

	PROCEDURE Do*;
		VAR sample: Counter; r, none: ActorV.Ref; m: Count; h: Hello; i, res, n: INTEGER;
	BEGIN
		ActorV.RegisterKind(sample, counters, res);
		ActorV.Clear(none);
		ASSERT(ActorV.Spawn(counters, none, r), 100);
		FOR i := 1 TO 10 DO m.n := i; ASSERT(ActorV.Tell(r, m), 101) END;
		h.from := none; h.text := "only the used part is copied";
		ASSERT(ActorV.Tell(r, h), 102);
		n := ActorV.Run(-1);
		Say("letters delivered: ", n);
		ASSERT(ActorV.Stop(r), 103);
		n := ActorV.Run(-1);
		IF ~ActorV.Tell(r, m) THEN Console.WriteStr("a stopped actor takes no letters"); Console.WriteLn END
	END Do;

END ObxActor13.
```

Вывод — как на странице [ObxActor13](../../../Obx/Docu/ru/Actor13.md).

### 1.1. Надзор: остановка, группы, задержка, мёртвая почта

Решение — ADR 0052. Родитель держит детей: сервер соединения и его разборщики, счёт и его
переводы. Когда родитель уходит, дети должны закончить раньше него. Когда один ребёнок отказал,
иногда надо перезапустить не только его. А если ребёнок отказывает сразу после перезапуска, частые
перезапуски только жгут процессор.

- *Остановка.* `Stop(r)` актора с детьми сначала останавливает детей (и их детей). Сам актор
  больше не разбирает писем ящика и получает `Stopping`, когда кончился последний ребёнок. Ждать он
  будет не дольше `SetStopWait(k, ms)` своего вида (по умолчанию 5 с; 0 — без предела). По сроку
  `Stopping` приходит и без детей, счётчик `stopTimeouts` растёт. Письма, оставшиеся в ящике,
  уходят в мёртвые.
- *Группы.* `SetStrategy(k, oneForAll, n)` перезапускает отказавшего ребёнка и всех его братьев;
  `restForOne` — отказавшего и братьев, созданных после него. Отказ считается только у отказавшего.
  Отказов больше `n` (в окне `SetWindow`) — останавливается вся группа.
- *Задержка.* `SetBackoff(k, min, max, factor, reset)`: первый перезапуск ребёнка — через `min` мс,
  каждый следующий — в `factor` раз позже, но не позже `max`. Отказ позже `reset` мс после прошлого
  начинает снова с `min`. Пока задержка идёт, актор не разбирает писем — они ждут в ящике и придут
  новому состоянию. `Stop` в это время даёт `Stopping` сразу. Для акторов без родителя —
  `SetRootBackoff`. `Backoff(r)` — последняя задержка.
- *Мёртвая почта.* `SetDeadLetters(w, perSec)`: каждое недоставленное письмо приходит актору `w`
  письмом `DeadLetter` — адресат `to`, отправитель `from`, номер типа `mtype` (имя даёт
  `TypeName`) и причина: `deadActor`, `mailboxFull`, `lateReply`, `remoteLost`. Писем не больше
  `perSec` в секунду, остальные считаются в `deadDropped`. Счётчики `dead`, `full`, `late`
  остаются.
- *Отказ вне `Receive`.* `Failed(r)` решает судьбу актора так же, как трап в его `Receive`. Им
  пользуется работа на рабочих нитях ОС: трап нити ловит `LinKernel.SetWorkerTrap`, главная нить
  получает ответ «отказ» и зовёт `Failed` (опыт `tools/vworkers-probe.sh`).

```
ActorV.SetStrategy(parents, ActorV.restForOne, 5); ActorV.SetWindow(parents, 10000);
ActorV.SetBackoff(parents, 10, 1000, 2, 30000);	(* 10, 20, 40 … 1000 мс; тишина 30 с — снова 10 *)
ActorV.SetStopWait(parents, 2000);
ActorV.SetDeadLetters(logger, 100);

PROCEDURE (VAR s: Logger) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	VAR name: ARRAY 64 OF CHAR;
BEGIN
	WITH m: ActorV.DeadLetter DO ActorV.TypeName(m.mtype, name); (* m.to, m.from, m.reason *)
	ELSE
	END
END Receive;
```

Задержка и ожидание детей — таймеры `ActorV`, мёртвое письмо — блок из пула: на этих путях нет
выделений (`Actor_devVSup.TestProcSupervisionNoAllocations`). Тесты — `Actor_devVSup`.

### 1.2. Исполнитель в окне BlackBox

ADR 0069. В окне единственная точка входа акторов в главный цикл — действие `Services` после
`ActorV.Attach`. Раньше цикл выполнял действия не чаще раза в `Loop.quantum` (50 мс) и просыпался
таймером GTK раз в 50 мс: письма, таймеры `After` и окна-демо упирались в 20 порций в секунду. Теперь:

- *Срок точный.* Модуль Lin `LinPace` (вместо блокирующего вызова GTK в `LinInit`) ставит
  одноразовый таймер GLib ровно на ближайший срок действия `Services` — срок таймера `After` или
  «сейчас», если есть письма. Простой не изменился: нет работы — цикл спит до события GTK.
- *Предел `Loop.quantum` обходит сам исполнитель* и только он: пока у него есть письма или срок
  ближе 100 мс, `quantum` равен 1 мс, когда работы нет — прежнее значение. Окно ставить `quantum` и
  заводить свой таймер GLib не должно.
- *Порция не дольше 5 мс.* Исполнитель разбирает письма, пока они есть и не прошло 5 мс, потом
  отдаёт цикл GTK (события, перерисовка) и возвращается через миллисекунду. Актор с тяжёлым
  обработчиком режется только между письмами.
- *Письмо актору из обработчика события GTK или таймера GLib* разбирается в следующем проходе цикла
  (около миллисекунды; раньше — до 50 мс). Письмо из чужой нити не поддержано: `ActorV` однонитевой.

Окно-демо — актор с таймером: письмо «Кадр», в обработчике — шаг модели и перерисовка (`Views.Update`
или кадр OpenGL), в конце `After(self, 16, кадр, id)`. Поколение цепочки в письме гасит кадры
прежнего запуска. Рисует главная нить: исполнитель в окне работает на ней.

```
PROCEDURE (VAR s: Painter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	VAR b: Beat; id: INTEGER; ok: BOOLEAN;
BEGIN
	WITH m: Beat DO
		IF m.chain = chain THEN	(* письмо прежней цепочки гаснет *)
			Step; Views.Update(view, Views.keepFrames);
			b.chain := chain; ok := ActorV.After(self, 16, b, id)
		END
	ELSE
	END
END Receive;
```

Правила для обработчика кадра: из `Receive` нельзя звать вложенный `ActorV.Run` (трап 22) и то, что
требует «не из обработчика» (`ActorVRemind.Fire`). Модель с блокирующим шагом на `Run` переводится на
письма: `ObxLife.Launch` заказывает шаг клеткам, а `ObxCity.Launch` ведёт часы актором-дирижёром;
«главную» работу вне обработчика дирижёр отдаёт `Services.Post`.

Проверки: `tools/test-pace-gui.sh` (кадры актора, задержка письма из таймера GLib, процессор простоя;
порча `--PACE_MUT=1` обязана покраснеть), `tools/test-life-gui.sh`, `tools/test-city-gui.sh`,
`tools/test-gl3d-gui.sh`; замеры — `docs/measurements.md`, раздел 42.

### 1.3. Профиль акторов и выборки на нитях

`ActorV.ProfileOn(TRUE)` включает счётчики по виду акторов; выключенный профиль стоит одну проверку флага на письмо (ADR 0086).

- `ProfileOn(on): BOOLEAN` — включить или выключить; первое включение берёт память вне кучи (135 КБ и по 4 байта метки на место письма), дальше выделений нет. `Profiling()`.
- `ProfileOf(k, p)`, `ProfileTotal(p)` — `ProfileRec`: `msgs` (писем, с `Started` и `Stopping`), `handlerNs`/`handlerMaxNs` (время в `Receive`, нс),
  `mailN`, `mailSum`, `mailMax` (длина ящика в момент разбора письма, письмо входит; средняя — `mailSum / mailN`), `delaySumNs`/`delayMaxNs` (от `Tell` до начала `Receive`).
  Сумма по всем нитям; точна при тишине (`Quiesce`). `ProfileReset` обнуляет.
- Ограничения: виды с номером от 63 считаются вместе; метка задержки — по модулю 275 с; длина ящика на нитях — длина цепочки, уже принятой исполнителем из ящика (нижняя оценка), в `Run` — точная.
- Цена: +70–80 нс на письмо (три чтения `CLOCK_MONOTONIC`); выключенный — в пределах шума (замеры — ADR 0086).

Где процессорное время — выборочный профилировщик `DevProfiler__Lin` (раздел «Профилировщик Linux» в `Dev/Docu/ru/Profiler__Lin.md`): сигнал SIGPROF прерывает любую нить исполнителя,
стек выборки идёт до `ActorV.WorkerMain`, выгрузка — свёрнутые стеки для flamegraph (`tools/profile.sh`).

### 1.4. Актор-задача `ActorVTask`

Последовательный стиль ядра (ADR 0091): код актора ждёт письма и ответы посреди обработки, читается сверху вниз. Актор-задача — задача `Tasks`
со своим стеком и ящиком, обычной ячейкой `ActorV`; ждёт она в `Tasks.ParkExternal`, поэтому главный цикл, исполнитель и остальные задачи идут.

```
TYPE Probe = POINTER TO RECORD (ActorVTask.Task) END;
PROCEDURE (t: Probe) Main-;   VAR q: Num; a: Ans; r: INTEGER;
BEGIN
	r := t.Ask(server, q, 1000, a);                 (* ждёт ответа: другие задачи работают *)
	IF t.Wait(500) = ActorVTask.ok THEN IF t.Get(num) THEN ... END END
END Main;
... ok := ActorVTask.Start(NEW(Probe), parent, 64);  t.Self(addr)   (* addr — для Tell *)
```

- `Start(t, parent, mailCap): BOOLEAN` — ящик (ребёнок `parent`), посредник для `Ask` и `Tasks.Start`; `Self(OUT r)` — адрес.
- `Wait(ms): INTEGER` — `ok`, `timeout` (0 — проверка, `< 0` — без срока), `stopped`, `refused`; принятое письмо: `Get(VAR m)` (TRUE, если тип `m` совпал; запись заранее нужного типа),
  `Sender`, `RequestId`, `Reply(answer)` на запрос `ActorV.Request`. Выборочного приёма пока нет (по просьбе).
- `Ask(to, q, ms, VAR a): INTEGER` — `ok`, `timeout`, `wrongType`, `refused`, `stopped`. Письма, пришедшие за ожидание, ждут в `Wait`. К зерну `ActorVGrain` — через `Locate` и `Ask(Ref)`.
- `Tell` (отправитель — ящик задачи), `After(ms, m, id)` самой себе, `ActorVTask.Stop(r)`; `Stopped`, `Dropped`.
- Письмо — до `slotMax` (256) байт, в кольце `mailCap` писем; лишнее отбрасывается и считается в `Dropped`.
- Длинные сообщения WebSocket (решение владельца 04.12.2026). Мост `WebWsActor.NewTask(to, maxLen)` для задачи до `chunkData` (240) байт шлёт письмом `Letter`,
  длиннее (до `maxLen`) — подряд письмами `Chunk` (`id`, `len`, `seq` с нуля, `last`, `binary`, данные до 240 байт; запись ровно в `slotMax`); больше `maxLen` — закрытие 1009.
  Сборка у задачи без кучи: `WebWsActor.Clear(a)`, затем на каждый `Get(ck)` — `Assemble(a, ck, buf)` с буфером вызывающего, по одному `Asm` на соединение:
  `done` (сообщение в `buf[0..a.len-1]`, `a.binary`), `more`, `badOrder` (кусок потерян, переставлен или повторён — начатое брошено, ждём `seq 0`; `a.broken` считает прерванные), `tooBig`.
  Кусок сверх кольца `mailCap` отбрасывается и идёт в `Dropped`, разрыв ловит `Assemble`; письмо, которое не принял ящик `ActorV`, — в `lost` моста (длинное сообщение — один раз). Обычный `ActorV` — как раньше, одним `Letter` до `maxData`.
  Тесты: `Web_devWsActor` (11, ядро active); подробности — заголовок `WebWsActor`.
- Режим нитей: письмо принимает рабочая нить, кольцо под спин-замком, а будит задачу опрос действием Services на главной нити (`ActorV.Poll`, 1 мс).
- Надзор: трап в `Main` или остановка останавливает ящик (наблюдатели получают `Terminated`); перезапуска по стратегии нет — родитель делает новый `Start`.
- Для задачи в `ActorV` добавлены `ReplyTo(to, rid, answer)` (ответ не из `Receive`) и `TellFrom(to, m, from)`.
Тесты: `Actor_devVTask` (11, ядро active).

## 2. Виртуальные акторы без выделений

Интерфейс `ActorVGrain` одобрен владельцем 03.12.2026 (план —
`docs/vactors-plan.md`, шаг 3; решение — ADR 0046; замеры — `docs/measurements.md`, раздел 24).

`ActorVGrain` — виртуальные акторы поверх `ActorV` (раздел 1) на одном процессе: адрес — вид и
ключ, актора нет, пока ему не написали, простаивающий выгружается снимком и поднимается следующим
письмом.

- *Адрес* `Id` — вид и ключ `LONGINT`, 16 байт; его можно класть в письма. `IdOf(k, key, id)`;
  строку в ключ превращает `KeyOf` (FNV-1a 64; разные строки могут совпасть, вероятность
  ~n²/2⁶⁵).
- *Состояние* — две записи без указателей. Сохраняемая — расширение `ActorVGrain.State` с методом
  `Handle(self, t, m)`; она уходит в снимок копией байтов. Временная — расширение `Temp` (или
  `NoTemp`): в снимок не идёт, после каждого подъёма — нули. Указатель в любой из них или
  раскладка, разная на i386 и amd64, — отказ `RegisterKind`.
- *Подъём*: `Tell(id, m)` неподнятому ключу читает снимок из хранилища, занимает ячейку `ActorV` и
  кладёт письмо; первым придёт `ActorV.Started` — состояние уже поднято.
- *Выгрузка*: `SetIdle(k, n)`; `Tick(k, max)` — проход по ячейкам вида: актор без писем в ящике,
  не получавший писем `n` проходов, пишет снимок и останавливается (`Stopping` придёт ему
  последним; изменения в нём в снимок не попадают). `Passivate(id)` — сразу. Вид с
  `store = NIL` — «без журнала»: выгрузка его просто забывает.
- *Снимок* — заголовок (номер имени типа по словарю хранилища, версия `SetVersion`, длина) и байты.
  Версия другая — перевод `AddConverter(k, версия, образец старого типа, Converter)`; перевода нет
  или имя типа чужое — актор «чужой»: письмо отвергается (`lastRes = alien`), байты в хранилище
  остаются. Хранилище — абстрактный `Store`; `NewMemStore()` держит снимки в памяти процесса вне
  кучи.
- *Перезапуск* после трапа (стратегия корня `ActorV`) поднимает последний снимок.
- *Запросы*: из обработчика — `Request(id, m, ms, rid)`, ответ — `ActorV.Reply`, тайм-аут —
  `ActorV.Timeout`. `Ask(id, q, ms, answer)` ждёт ответа только вне `Run`; из обработчика — трап
  `askInHandler`.
- *Исполнитель* — тот же `ActorV.Run`.

```
MODULE ObxActor14;
	IMPORT Console, Strings, ActorV, ActorVGrain;

	TYPE
		Deposit = RECORD (ActorV.Msg) sum: INTEGER END;
		Balance = RECORD (ActorV.Msg) END;
		Answer = RECORD (ActorV.Msg) sum, seen: INTEGER END;

		Account = RECORD (ActorVGrain.State) sum, deposits: INTEGER END;
		Cache = RECORD (ActorVGrain.Temp) seen: INTEGER END;

	VAR
		accounts: ActorVGrain.Kind;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (VAR a: Account) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
		VAR ans: Answer;
	BEGIN
		WITH m: ActorV.Started DO Say("up, sum = ", a.sum)
		| m: Deposit DO INC(a.sum, m.sum); INC(a.deposits); INC(t(Cache).seen)
		| m: Balance DO ans.sum := a.sum; ans.seen := t(Cache).seen; IF ActorV.Reply(ans) THEN END
		| m: ActorV.Stopping DO Say("down, sum = ", a.sum)
		ELSE
		END
	END Handle;

	PROCEDURE Show (IN who: ActorVGrain.Id);
		VAR q: Balance; ans: Answer;
	BEGIN
		ASSERT(ActorVGrain.Ask(who, q, 1000, ans), 100);
		Say("balance = ", ans.sum); Say("deposits since up = ", ans.seen)
	END Show;

	PROCEDURE Do*;
		VAR sample: Account; cache: Cache; alice: ActorVGrain.Id; d: Deposit; res, n, k: INTEGER;
	BEGIN
		ActorVGrain.RegisterKind("account", sample, cache, ActorVGrain.NewMemStore(), accounts, res);
		ActorVGrain.SetIdle(accounts, 1);
		ActorVGrain.IdOf(accounts, ActorVGrain.KeyOf("alice"), alice);
		d.sum := 10; ASSERT(ActorVGrain.Tell(alice, d), 101);
		d.sum := 5; ASSERT(ActorVGrain.Tell(alice, d), 102);
		n := ActorV.Run(-1);
		Show(alice);
		k := ActorVGrain.Tick(accounts, -1);
		n := ActorV.Run(-1);
		Say("passivated: ", k);
		Show(alice)
	END Do;

END ObxActor14.
```

Вывод — как на странице [ObxActor14](../../../Obx/Docu/ru/Actor14.md).

### 2.1. Журнал пачками

Решение — ADR 0048, замеры — `docs/measurements.md`, раздел 26. Реализации — модуль
`ActorVJournal`.

- `SetLog(log)` — журнал процесса: `ActorVJournal.OpenLog(путь, res)` (свой файл, fsync на пачку)
  или `NewJournalLog(j, поток)` поверх `ActorKvJournal`/Raft. Снимки — `OpenStore(путь, res)`.
- Пишется вид, у которого есть хранилище; `SetJournal(k, FALSE)` снимает его с журнала.
- Письма копятся в пачку; `Flush()` за проход пишет её одной записью, потом отложенные снимки и
  выгрузки. Пока `Flush` не вернул `TRUE`, письма прохода не подтверждены.
- При старте: `SetLog`, регистрация видов, `Recover(res)` — снимки плюс проигрыш хвоста; письма
  из обработчиков во время проигрыша не отправляются.
- `Checkpoint()` — снимки всех, уборка хранилища и обрезка журнала; `SetSnapEvery(k, n)` — снимок
  ключа через n писем.
- `Passivate(self)` из обработчика выполняется после письма; актор, отправивший `Request`, не
  выгружается до тайм-аута ответа.
- Перезапуск после трапа поднимает снимок и проигрывает хвост: письма ключа из журнала после
  снимка и из несброшенной пачки, по порядку, сразу после `Started` (`ActorV.Replay`). На хвосте
  письма из обработчика не отправляются и в пачку второй раз не пишутся; письмо, на котором
  случился трап, не повторяется. Перезапуск читает журнал с последней обрезки — `Checkpoint`
  держит его коротким (ADR 0052).

### 2.2. Сеть и кластер

`ActorVNet` (ADR 0049) разносит виртуальных акторов по узлам. Один узел на процесс.

```
VG.RegisterKind("account", sample, none, VG.NewMemStore(), accs, res);
ActorVNetTcp.New("10.0.0.1:7100", w, res);
ActorVNetTcp.Peer(w, "B", "10.0.0.2:7100");
ActorVNet.Join("A", w);	(* модуль — маршрутизатор ActorVGrain *)
ok := ActorVNet.SetAlive("B", TRUE); moved := ActorVNet.Rebalance();
LOOP	(* главный цикл узла *)
	k := ActorVNetTcp.Poll(w, 1); n := ActorV.Run(-1);
	ok := VG.Flush(); k := ActorVNet.Flush()
END
```

- **Маршрут.** Ключ попадает в одну из 4096 корзин. Корзина принадлежит живому члену с наибольшим
  весом рандеву-хеша `ActorVHash.Weight` (тот же вес у всех узлов). Состав задаёт `SetAlive`
  (новый член добавляется): службу состава ведёт тот, кто знает о жизни узлов.
  `VG.Tell` чужому ключу кладёт байты письма в пачку узла-владельца. `VG.Request` и `VG.Ask` чужому
  ключу дают отказ `remote`.
- **Кадр.** `ActorVNet.Flush` в конце прохода отдаёт по кадру на узел. Кадр несёт словарь видов и
  типов писем с отпечатком раскладки. Если отпечаток у получателя другой, письма этого типа
  отвергаются (`badLayout`).
- **Рукопожатие.** Узел с другим отпечатком видов (и типов из `Declare`) не соединяется. Узлы i386
  и amd64 соединяются: раскладка у переносимых записей одна.
- **Переезд.** `Rebalance` после смены состава выгружает ключи ушедших корзин и отправляет их
  снимки новому владельцу (`TakeOut`/`PutIn`). Следующее письмо поднимает актора там.
- **Потеря узла.** Пример кластера муравьёв (`Actor_dev/Mod/VAntsNet.cp`, ADR 0062): ключи
  группируются в зоны из ~170 корзин; погибший узел усыновляет живой — читает его снимки слоем и
  отдаёт ключи через `Rebalance`. Снимок на каждом проходе до отправки писем; ходы — «хотя бы раз».
  Не делайте зону из одной корзины: `Bucket` совпадает с хешем таблицы ключей `ActorVGrain`, ключи
  садятся в одно место и таблица вырождается.
- Доставка «не более одного раза». Запросов и надзора между узлами пока нет.
- **TLS 1.3 (ADR 0100).** `ActorVNetTcp.Secure(w, cfg)` с `cfg` из `ActorVTls.Load(корень, сертификат, ключ, cnsa, cfg, res)`
  ведёт каждое соединение через канал `ActorVSec`: взаимная проверка сертификатов, гибрид X25519MLKEM768, с `cnsa` —
  режим CNSA. Имя узла — DNS-имя в SAN: исходящее соединение к узлу X ждёт сертификата с именем X, принятое сверяет
  имя из сертификата с именем рукопожатия провода (иначе закрывается, `forged`). В рабочем режиме не выделяет.
  Сертификаты — `tools/vtls-certs.sh`. То же у `RaftVNodeTcp.Secure` и `PeerAs`.
- **Смена сертификата и отзыв (ADR 0103).** `ActorVTls.Rotate(c, res)` перечитывает корень, сертификат и ключ из
  файлов, которые запомнил `Load`, и подставляет новый контекст: следующие соединения идут с новым сертификатом,
  открытые доживают со старым. До подстановки смена проверяется — ключ обязан быть от нового сертификата; иначе
  `res` — `badKey`, `badRoot`, `badCertificate` или `noFiles`, и прежний контекст остаётся на месте. `RotatePem`
  делает то же с текстами PEM. Отзыв: `Revoke(c, номер)`, `RevokeFile(c, путь, res)` и `Rescan(c, res)` ведут
  список отозванных серийных номеров — шестнадцатеричных, по номеру в строке, `#` — комментарий. Сертификат второй
  стороны с номером из списка отвергается при рукопожатии, а когда список сменился, каждое живое соединение
  сверяется заново при следующем обращении провода и рвётся. `Signal(c, файл, acted)` перечитывает список и делает
  `Rotate`, когда содержимое файла-сигнала изменилось; чаще раза в 100 мс файл не смотрится. Номер для списка даёт
  `SerialOfFile`. Счётчики: `rotations`, `rotateFailed`, `revoked`, `listed`. В рабочем режиме (`Write`, `Flush`,
  `Recv`) сверка со списком не выделяет память; `Rotate`, `Revoke` и `Rescan` выделяют, их зовут вне цикла письма.
  Узлы муравьёв и процессы сетевого сценария Raft читают `CERTDIR/revoked.txt` и сигнал `DIR/signal`; проверка —
  `tools/test-ants.sh --rotate`, `tools/test-ants.sh --revoke`, `tools/test-raftv-net.sh --rotate`,
  `tools/test-raftv-net.sh --revoke`.
- **Срок сертификата и CRL (ADR 0104).** `CryptoTLS` сверяет `notBefore` и `notAfter` сертификата второй стороны при
  рукопожатии: истёкший и ещё не начавшийся сертификат обрывает его (`failed`). `Rotate` и `RotatePem` не принимают
  сертификат вне срока (`badCertificate`). CRL корня кластера (PEM, RFC 5280) принимают `RevokeCrl(c, pem, res)` и
  `RevokeCrlFile(c, путь, res)`: издатель — корень из `Config`, подпись и срок списка (`thisUpdate`, `nextUpdate`)
  проверяются, номера отозванных идут в тот же отбор, что и список `Revoke` (при рукопожатии и на живом соединении);
  новый CRL заменяет прежний. Отказ — `badCrl` (не CRL), `crlUntrusted` (чужой издатель, поддельная подпись),
  `crlStale` (срок списка вышел); прежний CRL остаётся. Счётчики: `crlListed`, `crlUpdates`, `crlFailed`. `Rescan` и
  `Signal` перечитывают и файл CRL. Узел Raft с отозванным или просроченным сертификатом в кластер не входит
  (`Raft_devVNodeTcp`, `TestTls*Excluded`).
- **Промежуточные центры, несколько CRL, срок на живом соединении (ADR 0111).** Издатель CRL — корень или промежуточный
  центр, которому верит `Config`: центр берётся из цепочки в файле собственного сертификата узла (лист, затем центр) или
  из `AddIssuers(c, pem, res)` (центр обязан вести к корню `Config`). Номер из списка издателя X отзывает только
  сертификат, выданный X. В одном тексте или файле может быть несколько CRL (по одному на издателя): принимаются все
  или ни одного, текст заменяет прежние CRL целиком. Подписи CRL — ECDSA (P-256, P-384 в CNSA) и RSA. Проверенное
  соединение раз в 250 мс сверяет срок цепочки второй стороны (лист и промежуточные) с часами хоста; истёкший
  сертификат рвёт соединение (`expired`, входит в `failed`), память не выделяется. Живые прогоны: `tools/test-ants.sh` и
  `tools/test-raftv-net.sh` с `--crl` (CRL корня из `CERTDIR/crl.pem`) и `--ica` (цепочка с центром, CRL центра).
- **Отзыв центра, глубокие цепочки, свой срок (ADR 0118).** Отзыв сверяется у каждого звена цепочки второй стороны:
  номер самого промежуточного центра в CRL корня (или вышестоящего центра) отвергает все цепочки под ним при
  рукопожатии и на живом соединении (`revoked`). Цепочка корень, центр, центр, лист работает (оба центра узнаются из
  файла сертификата узла или `AddIssuers`); глубина ограничена `SetMaxDepth(c, n)` (по умолчанию 8, предел
  `CryptoX509`; глубже — `tooDeep`). Срок собственной цепочки узла сверяется при открытии канала и раз в 250 мс на
  живом: вышел — канал не открывается или рвётся (`ownExpired`, `why` — причина). `tools/test-raftv-net.sh --ica-node`:
  P1 от центра, прочие от корня, CRL корня отзывает центр.
- **Отозванный центр снят из набора (ADR 0134).** Центр, которого касается список отозванных (его номер или номер центра
  над ним, в `Revoke`/файле либо в CRL его издателя), не считается издателем CRL: `issuerCount` — центры в силе,
  `issuerRevoked` — снятые; CRL, подписанный снятым центром, не принимается (`crlDropped`, при единственном —
  `crlUntrusted`). Иначе держатель ключа отозванного центра вернул бы себе доверие, заменив список корня своим.
  Прежние CRL других издателей при этой проверке учитываются, пока в новом тексте нет их замены. Снятие обратимо: пустой
  CRL корня возвращает центр. Состояние читается снимком, рукопожатия не ждут и не гонятся с Refresh.

Проверка по TCP: `tools/test-vcluster.sh` (`--mixed` — узел i386).

### 2.3. Напоминания и таймер выгруженному

`ActorVRemind` (ADR 0050) — напоминания виртуальным акторам. Напоминание лежит в хранилище: оно
переживает выгрузку актора и перезапуск процесса. В срок оно поднимает актора письмом `Reminder`.

```
VR.Open(st, NIL);	(* хранилище узла (FileStore — на диске), часы стены *)
ok := VR.Register(id, 1, 60000, 0);	(* номер 1: через минуту, один раз *)
ok := VR.Register(id, 2, 1000, 5000);	(* номер 2: через секунду, затем каждые 5 с *)
ok := VR.Cancel(id, 2);
LOOP	(* главный цикл *)
	n := ActorV.Run(-1); ok := VG.Flush(); k := VR.Fire(-1)
END

PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
BEGIN
	WITH m: VR.Reminder DO (* m.no, m.due, m.period *) ... END
END Handle;
```

- Напоминание — (адрес, номер, срок, период). Тот же номер заменяет прежнее. Период 0 — один раз.
  У актора не больше `maxPerActor` (64) напоминаний.
- `Register`, `Cancel`, `Get`, `Count` можно звать из обработчика и снаружи. На проигрыше журнала
  вызовы молчат.
- `Fire` зовут в главном цикле, не из обработчика. Он шлёт письма срокам до «сейчас». Письмо
  приходит хотя бы раз: после падения процесса до следующего `Fire` оно может прийти снова.
  Пропущенные за простой сроки периодического не догоняются: приходит одно письмо, следующий срок —
  первый после «сейчас».
- В памяти лежат только ближние сроки: корзины времени до «сейчас» + `ahead`. Остальные лежат в
  хранилище корзинами по `bucketMs` (`SetWheel` до первого `Open` нового хранилища). Миллионы
  напоминаний занимают хранилище, а не память.
- `Flush` — правки и `Sync` хранилища (перед остановкой процесса). Без него напоминание переживает
  kill -9, но не потерю питания.
- Кластер (`ActorVNet`): напоминание живёт у владельца корзины ключа. `Fire` не шлёт письма чужим
  ключам. `Rebalance` уносит напоминания ушедших ключей вместе со снимками. Часы узлов должны идти
  вместе.

**Таймер выгруженному.** `ActorVGrain.After(id, ms, m, tid)` — письмо `m` через `ms` мс. Если к
сроку актор выгружен, письмо поднимает его, мёртвого письма нет. Таймер живёт в памяти процесса:
перезапуск он не переживает, для этого напоминания. Снять таймер — `ActorV.Cancel(tid)`.

Проверки: `Actor_devVRemind` (тесты), `tools/vremind-crash.sh` (kill -9), `tools/stress-vremind.sh`
(замер).

**Пример: Particle Life.** Клетка сетки — виртуальный актор с частицами в состоянии фиксированного
размера, соседи обмениваются ореолом и перешедшими частицами письмами без общего такта (`ObxLife`,
`ObxLifeView`, ADR 0060, `measurements.md` §35; страница `Obx/Docu/ru/Life.md`).

**Пример: город и эпидемия.** Места и жители — виртуальные акторы, распорядок и болезнь — напоминания
`ActorVRemind` на модельных часах, суточные окна районов — `ActorVWindow`, неактивные жители уходят
в хранилище (`ObxCity`, `ObxCityView`, ADR 0061, `measurements.md` §36; страница
`Obx/Docu/ru/City.md`).

## 3. Потоки

Раздел 5а плана `docs/vactors-plan.md`. Общее правило ядра то же: элементы и письма — записи без
указателей, на горячем пути выделений нет, обобщённых типов и замыканий нет — их место занимают
записи пользователя с методами, типы сверяются по описателям при сборке.

Все пять потоков по очереди — на странице примера [ObxActor16](../../../Obx/Docu/ru/Actor16.md)
(`ObxActor16.Do`: `Seq` → `Rx` с таймером → `Flow` → `VStream` → `VWindow`).

### 3.1. Последовательности `ActorSeq` (pull)

ADR 0053. Ленивая цепочка, как F# `seq`: элементы читаются по одному вызовом `Next`.

```
TYPE
	Pair = RECORD (Seq.Item) a, b: INTEGER END;
	Even = RECORD (Seq.Pred) END;	(* условие *)
	Square = RECORD (Seq.Mapper) END;	(* Int -> Pair *)

PROCEDURE (VAR p: Even) Test (IN x: Seq.Item): BOOLEAN;
BEGIN RETURN ~ODD(x(Seq.Int).v) END Test;

PROCEDURE (VAR f: Square) Map (IN x: Seq.Item; VAR y: Seq.Item);
BEGIN y(Pair).a := SHORT(x(Seq.Int).v); y(Pair).b := y(Pair).a * y(Pair).a END Map;

VAR r: Seq.Range; s: Seq.Seq; e: Even; f: Square; i: Seq.Int; p, out: Pair;
...
Seq.SetRange(r, 1, MAX(LONGINT), 1);
Seq.From(s, r, i);	(* источник и его буфер: тип цепочки — Int *)
Seq.Filter(s, e); Seq.Map(s, f, i, p); Seq.Take(s, 5);	(* Map: образец входа i, буфер выхода p *)
WHILE s.Next(out) DO ... END	(* s.res = Seq.ok, иначе ошибка сборки *)
```

- Звенья: `Filter`, `Map`, `Take`, `Skip`; источники подряд — `Concat` (до звеньев); до конца —
  `Fold(s, f, x)` (запись `Folder` с методом `Add`), `Count(s, x)`.
- Записи, отданные цепочке (источник, условие, буферы), должны жить, пока цепочка читается.
- Тип входа `Map` и тип `x` у `Next` сверяются с типом цепочки; ошибка — `s.res = badType`, тип с
  указателем — `hasPointers`. `Take` не читает источник после n-го элемента.
- Источники: `Range` (`SetRange`), `Array` (`Over(a, arr[0], n)`), `Keys` (`OverKind` — ключи со
  снимком, `OverActive` — поднятые, `OverStore` — ключи хранилища), `Journal` (`FromLog(j, log,
  after)` — письма журнала пачек после записи `after`; элемент `Letter`, тело — `Body(l, m)`).
  `FromPending(j)` — письма несброшенной пачки (`ActorVGrain.ReadPending`); с `Concat` — журнал до
  «сейчас».
- `Seq` — сам источник: цепочку можно вложить в другую.

Проверки: `Actor_devSeq` (тесты, порчи `SEQ_MUT`), `Actor_devSeq.Bench` (замер, measurements §31).

### 3.2. Rx-цепочки `ActorRx` (push, внутри актора)

ADR 0054. Цепочка живёт в состоянии актора; элементы — письма; между звеньями писем нет.

```
TYPE
	Host = RECORD (ActorV.State)
		c: Rx.Chain; o: MyObserver; even: Even; sq: Square; num: Num; big: Big; b: Rx.Batch
	END;

PROCEDURE (VAR s: Host) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	VAR ok: BOOLEAN; no: INTEGER;
BEGIN
	WITH m: ActorV.Started DO
		Rx.Init(s.c, self, 1, s.num);	(* номер цепочки 1, вход — Num *)
		Rx.Filter(s.c, s.even); Rx.Map(s.c, s.sq, s.num, s.big);	(* Num -> Big *)
		Rx.Buffer(s.c, 100, 50, s.b);	(* пачка по 50 или через 100 мс *)
		no := Rx.Subscribe(s.c, s.o)	(* или Rx.ObserveOn(s.c, другойАктор) *)
	| m: Num DO ok := Rx.Push(s.c, m)
	| m: Rx.Tick DO ok := Rx.OnTick(s.c, m)	(* таймеры звеньев *)
	ELSE
	END
END Receive;
```

- Звенья: `Map`, `Filter`, `Scan` (накопитель `Acc`: `Add`, `Get`, `Reset`), `Take`, `Distinct`
  (таблица `Seen`), `Throttle`, `Debounce`, `Buffer`, `Window`, `Delay`.
- Время: таймер `ActorV.After` себе письмом `Tick`, которое `Receive` отдаёт в `OnTick`.
- `Complete` сбрасывает накопленное и зовёт `OnDone`; `Fail` — `OnError`. Закрытая цепочка
  отвергает `Push`.
- Подписчики: `Subscribe` (запись `Observer`), `Pipe` (в другую цепочку того же актора — слияние),
  `ObserveOn` (письмом другому актору; конец — письма `Done`/`Error`). `Unsubscribe(c, номер)`.
- У виртуального актора цепочка — во временной части и строится заново после `Started`.

Проверки: `Actor_devRx` (тесты, порчи `RX_MUT`), `Actor_devRx.Bench` (measurements §31.2).

### 3.3. Стадии со спросом `ActorFlow`

ADR 0055. Между акторами-стадиями элементы идут только под спрос: получатель шлёт `Demand(n)`,
отправитель шлёт не больше n элементов.

```
(* источник *)
| m: Flow.Demand DO ok := Flow.OnDemand(s.out, m);
	WHILE (s.next <= s.limit) & Flow.Emit(s.out, item) DO INC(s.next) END;	(* Emit = FALSE — нет кредита *)
	IF s.next > s.limit THEN Flow.Finish(s.out, self) END
(* приёмник *)
| m: Arg DO ok := Flow.Connect(s.in, self, m.up, 64)	(* первый Demand(64); второй Connect — слияние *)
| m: Item DO IF Flow.Got(s.in, m) THEN ... END; Flow.Refill(s.in, self, 64)
| m: Flow.Complete DO IF Flow.OnComplete(s.in, m) THEN (* все источники кончились *) END
(* поток: просит не больше, чем может отдать *)
| m: Item DO IF Flow.Got(s.in, m) THEN ok := Rx.Push(s.c, m) END; Flow.Refill(s.in, self, Flow.Credit(s.fwd.out))
```

- `Out` — подписчики и их кредиты; `Emit` шлёт всем (broadcast), когда кредит есть у каждого.
- `In` — до 8 источников; просьба идёт пачкой, когда запрошенного осталось половина `batch`.
- Звенья внутри стадии — цепочка `ActorRx`: им письма не нужны. Новая стадия-актор — только ради
  границы.

Проверки: `Actor_devFlow` (тесты, порчи `FLOW_MUT`), `Actor_devFlow.Bench` (measurements §31.3).

### 3.4. Потоки `ActorVStream` (как Orleans Streams)

ADR 0056. Поток — виртуальный актор; подписчики — виртуальные акторы по `Id`.

```
TYPE Temp = RECORD (VS.Event) celsius, pad: INTEGER END;	(* событие: stream и pos ставит поток *)
VS.NewKind("sensors", store, k, res);	(* store # NIL при VG.SetLog — надёжный; NIL — лёгкий *)
VS.StreamId(k, "sensors", "room-1", s);
ok := VS.Subscribe(s, me, 0);	(* me — VG.Id подписчика; 0 — только новое *)
e.celsius := 21; ok := VS.Publish(s, e);

(* подписчик: Cursor — в его состоянии *)
| m: Temp DO IF VS.Accept(st.cur, m) THEN (* новое, m.pos *) END	(* FALSE — повтор *)
| m: ActorV.Started DO ok := VS.Resume(st.cur, s, self)	(* после подъёма: догнать с cur.pos + 1 *)
```

- Подписчиков сверх 8 поток держит страницами в хранилище своего вида.
- Надёжный поток: позиция = запись журнала × 2^20 + номер события в записи; догоняние читает журнал
  и несброшенную пачку. Догнать можно то, что журнал ещё хранит (до `Checkpoint`).
- Лёгкий поток: позиция — счётчик, догоняния нет, выгрузка забывает подписчиков.
- В кластере поток живёт у владельца корзины своего ключа; письма ему и от него идут кадрами.

Проверки: `Actor_devVStream` (тесты, порчи `VSTREAM_MUT`), `Actor_devVStream.Bench` (measurements §31.4).

### 3.5. Окна по ключу `ActorVWindow` (как Flink)

ADR 0057. Ключ — виртуальный актор, окна — запись `Windows` в его состоянии.

```
TYPE Counter = RECORD (VG.State) w: VW.Windows END;

PROCEDURE (VAR s: Counter) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
BEGIN
	WITH m: Ev DO
		IF s.w.size = 0 THEN VW.Init(s.w, 300, 100) END;	(* окно 300 мс, шаг 100 *)
		ok := VW.Add(s.w, m.t, 1); ok := VW.Arm(s.w, self, 1)	(* напоминание № 1 на конец окна *)
	| m: VR.Reminder DO n := VW.Due(s.w, self, sink, 1)	(* окна — письмами VW.Result в sink *)
	ELSE
	END
END Handle;
```

- `size = slide` — окна встык, `size > slide` — скользящие. Пустые окна не уходят.
- Событие уже ушедшего окна попадает в `late`, событие дальше кольца (32 доли) — в `overflow`.
- Контрольная точка — `VG.Checkpoint`. После падения окно уходит хотя бы раз, поэтому приёмник
  отсекает повтор по `(key, end)`.

Проверки: `Actor_devVWindow` (тесты, порчи `VWIN_MUT`), `Actor_devVWindow.Bench` (measurements §31.5).

## 4. Отладчик акторов

Модули `ActorVDebug` (данные) и `ActorVDebugView` (окна и команды) — интерфейс одобрен владельцем 03.12.2026
(ADR 0083). Работают с ядром `active`. Отладчик ничего не стоит, пока выключен: в `ActorV` одна процедурная
переменная, на каждой точке — сравнение с `NIL`.

### 4.1. Включение и команды

```
ActorVDebugView.TraceOn            включить трассу писем (кольцо 65 536 событий, 64 байта каждое, один mmap)
ActorVDebugView.TraceOff           выключить (кольцо остаётся читаемым; освободить — ActorVDebug.Free)
ActorVDebugView.Actors             живые акторы: вид, ключ, состояние, длина ящика, нить; самые нагруженные
ActorVDebugView.LettersTop         последние письма самого загруженного актора
ActorVDebugView.Letters('вид:ячейка:поколение')   письма указанного актора (ссылки из отчёта «Акторы»)
ActorVDebugView.Dead               мёртвая почта (кому, от кого, тип, причина)
ActorVDebugView.Traps              трапы под надзором: актор, номер, стек со ссылками в исходник
ActorVDebugView.Graph              граф «кто кому пишет» за окно кольца: рёбра по видам, число писем
ActorVDebugView.Stuck              зависшие: первый вызов снимает срез, второй (через секунды) сверяет
ActorVDebugView.ActorsLog … StuckLog   те же отчёты в консоль (LettersTopLog тоже)
```

Команды открывают отчёт в окне (`Views.OpenAux`); ссылки в нём — на письма актора и на исходник процедуры кадра
(`DevReferences`). Из программы: `ActorVDebug.Enable(capacity)` -> `Letters`, `DeadList`, `GetTrap`, `Scan`, `Graph`,
`Sample`/`Stuck`; тексты — `ActorVDebugView.WriteActors/WriteLetters/WriteDead/WriteTraps/WriteGraph/WriteStuck`
над `TextMappers.Formatter` (их же зовут тесты).

Состояния в отчёте «Акторы» — флаги `ActorV.Info`: идёт, готов, останавливается, ждёт детей, пауза после отказа,
письмо на пути, в очереди нити.

### 4.2. Что отладчик не делает

- Трап на **рабочей нити** (ADR 0079): стек снимается из места трапа этой нити — `ActorV.SetPlaceHook` получает pc, sp, fp
  в обработчике трапа до отката (ядро Linux отдаёт их в `LinKernel.WorkerTrap`, Windows — из контекста исключения),
  копия 2 КБ от fp, до 16 кадров. Хуже, чем у главной нити, только когда цепочка кадров обрывается вне модулей BB.
- **Длина ящика** в режиме нитей не считает письма, которые ещё не приняты ящиком (флаг «письмо на пути»).
- «Переход к стеку» — след кадров со ссылками; окно `DevDebug` с переменными открывает сам `DevDebug` в обработчике
  трапа.
- Трасса стирает старое: «граф» и «письма» — за окно кольца; число потерянных события печатается.

### 4.3. Проверки

`Actor_devVDebug` (18 тестов; порчи `VDBG_MUT=0..11`: `tools/vdebug-mut.sh`), GUI-сценарий
`tools/test-gui.sh Actor_devVDebugGui`. Под gdb — `tools/gdb/bb.py` и `docs/debugging-gdb.md`.

## 5. Плотные акторы

Модуль `ActorDense` опытный: его интерфейс не согласован и может измениться.

Муравейник из ста миллионов муравьёв обычными акторами строить дорого. У актора `ActorV` свой
ящик, адрес с именем, родитель и наблюдатели; муравью, у которого три числа состояния, всё это не
нужно, а место и время на каждое письмо оно отнимает. Стадо из примера `ObxAnts` обходит это тем, что один актор ведёт десять тысяч
муравьёв в своём массиве, — но тогда муравей перестаёт быть актором: у него нет ни адреса, ни
ящика, и письма между муравьями программист раскладывает сам.

Сборщик не обходит того, чего в куче нет. Модуль `ActorDense` держит акторы одного типа в памяти,
взятой прямо у системы. *Вид* (`Kind`) — один объект кучи на все акторы с одним типом состояния;
ему принадлежат участок *ячеек* и очередь писем, оба вне кучи. Такие акторы названы плотными:
актор — это ячейка в сплошном участке, а не объект.

В памяти, которой сборщик не видит, не может лежать указатель в кучу: объект, на который он
смотрит, сборщик счёл бы мусором. Поэтому всё, из чего состоит плотный актор, — числа. *Состояние*
— запись пользователя, расширение `ActorDense.State`, без указателей. Письмо `Msg` — запись с
полями `what`, `a`, `b`, `c` и адресом отправителя `from`; оно копируется в очередь целиком. Адрес
`Ref` — три числа: номер ячейки, *поколение* ячейки и номер вида. Поколение растёт, когда актор
останавливается и когда ячейку занимает следующий, поэтому адрес остановленного актора не
совпадает ни с пустой ячейкой, ни с её новым жильцом.

Вид создаёт `Register`. Ему передают переменную типа состояния; значение не важно, нужен её тип.
По описателю типа библиотека узнаёт размер записи и читает список смещений указателей — тот
самый, по которому идёт сборщик. `Spawn` занимает ячейку и возвращает адрес; состояние нового
актора заполнено нулями. `Post` кладёт копию письма в очередь вида, `Run` снимает письма по
порядку и зовёт `Receive` адресата. Очередь у вида одна, поэтому письма одному актору приходят в
том порядке, в каком их послали. Состояние `Receive` получает VAR-параметром: это сама ячейка, без
копии. Пользователь пишет запись и её `Receive`; `SYSTEM` его модуль не импортирует.

Вне `Receive` до состояния добирается *посетитель* — запись-расширение `ActorDense.Visitor` с
методом `Do`. `With(ref, v)` зовёт `v.Do` на состоянии одного актора, `ForEach(k, v)` — на каждом
живом акторе вида по возрастанию номера ячейки. Посетитель лежит на стеке вызывающего и уносит
оттуда и туда что угодно: счётчик, сумму, новое значение поля.

```
MODULE ObxActor12;
	IMPORT Console, Strings, ActorDense;

	CONST
		ants = 1000;
		step = 1;	(* шаг на a клеток вправо; на третьей клетке муравей находит крошку *)
		crumb = 2;	(* крошка для матки *)

	TYPE
		Ant = RECORD (ActorDense.State) x, food: INTEGER END;
		Census = RECORD (ActorDense.Visitor) count, food: INTEGER END;

	VAR
		herd: ActorDense.Kind;

	PROCEDURE (VAR a: Ant) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
		VAR c: ActorDense.Msg;
	BEGIN
		IF m.what = step THEN
			INC(a.x, m.a);
			IF a.x = 3 THEN
				c.what := crumb; c.a := 1; c.b := 0; c.c := 0; c.from := self;
				IF ActorDense.Post(m.from, c) THEN END
			END
		ELSIF m.what = crumb THEN INC(a.food, m.a)
		END
	END Receive;

	PROCEDURE (VAR v: Census) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		INC(v.count);
		WITH s: Ant DO INC(v.food, s.food) ELSE END
	END Do;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE Do*;
		VAR sample: Ant; r: ARRAY ants OF ActorDense.Ref; m: ActorDense.Msg; v: Census;
			i, round, res, letters: INTEGER;
	BEGIN
		ActorDense.Register(sample, herd, res);
		ASSERT(res = ActorDense.ok, 100);
		FOR i := 0 TO ants - 1 DO ASSERT(ActorDense.Spawn(herd, r[i]), 101) END;
		m.what := step; m.a := 1; m.b := 0; m.c := 0; m.from := r[0];	(* матка — муравей 0 *)
		letters := 0;
		FOR round := 1 TO 3 DO
			FOR i := 1 TO ants - 1 DO
				IF ActorDense.Post(r[i], m) THEN END
			END;
			INC(letters, ActorDense.Run(herd, -1))
		END;
		v.count := 0; v.food := 0; ActorDense.ForEach(herd, v);
		Say("ants: ", v.count);
		Say("letters handled: ", letters);
		Say("crumbs at the queen: ", v.food);
		IF ActorDense.Stop(r[7]) & ActorDense.Post(r[7], m) THEN END;
		letters := ActorDense.Run(herd, -1);
		Say("ants after Stop: ", herd.live);
		Say("letters to the stopped ant: ", herd.dead);
		ActorDense.Close(herd)
	END Do;

END ObxActor12.
```

Тысяча муравьёв трижды получает письмо `step`. На третьем шаге муравей шлёт матке письмо `crumb`;
оно ложится в ту же очередь, и тот же `Run` его разбирает — поэтому писем обработано 3996, а у
матки 999 крошек. Седьмого муравья останавливают и пишут по его старому адресу: `Run` сверяет
поколение, письмо не доставляет и считает его в `herd.dead`. Разбор по шагам — на странице
[ObxActor12](../../../Obx/Docu/ru/Actor12.md).

Что будет, если нарушить правила. Тип состояния с указателем — в самом состоянии, в базовом типе,
во вложенной записи или в массиве — `Register` отвергает: `res = hasPointers`, вид не создан.
Компилятор этого не проверяет, проверяет библиотека по описателю типа. Письмо по устаревшему
адресу не доставляется и считается (`k.dead`); письмо на адрес закрытого вида считается в
`strays`. Трап в `Receive` актора не останавливает: письмо потеряно, `k.failed` растёт, состояние
остаётся таким, каким было в момент трапа, `Run` идёт дальше; ядро печатает отчёт о трапе. Надзора
за отдельным плотным актором нет. `Run`, `Close`, `Load` и `Reserve` своего вида из `Receive` и из
посетителя трапуют с кодом 22 (в `Receive` такой трап, как любой другой, считается в `k.failed`).

Одно правило идёт от устройства памяти. Участок ячеек растёт удвоением: библиотека берёт новый
участок, копирует ячейки и возвращает старый. Номера ячеек при этом те же, и адреса остаются в
силе. Но пока идёт `Receive` или `Do`, его VAR-параметр смотрит в старый участок, и переезжать
нельзя. Поэтому `Spawn`, вызванный в это время, получает только свободные ячейки, а когда они
кончились, возвращает `FALSE` и считает отказ в `k.refused`. `Run` перед каждым письмом
держит запас: `spawnRoom` (16) вызовов `Spawn` своего вида из одного `Receive` проходят всегда.
Кому нужно больше, заказывает место заранее вызовом `Reserve`.

Чем платят за плотность:

- в состоянии нет указателей: ни строк в куче, ни списков, ни ссылок на объекты;
- письмо одного вида — четыре числа и отправитель; письма произвольного типа остаются у
  `ActorV`;
- надзора, наблюдения, стека поведений, тайм-аутов и `Ask` нет;
- исполнитель у вида один — тот, кто зовёт `Run`; обычно это актор `ActorV` или задача, которым вид
  принадлежит;
- адрес действует только внутри процесса: `Ref.kind` — номер вида в этом процессе;
- память вида возвращает только `Close`; сборщик вид не уберёт.

Брать плотные акторы стоит, когда сущностей одного типа сотни тысяч и больше, состояние каждой —
несколько чисел, а письма между ними — тоже числа. Сущностям с богатым состоянием, разными
письмами и надзором нужен `ActorV` (раздел 1). Оба вида акторов живут в одном процессе: плотный пул
принадлежит обычному актору, и тот зовёт `Run` из своего `Receive`.

`Save` пишет вид в массив байт куском памяти: заголовок и ячейки с поколениями. `Load` заменяет
акторы вида снимком и отказывает (`badType`), если снимок сделан с типа с другим именем или
размером. Очередь писем в снимок не входит, поэтому снимают между шагами, когда она пуста.

Цена. Замер 01.12.2026, Linux x86-64, машина занята чужой нагрузкой (load average 2–7), три
прогона ступени, команда `tools/iso.sh tools/stress-dense.sh`; таблицы — `docs/measurements.md`,
раздел 22. Муравей с тремя числами занимает 20 байт: 12 байт
состояния и 8 байт заголовка ячейки. Создание стоит 19–31 нс на актор. Сто миллионов муравьёв
создаются за 2,5–2,7 с и занимают 1,9 ГБ; миллиард — за 21,7–22,9 с и 19,1 ГБ. Полная сборка мусора
длится 75–156 мкс при пустом пуле и 75–113 мкс при ста миллионах плотных акторов: от их числа
пауза не зависит. Письмо каждому из ста миллионов и полный разбор занимают 3,5–3,7 с, если слать
пачками по 65 536, то есть 27–28 миллионов писем в секунду; одной очередью на все сто миллионов —
3,9–8,6 с, и очередь на это время занимает ещё 4 ГБ. Случайные пары, когда каждое письмо
попадает в ячейку не из кэша, идут со скоростью 5,5–6,5 миллиона писем в секунду при ста
миллионах акторов и 7–10 миллионов при одном. Удвоение участка на десять миллионов акторов
(190 МБ) занимает 94–115 мс, на сто миллионов — секунду; на это время нужна память под оба
участка. Снимок десяти миллионов пишется за 14–17 мс и читается за 102–118 мс. Плотных акторов
помещается столько, сколько есть памяти по 20 байт на муравья; модуль ограничивает вид
2^30 ячейками.

### 5.1. ActorDense

```
DEFINITION ActorDense;

	CONST
		ok = 0; hasPointers = 1; tooSmall = 2; tooBig = 3; badFormat = 4; badType = 5; noMemory = 6;
		spawnRoom = 16;

	TYPE
		Ref = RECORD
			i-, gen-, kind-: INTEGER
		END;

		Msg = RECORD
			what, a, b, c: INTEGER;
			from: Ref
		END;

		State = ABSTRACT RECORD
			(VAR s: State) Receive (IN self: Ref; IN m: Msg), NEW, ABSTRACT
		END;

		Visitor = ABSTRACT RECORD
			(VAR v: Visitor) Do (IN self: Ref; VAR s: State), NEW, ABSTRACT
		END;

		Kind = POINTER TO LIMITED RECORD
			id-, live-, hi-, cap-: INTEGER;
			delivered-, dead-, failed-, refused-: LONGINT;
			grows-: INTEGER
		END;

	VAR
		strays-: LONGINT;

	PROCEDURE Register (IN sample: State; OUT k: Kind; OUT res: INTEGER);
	PROCEDURE Reserve (k: Kind; cells: INTEGER): BOOLEAN;
	PROCEDURE Close (k: Kind);
	PROCEDURE Clear (OUT r: Ref);
	PROCEDURE Alive (IN r: Ref): BOOLEAN;
	PROCEDURE Spawn (k: Kind; OUT ref: Ref): BOOLEAN;
	PROCEDURE Stop (IN ref: Ref): BOOLEAN;
	PROCEDURE RefAt (k: Kind; i: INTEGER; OUT ref: Ref): BOOLEAN;
	PROCEDURE Post (IN to: Ref; IN m: Msg): BOOLEAN;
	PROCEDURE Pending (k: Kind): INTEGER;
	PROCEDURE Trim (k: Kind);
	PROCEDURE Run (k: Kind; max: INTEGER): INTEGER;
	PROCEDURE With (IN ref: Ref; VAR v: Visitor): BOOLEAN;
	PROCEDURE ForEach (k: Kind; VAR v: Visitor);
	PROCEDURE SnapshotLen (k: Kind): LONGINT;
	PROCEDURE Save (k: Kind; VAR buf: ARRAY OF BYTE; OUT len, res: INTEGER);
	PROCEDURE Load (k: Kind; IN buf: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER);

END ActorDense.
```

**TYPE Ref** — адрес плотного актора: номер ячейки `i`, поколение ячейки `gen`, номер вида `kind`.
Действует внутри процесса. Запись из нулей не адресует никого.

**TYPE Msg** — письмо; копируется целиком. Смысл полей задаёт пользователь; `from` заполняет
отправитель, если ждёт ответа.

**TYPE State** — состояние актора; расширение — запись без указателей. `Receive` обрабатывает
письмо `m`, `self` — адрес этого актора. После `Stop(self)` состояние трогать нельзя; этого
библиотека не проверяет.

**TYPE Visitor** — посетитель; `Do` получает адрес и состояние актора, состояние действует до
возврата из `Do`.

**TYPE Kind** — вид: `id` — номер вида, он же `Ref.kind`; `live` — акторов живо; `hi` — номера
ячеек меньше `hi`; `cap` — ячеек в участке; `delivered` — писем отдано в `Receive`; `dead` — писем
по устаревшему адресу; `failed` — трапов в `Receive`; `refused` — отказов `Spawn` и `Post`;
`grows` — переездов участка ячеек.

**VAR strays** — писем на адрес без вида: вид закрыт или запись — не адрес.

**PROCEDURE Register (IN sample: State; OUT k: Kind; OUT res: INTEGER)** — Пост: `res = ok` и `k` —
новый пустой вид с состоянием типа `sample`; иначе `k = NIL`: `hasPointers` — в типе есть
указатель, `noMemory` — система не дала памяти. Значение `sample` не используется.

**PROCEDURE Reserve (k: Kind; cells: INTEGER): BOOLEAN** — Пред: `k # NIL` — трап 20; вид открыт —
трап 21; состояния вида не отданы в `Receive` или `Do` — трап 22. Пост: `TRUE` — `k.cap >= cells`;
`FALSE` — памяти нет, вид не изменён.

**PROCEDURE Close (k: Kind)** — Пред: `k # NIL` — трап 20; состояния вида не отданы — трап 22.
Пост: память вида возвращена системе, адреса его акторов не действуют; повторный вызов ничего не
делает.

**PROCEDURE Clear (OUT r: Ref)** — Пост: `r` не адресует никого.

**PROCEDURE Alive (IN r: Ref): BOOLEAN** — Пост: `r` адресует живой актор.

**PROCEDURE Spawn (k: Kind; OUT ref: Ref): BOOLEAN** — Пред: `k # NIL` — трап 20; вид открыт —
трап 21. Пост: `TRUE` — `ref` адресует новый актор с состоянием из нулей; `FALSE` — актор не
создан, `ref` не адресует никого, `k.refused` выросло: памяти нет или свободных ячеек нет, а
состояние вида отдано в `Receive` или `Do`.

**PROCEDURE Stop (IN ref: Ref): BOOLEAN** — Пост: `TRUE` — актор был жив и остановлен, его ячейка
свободна; `FALSE` — адрес устарел.

**PROCEDURE RefAt (k: Kind; i: INTEGER; OUT ref: Ref): BOOLEAN** — Пред: `k # NIL` — трап 20; вид
открыт — трап 21. Пост: `TRUE` — ячейка `i` занята, `ref` — адрес её актора; `FALSE` — ячейка
свободна или `i` вне `0 .. k.hi - 1`, `ref` не адресует никого.

**PROCEDURE Post (IN to: Ref; IN m: Msg): BOOLEAN** — Пост: `TRUE` — копия письма в очереди вида
адресата; жив ли адресат, проверит `Run`. `FALSE` — письмо не принято: адрес без вида (`strays`),
номер ячейки вне пула (`k.dead`) или нет памяти на очередь (`k.refused`).

**PROCEDURE Pending (k: Kind): INTEGER** — Пред: `k # NIL` — трап 20. Пост: писем в очереди вида.

**PROCEDURE Trim (k: Kind)** — Пред: `k # NIL` — трап 20. Пост: память пустой очереди возвращена
системе; непустая очередь не тронута. Сама очередь не сжимается.

**PROCEDURE Run (k: Kind; max: INTEGER): INTEGER** — Пред: `k # NIL` — трап 20; вид открыт —
трап 21; `Run` этого вида не идёт и его состояния не отданы — трап 22. Пост: результат — сколько
писем снято с очереди; при `max < 0` очередь пуста, иначе снято не больше `max`. Письма, положенные
во время разбора, разбираются тем же вызовом. Трап 127 (задача отменена) в `Receive` прерывает
разбор и выходит к вызвавшему.

**PROCEDURE With (IN ref: Ref; VAR v: Visitor): BOOLEAN** — Пост: `TRUE` — `v.Do` вызван один раз на
состоянии актора `ref`; `FALSE` — адрес устарел, `Do` не вызван. Трап в `Do` выходит к вызвавшему
трапом 100, отмена задачи — трапом 127.

**PROCEDURE ForEach (k: Kind; VAR v: Visitor)** — Пред: `k # NIL` — трап 20; вид открыт — трап 21.
Пост: `v.Do` вызван для каждого живого актора по возрастанию номера ячейки. Трап в `Do` — как у
`With`.

**PROCEDURE SnapshotLen (k: Kind): LONGINT** — Пред: `k # NIL` — трап 20; вид открыт — трап 21.
Пост: байт в снимке вида.

**PROCEDURE Save (k: Kind; VAR buf: ARRAY OF BYTE; OUT len, res: INTEGER)** — Пред: `k # NIL` —
трап 20; вид открыт — трап 21; состояния вида не отданы — трап 22. Пост: `res = ok` — снимок в
`buf[0 .. len - 1]`; `tooSmall` — буфер мал, `len` — нужная длина; `tooBig` — снимок больше 2 ГБ,
`len = 0`.

**PROCEDURE Load (k: Kind; IN buf: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER)** — Пред:
`k # NIL` — трап 20; вид открыт — трап 21; состояния вида не отданы — трап 22; очередь вида пуста —
трап 23. Пост: `res = ok` — акторы вида те же, что в снимке, адреса, выданные до `Save` этим видом,
действуют; иначе вид не изменён: `badFormat` — буфер не снимок или обрезан, `badType` — снимок
сделан с типа с другим именем или размером, `noMemory`.

## 6. Журналы событий

Журнал хранит события потоков с номерами без пропусков и снимки состояния; на нём стоят состояния виртуальных акторов (раздел 2). Три реализации: в памяти (`ActorJournal.NewMem`), в файле (`ActorFileJournal`) и в базе `KvDb` (`ActorKvJournal`).

### 6.1. ActorJournal

```
DEFINITION ActorJournal;

	CONST
		ok = 0; conflict = 1; absent = 2; failed = 3; corrupt = 4;
		nameLen = 128;

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;
		Name = ARRAY 128 OF CHAR;

		Meta = RECORD
			seq, time, cause: LONGINT;
			author: Name
		END;

		Sink = POINTER TO ABSTRACT RECORD
			(s: Sink) Event (IN m: Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN, NEW, ABSTRACT
		END;

		Journal = POINTER TO ABSTRACT RECORD
			(j: Journal) Last (IN stream: ARRAY OF CHAR): LONGINT, NEW, ABSTRACT;
			(j: Journal) Append (IN stream: ARRAY OF CHAR; expected: LONGINT; IN m: Meta;
				IN body: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER), NEW, ABSTRACT;
			(j: Journal) Read (IN stream: ARRAY OF CHAR; from: LONGINT; s: Sink; OUT res: INTEGER), NEW, ABSTRACT;
			(j: Journal) SaveSnapshot (IN stream: ARRAY OF CHAR; seq: LONGINT;
				IN data: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER), NEW, ABSTRACT;
			(j: Journal) LoadSnapshot (IN stream: ARRAY OF CHAR; OUT seq: LONGINT;
				OUT data: Bytes; OUT len, res: INTEGER), NEW, ABSTRACT;
			(j: Journal) Close, NEW, EMPTY;
			(j: Journal) Submit (IN stream: ARRAY OF CHAR; expected: LONGINT; IN m: Meta;
				IN body: ARRAY OF BYTE; len: INTEGER; r: Request), NEW, EXTENSIBLE;
			(j: Journal) SubmitSnapshot (IN stream: ARRAY OF CHAR; seq: LONGINT;
				IN data: ARRAY OF BYTE; len: INTEGER; r: Request), NEW, EXTENSIBLE;
			(j: Journal) SubmitLast (IN stream: ARRAY OF CHAR; r: Request), NEW, EXTENSIBLE;
			(j: Journal) Replay (IN stream: ARRAY OF CHAR; r: Request), NEW, EXTENSIBLE
		END;

		Request = POINTER TO ABSTRACT RECORD (Sink)
			(r: Request) Event (IN m: Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN, EXTENSIBLE;
			(r: Request) Snapshot (seq: LONGINT; IN data: ARRAY OF BYTE; len: INTEGER), NEW, EMPTY;
			(r: Request) Last (seq: LONGINT), NEW, EMPTY;
			(r: Request) Done (res: INTEGER), NEW, ABSTRACT
		END;

	VAR
		dir-, stdDir-: Journal;

	PROCEDURE NewMem (): Journal;
	PROCEDURE SetDir (j: Journal);
	PROCEDURE Now (): LONGINT;

END ActorJournal.
```

Журнал — набор потоков; поток — события с номерами 1, 2, 3 … без пропусков. `res`: `ok`; `conflict`
— ожидаемый номер не совпал; `absent` — снимка нет; `failed` — ошибка среды; `corrupt` — данные не
читаются.

`Submit`, `SubmitSnapshot`, `SubmitLast` и `Replay` — те же `Append`, `SaveSnapshot`, `Last` и чтение
снимка с событиями, но итог приходит в запрос `r` методом `Done(res)` — ровно один раз, внутри вызова
или позже, из чужого контекста; `Replay` отдаёт снимок в `r.Snapshot` и события в `r.Event` до
`Done`, `SubmitLast` — номер в `r.Last`. По умолчанию
они зовут синхронные методы и отвечают сразу, поэтому синхронному журналу их не переопределяют;
журнал с ответом позже — например, поверх реплицированного лога, где запись подтверждается после фиксации, — переопределяет. Пред: `r # NIL` — трап 23 (`Replay` — 20).

`Meta` — метаданные события: номер `seq`, время записи `time` (UTC, `ГГГГММДДччммсс`), причина
`cause`, автор `author`. Журнал хранит их отдельно от тела и отдаёт без разбора тела.

**PROCEDURE (s: Sink) Event (IN m: Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN**
Получатель событий `Read`. `body[0 .. len-1]` — кадр события. Пост: `FALSE` — чтение прекращается.

**PROCEDURE (j: Journal) Last (IN stream: ARRAY OF CHAR): LONGINT**
Пост: номер последнего события потока; 0 — поток пуст.

**PROCEDURE (j: Journal) Append (IN stream; expected: LONGINT; IN m: Meta; IN body; len: INTEGER; OUT res: INTEGER)**
Пред: `stream # ""` — трап 20; `m.seq = expected + 1` — 21; `0 <= len <= LEN(body)` — 22.
Пост: `res = ok` — событие записано с номером `m.seq`; `res = conflict` — `Last(stream) # expected`,
ничего не записано; иначе `failed`.

**PROCEDURE (j: Journal) Read (IN stream; from: LONGINT; s: Sink; OUT res: INTEGER)**
Пред: `s # NIL` — трап 20. Пост: события с номерами `>= from` отданы `s.Event` по возрастанию номера,
пока `s.Event` отвечает `TRUE`; `res = ok` или ошибка журнала.

**PROCEDURE (j: Journal) SaveSnapshot (IN stream; seq: LONGINT; IN data; len: INTEGER; OUT res: INTEGER)**
Пред: `0 < seq <= Last(stream)` — трап 20; `0 <= len <= LEN(data)` — 21.
Пост: `res = ok` — снимок `data[0 .. len-1]` после события `seq` заменил прежний снимок потока.
События до снимка остаются.

**PROCEDURE (j: Journal) LoadSnapshot (IN stream; OUT seq: LONGINT; OUT data: Bytes; OUT len, res: INTEGER)**
Пост: `res = ok` — последний снимок потока, `seq` — номер события, после которого он снят;
`res = absent` — снимка нет, `seq = 0`.

**PROCEDURE (j: Journal) Close**
Пост: ресурсы журнала освобождены; после `Close` журнал не используется.

**PROCEDURE NewMem (): Journal**
Пост: новый пустой журнал в памяти.

**PROCEDURE SetDir (j: Journal)**
Пред: `j # NIL` — трап 20. Пост: `dir = j`; первый установленный журнал остаётся в `stdDir`. При
загрузке модуля `dir` — журнал в памяти.

**PROCEDURE Now (): LONGINT**
Пост: текущее время UTC в виде `ГГГГММДДччммсс`.

### 6.2. ActorFileJournal

```
DEFINITION ActorFileJournal;

	IMPORT Files, CasStore, ActorJournal;

	PROCEDURE Open (loc: Files.Locator; IN name: Files.Name; snaps: CasStore.Store;
		OUT res: INTEGER): ActorJournal.Journal;

END ActorFileJournal.
```

Журнал в одном файле «только дозапись»: запись — байт `0A5X`, длина тела (4 байта), тело
(поток, `seq`, `time`, `cause`, автор, кадр), контрольная сумма FNV-1a (4 байта). Снимки — блоки
`snaps`: ссылка `"s"` + 40 знаков хеша имени потока указывает на блок «`seq` (8 байт), кадр».

**PROCEDURE Open (loc; IN name; snaps: CasStore.Store; OUT res: INTEGER): ActorJournal.Journal**
Пред: `loc # NIL` — трап 20; `name # ""` — 21; `snaps # NIL` — 22.
Пост: `res = ActorJournal.ok` — журнал с событиями всех целых записей файла (нет файла — новый
пустой); первая недописанная запись или запись с неверной суммой и всё после неё отброшены,
следующая запись ляжет на их место. `res = failed` — файл не открыт, результат `NIL`. Файл
открыт исключительно до `Close`.

Границы: `Flush` без `fsync`; один процесс на файл; указатель потоков в памяти (одна запись на
событие); открытие читает весь файл; сумма ловит обрыв и случайную порчу, но не подмену.

### 6.3. ActorKvJournal

```
DEFINITION ActorKvJournal;

	IMPORT KvDb, ActorJournal;

	PROCEDURE New (db: KvDb.Db): ActorJournal.Journal;

END ActorKvJournal.
```

Журнал в базе `KvDb`: событие — ключ `"e" + поток (UTF-8) + 0X + seq` (8 байт, старший вперёд),
значение — `time`, `cause`, автор и кадр; снимок — ключ `"s" + поток`, значение — `seq` и кадр.
`Append` — одна пишущая транзакция (`KvDb.Update`) с фиксацией на носителе; `conflict` — ничего не
записано. Ошибки базы: `KvDb.corrupt` — `ActorJournal.corrupt`, прочие — `failed`.

**PROCEDURE New (db: KvDb.Db): ActorJournal.Journal**
Пред: `db # NIL` — трап 20.
Пост: журнал в открытой базе `db`; `Close` журнала закрывает базу.


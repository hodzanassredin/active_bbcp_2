MODULE Actor_devVPar;
(** Многонитевой исполнитель ActorV (ADR 0079): письма и акторы на N рабочих нитях ОС.

	Инварианты, которые проверяют тесты (каждый тест — свой процесс, имена TestProc):
	- актор разбирает письма не больше чем на одной нити сразу (busy в состоянии; нарушение — viol);
	- письма не теряются и не дублируются: сумма разобранных = сумме отправленных, в кольце, звезде, при вызове Tell
	  с главной нити и из обработчиков;
	- письма одного отправителя одному получателю приходят в порядке отправки (MPSC);
	- письмо по старому адресу не доходит до нового жильца той же ячейки (проверка по номеру жильца в письме);
	- таймеры After срабатывают на рабочих нитях;
	- N = 1 разбирает письма в том же порядке, что Run: хеш порядка прихода тот же;
	- StartWorkers/StopWorkers переносят письма из ящиков в очередь Run и обратно без потерь;
	- блоки возвращаются: ActorV.BlocksInUse до и после равны (в том числе запас главной нити после StopWorkers);
	- спящая нить просыпается от письма главной нити (один непринятый сигнал за раз не теряет пробуждений);
	- счётчики надстроек (AtomicAdd, AtomicInc) не теряют приращений с четырёх нитей, перенос в старшие четыре байта верен;
	- пачка главной нити (BeginBatch/EndBatch, ADR 0094): до публикации письма лежат в ящиках, но не разбираются; после —
	  разобраны все; ожидание главной нити (Quiesce) публикует пачку само; полная пачка публикуется сама.
	- запас блоков главной нити (массив номеров и обменный массив с рабочими нитями): блок не выдаётся дважды, излишек
	  при переполнении не теряется.
	Порчи (VPAR_MUT=n, ActorV.mutations n = 13..19, 23..33): тесты на них обязаны стать красными (tools/vpar-mut.sh). *)

	IMPORT S := SYSTEM, VOs := ActorVOs, Os, Console, Strings, Services, Kernel, ActorV, Stress := Actor_devVStressUtil, UnitAssert;

	CONST
		maxSenders = 64;

	TYPE
		Hop = RECORD (ActorV.Msg) left, token, from, pad: INTEGER END;
		Cfg = RECORD (ActorV.Msg) next: ActorV.Ref; id, extra: INTEGER END;	(* Ref первым: выравнивание amd64 *)
		Go = RECORD (ActorV.Msg) a, b: INTEGER END;
		Ping = RECORD (ActorV.Msg) target, seq: INTEGER END;
		Tick = RECORD (ActorV.Msg) n: INTEGER END;
		Shoot = RECORD (ActorV.Msg) r: ActorV.Ref; id, count: INTEGER END;
		Inc = RECORD (ActorV.Msg) a: INTEGER END;
		Boom = RECORD (ActorV.Msg) a: INTEGER END;
		Flood = RECORD (ActorV.Msg) sink: ActorV.Ref; id, count: INTEGER END;
		Churn = RECORD (ActorV.Msg) left: INTEGER END;

		Node = RECORD (ActorV.State)
			next: ActorV.Ref;
			id, n, busy, hash, timers: INTEGER
		END;

		Spawner = RECORD (ActorV.State)
			shooter: ActorV.Ref;
			stale: ARRAY 8 OF ActorV.Ref;
			staleId: ARRAY 8 OF INTEGER;
			nStale, id, spawned: INTEGER
		END;

		Child = RECORD (ActorV.State) id, got, wrong: INTEGER END;
		Churner = RECORD (ActorV.State) id, spawned, bad: INTEGER END;

		Sink = RECORD (ActorV.State)
			last: ARRAY maxSenders OF INTEGER;
			n, bad: INTEGER
		END;

		Sender = RECORD (ActorV.State) sent: INTEGER END;
		Crashy = RECORD (ActorV.State) n, id: INTEGER END;
		Boss = RECORD (ActorV.State) pad: INTEGER END;
		Victim = RECORD (ActorV.State) n: INTEGER END;
		GetC = RECORD (ActorV.Visitor) c: Crashy END;

		Get = RECORD (ActorV.Visitor) n: Node END;
		GetS = RECORD (ActorV.Visitor) s: Sink END;

	VAR
		cntL: LONGINT; cntI: INTEGER;	(* TestProcAtomicCounters *)
		nodes, spawners, children, sinks, senders, crashies, bosses, churners, victims: ActorV.Kind;
		placeN, placeSlot: INTEGER; placePc, placeSp, placeFp, placeNext: S.ADDRESS;	(* место трапа, снятое крючком *)
		sNode: Node; sSpawn: Spawner; sChild: Child; sSink: Sink; sSender: Sender; sCrash: Crashy; sBoss: Boss; sChurn: Churner; sVictim: Victim;
		viol, childWrong: INTEGER;

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
	(* Порча n < 32 — результат; n >= 32 — в ActorV.mutations2 (элемент n - 32), результат пуст. *)
		VAR n: LONGINT;
	BEGIN
		n := Os.hook.EnvInt(name); ActorV.mutations2 := {};
		IF n < 0 THEN RETURN {} END;
		IF n >= 32 THEN ActorV.mutations2 := {SHORT(n) - 32}; RETURN {} END;
		RETURN {SHORT(n)}
	END EnvMut;

	PROCEDURE Mix (h, x: INTEGER): INTEGER;
	BEGIN
		RETURN SHORT((LONG(h) * 31 + x) MOD 1073741824)
	END Mix;

	(* --- обработчики --------------------------------------------------------------------- *)

	PROCEDURE (VAR s: Node) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR h: Hop; ok: BOOLEAN; t: Tick; id: INTEGER;
	BEGIN
		WITH m: Cfg DO s.next := m.next; s.id := m.id
		| m: Hop DO
			IF s.busy # 0 THEN INC(viol) END;	(* актор на двух нитях сразу *)
			s.busy := 1;
			INC(s.n); s.hash := Mix(Mix(s.hash, m.token), m.from);
			IF m.left > 0 THEN
				h.left := m.left - 1; h.token := m.token; h.from := s.id;
				ok := ActorV.Tell(s.next, h); ASSERT(ok, 100)
			END;
			IF s.busy # 1 THEN INC(viol) END;
			s.busy := 0
		| m: Tick DO
			INC(s.timers);
			IF m.n > 1 THEN t.n := m.n - 1; ok := ActorV.After(self, 1, t, id); ASSERT(ok, 101) END
		| m: Go DO
			t.n := m.a; ok := ActorV.After(self, 1, t, id); ASSERT(ok, 102)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Child) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Cfg DO s.id := m.id
		| m: Ping DO
			INC(s.got);
			IF m.target # s.id THEN INC(s.wrong); INC(childWrong) END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Spawner) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR c: ActorV.Ref; cfg: Cfg; p: Ping; sh: Shoot; ok: BOOLEAN; i, k: INTEGER;
	BEGIN
		WITH m: Cfg DO s.id := m.id; s.shooter := m.next
		| m: Go DO
			(* круг: создать ребёнка, послать ему письма, остановить, запомнить старый адрес; письма по старым адресам *)
			FOR k := 1 TO m.a DO
				cfg.id := s.id * 1000000 + s.spawned; INC(s.spawned);
				ActorV.Clear(cfg.next);
				ok := ActorV.SpawnWith(children, self, cfg, NIL, c);
				IF ok THEN
					p.target := cfg.id; p.seq := 1; ok := ActorV.Tell(c, p);
					p.seq := 2; ok := ActorV.Tell(c, p);
					IF s.shooter.kind # 0 THEN	(* другая нить бьёт по адресу, пока ячейка освобождается *)
						sh.r := c; sh.id := cfg.id; sh.count := 60; ok := ActorV.Tell(s.shooter, sh)
					END;
					ok := ActorV.Stop(c);
					IF s.nStale = LEN(s.stale) THEN
						FOR i := 0 TO s.nStale - 2 DO s.stale[i] := s.stale[i + 1]; s.staleId[i] := s.staleId[i + 1] END;
						DEC(s.nStale)
					END;
					s.stale[s.nStale] := c; s.staleId[s.nStale] := cfg.id; INC(s.nStale)
				END;
				FOR i := 0 TO s.nStale - 1 DO	(* адреса прежних жильцов: письмо не должно дойти до нового *)
					p.target := s.staleId[i]; p.seq := 3; ok := ActorV.Tell(s.stale[i], p)
				END
			END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Churner) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	(* Круг без родителя и без аргумента (Spawn без общего замка): ребёнок, два письма, Stop, письмо по старому адресу, следующий круг
	   письмом себе — ячейки сразу возвращаются в стек свободных и берутся снова с разных нитей. *)
		VAR c, none: ActorV.Ref; cfg: Cfg; p: Ping; n: Churn; ok: BOOLEAN;
	BEGIN
		WITH m: Cfg DO s.id := m.id
		| m: Churn DO
			cfg.id := s.id * 1000000 + s.spawned; INC(s.spawned); ActorV.Clear(cfg.next);
			ActorV.Clear(none);
			IF ActorV.Spawn(children, none, c) THEN
				ok := ActorV.Tell(c, cfg);	(* номер жильца — первым письмом *)
				p.target := cfg.id; p.seq := 1; ok := ActorV.Tell(c, p);
				p.seq := 2; ok := ActorV.Tell(c, p);
				ok := ActorV.Stop(c);
				p.seq := 3; ok := ActorV.Tell(c, p)
			ELSE INC(s.bad)
			END;
			IF m.left > 1 THEN n.left := m.left - 1; ok := ActorV.Tell(self, n); ASSERT(ok, 104) END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Sink) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Ping DO	(* target — номер отправителя, seq — его порядковый номер *)
			INC(s.n);
			IF (m.target >= 0) & (m.target < maxSenders) THEN
				IF m.seq # s.last[m.target] + 1 THEN INC(s.bad) END;
				s.last[m.target] := m.seq
			ELSE INC(s.bad)
			END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Sender) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR p: Ping; i: INTEGER; ok: BOOLEAN;
	BEGIN
		WITH m: Shoot DO
			p.target := m.id; p.seq := 0;
			FOR i := 1 TO m.count DO ok := ActorV.Tell(m.r, p) END
		| m: Flood DO
			FOR i := 1 TO m.count DO
				p.target := m.id; INC(s.sent); p.seq := s.sent;
				ok := ActorV.Tell(m.sink, p); ASSERT(ok, 103)
			END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Crashy) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR x: INTEGER;
	BEGIN
		WITH m: Inc DO INC(s.n)
		| m: Boom DO
			IF ODD(m.a) THEN ASSERT(FALSE, 90) ELSE S.GET(8, x); INC(s.n, x) END	(* два вида трапа: ASSERT и разыменование NIL *)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Victim) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN INC(s.n)
	END Receive;

	PROCEDURE (VAR s: Boss) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
	END Receive;

	PROCEDURE (VAR v: GetC) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.c := s(Crashy)
	END Do;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.n := s(Node)
	END Do;

	PROCEDURE (VAR v: GetS) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.s := s(Sink)
	END Do;

	(* --- настройка ---------------------------------------------------------------------- *)

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		ActorV.mutations := EnvMut("VPAR_MUT");
		IF nodes = NIL THEN
			ActorV.RegisterKind(sNode, nodes, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterKind(sSpawn, spawners, res); ASSERT(res = ActorV.ok, 101);
			ActorV.RegisterKind(sChild, children, res); ASSERT(res = ActorV.ok, 102);
			ActorV.RegisterKind(sSink, sinks, res); ASSERT(res = ActorV.ok, 103);
			ActorV.RegisterKind(sSender, senders, res); ASSERT(res = ActorV.ok, 104);
			ActorV.RegisterKind(sCrash, crashies, res); ASSERT(res = ActorV.ok, 105);
			ActorV.RegisterKind(sBoss, bosses, res); ASSERT(res = ActorV.ok, 106);
			ActorV.RegisterKind(sChurn, churners, res); ASSERT(res = ActorV.ok, 107);
			ActorV.RegisterKind(sVictim, victims, res); ASSERT(res = ActorV.ok, 108)
		END;
		viol := 0; childWrong := 0
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF ActorV.Workers() > 0 THEN ActorV.StopWorkers END;
		ActorV.Detach;
		ActorV.mutations := {}; ActorV.mutations2 := {}; ActorV.testDelayUs := 0; ActorV.testRequeueUs := 0
	END Teardown;

	PROCEDURE NewNodes (n: INTEGER; VAR refs: ARRAY OF ActorV.Ref);
		VAR i: INTEGER; none: ActorV.Ref; ok: BOOLEAN; c: Cfg;
	BEGIN
		ActorV.Clear(none);
		FOR i := 0 TO n - 1 DO ok := ActorV.Spawn(nodes, none, refs[i]); UnitAssert.True(ok, "узел создан") END;
		FOR i := 0 TO n - 1 DO
			c.next := refs[(i + 1) MOD n]; c.id := i; c.extra := 0;
			ok := ActorV.Tell(refs[i], c); UnitAssert.True(ok, "настройка принята")
		END
	END NewNodes;

	PROCEDURE SumNodes (IN refs: ARRAY OF ActorV.Ref; n: INTEGER; OUT total, hash: INTEGER);
		VAR i: INTEGER; g: Get; ok: BOOLEAN;
	BEGIN
		total := 0; hash := 0;
		FOR i := 0 TO n - 1 DO
			g.n.n := -1; ok := ActorV.With(refs[i], g); UnitAssert.True(ok, "узел жив");
			INC(total, g.n.n); hash := Mix(hash, g.n.hash)
		END
	END SumNodes;

	PROCEDURE StopAll (IN refs: ARRAY OF ActorV.Ref; n: INTEGER);
		VAR i: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR i := 0 TO n - 1 DO ok := ActorV.Stop(refs[i]) END
	END StopAll;

	PROCEDURE Tokens (IN refs: ARRAY OF ActorV.Ref; n, tokens, hops: INTEGER);
	(* tokens писем Hop на разные узлы кольца с главной нити (вне исполнителя). *)
		VAR t: INTEGER; h: Hop; ok: BOOLEAN;
	BEGIN
		FOR t := 0 TO tokens - 1 DO
			h.left := hops; h.token := t; h.from := -1;
			ok := ActorV.Tell(refs[(t * 7) MOD n], h); UnitAssert.True(ok, "письмо принято")
		END
	END Tokens;

	(* --- тесты -------------------------------------------------------------------------- *)

	PROCEDURE RingRun (workers, ringN, tokens, hops: INTEGER);
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; total, hash, b0: INTEGER;
	BEGIN
		NEW(refs, ringN);
		b0 := ActorV.BlocksInUse();
		NewNodes(ringN, refs^);
		UnitAssert.True(ActorV.StartWorkers(workers), "нити запущены");
		Tokens(refs^, ringN, tokens, hops);
		UnitAssert.True(ActorV.Quiesce(60000), "тишина");
		SumNodes(refs^, ringN, total, hash);
		UnitAssert.EqualInt(tokens * (hops + 1), total, "каждое письмо разобрано ровно раз");
		UnitAssert.EqualInt(0, viol, "актор не на двух нитях сразу");
		StopAll(refs^, ringN);
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после остановки");
		ActorV.StopWorkers;
		UnitAssert.EqualInt(b0, ActorV.BlocksInUse(), "блоки вернулись")
	END RingRun;

	PROCEDURE TestProcRing1*;
	BEGIN RingRun(1, 100, 200, 500)
	END TestProcRing1;

	PROCEDURE TestProcRing2*;
	BEGIN RingRun(2, 1000, 400, 1000)
	END TestProcRing2;

	PROCEDURE TestProcRing4*;
	BEGIN RingRun(4, 1000, 800, 1000)
	END TestProcRing4;

	PROCEDURE TestProcRing8*;
	BEGIN RingRun(8, 4000, 2000, 500)
	END TestProcRing8;

	(* Звезда: S отправителей, каждый шлёт M писем одному приёмнику; порядок от одного отправителя сохраняется. *)

	PROCEDURE StarRun (workers, nSenders, each: INTEGER);
		VAR sink: ActorV.Ref; snd: ARRAY maxSenders OF ActorV.Ref; i: INTEGER; none: ActorV.Ref; ok: BOOLEAN;
			f: Flood; gs: GetS; b0: INTEGER;
	BEGIN
		b0 := ActorV.BlocksInUse();
		ActorV.Clear(none);
		UnitAssert.True(ActorV.Spawn(sinks, none, sink), "приёмник создан");
		FOR i := 0 TO nSenders - 1 DO UnitAssert.True(ActorV.Spawn(senders, none, snd[i]), "отправитель создан") END;
		UnitAssert.True(ActorV.StartWorkers(workers), "нити запущены");
		FOR i := 0 TO nSenders - 1 DO
			f.sink := sink; f.id := i; f.count := each;
			ok := ActorV.Tell(snd[i], f); UnitAssert.True(ok, "поток заказан");
			ok := ActorV.Tell(snd[i], f)	(* второй заход: нумерация продолжается *)
		END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина");
		gs.s.n := -1; UnitAssert.True(ActorV.With(sink, gs), "приёмник жив");
		UnitAssert.EqualInt(nSenders * each * 2, gs.s.n, "все письма дошли");
		UnitAssert.EqualInt(0, gs.s.bad, "порядок от каждого отправителя сохранён");
		ok := ActorV.Stop(sink);
		FOR i := 0 TO nSenders - 1 DO ok := ActorV.Stop(snd[i]) END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после остановки");
		ActorV.StopWorkers;
		UnitAssert.EqualInt(b0, ActorV.BlocksInUse(), "блоки вернулись")
	END StarRun;

	PROCEDURE TestProcStarOrder4*;
	BEGIN StarRun(4, 32, 20000)
	END TestProcStarOrder4;

	PROCEDURE TestProcStarOrder8*;
	BEGIN StarRun(8, 48, 20000)
	END TestProcStarOrder8;

	(* Рождение и остановка из обработчиков на нитях, письма по старым адресам. *)

	PROCEDURE ChurnRun (workers, nSpawners, rounds: INTEGER);
		VAR sp: ARRAY 32 OF ActorV.Ref; shoot: ARRAY 4 OF ActorV.Ref; i: INTEGER; none: ActorV.Ref; ok: BOOLEAN;
			g: Go; c: Cfg; b0: INTEGER;
	BEGIN
		ActorV.Clear(none);
		b0 := ActorV.BlocksInUse();
		FOR i := 0 TO 3 DO UnitAssert.True(ActorV.Spawn(senders, none, shoot[i]), "стрелок создан") END;
		FOR i := 0 TO nSpawners - 1 DO
			UnitAssert.True(ActorV.Spawn(spawners, none, sp[i]), "создатель создан");
			c.id := i + 1; c.extra := 0; c.next := shoot[i MOD 4]; ok := ActorV.Tell(sp[i], c)
		END;
		UnitAssert.True(ActorV.StartWorkers(workers), "нити запущены");
		IF 15 IN ActorV.mutations THEN ActorV.testDelayUs := 200 END;	(* окно гонки Finish/Send шире, чтобы порчу было видно *)
		FOR i := 0 TO nSpawners - 1 DO g.a := rounds; g.b := 0; ok := ActorV.Tell(sp[i], g) END;
		UnitAssert.True(ActorV.Quiesce(120000), "тишина");
		UnitAssert.EqualInt(0, childWrong, "письмо не дошло до нового жильца ячейки");
		FOR i := 0 TO nSpawners - 1 DO ok := ActorV.Stop(sp[i]) END;
		FOR i := 0 TO 3 DO ok := ActorV.Stop(shoot[i]) END;
		UnitAssert.True(ActorV.Quiesce(120000), "тишина после остановки");
		ActorV.StopWorkers;
		UnitAssert.EqualInt(0, children.live, "все дети кончились");
		UnitAssert.EqualInt(0, spawners.live, "все создатели кончились");
		UnitAssert.EqualInt(b0, ActorV.BlocksInUse(), "блоки вернулись")
	END ChurnRun;

	PROCEDURE ChurnFree (workers, nChurners, rounds: INTEGER);
	(* Рождение и остановка без родителя на нитях: стек свободных ячеек и Finish без общего замка. Ячейки возвращаются:
	   занято мест (hi) на порядок меньше числа рождений; жильцы не путаются. *)
		VAR ch: ARRAY 32 OF ActorV.Ref; i: INTEGER; none: ActorV.Ref; ok: BOOLEAN; n: Churn; c: Cfg; b0: INTEGER;
	BEGIN
		ActorV.Clear(none);
		b0 := ActorV.BlocksInUse();
		FOR i := 0 TO nChurners - 1 DO
			UnitAssert.True(ActorV.Spawn(churners, none, ch[i]), "создатель создан");
			c.id := i + 1; c.extra := 0; ActorV.Clear(c.next); ok := ActorV.Tell(ch[i], c)
		END;
		UnitAssert.True(ActorV.StartWorkers(workers), "нити запущены");
		FOR i := 0 TO nChurners - 1 DO n.left := rounds; ok := ActorV.Tell(ch[i], n) END;
		UnitAssert.True(ActorV.Quiesce(120000), "тишина");
		UnitAssert.EqualInt(0, childWrong, "письмо не дошло до нового жильца ячейки");
		UnitAssert.EqualInt(0, viol, "актор не на двух нитях сразу");
		FOR i := 0 TO nChurners - 1 DO ok := ActorV.Stop(ch[i]) END;
		UnitAssert.True(ActorV.Quiesce(120000), "тишина после остановки");
		ActorV.StopWorkers;
		UnitAssert.EqualInt(0, children.live, "все дети кончились");
		UnitAssert.EqualInt(0, churners.live, "все создатели кончились");
		UnitAssert.EqualInt(children.hi, ActorV.FreeCells(children), "каждая ячейка вида — в стеке свободных (ни потерянных, ни дважды)");
		UnitAssert.EqualInt(b0, ActorV.BlocksInUse(), "блоки вернулись")
	END ChurnFree;

	PROCEDURE TestProcStopDuringRequeue*;
	(* Нить A разобрала письмо, вышла из hold и стоит в Requeue (пауза testRequeueUs); тем временем Stop с главной нити, нить B
	   разбирает Stopping и освобождает ячейку. Положить её в стек свободных должен ровно один (B, увидевший метку): по
	   поколению, прочитанному A после выхода из hold, её кладут дважды (порча 25) — стек с петлёй, FreeCells > hi. *)
		VAR r, none: ActorV.Ref; p: Ping; round, free, w: INTEGER; ok: BOOLEAN;
	BEGIN
		ActorV.Clear(none);
		UnitAssert.True(ActorV.StartWorkers(4), "нити запущены");
		ActorV.testRequeueUs := 400;
		round := 0; free := 0;
		WHILE (round < 400) & (free <= victims.hi) DO
			UnitAssert.True(ActorV.Spawn(victims, none, r), "жертва создана");
			p.target := 0; p.seq := round; ok := ActorV.Tell(r, p); ActorV.Flush;
			Os.hook.SleepUs(50 + (round MOD 4) * 25);	(* A уже в паузе Requeue, ещё не прочитала поколение *)
			ok := ActorV.Stop(r); ActorV.Flush;
			UnitAssert.True(ActorV.Quiesce(10000), "тишина");
			Os.hook.SleepUs(3 * 400);	(* Quiesce не ждёт нить, стоящую в паузе Requeue после счёта разобранного *)
			free := ActorV.FreeCells(victims); w := 0;
			WHILE (free < victims.hi) & (w < 100) DO Os.hook.SleepUs(200); free := ActorV.FreeCells(victims); INC(w) END;	(* ячейка ещё не вернулась — ждём, иначе следующий Spawn возьмёт новую *)
			INC(round)
		END;
		ActorV.testRequeueUs := 0;
		UnitAssert.EqualInt(0, victims.live, "все жертвы кончились");
		UnitAssert.EqualInt(victims.hi, free, "освобождённая ячейка в стеке свободных ровно раз");
		ActorV.StopWorkers
	END TestProcStopDuringRequeue;

	PROCEDURE TestProcChurnFree4*;
	BEGIN ChurnFree(4, 16, 3000)
	END TestProcChurnFree4;

	PROCEDURE TestProcChurnFree8*;
	BEGIN ChurnFree(8, 32, 3000)
	END TestProcChurnFree8;

	PROCEDURE TestProcChurn4*;
	BEGIN ChurnRun(4, 16, 3000)
	END TestProcChurn4;

	PROCEDURE TestProcChurn8*;
	BEGIN ChurnRun(8, 32, 3000)
	END TestProcChurn8;

	(* Таймеры на рабочих нитях. *)

	PROCEDURE TestProcTimers*;
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; i, total, hash: INTEGER; g: Go; ok: BOOLEAN; g2: Get; t0: LONGINT; ts: ARRAY 32 OF CHAR; stable: INTEGER;
	BEGIN
		NEW(refs, 50);
		NewNodes(50, refs^);
		UnitAssert.True(ActorV.StartWorkers(4), "нити запущены");
		FOR i := 0 TO 49 DO g.a := 20; g.b := 0; ok := ActorV.Tell(refs[i], g) END;
		t0 := Services.Ticks();
		(* таймеры не в счёте Quiesce, а «нет таймеров и нет писем» читается не атомарно: письмо от сработавшего таймера
		   успевает перезавести таймер между двумя чтениями (под нагрузкой тишина объявлялась раньше срока).
		   Ждём по самому результату: у каждого узла 20 срабатываний (счётчик читается без замка — слово целое). *)
		REPEAT
			stable := 0;
			FOR i := 0 TO 49 DO g2.n.timers := -1; ok := ActorV.With(refs[i], g2); IF g2.n.timers = 20 THEN INC(stable) END END;
			IF stable < 50 THEN Os.hook.SleepUs(3000) END
		UNTIL (stable = 50) OR (Services.Ticks() - t0 > 20000);
		UnitAssert.True(ActorV.Quiesce(5000), "тишина");
		FOR i := 0 TO 49 DO
			g2.n.n := -1; ok := ActorV.With(refs[i], g2);
			IF g2.n.timers # 20 THEN
				Console.WriteStr("TIMERS узел "); Strings.IntToString(i, ts); Console.WriteStr(ts);
				Strings.IntToString(g2.n.timers, ts); Console.WriteStr(" got "); Console.WriteStr(ts);
				Strings.IntToString(ActorV.Timers(), ts); Console.WriteStr(" thCount "); Console.WriteStr(ts);
				Strings.IntToString(ActorV.InFlight(), ts); Console.WriteStr(" inflight "); Console.WriteStr(ts); Console.WriteLn
			END;
			UnitAssert.EqualInt(20, g2.n.timers, "все срабатывания таймера дошли")
		END;
		SumNodes(refs^, 50, total, hash);
		StopAll(refs^, 50);
		UnitAssert.True(ActorV.Quiesce(5000), "тишина после остановки");
		ActorV.StopWorkers
	END TestProcTimers;

	(* N = 1 даёт тот же порядок прихода, что Run. *)

	PROCEDURE OrderHash (par: BOOLEAN; OUT total, hash: INTEGER);
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; n, k: INTEGER;
	BEGIN
		n := 300;
		NEW(refs, n);
		NewNodes(n, refs^);
		Tokens(refs^, n, 250, 40);	(* письма лежат до старта: порядок разбора задан очередью, а не гонкой отправителя *)
		IF par THEN UnitAssert.True(ActorV.StartWorkers(1), "нить запущена") END;
		IF par THEN
			UnitAssert.True(ActorV.Quiesce(60000), "тишина")
		ELSE
			k := ActorV.Run(-1)
		END;
		SumNodes(refs^, n, total, hash);
		StopAll(refs^, n);
		IF par THEN ActorV.StopWorkers END;
		k := ActorV.Run(-1)
	END OrderHash;

	PROCEDURE TestProcSingleWorkerKeepsRunOrder*;
		VAR t1, h1, t2, h2: INTEGER;
	BEGIN
		OrderHash(FALSE, t1, h1);
		OrderHash(TRUE, t2, h2);
		UnitAssert.EqualInt(t1, t2, "писем столько же");
		UnitAssert.EqualInt(h1, h2, "порядок прихода тот же, что у Run (хеш)")
	END TestProcSingleWorkerKeepsRunOrder;

	(* Письма, ждавшие до StartWorkers и оставшиеся к StopWorkers, не пропадают. *)

	PROCEDURE TestProcAttachedRunnerIdleOnThreads*;
	(* Исполнитель-действие Services (Attach) заказан письмами до StartWorkers (окно 3D-трафика: мир создан последовательно, затем
		нити, ADR 0148): в режиме нитей действие срабатывает и не трогает Run (трап 24 — отчёт о ловушке на главной нити, сотни
		выделений и сборка), письма разбирают нити. *)
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; n, total, hash, k: INTEGER; t: LONGINT;
	BEGIN
		n := 20; NEW(refs, n);
		NewNodes(n, refs^);
		ActorV.Attach;
		Tokens(refs^, n, 10, 5);	(* исполнитель заказан на сейчас *)
		UnitAssert.True(ActorV.StartWorkers(2), "нити запущены");
		FOR k := 1 TO 3 DO Services.actionHook.Step END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина");
		SumNodes(refs^, n, total, hash);
		UnitAssert.EqualInt(10 * 6, total, "письма разобраны нитями");
		Tokens(refs^, n, 200, 50);
		ActorV.StopWorkers;	(* без тишины: остатки — в очередь Run, их разбирает снова исполнитель-действие *)
		t := Services.Ticks() + 5000;
		REPEAT Services.actionHook.Step UNTIL (ActorV.Ready() = 0) OR (Services.Ticks() > t);
		SumNodes(refs^, n, total, hash);
		UnitAssert.EqualInt(10 * 6 + 200 * 51, total, "остатки после StopWorkers разобрал исполнитель-действие");
		StopAll(refs^, n); k := ActorV.Run(-1);
		ActorV.Detach
	END TestProcAttachedRunnerIdleOnThreads;

	PROCEDURE TestGlobalsLayoutPinned*;
	(* Раскладка глобальных ActorV по строкам кеша закреплена (ADR 0150): глобальная, дописанная без отбивки до 64 байт,
		сдвигает все прежние (компилятор кладёт их от конца списка), и «звезда» на 8 нитях теряет 18 %. *)
		VAR m: Kernel.Module; at: INTEGER;
	BEGIN
		m := Kernel.ThisMod("ActorV");
		IF SIZE(S.ADDRESS) = 8 THEN at := 40 ELSE at := 4 END;	(* i386: раскладка закреплена как есть, не мерена *)
		UnitAssert.EqualInt(at, SHORT((S.ADR(ActorV.steals) - m.data) MOD 64), "место steals в строке кеша")
	END TestGlobalsLayoutPinned;

	PROCEDURE TestProcModeSwitchKeepsLetters*;
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; n, total, hash, k, b0: INTEGER;
	BEGIN
		n := 200;
		NEW(refs, n);
		b0 := ActorV.BlocksInUse();
		NewNodes(n, refs^);
		Tokens(refs^, n, 100, 30);	(* письма ждут в очереди Run *)
		UnitAssert.True(ActorV.StartWorkers(3), "нити запущены");
		UnitAssert.True(ActorV.Quiesce(60000), "тишина");
		SumNodes(refs^, n, total, hash);
		UnitAssert.EqualInt(100 * 31, total, "письма до StartWorkers разобраны нитями");
		Tokens(refs^, n, 50, 20);
		ActorV.StopWorkers;	(* без ожидания тишины: остатки — в очередь Run *)
		k := ActorV.Run(-1);
		SumNodes(refs^, n, total, hash);
		UnitAssert.EqualInt(100 * 31 + 50 * 21, total, "письма, оставшиеся к StopWorkers, разобраны Run");
		UnitAssert.EqualInt(0, viol, "актор не на двух нитях сразу");
		UnitAssert.True(ActorV.StartWorkers(2), "нити запущены снова");
		Tokens(refs^, n, 10, 10);
		UnitAssert.True(ActorV.Quiesce(60000), "тишина");
		StopAll(refs^, n);
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после остановки");
		ActorV.StopWorkers;
		k := ActorV.Run(-1);
		UnitAssert.EqualInt(b0, ActorV.BlocksInUse(), "блоки вернулись")
	END TestProcModeSwitchKeepsLetters;


	(* --- надзор на нитях: трап в Receive — отказ актора, процесс жив ------------------------------ *)

	PROCEDURE CrashN (IN r: ActorV.Ref): INTEGER;
		VAR g: GetC;
	BEGIN
		g.c.n := -1;
		IF ~ActorV.With(r, g) THEN RETURN -2 END;
		RETURN g.c.n
	END CrashN;

	PROCEDURE SupRestartRun (workers, nAct, rounds: INTEGER);
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; i, r, k: INTEGER; none: ActorV.Ref; ok: BOOLEAN; inc: Inc; bm: Boom; b0: INTEGER;
	BEGIN
		NEW(refs, nAct);
		ActorV.Clear(none);
		b0 := ActorV.BlocksInUse();
		ActorV.SetRootStrategy(ActorV.restart, 1000000);
		FOR i := 0 TO nAct - 1 DO UnitAssert.True(ActorV.Spawn(crashies, none, refs[i]), "актор создан") END;
		UnitAssert.True(ActorV.StartWorkers(workers), "нити запущены");
		FOR r := 1 TO rounds DO
			FOR i := 0 TO nAct - 1 DO
				inc.a := 1; bm.a := r;
				FOR k := 1 TO 10 DO ok := ActorV.Tell(refs[i], inc) END;
				ok := ActorV.Tell(refs[i], bm);
				FOR k := 1 TO 5 DO ok := ActorV.Tell(refs[i], inc) END
			END
		END;
		UnitAssert.True(ActorV.Quiesce(120000), "тишина после трапов");
		FOR i := 0 TO nAct - 1 DO
			UnitAssert.EqualInt(rounds, ActorV.Failures(refs[i]), "каждый трап — один отказ");
			UnitAssert.EqualInt(5, CrashN(refs[i]), "состояние обнулено перезапуском, письма после трапа дошли")
		END;
		UnitAssert.EqualInt(0, viol, "актор не на двух нитях сразу");
		FOR i := 0 TO nAct - 1 DO ok := ActorV.Stop(refs[i]) END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после остановки");
		ActorV.StopWorkers;
		UnitAssert.EqualInt(b0, ActorV.BlocksInUse(), "блоки вернулись")
	END SupRestartRun;

	PROCEDURE TestProcSupRestart1*;
	BEGIN SupRestartRun(1, 16, 30)
	END TestProcSupRestart1;

	PROCEDURE TestProcSupRestart4*;
	BEGIN SupRestartRun(4, 64, 40)
	END TestProcSupRestart4;

	PROCEDURE OnPlace (slot: INTEGER; pc, sp, fp: S.ADDRESS);
	BEGIN
		INC(placeN); placeSlot := slot; placePc := pc; placeSp := sp; placeFp := fp;
		S.GET(fp, placeNext)	(* кадр читаем здесь: после отката нить возвращается в цикл и затирает стек трапа *)
	END OnPlace;

	PROCEDURE TestProcTrapPlaceIsPerThread*;
	(* Трап в Receive на рабочей нити: крючок SetPlaceHook получает место трапа этой нити (pc, sp, fp), по нему читается
	   её стек: fp не ниже sp и ведёт к следующему кадру выше. *)
		VAR r: ActorV.Ref; none: ActorV.Ref; ok: BOOLEAN; bm: Boom; d, e: LONGINT;
	BEGIN
		ActorV.Clear(none);
		ActorV.SetRootStrategy(ActorV.restart, 1000000);
		UnitAssert.True(ActorV.Spawn(crashies, none, r), "актор создан");
		UnitAssert.True(ActorV.StartWorkers(2), "нити запущены");
		placeN := 0; ActorV.SetPlaceHook(OnPlace);
		bm.a := 1; ok := ActorV.Tell(r, bm);
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после трапа");
		ActorV.SetPlaceHook(NIL);
		UnitAssert.EqualInt(1, placeN, "крючок места трапа позван один раз");
		UnitAssert.True((placeSlot >= 0) & (placeSlot < 2), "номер рабочей нити");
		UnitAssert.True(placePc # 0, "pc трапа");
		d := placeFp; e := placeSp;	(* i386: адреса выше 2^31 отрицательны — сравниваем в LONGINT *)
		UnitAssert.True(d >= e, "fp не ниже sp");
		e := placeNext;
		UnitAssert.True(e > d, "цепочка кадров ведёт вверх");
		ok := ActorV.Stop(r);
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после остановки");
		ActorV.StopWorkers
	END TestProcTrapPlaceIsPerThread;

	(* Запас блоков главной нити (письма с неё идут через extHead, не через общий список на каждое письмо). *)

	PROCEDURE TestProcExtCacheBalance*;
		VAR r, none: ActorV.Ref; i, base, after: INTEGER; inc: Inc; ok: BOOLEAN;
	BEGIN
		ActorV.Clear(none);
		UnitAssert.True(ActorV.Spawn(crashies, none, r), "актор");
		UnitAssert.True(ActorV.StartWorkers(3), "нити запущены");
		UnitAssert.True(ActorV.Quiesce(5000), "тишина");
		base := ActorV.BlocksInUse();
		inc.a := 1;
		FOR i := 1 TO 3000 DO ok := ActorV.Tell(r, inc); UnitAssert.True(ok, "письмо") END;
		UnitAssert.True(ActorV.Quiesce(30000), "тишина после писем");
		UnitAssert.EqualInt(3000, CrashN(r), "все письма разобраны");
		UnitAssert.EqualInt(base, ActorV.BlocksInUse(), "блоки на месте при нитях");
		ActorV.StopWorkers;
		after := ActorV.BlocksInUse();
		UnitAssert.EqualInt(base, after, "запас главной нити вернулся в общий список при StopWorkers");
		ok := ActorV.Stop(r); i := ActorV.Run(-1)
	END TestProcExtCacheBalance;

	(* Запас главной нити — массив номеров (ADR 0098): берёт из обменного массива, куда рабочие нити отдают излишек своих
	   запасов, и при переполнении отдаёт туда половину. Таймеры главной нити: After берёт блок на ней, Cancel там же его
	   освобождает — запас проходит через переполнение и обратно; письма с главной нити — через обменный массив. *)

	PROCEDURE TestProcMainCacheCycle*;
		VAR r, none: ActorV.Ref; i, j, base: INTEGER; inc: Inc; ok: BOOLEAN; ids: POINTER TO ARRAY OF INTEGER;
	BEGIN
		ActorV.Clear(none); NEW(ids, 1500);
		UnitAssert.True(ActorV.Spawn(crashies, none, r), "актор");
		UnitAssert.True(ActorV.StartWorkers(3), "нити запущены");
		UnitAssert.True(ActorV.Quiesce(5000), "тишина");
		base := ActorV.BlocksInUse();
		inc.a := 1;
		FOR j := 1 TO 4 DO
			FOR i := 1 TO 3000 DO ok := ActorV.Tell(r, inc); UnitAssert.True(ok, "письмо") END;
			UnitAssert.True(ActorV.Quiesce(30000), "тишина после писем");
			FOR i := 0 TO LEN(ids^) - 1 DO UnitAssert.True(ActorV.After(r, 600000, inc, ids[i]), "таймер") END;
			FOR i := 0 TO LEN(ids^) - 1 DO UnitAssert.True(ActorV.Cancel(ids[i]), "отмена") END
		END;
		UnitAssert.EqualInt(4 * 3000, CrashN(r), "все письма разобраны, ни одно не пропало и не задвоилось");
		UnitAssert.EqualInt(base, ActorV.BlocksInUse(), "блоки на месте при нитях");
		ActorV.StopWorkers;
		UnitAssert.EqualInt(base, ActorV.BlocksInUse(), "блоки на месте после StopWorkers");
		ok := ActorV.Stop(r); i := ActorV.Run(-1)
	END TestProcMainCacheCycle;

	(* Спящая нить просыпается от письма главной нити. Нити спят после спина (spinN оборотов), поэтому между письмами пауза. *)

	PROCEDURE TestProcSleepWake*;
		VAR r, none: ActorV.Ref; i: INTEGER; inc: Inc; ok: BOOLEAN;
	BEGIN
		ActorV.Clear(none);
		UnitAssert.True(ActorV.Spawn(crashies, none, r), "актор");
		UnitAssert.True(ActorV.StartWorkers(4), "нити запущены");
		inc.a := 1;
		FOR i := 1 TO 12 DO
			Os.hook.SleepUs(60000);
			ok := ActorV.Tell(r, inc);
			UnitAssert.True(ActorV.Quiesce(2000), "письмо разобрано после сна нитей");
			UnitAssert.EqualInt(i, CrashN(r), "письмо разобрано")
		END;
		ok := ActorV.Stop(r);
		UnitAssert.True(ActorV.Quiesce(2000), "тишина после остановки");
		ActorV.StopWorkers; i := ActorV.Run(-1)
	END TestProcSleepWake;

	(* Пачка главной нити (ADR 0094). *)

	PROCEDURE BatchTell (VAR refs: ARRAY OF ActorV.Ref; n, each: INTEGER);
		VAR i, j: INTEGER; inc: Inc;
	BEGIN
		inc.a := 1;
		FOR j := 1 TO each DO
			FOR i := 0 TO n - 1 DO UnitAssert.True(ActorV.Tell(refs[i], inc), "письмо в пачке") END
		END
	END BatchTell;

	PROCEDURE TestProcExtBatch*;
	(* Письма в пачке не разбираются до EndBatch (акторы не в очередях), после — все; вложенная пара не публикует. *)
		VAR refs: ARRAY 64 OF ActorV.Ref; none: ActorV.Ref; i, sum: INTEGER; ok: BOOLEAN;
	BEGIN
		ActorV.Clear(none);
		FOR i := 0 TO 63 DO UnitAssert.True(ActorV.Spawn(crashies, none, refs[i]), "актор") END;
		UnitAssert.True(ActorV.StartWorkers(4), "нити запущены");
		UnitAssert.True(ActorV.Quiesce(5000), "тишина");
		ActorV.BeginBatch; ActorV.BeginBatch;
		BatchTell(refs, 64, 10);
		ActorV.EndBatch;
		UnitAssert.EqualInt(64, ActorV.Batched(), "в пачке по одному на актора");
		UnitAssert.True(ActorV.InFlight() = 640, "письма в пути");
		Os.hook.SleepUs(20000);
		sum := 0; FOR i := 0 TO 63 DO INC(sum, CrashN(refs[i])) END;
		UnitAssert.EqualInt(0, sum, "до публикации не разобрано ни одно");
		ActorV.EndBatch;
		UnitAssert.EqualInt(0, ActorV.Batched(), "пачка опубликована");
		UnitAssert.True(ActorV.Quiesce(10000), "тишина после публикации");
		FOR i := 0 TO 63 DO UnitAssert.EqualInt(10, CrashN(refs[i]), "все письма разобраны") END;
		FOR i := 0 TO 63 DO ok := ActorV.Stop(refs[i]) END;
		UnitAssert.True(ActorV.Quiesce(5000), "тишина после остановки");
		ActorV.StopWorkers; i := ActorV.Run(-1)
	END TestProcExtBatch;

	PROCEDURE TestProcExtBatchWaits*;
	(* Quiesce главной нити при открытой пачке публикует её; Flush публикует, не закрывая; больше 4096 акторов — пачка
	   публикуется сама; StopWorkers с открытой пачкой не теряет писем. *)
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; none: ActorV.Ref; i: INTEGER; ok: BOOLEAN;
	BEGIN
		ActorV.Clear(none); NEW(refs, 5000);
		FOR i := 0 TO 4999 DO UnitAssert.True(ActorV.Spawn(crashies, none, refs[i]), "актор") END;
		UnitAssert.True(ActorV.StartWorkers(4), "нити запущены");
		UnitAssert.True(ActorV.Quiesce(5000), "тишина");
		ActorV.BeginBatch;
		BatchTell(refs^, 100, 3);
		UnitAssert.True(ActorV.Quiesce(5000), "Quiesce в пачке дождался своих писем");
		FOR i := 0 TO 99 DO UnitAssert.EqualInt(3, CrashN(refs[i]), "письма до Quiesce разобраны") END;
		BatchTell(refs^, 100, 1);
		ActorV.Flush;
		UnitAssert.EqualInt(0, ActorV.Batched(), "Flush опубликовал");
		UnitAssert.True(ActorV.Quiesce(5000), "тишина после Flush");
		BatchTell(refs^, 5000, 1);
		UnitAssert.EqualInt(5000 - 4096, ActorV.Batched(), "полная пачка опубликована сама");
		BatchTell(refs^, 50, 1);
		ActorV.StopWorkers;
		i := ActorV.Run(-1);
		FOR i := 0 TO 49 DO UnitAssert.EqualInt(6, CrashN(refs[i]), "письма пачки дошли после StopWorkers") END;
		FOR i := 50 TO 99 DO UnitAssert.EqualInt(5, CrashN(refs[i]), "письма дошли") END;
		FOR i := 100 TO 4999 DO UnitAssert.EqualInt(1, CrashN(refs[i]), "письма дошли") END;
		ActorV.EndBatch;
		FOR i := 0 TO 4999 DO ok := ActorV.Stop(refs[i]) END;
		i := ActorV.Run(-1)
	END TestProcExtBatchWaits;

	(* Счётчики без замка. *)

	PROCEDURE CounterBody (arg: S.ADDRESS);
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO 200000 DO ActorV.AtomicInc(cntL); ActorV.AtomicAdd(cntI, 2) END
	END CounterBody;

	PROCEDURE TestProcAtomicCounters*;
		VAR t: ARRAY 4 OF VOs.Thread; i, started: INTEGER;
	BEGIN
		cntL := 4294967296 - 400000; cntI := 0;
		started := 0;
		FOR i := 0 TO 3 DO IF VOs.hook.Start(CounterBody, 0, t[i]) THEN INC(started) END END;
		UnitAssert.EqualInt(4, started, "нити запущены");
		FOR i := 0 TO 3 DO VOs.hook.Join(t[i]) END;
		UnitAssert.True(cntL = 4294967296 + 400000, "AtomicInc: 800000 приращений через перенос в старшие байты");
		UnitAssert.EqualInt(1600000, cntI, "AtomicAdd: 800000 приращений по 2")
	END TestProcAtomicCounters;

	PROCEDURE TestProcSupStopAfterMax*;
		VAR refs: ARRAY 16 OF ActorV.Ref; i, k: INTEGER; none: ActorV.Ref; ok: BOOLEAN; inc: Inc; bm: Boom;
	BEGIN
		ActorV.Clear(none);
		ActorV.SetRootStrategy(ActorV.stop, 2);	(* третий отказ — остановка *)
		FOR i := 0 TO 15 DO UnitAssert.True(ActorV.Spawn(crashies, none, refs[i]), "актор создан") END;
		UnitAssert.True(ActorV.StartWorkers(3), "нити запущены");
		FOR i := 0 TO 15 DO
			inc.a := 1;
			FOR k := 1 TO 2 DO bm.a := k; ok := ActorV.Tell(refs[i], bm); ok := ActorV.Tell(refs[i], inc) END;
			bm.a := 3; ok := ActorV.Tell(refs[i], bm)
		END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина");
		FOR i := 0 TO 15 DO
			inc.a := 1;
			UnitAssert.True(~ActorV.Tell(refs[i], inc), "после третьего отказа актор остановлен")
		END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после остановки");
		ActorV.StopWorkers
	END TestProcSupStopAfterMax;

	PROCEDURE TestProcSupOneForAll*;
		VAR boss: ARRAY 8 OF ActorV.Ref; kid: ARRAY 8, 4 OF ActorV.Ref; i, j, k: INTEGER; none: ActorV.Ref; ok: BOOLEAN;
			inc: Inc; bm: Boom;
	BEGIN
		ActorV.Clear(none);
		ActorV.SetStrategy(bosses, ActorV.oneForAll, 1000000);
		FOR i := 0 TO 7 DO
			UnitAssert.True(ActorV.Spawn(bosses, none, boss[i]), "начальник создан");
			FOR j := 0 TO 3 DO UnitAssert.True(ActorV.Spawn(crashies, boss[i], kid[i, j]), "подчинённый создан") END
		END;
		UnitAssert.True(ActorV.StartWorkers(4), "нити запущены");
		FOR k := 1 TO 20 DO
			inc.a := 1;
			FOR i := 0 TO 7 DO FOR j := 0 TO 3 DO ok := ActorV.Tell(kid[i, j], inc); ok := ActorV.Tell(kid[i, j], inc); ok := ActorV.Tell(kid[i, j], inc) END END;
			UnitAssert.True(ActorV.Quiesce(60000), "тишина");
			FOR i := 0 TO 7 DO FOR j := 0 TO 3 DO UnitAssert.EqualInt(3, CrashN(kid[i, j]), "три письма разобраны") END END;
			bm.a := k; FOR i := 0 TO 7 DO ok := ActorV.Tell(kid[i, k MOD 4], bm) END;
			UnitAssert.True(ActorV.Quiesce(60000), "тишина после трапа");
			FOR i := 0 TO 7 DO FOR j := 0 TO 3 DO UnitAssert.EqualInt(0, CrashN(kid[i, j]), "перезапущены все братья") END END
		END;
		FOR i := 0 TO 7 DO ok := ActorV.Stop(boss[i]) END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после остановки");
		ActorV.StopWorkers
	END TestProcSupOneForAll;

	(* --- замеры (печатают, не проверяют; docs/measurements.md) ------------------------------ *)

	PROCEDURE Say (IN what: ARRAY OF CHAR; workers: INTEGER; msgs: INTEGER; ns: LONGINT);
		VAR s: ARRAY 32 OF CHAR; rate: LONGINT;
	BEGIN
		IF ns < 1 THEN ns := 1 END;
		rate := LONG(msgs) * 1000000 DIV ns;
		Console.WriteStr("BENCH "); Console.WriteStr(what); Console.WriteStr(" N=");
		Strings.IntToString(workers, s); Console.WriteStr(s); Console.WriteStr(" тыс.писем/с=");
		Strings.IntToString(SHORT(rate), s); Console.WriteStr(s); Console.WriteStr(" мс=");
		Strings.IntToString(SHORT(ns DIV 1000000), s); Console.WriteStr(s); Console.WriteLn
	END Say;

	PROCEDURE BenchRing (workers, ringN, tokens, hops: INTEGER);
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; t0: LONGINT; k: INTEGER;
	BEGIN
		NEW(refs, ringN); NewNodes(ringN, refs^);
		IF workers > 0 THEN UnitAssert.True(ActorV.StartWorkers(workers), "нити") END;
		t0 := Stress.Now();
		Tokens(refs^, ringN, tokens, hops);
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(120000), "тишина") ELSE k := ActorV.Run(-1) END;
		Say("кольцо", workers, tokens * (hops + 1), Stress.Now() - t0);
		StopAll(refs^, ringN);
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(60000), "тишина"); ActorV.StopWorkers END;
		k := ActorV.Run(-1)
	END BenchRing;

	PROCEDURE BenchStar (workers, nSenders, each: INTEGER);
		VAR sink: ActorV.Ref; snd: ARRAY maxSenders OF ActorV.Ref; i, k: INTEGER; none: ActorV.Ref; ok: BOOLEAN;
			f: Flood; t0: LONGINT;
	BEGIN
		ActorV.Clear(none);
		ok := ActorV.Spawn(sinks, none, sink);
		FOR i := 0 TO nSenders - 1 DO ok := ActorV.Spawn(senders, none, snd[i]) END;
		IF workers > 0 THEN UnitAssert.True(ActorV.StartWorkers(workers), "нити") END;
		t0 := Stress.Now();
		FOR i := 0 TO nSenders - 1 DO f.sink := sink; f.id := i; f.count := each; ok := ActorV.Tell(snd[i], f) END;
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(120000), "тишина") ELSE k := ActorV.Run(-1) END;
		Say("звезда", workers, nSenders * each, Stress.Now() - t0);
		ok := ActorV.Stop(sink);
		FOR i := 0 TO nSenders - 1 DO ok := ActorV.Stop(snd[i]) END;
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(60000), "тишина"); ActorV.StopWorkers END;
		k := ActorV.Run(-1)
	END BenchStar;

	PROCEDURE BenchLatency (workers: INTEGER);
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; t0: LONGINT; k: INTEGER;
	BEGIN
		NEW(refs, 2); NewNodes(2, refs^);
		IF workers > 0 THEN UnitAssert.True(ActorV.StartWorkers(workers), "нити") END;
		t0 := Stress.Now();
		Tokens(refs^, 2, 1, 200000);	(* один жетон: каждый шаг — переход между акторами *)
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(120000), "тишина") ELSE k := ActorV.Run(-1) END;
		Say("задержка-шаг", workers, 200001, Stress.Now() - t0);
		StopAll(refs^, 2);
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(60000), "тишина"); ActorV.StopWorkers END;
		k := ActorV.Run(-1)
	END BenchLatency;

	PROCEDURE BenchWake (workers, k, rounds: INTEGER);
	(* Пробуждение спящих нитей (ADR 0121): перед кругом нити успевают уснуть (пауза не в счёт), затем главная нить шлёт
	   по письму k разным узлам и ждёт, пока письма разобраны. Считается только время от первого письма до разбора
	   последнего. *)
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; r, j, n: INTEGER; h: Hop; ok: BOOLEAN; t0, sum: LONGINT;
	BEGIN
		NEW(refs, 64); NewNodes(64, refs^);
		UnitAssert.True(ActorV.StartWorkers(workers), "нити");
		UnitAssert.True(ActorV.Quiesce(60000), "тишина");
		sum := 0;
		FOR r := 1 TO rounds DO
			Os.hook.SleepUs(3000);
			t0 := Stress.Now();
			FOR j := 0 TO k - 1 DO
				h.left := 0; h.token := r; h.from := -1;
				ok := ActorV.Tell(refs[(r + j * 5) MOD 64], h); UnitAssert.True(ok, "письмо принято")
			END;
			n := 0; WHILE (ActorV.InFlight() # 0) & (n < 100000000) DO INC(n) END;
			sum := sum + (Stress.Now() - t0)
		END;
		IF k = 1 THEN Say("пробуждение-1", workers, k * rounds, sum) ELSE Say("пробуждение-8", workers, k * rounds, sum) END;
		StopAll(refs^, 64);
		UnitAssert.True(ActorV.Quiesce(60000), "тишина"); ActorV.StopWorkers;
		n := ActorV.Run(-1)
	END BenchWake;

	PROCEDURE TestProcBench*;
		VAR n: INTEGER;
	BEGIN
		BenchRing(0, 4000, 4000, 500);
		n := 1; WHILE n <= 8 DO BenchRing(n, 4000, 4000, 500); n := n * 2 END;
		BenchStar(0, 48, 20000);
		n := 1; WHILE n <= 8 DO BenchStar(n, 48, 20000); n := n * 2 END;
		BenchLatency(0); BenchLatency(1); BenchLatency(2);
		n := 2; WHILE n <= 8 DO BenchWake(n, 1, 400); n := n * 2 END;
		n := 2; WHILE n <= 8 DO BenchWake(n, 8, 400); n := n * 2 END
	END TestProcBench;

END Actor_devVPar.

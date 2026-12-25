MODULE Actor_devV;
(** Тесты ядра местных акторов ActorV (опытный модуль). Модуль — пример
	модуля пользователя; SYSTEM импортируется только ради проверки
	заполнителей письма (TestPaddingIsZeroed). *)

	IMPORT SYSTEM, Kernel, Console, Strings, Services, ActorV, UnitAssert;

	CONST
		boom = 1; stopSelfSpawn = 2; req = 3; stash = 4; unstash = 5; after = 6; watch = 7; mute = 8;
		spawnChild = 9; checkText = 10;

	TYPE
		Num = RECORD (ActorV.Msg) x: INTEGER END;
		Ans = RECORD (ActorV.Msg) x: INTEGER END;
		Cmd = RECORD (ActorV.Msg) to: ActorV.Ref; op, a, b, pad: INTEGER END;	(* Ref — 16 байт: на amd64 выравнивается на 8, поэтому первым и размер кратен 8 *)
		Text = RECORD (ActorV.Msg) n, pad: INTEGER; s: ARRAY 64 OF CHAR END;	(* поле от 8 байт — со смещения, кратного 8 *)
		Var = RECORD (ActorV.Msg) n, pad: INTEGER; data: ARRAY 100 OF INTEGER END;
		Pad = RECORD (ActorV.Msg) b: BYTE; i: INTEGER END;
		Arg = RECORD (ActorV.Msg) seed: INTEGER END;

		WithPtr = RECORD (ActorV.Msg) p: ANYPTR END;
		NoPort = RECORD (ActorV.Msg) i: INTEGER; l: LONGINT END;
		Huge = RECORD (ActorV.Msg) a: ARRAY 5000 OF BYTE END;
		RefLate = RECORD (ActorV.Msg) a: INTEGER; r: ActorV.Ref END;	(* Ref на 4 (i386) и на 8 (amd64) *)
		StrLate = RECORD (ActorV.Msg) a: INTEGER; s: ARRAY 8 OF CHAR END;

		Echo = RECORD (ActorV.State)
			n, sum, last, bad, started, args, seed, terms, timeouts, toId, reqId, ans, ansId, mode, nums: INTEGER;
			who, child: ActorV.Ref;
			order: ARRAY 8 OF INTEGER
		END;

		Obj = POINTER TO RECORD v: INTEGER END;
		HeapSt = RECORD (ActorV.State) obj: Obj; n, started: INTEGER END;

		Get = RECORD (ActorV.Visitor) e: Echo END;
		GetH = RECORD (ActorV.Visitor) h: HeapSt END;

	VAR
		echoes, parents, heaps: ActorV.Kind;
		sampleEcho: Echo; sampleHeap: HeapSt;
		stoppings, textOk, varOk, padOk: INTEGER;
		lastChild: ActorV.Ref;

	PROCEDURE (IN m: Var) Used* (): INTEGER;
	BEGIN
		RETURN 8 + 4 * m.n
	END Used;

	PROCEDURE SendNum (IN to: ActorV.Ref; x: INTEGER): BOOLEAN;
		VAR m: Num;
	BEGIN
		m.x := x; RETURN ActorV.Tell(to, m)
	END SendNum;

	PROCEDURE (VAR s: Echo) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR a: Ans; nm: Num; id, i: INTEGER; ok: BOOLEAN; b: BYTE; none: ActorV.Ref;
	BEGIN
		WITH m: ActorV.Started DO INC(s.started)
		| m: ActorV.Stopping DO INC(stoppings)
		| m: Arg DO INC(s.args); s.seed := m.seed
		| m: Num DO
			IF (s.mode = 1) & ODD(m.x) OR (s.mode = 2) THEN ActorV.Stash(m)
			ELSIF ActorV.RequestId(m) # 0 THEN
				IF s.mode # 3 THEN a.x := 2 * m.x; ok := ActorV.Reply(a) END
			ELSE
				IF s.nums < LEN(s.order) THEN s.order[s.nums] := m.x END;
				INC(s.nums); INC(s.n); INC(s.sum, m.x);
				IF m.x # s.last + 1 THEN INC(s.bad) END;
				s.last := m.x
			END
		| m: Ans DO s.ans := m.x; s.ansId := ActorV.RequestId(m)
		| m: ActorV.Terminated DO INC(s.terms); s.who := m.who
		| m: ActorV.Timeout DO INC(s.timeouts); s.toId := m.id
		| m: Text DO
			ok := (m.s = "привет") & (m.n = 5);
			FOR i := 7 TO LEN(m.s) - 1 DO IF m.s[i] # 0X THEN ok := FALSE END END;
			IF ok THEN INC(textOk) END
		| m: Var DO
			ok := (m.data[0] = 11) & (m.data[1] = 12);
			FOR i := 2 TO LEN(m.data) - 1 DO IF m.data[i] # 0 THEN ok := FALSE END END;
			IF ok THEN INC(varOk) END
		| m: Pad DO
			ok := (m.b = 7) & (m.i = 9);
			FOR i := 1 TO 3 DO SYSTEM.GET(SYSTEM.ADR(m.b) + i, b); IF b # 0 THEN ok := FALSE END END;
			IF ok THEN INC(padOk) END
		| m: Cmd DO
			CASE m.op OF
			| boom: INC(s.n); HALT(77)
			| stopSelfSpawn:
				ok := ActorV.Stop(self);
				ActorV.Clear(none); ok := ActorV.Spawn(echoes, none, s.child);
				lastChild := s.child;
				s.n := 999	(* запись в состояние после Stop(self): ячейка ещё наша *)
			| spawnChild: ok := ActorV.Spawn(echoes, self, s.child); lastChild := s.child
			| req: nm.x := m.a; ok := ActorV.Request(m.to, nm, m.b, id); s.reqId := id
			| stash: s.mode := m.a
			| unstash: s.mode := 0; ActorV.Unstash(self)
			| after: nm.x := m.a; ok := ActorV.After(self, m.b, nm, id); s.reqId := id
			| watch: ok := ActorV.Watch(self, m.to)
			| mute: s.mode := 3
			ELSE
			END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: HeapSt) Init (IN self: ActorV.Ref; obj: ANYPTR);
	BEGIN
		s.obj := obj(Obj)
	END Init;

	PROCEDURE (VAR s: HeapSt) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: ActorV.Started DO INC(s.started)
		| m: Num DO INC(s.n, m.x); IF m.x = 13 THEN HALT(78) END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.e := s(Echo)
	END Do;

	PROCEDURE (VAR v: GetH) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.h := s(HeapSt)
	END Do;

	PROCEDURE Snap (IN r: ActorV.Ref; OUT e: Echo);
		VAR g: Get;
	BEGIN
		g.e.n := -1;
		UnitAssert.True(ActorV.With(r, g), "актор есть");
		e := g.e
	END Snap;

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		n := ActorV.Run(-1)
	END Drain;

	PROCEDURE New (OUT r: ActorV.Ref);
		VAR none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none);
		UnitAssert.True(ActorV.Spawn(echoes, none, r), "актор создан")
	END New;

	PROCEDURE Do (IN to: ActorV.Ref; op, a, b: INTEGER; IN r: ActorV.Ref);
		VAR c: Cmd;
	BEGIN
		c.op := op; c.a := a; c.b := b; c.to := r;
		UnitAssert.True(ActorV.Tell(to, c), "команда принята")
	END Do;

	PROCEDURE WaitMs (ms: INTEGER);
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks() + ms;
		WHILE Services.Ticks() < t DO Drain END;
		Drain
	END WaitMs;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		Drain;
		ActorV.SetRootStrategy(ActorV.restart, 3);
		ActorV.RegisterKind(sampleEcho, echoes, res); ASSERT(res = ActorV.ok, 100);
		ActorV.RegisterKind(sampleEcho, parents, res); ASSERT(res = ActorV.ok, 101);
		ActorV.RegisterKind(sampleHeap, heaps, res); ASSERT(res = ActorV.ok, 102)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Drain
	END Teardown;

	(* --- письма и ящик -------------------------------------------------------- *)

	PROCEDURE TestTellDeliversInOrder*;
		VAR r: ActorV.Ref; e: Echo; i: INTEGER;
	BEGIN
		New(r);
		FOR i := 1 TO 1000 DO UnitAssert.True(SendNum(r, i), "принято") END;
		Drain; Snap(r, e);
		UnitAssert.EqualInt(1000, e.n, "все доставлены");
		UnitAssert.EqualInt(0, e.bad, "порядок сохранён");
		UnitAssert.EqualInt(1, e.started, "Started пришло один раз");
		UnitAssert.EqualInt(1, e.order[0], "первое письмо первым")
	END TestTellDeliversInOrder;

	PROCEDURE TestLetterToDeadActorIsRefused*;
		VAR r: ActorV.Ref; d: LONGINT; s0: INTEGER;
	BEGIN
		New(r); Drain; s0 := stoppings;
		UnitAssert.True(ActorV.Stop(r), "остановлен");
		UnitAssert.True(~ActorV.Alive(r), "не жив сразу после Stop");
		d := ActorV.dead;
		UnitAssert.True(~SendNum(r, 1), "письмо останавливающемуся — отказ");
		UnitAssert.EqualInt(ActorV.deadActor, ActorV.lastRes, "причина — мёртвый");
		Drain;
		UnitAssert.EqualInt(s0 + 1, stoppings, "Stopping доставлено");
		UnitAssert.True(~SendNum(r, 1), "письмо мёртвому — отказ");
		UnitAssert.EqualInt(d + 2, ActorV.dead, "оба письма в dead")
	END TestLetterToDeadActorIsRefused;

	PROCEDURE TestStaleRefDoesNotReachNewTenant*;
		VAR a, b: ActorV.Ref; e: Echo;
	BEGIN
		New(a); Drain;
		UnitAssert.True(ActorV.Stop(a), "остановлен"); Drain;
		New(b);
		UnitAssert.EqualInt(a.i, b.i, "ячейка занята повторно");
		UnitAssert.True(a.gen # b.gen, "поколение другое");
		UnitAssert.True(~SendNum(a, 1), "старый адрес не доходит");
		Drain; Snap(b, e);
		UnitAssert.EqualInt(0, e.n, "новый жилец письма не получил")
	END TestStaleRefDoesNotReachNewTenant;

	PROCEDURE TestPoolsGrow*;
		CONST n = 10000;
		VAR rs: POINTER TO ARRAY OF ActorV.Ref; i, j: INTEGER; e: Echo; t: Text; v: Var; s0: INTEGER; total: LONGINT;
	BEGIN
		NEW(rs, n); s0 := ActorV.slabs; textOk := 0; varOk := 0;
		FOR i := 0 TO n - 1 DO New(rs[i]) END;
		FOR j := 1 TO 3 DO FOR i := 0 TO n - 1 DO UnitAssert.True(SendNum(rs[i], j), "принято") END END;
		FOR i := 0 TO n - 1 DO
			t.n := 5; t.s := "привет"; UnitAssert.True(ActorV.Tell(rs[i], t), "строка");
			v.n := 2; v.data[0] := 11; v.data[1] := 12; UnitAssert.True(ActorV.Tell(rs[i], v), "запись 408 байт")
		END;
		UnitAssert.True(echoes.hi >= n, "ячеек больше двух кусков");
		UnitAssert.True(ActorV.slabs > s0, "участки блоков выросли");
		Drain;
		total := 0;
		FOR i := 0 TO n - 1 DO Snap(rs[i], e); INC(total, e.sum); IF e.bad # 0 THEN UnitAssert.Fail("порядок") END END;
		UnitAssert.EqualInt(6 * n, total, "каждый получил свои письма");
		UnitAssert.EqualInt(n, textOk, "строки дошли");
		UnitAssert.EqualInt(n, varOk, "записи дошли")
	END TestPoolsGrow;

	PROCEDURE TestCapacityRefusesAndCounts*;
		VAR r: ActorV.Ref; f: LONGINT; e: Echo;
	BEGIN
		New(r); Drain;
		UnitAssert.True(ActorV.SetCapacity(r, 3), "предел");
		f := ActorV.full;
		UnitAssert.True(SendNum(r, 1) & SendNum(r, 2) & SendNum(r, 3), "три в ящике");
		UnitAssert.True(~SendNum(r, 4), "четвёртое — отказ");
		UnitAssert.EqualInt(ActorV.mailboxFull, ActorV.lastRes, "причина — полный ящик");
		UnitAssert.EqualInt(f + 1, ActorV.full, "счётчик");
		Drain;
		UnitAssert.True(SendNum(r, 4), "после разбора снова принимает");
		Drain; Snap(r, e); UnitAssert.EqualInt(4, e.n, "четыре доставлено")
	END TestCapacityRefusesAndCounts;

	PROCEDURE TestStashAndUnstash*;
		VAR r: ActorV.Ref; e: Echo; i: INTEGER; none: ActorV.Ref;
	BEGIN
		New(r); ActorV.Clear(none);
		Do(r, stash, 1, 0, none);
		FOR i := 1 TO 6 DO UnitAssert.True(SendNum(r, i), "принято") END;
		Drain; Snap(r, e);
		UnitAssert.EqualInt(3, e.n, "нечётные отложены");
		Do(r, unstash, 0, 0, none); Drain; Snap(r, e);
		UnitAssert.EqualInt(6, e.n, "отложенные вернулись");
		UnitAssert.EqualInt(2, e.order[0], "сначала чётные");
		UnitAssert.EqualInt(1, e.order[3], "отложенные в порядке откладывания");
		UnitAssert.EqualInt(5, e.order[5], "последнее отложенное")
	END TestStashAndUnstash;

	(* --- типы писем ---------------------------------------------------------- *)

	PROCEDURE TestMessageTypesAreChecked*;
		VAR wp: WithPtr; np: NoPort; h: Huge; rl: RefLate; sl: StrLate; res: INTEGER; r: ActorV.Ref; n: Num;
	BEGIN
		ActorV.RegisterMsg(wp, res); UnitAssert.EqualInt(ActorV.hasPointers, res, "указатель — отказ");
		ActorV.RegisterMsg(np, res); UnitAssert.EqualInt(ActorV.notPortable, res, "раскладка i386/amd64 расходится — отказ");
		ActorV.RegisterMsg(h, res); UnitAssert.EqualInt(ActorV.tooBig, res, "больше блока — отказ");
		ActorV.RegisterMsg(rl, res); UnitAssert.EqualInt(ActorV.notPortable, res, "Ref после INTEGER — отказ");
		UnitAssert.EqualStr("Actor_devV.RefLate.r: поле от 8 байт на смещении 4, перед ним вставьте 4 байт заполнителя (смещение должно быть кратно 8)", ActorV.hint, "подсказка");
		ActorV.RegisterMsg(sl, res); UnitAssert.EqualInt(ActorV.notPortable, res, "строка 16 байт после INTEGER — отказ");
		ActorV.RegisterMsg(n, res); UnitAssert.EqualInt(ActorV.ok, res, "простое письмо");
		New(r);
		UnitAssert.True(~ActorV.Tell(r, wp), "Tell письма с указателем — отказ");
		UnitAssert.EqualInt(ActorV.hasPointers, ActorV.lastRes, "причина");
		UnitAssert.True(~ActorV.Tell(r, np), "Tell непереносимого — отказ");
		UnitAssert.EqualInt(ActorV.notPortable, ActorV.lastRes, "причина")
	END TestMessageTypesAreChecked;

	PROCEDURE TestUsedLengthLeavesZerosBehind*;
	(* Мусор за 0X строки и за использованной длиной записи не копируется. *)
		VAR r: ActorV.Ref; t: Text; v: Var; i: INTEGER;
	BEGIN
		New(r); textOk := 0; varOk := 0;
		FOR i := 0 TO LEN(t.s) - 1 DO t.s[i] := "z" END;
		t.s := "привет"; t.s[10] := "x"; t.n := 5;
		FOR i := 0 TO LEN(v.data) - 1 DO v.data[i] := 77 END;
		v.n := 2; v.data[0] := 11; v.data[1] := 12;
		UnitAssert.True(ActorV.Tell(r, t) & ActorV.Tell(r, v), "приняты");
		Drain;
		UnitAssert.EqualInt(1, textOk, "за строкой нули");
		UnitAssert.EqualInt(1, varOk, "за использованной длиной нули")
	END TestUsedLengthLeavesZerosBehind;

	PROCEDURE TestPaddingIsZeroed*;
		VAR r: ActorV.Ref; p: Pad; i: INTEGER; b: BYTE;
	BEGIN
		UnitAssert.EqualInt(1, ActorV.Gaps(p), "один заполнитель: 3 байта после b");
		New(r); padOk := 0;
		b := -1; FOR i := 1 TO 3 DO SYSTEM.PUT(SYSTEM.ADR(p.b) + i, b) END;
		p.b := 7; p.i := 9;
		UnitAssert.True(ActorV.Tell(r, p), "принято"); Drain;
		UnitAssert.EqualInt(1, padOk, "заполнитель обнулён")
	END TestPaddingIsZeroed;

	(* --- создание, остановка ---------------------------------------------------- *)

	PROCEDURE TestSpawnWithArgAndRestartRepeatsIt*;
		VAR r: ActorV.Ref; a: Arg; e: Echo; none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); a.seed := 42;
		UnitAssert.True(ActorV.SpawnWith(echoes, none, a, NIL, r), "создан");
		Drain; Snap(r, e);
		UnitAssert.EqualInt(1, e.started, "Started");
		UnitAssert.EqualInt(1, e.args, "аргумент пришёл");
		UnitAssert.EqualInt(42, e.seed, "значение аргумента");
		Do(r, boom, 0, 0, none); Drain; Snap(r, e);
		UnitAssert.EqualInt(1, e.started, "после перезапуска состояние новое и Started снова");
		UnitAssert.EqualInt(1, e.args, "аргумент снова");
		UnitAssert.EqualInt(42, e.seed, "значение то же")
	END TestSpawnWithArgAndRestartRepeatsIt;

	PROCEDURE TestStopSelfAndSpawnInReceiveGiveDifferentCells*;
		VAR r: ActorV.Ref; e: Echo; none: ActorV.Ref;
	BEGIN
		New(r); Drain; ActorV.Clear(none);
		Do(r, stopSelfSpawn, 0, 0, none); Drain;
		UnitAssert.True(~ActorV.Alive(r), "остановился");
		UnitAssert.True(lastChild.i # r.i, "новый актор в другой ячейке");
		UnitAssert.True(ActorV.Alive(lastChild), "новый актор (без родителя) жив")
	END TestStopSelfAndSpawnInReceiveGiveDifferentCells;

	PROCEDURE TestStopOfParentStopsChildren*;
		VAR p: ActorV.Ref; none: ActorV.Ref;
	BEGIN
		New(p); ActorV.Clear(none);
		Do(p, spawnChild, 0, 0, none); Drain;
		UnitAssert.True(ActorV.Alive(lastChild), "ребёнок жив");
		UnitAssert.True(ActorV.Stop(p), "родитель остановлен"); Drain;
		UnitAssert.True(~ActorV.Alive(lastChild), "ребёнок остановлен вместе с родителем")
	END TestStopOfParentStopsChildren;

	PROCEDURE TestHeapKindKeepsObjectThroughCollector*;
		VAR r: ActorV.Ref; o: Obj; g: GetH; none: ActorV.Ref; n: Num; i: INTEGER;
	BEGIN
		UnitAssert.True(heaps.heap, "вид с указателем — в куче");
		UnitAssert.True(~echoes.heap, "вид без указателей — вне кучи");
		ActorV.Clear(none); NEW(o); o.v := 5; n.x := 1;
		UnitAssert.True(ActorV.SpawnWith(heaps, none, n, o, r), "создан");
		o := NIL;
		FOR i := 1 TO 5000 DO NEW(o); o := NIL END;
		Kernel.Collect; Drain; Kernel.Collect;
		UnitAssert.True(ActorV.With(r, g), "есть");
		UnitAssert.True(g.h.obj # NIL, "объект владельца отдан в Init");
		UnitAssert.EqualInt(5, g.h.obj.v, "объект пережил сборку");
		UnitAssert.EqualInt(1, g.h.started, "Started")
	END TestHeapKindKeepsObjectThroughCollector;

	(* --- надзор ------------------------------------------------------------- *)

	PROCEDURE Child (strategy: INTEGER; OUT p, c: ActorV.Ref);
		VAR none: ActorV.Ref; e: Echo;
	BEGIN
		ActorV.Clear(none);
		ActorV.SetStrategy(parents, strategy, 3);
		UnitAssert.True(ActorV.Spawn(parents, none, p), "родитель");
		UnitAssert.True(ActorV.Spawn(echoes, p, c), "ребёнок");
		Drain; Snap(c, e)
	END Child;

	PROCEDURE TestTrapRestartsChild*;
		VAR p, c, none: ActorV.Ref; e: Echo; r0: LONGINT;
	BEGIN
		Child(ActorV.restart, p, c); ActorV.Clear(none); r0 := echoes.restarts;
		UnitAssert.True(SendNum(c, 1), "письмо"); Do(c, boom, 0, 0, none); UnitAssert.True(SendNum(c, 2), "письмо после трапа");
		Drain;
		UnitAssert.True(ActorV.Alive(c), "жив");
		Snap(c, e);
		UnitAssert.EqualInt(1, e.n, "состояние обнулено, письмо после трапа дошло");
		UnitAssert.EqualInt(r0 + 1, echoes.restarts, "перезапуск");
		UnitAssert.EqualInt(1, ActorV.Failures(c), "отказ счтён")
	END TestTrapRestartsChild;

	PROCEDURE TestTrapStopsChild*;
		VAR p, c, none: ActorV.Ref;
	BEGIN
		Child(ActorV.stop, p, c); ActorV.Clear(none);
		Do(c, boom, 0, 0, none); Drain;
		UnitAssert.True(~ActorV.Alive(c), "остановлен");
		UnitAssert.True(ActorV.Alive(p), "родитель жив")
	END TestTrapStopsChild;

	PROCEDURE TestTrapResumesChild*;
		VAR p, c, none: ActorV.Ref; e: Echo;
	BEGIN
		Child(ActorV.resume, p, c); ActorV.Clear(none);
		Do(c, boom, 0, 0, none); UnitAssert.True(SendNum(c, 1), "письмо"); Drain;
		Snap(c, e);
		UnitAssert.EqualInt(2, e.n, "состояние сохранено (1 до трапа + письмо)")
	END TestTrapResumesChild;

	PROCEDURE TestEscalateFailsParent*;
		VAR p, c, none: ActorV.Ref; e: Echo;
	BEGIN
		Child(ActorV.escalate, p, c); ActorV.Clear(none);
		UnitAssert.True(SendNum(p, 1), "письмо родителю"); Drain;
		Do(c, boom, 0, 0, none); Drain;
		UnitAssert.True(~ActorV.Alive(c), "ребёнок остановлен");
		UnitAssert.EqualInt(1, ActorV.Failures(p), "отказ перешёл к родителю");
		Snap(p, e);
		UnitAssert.EqualInt(0, e.n, "родитель перезапущен стратегией корня")
	END TestEscalateFailsParent;

	PROCEDURE TestTooManyFailuresStop*;
		VAR p, c, none: ActorV.Ref; i: INTEGER;
	BEGIN
		Child(ActorV.restart, p, c); ActorV.Clear(none);
		ActorV.SetStrategy(parents, ActorV.restart, 2);
		FOR i := 1 TO 2 DO Do(c, boom, 0, 0, none); Drain END;
		UnitAssert.True(ActorV.Alive(c), "два отказа — жив");
		Do(c, boom, 0, 0, none); Drain;
		UnitAssert.True(~ActorV.Alive(c), "третий — остановлен")
	END TestTooManyFailuresStop;

	PROCEDURE TestFailureWindowRestartsCount*;
		VAR p, c, none: ActorV.Ref;
	BEGIN
		Child(ActorV.restart, p, c); ActorV.Clear(none);
		ActorV.SetStrategy(parents, ActorV.restart, 1); ActorV.SetWindow(parents, 30);
		Do(c, boom, 0, 0, none); Drain;
		WaitMs(60);
		Do(c, boom, 0, 0, none); Drain;
		UnitAssert.True(ActorV.Alive(c), "отказ после окна — счёт заново");
		Do(c, boom, 0, 0, none); Drain;
		UnitAssert.True(~ActorV.Alive(c), "второй отказ в окне — остановлен");
		ActorV.SetWindow(parents, 0)
	END TestFailureWindowRestartsCount;

	PROCEDURE TestWatchGetsTerminated*;
		VAR w, t, t2, none: ActorV.Ref; e: Echo;
	BEGIN
		New(w); New(t); New(t2); ActorV.Clear(none);
		Do(w, watch, 0, 0, t); Drain;
		UnitAssert.True(ActorV.Watch(w, t2), "подписка");
		ActorV.Unwatch(w, t2);
		UnitAssert.True(ActorV.Stop(t) & ActorV.Stop(t2), "остановлены"); Drain;
		Snap(w, e);
		UnitAssert.EqualInt(1, e.terms, "одно Terminated: от t, от t2 подписка снята");
		UnitAssert.True(ActorV.Same(t, e.who), "кто кончился");
		Do(w, watch, 0, 0, t2); Drain; Snap(w, e);
		UnitAssert.EqualInt(2, e.terms, "подписка на мёртвого — Terminated сразу")
	END TestWatchGetsTerminated;

	(* --- запросы и таймеры ------------------------------------------------------- *)

	PROCEDURE TestRequestGetsReply*;
		VAR a, b: ActorV.Ref; e: Echo;
	BEGIN
		New(a); New(b); Drain;
		Do(a, req, 21, 1000, b); Drain; Snap(a, e);
		UnitAssert.True(e.reqId > 0, "номер запроса");
		UnitAssert.EqualInt(42, e.ans, "ответ");
		UnitAssert.EqualInt(e.reqId, e.ansId, "ответ с номером запроса");
		UnitAssert.EqualInt(0, e.timeouts, "тайм-аута нет");
		UnitAssert.EqualInt(0, ActorV.Timers(), "ожидание снято")
	END TestRequestGetsReply;

	PROCEDURE TestRequestTimesOutAndLateReplyIsDropped*;
		VAR a, b, none: ActorV.Ref; e: Echo; l: LONGINT;
	BEGIN
		New(a); New(b); ActorV.Clear(none);
		Do(b, stash, 2, 0, none); Drain;
		Do(a, req, 21, 20, b); Drain; Snap(a, e);
		UnitAssert.EqualInt(0, e.timeouts, "срок не вышел");
		WaitMs(60); Snap(a, e);
		UnitAssert.EqualInt(1, e.timeouts, "Timeout пришло");
		UnitAssert.EqualInt(e.reqId, e.toId, "с номером запроса");
		l := ActorV.late;
		Do(b, unstash, 0, 0, none); Drain; Snap(a, e);
		UnitAssert.EqualInt(l + 1, ActorV.late, "опоздавший ответ счтён");
		UnitAssert.EqualInt(0, e.ans, "и не доставлен")
	END TestRequestTimesOutAndLateReplyIsDropped;

	PROCEDURE TestTimerFiresAndCancelStopsIt*;
		VAR r, none: ActorV.Ref; e: Echo; n: Num; id: INTEGER;
	BEGIN
		New(r); ActorV.Clear(none); Drain;
		Do(r, after, 1, 20, none); Drain; Snap(r, e);
		UnitAssert.EqualInt(0, e.n, "рано");
		n.x := 2;
		UnitAssert.True(ActorV.After(r, 20, n, id), "второй таймер");
		UnitAssert.True(ActorV.Cancel(id), "отменён");
		UnitAssert.True(~ActorV.Cancel(id), "повторная отмена — нет");
		WaitMs(60); Snap(r, e);
		UnitAssert.EqualInt(1, e.n, "сработал только первый");
		UnitAssert.EqualInt(1, e.last, "его письмо")
	END TestTimerFiresAndCancelStopsIt;

	PROCEDURE TestStaleTimerIdIsNotReused*;
	(* Старый номер таймера не совпадает с новыми: слот переиспользуется много раз (было: после 255 —
		тот же номер, и опоздавший Cancel снимал чужой таймер). *)
		VAR r, none: ActorV.Ref; n: Num; id0, id, i, hits: INTEGER;
	BEGIN
		New(r); ActorV.Clear(none); Drain; n.x := 1;
		UnitAssert.True(ActorV.After(r, 100000, n, id0), "таймер");
		UnitAssert.True(ActorV.Cancel(id0), "отменён");
		hits := 0;
		FOR i := 1 TO 20000 DO
			UnitAssert.True(ActorV.After(r, 100000, n, id), "таймер в цикле");
			IF (id = id0) OR ActorV.Cancel(id0) THEN INC(hits) END;
			UnitAssert.True(ActorV.Cancel(id), "отмена в цикле")
		END;
		UnitAssert.EqualInt(0, hits, "старый номер не принят");
		UnitAssert.EqualInt(0, ActorV.Timers(), "таймеров нет")
	END TestStaleTimerIdIsNotReused;

	PROCEDURE TestLateReplyAfterManyTimersIsDropped*;
	(* Запрос ушёл в тайм-аут, затем много таймеров в освободившихся слотах; опоздавший ответ
		при живом таймере не принимается за ответ на него. *)
		VAR a, b, none: ActorV.Ref; e: Echo; n: Num; id, i, hits: INTEGER; l: LONGINT;
	BEGIN
		New(a); New(b); ActorV.Clear(none);
		Do(b, stash, 2, 0, none); Drain;
		Do(a, req, 21, 20, b); Drain;
		WaitMs(60); Snap(a, e);
		UnitAssert.EqualInt(1, e.timeouts, "Timeout пришло");
		n.x := 1; hits := 0;
		FOR i := 1 TO 20000 DO
			UnitAssert.True(ActorV.After(a, 100000, n, id), "таймер в цикле");
			IF id = e.reqId THEN INC(hits) END;
			UnitAssert.True(ActorV.Cancel(id), "отмена в цикле")
		END;
		UnitAssert.EqualInt(0, hits, "номер запроса не выдан снова");
		UnitAssert.True(ActorV.After(a, 100000, n, id), "живой таймер");
		l := ActorV.late;
		Do(b, unstash, 0, 0, none); Drain; Snap(a, e);
		UnitAssert.EqualInt(l + 1, ActorV.late, "опоздавший ответ счтён");
		UnitAssert.EqualInt(0, e.ans, "и не доставлен");
		UnitAssert.True(ActorV.Cancel(id), "живой таймер цел")
	END TestLateReplyAfterManyTimersIsDropped;

	(* --- каталог и исполнитель ----------------------------------------------------- *)

	PROCEDURE TestDirectory*;
		VAR a, b, r: ActorV.Ref;
	BEGIN
		New(a); New(b);
		UnitAssert.True(ActorV.Register("v-test", a), "имя");
		UnitAssert.True(~ActorV.Register("v-test", b), "имя занято живым");
		UnitAssert.True(ActorV.Lookup("v-test", r) & ActorV.Same(a, r), "найден");
		UnitAssert.True(ActorV.Stop(a), "стоп"); Drain;
		UnitAssert.True(~ActorV.Lookup("v-test", r), "мёртвый не находится");
		UnitAssert.True(ActorV.Register("v-test", b), "имя освободилось");
		ActorV.Unregister("v-test");
		UnitAssert.True(~ActorV.Lookup("v-test", r), "снято")
	END TestDirectory;

	PROCEDURE TestServicesActionRunsLetters*;
		VAR r: ActorV.Ref; e: Echo; t: LONGINT;
	BEGIN
		New(r); Drain;
		ActorV.Attach;
		UnitAssert.True(SendNum(r, 1), "принято");
		t := Services.Ticks() + 2000;
		REPEAT Services.actionHook.Step; Snap(r, e) UNTIL (e.n = 1) OR (Services.Ticks() > t);
		ActorV.Detach;
		UnitAssert.EqualInt(1, e.n, "письмо разобрано действием")
	END TestServicesActionRunsLetters;

	PROCEDURE TestRunRespectsMax*;
		VAR r: ActorV.Ref; i, n: INTEGER;
	BEGIN
		New(r); Drain;
		FOR i := 1 TO 100 DO UnitAssert.True(SendNum(r, i), "") END;
		n := ActorV.Run(10);
		UnitAssert.EqualInt(10, n, "не больше max");
		UnitAssert.EqualInt(90, ActorV.Mailbox(r), "остальное ждёт")
	END TestRunRespectsMax;

	(* --- выделения и сборщик -------------------------------------------------------- *)

	PROCEDURE Line (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(key); Console.WriteStr(s)
	END Line;

	PROCEDURE TestProcNoAllocationsInSteadyState*;
	(* Миллион писем между тысячей акторов, с запросами и таймерами: ни
	   одного объекта кучи после прогрева. *)
		CONST n = 1000;
		VAR rs: POINTER TO ARRAY OF ActorV.Ref; i, j, id: INTEGER; a0, a1: LONGINT; m: Num; ok: BOOLEAN;
	BEGIN
		NEW(rs, n);
		FOR i := 0 TO n - 1 DO New(rs[i]) END;
		FOR j := 1 TO 2 DO FOR i := 0 TO n - 1 DO ok := SendNum(rs[i], j) END; Drain END;
		m.x := 0; ok := ActorV.After(rs[0], 100000, m, id); ok := ActorV.Cancel(id);
		Drain;
		a0 := Kernel.AllocCount();
		FOR j := 3 TO 1002 DO
			FOR i := 0 TO n - 1 DO ok := SendNum(rs[i], j) END;
			IF j MOD 100 = 0 THEN ok := ActorV.After(rs[0], 100000, m, id); ok := ActorV.Cancel(id) END;
			Drain
		END;
		a1 := Kernel.AllocCount();
		Line("V allocs=", a1 - a0); Console.WriteLn;
		UnitAssert.EqualInt(0, a1 - a0, "ноль выделений на миллион писем")
	END TestProcNoAllocationsInSteadyState;

	PROCEDURE Collects (rounds: INTEGER): LONGINT;
		VAR t: LONGINT; i: INTEGER;
	BEGIN
		t := Kernel.Time();
		FOR i := 1 TO rounds DO Kernel.Collect END;
		RETURN Kernel.Time() - t
	END Collects;

	PROCEDURE TestProcCollectorDoesNotSeeActors*;
	(* Пауза сборки при 10 тысячах и при миллионе акторов без указателей (с
	   письмом каждому в ящике) одна и та же; контроль — миллион объектов
	   кучи её удлиняет. *)
		CONST small = 10000; big = 1000000;
		VAR rounds, ctl, i: INTEGER; tSmall, tBig, tHeap, t: LONGINT; rs: POINTER TO ARRAY OF ActorV.Ref;
			heap: POINTER TO ARRAY OF Obj; none: ActorV.Ref; ok: BOOLEAN;
	BEGIN
		ActorV.Clear(none); NEW(rs, big);
		FOR i := 0 TO small - 1 DO ok := ActorV.Spawn(echoes, none, rs[i]) END;
		Drain; Kernel.Collect;
		rounds := 0; t := Kernel.Time();
		REPEAT Kernel.Collect; INC(rounds) UNTIL (rounds >= 2000) OR (rounds >= 5) & (Kernel.Time() - t >= 100);
		tSmall := Collects(rounds);
		FOR i := small TO big - 1 DO ok := ActorV.Spawn(echoes, none, rs[i]) END;
		Drain;
		FOR i := 0 TO big - 1 DO ok := SendNum(rs[i], 1) END;
		Kernel.Collect;
		tBig := Collects(rounds);
		UnitAssert.EqualInt(big, ActorV.Run(-1), "письма пережили сборки");
		UnitAssert.True(tBig <= 2 * tSmall + 50, "пауза сборки не растёт с числом акторов");
		NEW(heap, big);
		FOR i := 0 TO big - 1 DO NEW(heap[i]) END;
		ctl := MIN(rounds, 5);
		tHeap := Collects(ctl);
		Line("V gc rounds=", rounds); Line(" smallMs=", tSmall); Line(" bigMs=", tBig);
		Line(" heapRounds=", ctl); Line(" heapMs=", tHeap); Console.WriteLn;
		UnitAssert.True(tHeap * rounds > (2 * tSmall + 50) * ctl, "контроль: миллион объектов удлиняет сборку");
		UnitAssert.True(heap[big - 1] # NIL, "контроль жив")
	END TestProcCollectorDoesNotSeeActors;

END Actor_devV.

MODULE Actor_devVProf;
(** Профиль акторов ActorV (ProfileOn, ProfileOf, ProfileTotal; ADR 0080) и выборочный профилировщик на нитях
	исполнителя (DevProfiler__Lin).

	Проверяется:
	- последовательный Run: писем M + служебное Started; длина ящика при разборе M, M-1, ..., 1 — сумма M(M+1)/2,
	  наибольшая M; задержка письма не меньше паузы между Tell и Run; время в Receive не меньше работы обработчика;
	- выключенный профиль не считает ничего; включённый не выделяет в куче (Kernel.AllocCount до и после);
	- N рабочих нитей: каждое письмо учтено ровно раз (сумма по нитям), время в Receive растёт;
	- выборочный профилировщик видит выборки на нескольких нитях ОС исполнителя, и их стек идёт через ActorV.ProcessPar.
	Порчи PROF_MUT (tools/prof-mut.sh): 2 — все выборки одной нити (DevProfiler__Lin.mutations), 20 — задержка письма не учитывается,
	21 — длина ящика всегда 1, 22 — время в Receive не учитывается (ActorV.mutations) — каждая обязана краснить свой тест. *)

	IMPORT S := SYSTEM, Libc := LinLibc, Thr := LinThreads, Kernel, Strings, ActorV, DevProfiler, DevProfiler__Lin, UnitAssert;

	CONST
		spinN = 20000;	(* шагов арифметики в Receive: около 20 мкс *)

	TYPE
		Work = RECORD (ActorV.Msg) n: INTEGER END;

		Worker = RECORD (ActorV.State) got: INTEGER END;

	VAR
		workers: ActorV.Kind; sWorker: Worker;
		sink: LONGINT;

	PROCEDURE EnvMut (): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := "PROF_MUT";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Spin (n: INTEGER);
		VAR x, i: INTEGER;
	BEGIN
		x := 1;
		FOR i := 1 TO n DO x := x DIV 2 + i END;	(* без переполнения: на i386 оно трапает *)
		sink := x
	END Spin;

	PROCEDURE (VAR s: Worker) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Work DO INC(s.got); Spin(m.n)
		ELSE
		END
	END Receive;

	PROCEDURE Setup;
		VAR res: INTEGER;
	BEGIN
		DevProfiler__Lin.mutations := EnvMut(); ActorV.mutations := EnvMut();
		IF workers = NIL THEN ActorV.RegisterKind(sWorker, workers, res); ASSERT(res = ActorV.ok, 100) END
	END Setup;

	PROCEDURE Teardown;
	BEGIN
		IF ActorV.Workers() > 0 THEN ActorV.StopWorkers END;
		ActorV.mutations := {};
		IF ActorV.Profiling() THEN IF ActorV.ProfileOn(FALSE) THEN END END
	END Teardown;

	PROCEDURE SpawnMany (n: INTEGER; VAR refs: ARRAY OF ActorV.Ref);
		VAR i: INTEGER; none: ActorV.Ref; ok: BOOLEAN;
	BEGIN
		ActorV.Clear(none);
		FOR i := 0 TO n - 1 DO ok := ActorV.Spawn(workers, none, refs[i]); UnitAssert.True(ok, "актор создан") END
	END SpawnMany;

	PROCEDURE StopMany (n: INTEGER; IN refs: ARRAY OF ActorV.Ref);
		VAR i: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR i := 0 TO n - 1 DO ok := ActorV.Stop(refs[i]) END
	END StopMany;

	PROCEDURE Tells (IN r: ActorV.Ref; count, spin: INTEGER);
		VAR w: Work; i: INTEGER; ok: BOOLEAN;
	BEGIN
		w.n := spin;
		FOR i := 1 TO count DO ok := ActorV.Tell(r, w); UnitAssert.True(ok, "письмо принято") END
	END Tells;

	(* --- Run --- *)

	PROCEDURE TestProcRunCounters*;
		CONST m = 200;
		VAR r: ActorV.Ref; refs: ARRAY 1 OF ActorV.Ref; p: ActorV.ProfileRec; k, res: INTEGER;
	BEGIN
		Setup;
		SpawnMany(1, refs); r := refs[0];
		UnitAssert.True(ActorV.ProfileOn(TRUE), "профиль включён");
		ActorV.ProfileReset;
		k := ActorV.Run(-1);	(* Started *)
		Tells(r, m, spinN);
		res := Thr.usleep(5000);	(* письма ждут в ящике не меньше 5 мс *)
		k := ActorV.Run(-1);
		ActorV.ProfileOf(workers, p);
		UnitAssert.EqualInt(m + 1, SHORT(p.msgs), "писем — M и служебное Started");
		UnitAssert.EqualInt(m, SHORT(p.mailN), "из ящика — M");
		UnitAssert.EqualInt(m * (m + 1) DIV 2, SHORT(p.mailSum), "длина ящика при разборе: M, M-1, ..., 1");
		UnitAssert.EqualInt(m, SHORT(p.mailMax), "наибольшая длина ящика — M");
		UnitAssert.True(p.delayMaxNs >= 4900000, "задержка письма не меньше паузы между Tell и Run");
		UnitAssert.True(p.delaySumNs >= m * 4900000, "каждое письмо ждало паузу");
		UnitAssert.True(p.handlerNs >= m * 2000, "время в Receive не меньше работы обработчика (2 мкс на письмо)");
		UnitAssert.True(p.handlerMaxNs >= 2000, "наибольшее время Receive");
		UnitAssert.True(p.handlerMaxNs <= p.handlerNs, "наибольшее не больше суммы");
		StopMany(1, refs); k := ActorV.Run(-1);
		Teardown
	END TestProcRunCounters;

	PROCEDURE TestProcOffCounts*;
		VAR refs: ARRAY 1 OF ActorV.Ref; p: ActorV.ProfileRec; k: INTEGER;
	BEGIN
		Setup;
		SpawnMany(1, refs);
		UnitAssert.True(ActorV.ProfileOn(TRUE), "профиль включён");
		UnitAssert.True(ActorV.ProfileOn(FALSE), "профиль выключен");
		ActorV.ProfileReset;
		Tells(refs[0], 50, 100);
		k := ActorV.Run(-1);
		ActorV.ProfileTotal(p);
		UnitAssert.EqualInt(0, SHORT(p.msgs), "выключенный профиль не считает письма");
		UnitAssert.EqualInt(0, SHORT(p.handlerNs), "и время");
		StopMany(1, refs); k := ActorV.Run(-1);
		Teardown
	END TestProcOffCounts;

	PROCEDURE TestProcNoAlloc*;
		(* включённый профиль не выделяет в куче: AllocCount до и после тысячи писем равен *)
		VAR refs: ARRAY 1 OF ActorV.Ref; a0, a1: LONGINT; k: INTEGER; p: ActorV.ProfileRec;
	BEGIN
		Setup;
		SpawnMany(1, refs);
		UnitAssert.True(ActorV.ProfileOn(TRUE), "профиль включён");
		Tells(refs[0], 100, 10); k := ActorV.Run(-1);	(* разогрев: блоки, таблицы *)
		a0 := Kernel.AllocCount();
		Tells(refs[0], 1000, 10); k := ActorV.Run(-1);
		a1 := Kernel.AllocCount();
		ActorV.ProfileOf(workers, p);
		UnitAssert.True(p.msgs >= 1100, "письма учтены");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "ни одного выделения в куче на письма с включённым профилем");
		StopMany(1, refs); k := ActorV.Run(-1);
		Teardown
	END TestProcNoAlloc;

	(* --- нити --- *)

	PROCEDURE Fan (workersN, actors, each: INTEGER);
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; i: INTEGER;
	BEGIN
		NEW(refs, actors);
		SpawnMany(actors, refs^);
		UnitAssert.True(ActorV.StartWorkers(workersN), "нити запущены");
		FOR i := 0 TO actors - 1 DO Tells(refs[i], each, spinN) END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина");
		StopMany(actors, refs^);
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после остановки");
		ActorV.StopWorkers
	END Fan;

	PROCEDURE TestProcWorkerCounters*;
		CONST actors = 32; each = 300;
		VAR p: ActorV.ProfileRec;
	BEGIN
		Setup;
		UnitAssert.True(ActorV.ProfileOn(TRUE), "профиль включён");
		ActorV.ProfileReset;
		Fan(4, actors, each);
		ActorV.ProfileOf(workers, p);
		UnitAssert.EqualInt(actors * each + actors + actors, SHORT(p.msgs), "каждое письмо учтено ровно раз: письма, Started и Stopping");
		UnitAssert.EqualInt(actors * each, SHORT(p.mailN), "из ящика — все письма работы");
		UnitAssert.True(p.handlerNs >= actors * each * 2000, "время в Receive на нитях суммируется");
		UnitAssert.True(p.mailMax >= 1, "длина ящика видна");
		UnitAssert.True(p.delaySumNs > 0, "задержка письма видна");
		Teardown
	END TestProcWorkerCounters;

	PROCEDURE Has (IN s, part: ARRAY OF CHAR): BOOLEAN;
		VAR pos: INTEGER;
	BEGIN
		Strings.Find(s, part, 0, pos);
		RETURN pos >= 0
	END Has;

	PROCEDURE TestProcSampleThreads*;
		(* выборочный профилировщик на 4 нитях исполнителя: выборки идут на нескольких нитях ОС, стек — через ProcessPar *)
		CONST actors = 64; each = 1500;
		VAR i, c, inM, outM, spin, viaPar, total: INTEGER; line: ARRAY 4096 OF CHAR;
	BEGIN
		Setup;
		DevProfiler.SetModuleList("ActorV Actor_devVProf");
		DevProfiler.SetStackDepth(16);
		DevProfiler__Lin.SetPeriod(1000);
		DevProfiler.Start;
		Fan(4, actors, each);
		DevProfiler.Stop;
		DevProfiler.Samples(inM, outM);
		UnitAssert.True(inM >= 40, "выборки идут");
		UnitAssert.True(DevProfiler__Lin.Threads() >= 2, "выборки идут на нескольких нитях ОС");
		total := 0; i := 0;
		WHILE i < DevProfiler__Lin.Threads() DO INC(total, DevProfiler__Lin.ThreadSamples(i)); INC(i) END;
		UnitAssert.EqualInt(inM + outM, total, "выборки по нитям в сумме — все выборки");
		spin := 0; viaPar := 0;
		FOR i := 0 TO DevProfiler.stSlots - 1 DO
			DevProfiler.Stack(i, line, c);
			IF c > 0 THEN
				IF Has(line, "Actor_devVProf.Spin") THEN INC(spin, c);
					IF Has(line, "ActorV.ProcessPar;") THEN INC(viaPar, c) END
				END
			END
		END;
		UnitAssert.True(spin * 10 >= inM * 5, "половина выборок — в Spin (обработчик)");
		UnitAssert.True(viaPar * 10 >= spin * 8, "стек Spin идёт через ActorV.ProcessPar (рабочая нить)");
		DevProfiler.Reset;
		Teardown
	END TestProcSampleThreads;

END Actor_devVProf.

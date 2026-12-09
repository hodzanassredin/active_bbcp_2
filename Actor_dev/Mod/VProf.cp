MODULE Actor_devVProf;
(** Профиль акторов ActorV (ProfileOn, ProfileOf, ProfileTotal; ADR 0086) и выборочный профилировщик на нитях
	исполнителя (DevProfiler__Lin).

	Проверяется:
	- последовательный Run: писем M + служебное Started; длина ящика при разборе M, M-1, ..., 1 — сумма M(M+1)/2,
	  наибольшая M; задержка письма не меньше паузы между Tell и Run; время в Receive не меньше работы обработчика;
	- выключенный профиль не считает ничего; включённый не выделяет в куче (Kernel.AllocCount до и после);
	- N рабочих нитей: каждое письмо учтено ровно раз (сумма по нитям), время в Receive растёт;
	- выборочный профилировщик видит выборки на нескольких нитях ОС исполнителя, и их стек идёт через ActorV.ProcessPar.
	- профиль по типу письма (ProfileOfMsg, ProfileOfType) и по ключу виртуального актора (ActorVGrain.ProfileOfKey,
	  ProfileTopKeys; ADR 0198): каждое письмо учтено у своего типа и своего ключа, без выделений.
	Порчи PROF_MUT (tools/prof-mut.sh): 2 — все выборки одной нити (DevProfiler__Lin.mutations), 20 — задержка письма не учитывается,
	21 — длина ящика всегда 1, 22 — время в Receive не учитывается (ActorV.mutations), 52 — профиль типа письма по номеру
	вида (ActorV.mutations2), 127 — профиль всех ключей в одной записи (ActorVGrain.mutProfKeyCell0) — каждая обязана
	краснить свой тест. *)

	IMPORT S := SYSTEM, Libc := LinLibc, Thr := LinThreads, Kernel, Strings, ActorV, VG := ActorVGrain, DevProfiler, DevProfiler__Lin, UnitAssert;

	CONST
		spinN = 20000;	(* шагов арифметики в Receive: около 20 мкс *)

	TYPE
		Work = RECORD (ActorV.Msg) n: INTEGER END;

		Worker = RECORD (ActorV.State) got: INTEGER END;
		Ping = RECORD (ActorV.Msg) x: INTEGER END;
		Never = RECORD (ActorV.Msg) y: INTEGER END;
		Grain = RECORD (VG.State) got: INTEGER END;

	VAR
		workers: ActorV.Kind; sWorker: Worker;
		grains: VG.Kind; sGrain: Grain; noTemp: VG.NoTemp;
		sink: LONGINT;

	PROCEDURE EnvNum (): INTEGER;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := "PROF_MUT";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(s)));
		IF p = NIL THEN RETURN -1 END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN -1 END;
		RETURN n
	END EnvNum;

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
		| m: Ping DO INC(s.got)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Grain) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Work DO INC(s.got); Spin(m.n)
		ELSE
		END
	END Handle;

	PROCEDURE Setup;
		VAR res: INTEGER;
	BEGIN
		IF EnvNum() < 32 THEN DevProfiler__Lin.mutations := EnvMut(); ActorV.mutations := EnvMut() END;
		IF EnvNum() = 52 THEN ActorV.mutations2 := {ActorV.mut2ProfTypeAsKind} END;
		IF EnvNum() = 127 THEN VG.mutations := {VG.mutProfKeyCell0} END;
		IF workers = NIL THEN ActorV.RegisterKind(sWorker, workers, res); ASSERT(res = ActorV.ok, 100) END
	END Setup;

	PROCEDURE Teardown;
	BEGIN
		IF ActorV.Workers() > 0 THEN ActorV.StopWorkers END;
		ActorV.mutations := {}; ActorV.mutations2 := {}; VG.mutations := {};
		IF VG.ProfilingKeys() THEN IF VG.ProfileKeys(FALSE) THEN END END;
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

	(* --- по типу письма (ADR 0198) --- *)

	PROCEDURE TestProcByMsgType*;
		CONST works = 30; pings = 70;
		VAR refs: ARRAY 1 OF ActorV.Ref; p, pp, ps, pt: ActorV.ProfileRec; w: Work; g: Ping; nv: Never; st: ActorV.Started;
			k, i, res: INTEGER; ok: BOOLEAN; name: ARRAY 128 OF CHAR; a0, a1: LONGINT; seen: BOOLEAN;
	BEGIN
		Setup;
		SpawnMany(1, refs);
		UnitAssert.True(ActorV.ProfileOn(TRUE), "профиль включён");
		ActorV.ProfileReset;
		ActorV.RegisterMsg(nv, res);
		w.n := spinN; g.x := 1;
		ok := ActorV.Tell(refs[0], w); ok := ActorV.Tell(refs[0], g);	(* разогрев: словарь типов, блоки *)
		k := ActorV.Run(-1);	(* Started и разогрев *)
		ActorV.ProfileReset;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO works DO ok := ActorV.Tell(refs[0], w) END;
		FOR i := 1 TO pings DO ok := ActorV.Tell(refs[0], g) END;
		k := ActorV.Run(-1);
		a1 := Kernel.AllocCount();
		ActorV.ProfileOfMsg(w, p); ActorV.ProfileOfMsg(g, pp); ActorV.ProfileOfMsg(st, ps); ActorV.ProfileOfMsg(nv, pt);
		UnitAssert.EqualInt(works, SHORT(p.msgs), "писем Work — свои");
		UnitAssert.EqualInt(works, SHORT(p.mailN), "Work из ящика");
		UnitAssert.EqualInt(pings, SHORT(pp.msgs), "писем Ping — свои");
		UnitAssert.EqualInt(0, SHORT(ps.msgs), "Started после сброса не было");
		UnitAssert.EqualInt(0, SHORT(ps.mailN), "служебное — без длины ящика");
		UnitAssert.EqualInt(0, SHORT(pt.msgs), "тип без писем — ноль");
		UnitAssert.True(p.handlerNs >= works * 2000, "время Receive у Work");
		UnitAssert.True(pp.handlerNs < p.handlerNs, "Ping дешевле Work");
		UnitAssert.EqualInt(works + pings, SHORT(p.mailMax), "длина ящика у первого Work — все письма");
		UnitAssert.EqualInt(pings, SHORT(pp.mailMax), "у первого Ping — только Ping");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "профиль по типу без выделений");
		seen := FALSE;
		FOR i := 1 TO ActorV.ProfileTypes() - 1 DO
			ActorV.TypeName(i, name); ActorV.ProfileOfType(i, pt);
			IF name = "Actor_devVProf.Ping" THEN seen := TRUE; UnitAssert.EqualInt(pings, SHORT(pt.msgs), "по номеру — то же") END
		END;
		UnitAssert.True(seen, "тип Ping в словаре");
		StopMany(1, refs); k := ActorV.Run(-1);
		Teardown
	END TestProcByMsgType;

	(* --- по ключу виртуального актора (ADR 0198) --- *)

	PROCEDURE GrainTells (key: LONGINT; count: INTEGER);
		VAR id: VG.Id; w: Work; i: INTEGER; ok: BOOLEAN;
	BEGIN
		VG.IdOf(grains, key, id); w.n := spinN;
		FOR i := 1 TO count DO ok := VG.Tell(id, w); UnitAssert.True(ok, "письмо зерну") END
	END GrainTells;

	PROCEDURE SetupGrains;
		VAR res: INTEGER;
	BEGIN
		IF grains = NIL THEN VG.RegisterKind("Actor_devVProf.Grain", sGrain, noTemp, NIL, grains, res); ASSERT(res = VG.ok, 101) END
	END SetupGrains;

	PROCEDURE TestProcByKey*;
		VAR p: VG.KeyProfile; top: ARRAY 2 OF VG.KeyProfile; n, k: INTEGER; id: VG.Id; ok: BOOLEAN; a0, a1, a2, a3: LONGINT;
	BEGIN
		Setup; SetupGrains;
		UnitAssert.True(VG.ProfileKeys(TRUE), "профиль по ключу включён");
		VG.ProfileKeysReset;
		GrainTells(101, 9); GrainTells(202, 2); GrainTells(303, 1);
		k := ActorV.Run(-1);	(* подъём выделяет сам: письма считаются после *)
		a0 := Kernel.AllocCount();
		GrainTells(101, 1); GrainTells(202, 1); GrainTells(303, 1);
		k := ActorV.Run(-1);
		a1 := Kernel.AllocCount();
		UnitAssert.True(VG.ProfileKeys(FALSE), "выключен на замер");
		a2 := Kernel.AllocCount();
		GrainTells(101, 1); GrainTells(202, 1); GrainTells(303, 1);
		k := ActorV.Run(-1);
		a3 := Kernel.AllocCount();
		UnitAssert.True(VG.ProfileKeys(TRUE), "снова включён");
		GrainTells(101, 1); GrainTells(202, 1); GrainTells(303, 1);	(* шаг выключенного профиля возвращается *)
		k := ActorV.Run(-1);
		UnitAssert.True(VG.ProfileOfKey(grains, 101, p), "ключ 101 поднят");
		UnitAssert.EqualInt(12, SHORT(p.msgs), "ключ 101: Started и 11 писем при включённом профиле");
		UnitAssert.True(p.handlerNs >= 10 * 2000, "время Handle ключа 101");
		UnitAssert.True(p.handlerMaxNs <= p.handlerNs, "наибольшее не больше суммы");
		UnitAssert.True(VG.ProfileOfKey(grains, 202, p), "ключ 202 поднят");
		UnitAssert.EqualInt(5, SHORT(p.msgs), "ключ 202: Started и 4 письма");
		UnitAssert.True(VG.ProfileOfKey(grains, 303, p), "ключ 303 поднят");
		UnitAssert.EqualInt(4, SHORT(p.msgs), "ключ 303: Started и 3 письма");
		UnitAssert.True(~VG.ProfileOfKey(grains, 404, p), "ключ 404 не поднимался");
		n := VG.ProfileTopKeys(grains, top);
		UnitAssert.EqualInt(2, n, "занятых ключей — по месту");
		UnitAssert.True((top[0].key = 101) & (top[1].key = 202), "самые занятые — 101, затем 202");
		UnitAssert.EqualInt(0, SHORT((a1 - a0) - (a3 - a2)), "профиль по ключу не добавляет выделений на письмо");
		(* выгрузка: ключ больше не поднят *)
		VG.IdOf(grains, 101, id); ok := VG.Passivate(id); k := ActorV.Run(-1);
		UnitAssert.True(~VG.ProfileOfKey(grains, 101, p), "выгруженный ключ без профиля");
		(* выключенный профиль не считает *)
		UnitAssert.True(VG.ProfileKeys(FALSE), "выключен");
		GrainTells(202, 5); k := ActorV.Run(-1);
		UnitAssert.True(VG.ProfileOfKey(grains, 202, p), "ключ 202 поднят");
		UnitAssert.EqualInt(5, SHORT(p.msgs), "выключенный профиль не считает");
		VG.IdOf(grains, 202, id); ok := VG.Passivate(id); VG.IdOf(grains, 303, id); ok := VG.Passivate(id);
		k := ActorV.Run(-1);
		Teardown
	END TestProcByKey;

	PROCEDURE TestProcByKeyWorkers*;
		(* 4 нити, 64 ключа по 50 писем: каждое письмо учтено у своего ключа ровно раз *)
		CONST keys = 64; each = 50;
		VAR p: VG.KeyProfile; i: INTEGER; total: LONGINT; id: VG.Id; ok: BOOLEAN;
	BEGIN
		Setup; SetupGrains;
		UnitAssert.True(VG.ProfileKeys(TRUE), "профиль по ключу включён");
		VG.ProfileKeysReset;
		UnitAssert.True(ActorV.StartWorkers(4), "нити запущены");
		FOR i := 0 TO keys - 1 DO GrainTells(1000 + i, each) END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина");
		total := 0;
		FOR i := 0 TO keys - 1 DO
			IF VG.ProfileOfKey(grains, 1000 + i, p) THEN INC(total, p.msgs);
				UnitAssert.EqualInt(each + 1, SHORT(p.msgs), "ключ: Started и свои письма")
			ELSE UnitAssert.True(FALSE, "ключ поднят")
			END
		END;
		UnitAssert.EqualInt(keys * (each + 1), SHORT(total), "сумма по ключам");
		FOR i := 0 TO keys - 1 DO VG.IdOf(grains, 1000 + i, id); ok := VG.Passivate(id) END;
		UnitAssert.True(ActorV.Quiesce(60000), "тишина после выгрузки");
		ActorV.StopWorkers;
		Teardown
	END TestProcByKeyWorkers;

END Actor_devVProf.

MODULE Actor_devBench;
(** Замеры подсистемы Actor. Строка BENCH <имя> ops=… totalNs=… nsPerOp=…
	allocsPer1000=… switchesPer1000=…; тесты TestSlow… проверяют итог, а
	не время. Тело замера идёт в задаче: Unpark из задачи будит
	исполнителя без задержки планировщика. *)

	IMPORT Kernel, Services, Tasks, Console, Strings, Stores, Files, CasStore, ActorCore, ActorRun,
		ActorJournal, ActorCodec, ActorPersist, ActorFileJournal, KvStore, KvDb, KvLin, ActorKvJournal,
		UnitAssert, System_devClock;

	CONST
		actors = 10000;
		exchanges = 100000;
		events = 100000;
		kvEvents = 2048;	(* с Sync на каждое событие *)
		watchAll = 120000; watchPart = 20000;	(* наблюдаемых всего и в замеряемой пачке *)

	TYPE
		Msg = ActorCore.Msg;
		Ball = POINTER TO RECORD (Msg) END;
		Counter = POINTER TO RECORD (ActorCore.Actor) END;
		Pinger = POINTER TO RECORD (ActorCore.Actor) kick: ActorCore.Ref END;
		WatchBatch = POINTER TO RECORD (Msg) from, n: INTEGER END;
		Herder = POINTER TO RECORD (ActorCore.Actor) END;
		Driver = POINTER TO RECORD (Tasks.Task) body: PROCEDURE END;

		Added = POINTER TO RECORD (ActorPersist.Event) n: INTEGER END;
		Burst = POINTER TO RECORD (Msg) n: INTEGER END;
		Saver = POINTER TO RECORD (ActorPersist.Actor) sum: LONGINT END;
		KvWriter = POINTER TO RECORD (Tasks.Task) name: ARRAY 8 OF CHAR; n: INTEGER END;

	VAR
		got, starts, hops, limit: INTEGER;
		ball: Ball;
		kickTo: ActorCore.Ref;
		allocs0, switches0: LONGINT;
		driverDone: BOOLEAN;
		pool: INTEGER;
		jr: ActorJournal.Journal;
		saved, recovered: BOOLEAN;
		total: LONGINT;
		kvDone: INTEGER;
		smallNs, largeNs: LONGINT;
		herd: POINTER TO ARRAY OF ActorCore.Ref;
		herdNs: LONGINT; herded: INTEGER;

	PROCEDURE W (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr(s)
	END W;

	PROCEDURE N (x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); W(s)
	END N;

	PROCEDURE Now (): LONGINT;
	BEGIN
		allocs0 := Kernel.AllocCount(); switches0 := Tasks.Switches();
		RETURN System_devClock.now()
	END Now;

	PROCEDURE Report (IN name: ARRAY OF CHAR; ops: INTEGER; t0: LONGINT);
		VAR ns: LONGINT;
	BEGIN
		ns := System_devClock.now() - t0;
		W("BENCH "); W(name); W(" ops="); N(ops); W(" totalNs="); N(ns);
		W(" nsPerOp="); N(ns DIV ops);
		W(" allocsPer1000="); N((Kernel.AllocCount() - allocs0) * 1000 DIV ops);
		W(" switchesPer1000="); N((Tasks.Switches() - switches0) * 1000 DIV ops); Console.WriteLn
	END Report;

	PROCEDURE (d: Driver) Run;
	BEGIN
		d.body; driverDone := TRUE
	END Run;

	PROCEDURE Drive (body: PROCEDURE; ms: LONGINT): BOOLEAN;
		VAR d: Driver; t: LONGINT;
	BEGIN
		driverDone := FALSE; NEW(d); d.body := body; Tasks.Start(d);
		t := Kernel.Time();
		WHILE ~driverDone & (Kernel.Time() - t <= ms) DO Services.actionHook.Step END;
		RETURN driverDone
	END Drive;

	PROCEDURE (a: Counter) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		IF m IS Ball THEN INC(got) ELSIF m IS ActorCore.Started THEN INC(starts) END
	END Receive;

	PROCEDURE NewCounter (): ActorCore.Actor;
		VAR a: Counter;
	BEGIN
		NEW(a); RETURN a
	END NewCounter;

	PROCEDURE (a: Pinger) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		IF m IS ActorCore.Started THEN
			IF a.kick # NIL THEN c.Tell(a.kick, ball) END
		ELSIF m IS Ball THEN
			INC(hops);
			IF hops < limit THEN c.Respond(m) END
		END
	END Receive;

	PROCEDURE NewPinger (): ActorCore.Actor;
		VAR a: Pinger;
	BEGIN
		NEW(a); a.kick := kickTo; RETURN a
	END NewPinger;

	(* --- персистентность ----------------------------------------------------- *)

	PROCEDURE (e: Added) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		e.Externalize^(wr); wr.WriteVersion(0); wr.WriteInt(e.n)
	END Externalize;

	PROCEDURE (e: Added) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		e.Internalize^(rd); IF rd.cancelled THEN RETURN END;
		rd.ReadVersion(0, 0, v); IF ~rd.cancelled THEN rd.ReadInt(e.n) END
	END Internalize;

	PROCEDURE (a: Saver) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		a.Externalize^(wr); wr.WriteVersion(0); wr.WriteLong(a.sum)
	END Externalize;

	PROCEDURE (a: Saver) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		a.Internalize^(rd); IF rd.cancelled THEN RETURN END;
		rd.ReadVersion(0, 0, v); IF ~rd.cancelled THEN rd.ReadLong(a.sum) END
	END Internalize;

	PROCEDURE (a: Saver) Restore (s: Stores.Store);
	BEGIN
		a.sum := s(Saver).sum
	END Restore;

	PROCEDURE (a: Saver) Apply (e: ActorPersist.Event);
	BEGIN
		INC(a.sum, e(Added).n)
	END Apply;

	PROCEDURE (a: Saver) Handle (c: ActorCore.Context; m: Msg);
		VAR i: INTEGER; e: Added;
	BEGIN
		WITH m: ActorPersist.ReplayComplete DO total := a.sum; recovered := TRUE
		| m: Burst DO
			FOR i := 1 TO m.n DO NEW(e); e.n := 1; a.Persist(c, e, i) END;
			IF m.n = 0 THEN a.SaveSnapshot(c) END;
			total := a.sum; saved := TRUE
		ELSE
		END
	END Handle;

	PROCEDURE NewSaver (): ActorCore.Actor;
		VAR a: Saver;
	BEGIN
		NEW(a); a.journal := jr; RETURN a
	END NewSaver;

	PROCEDURE SendBurst (n: INTEGER);
	(* Пост: актор "saver" получил команду записать n событий (0 — снимок) и выполнил её. *)
		VAR b: Burst;
	BEGIN
		NEW(b); b.n := n; saved := FALSE;
		ActorCore.Tell(ActorCore.dir.Lookup(ActorCore.node, "saver"), b);
		WHILE ~saved DO Tasks.Yield END
	END SendBurst;

	PROCEDURE StartSaver;
	BEGIN
		recovered := FALSE;
		IF ActorCore.Spawn(NIL, ActorCore.NewProps(NewSaver), "saver") = NIL THEN END;
		WHILE ~recovered DO Tasks.Yield END
	END StartSaver;

	PROCEDURE StopSaver;
	BEGIN
		ActorCore.StopActor(ActorCore.dir.Lookup(ActorCore.node, "saver"));
		WHILE ActorCore.dir.Lookup(ActorCore.node, "saver") # NIL DO Tasks.Yield END
	END StopSaver;

	PROCEDURE PersistRun (IN kind: ARRAY OF CHAR; events: INTEGER);
	(* Пост: events событий записаны в jr, восстановлены без снимка и со снимком; строки BENCH. *)
		VAR t0: LONGINT;
	BEGIN
		StartSaver;
		t0 := Now(); SendBurst(events); Report("persist-" + kind, events, t0);
		StopSaver;
		t0 := Now(); StartSaver; Report("recover-" + kind + "-nosnap", events, t0);
		SendBurst(0); StopSaver;
		t0 := Now(); StartSaver; Report("recover-" + kind + "-snap", events, t0);
		StopSaver
	END PersistRun;

	PROCEDURE PersistMem;
	BEGIN
		jr := ActorJournal.NewMem(); PersistRun("mem", events)
	END PersistMem;

	PROCEDURE PersistFile;
		VAR loc: Files.Locator; res: INTEGER;
	BEGIN
		loc := Files.dir.This("/tmp/actor_dev_bench"); Files.dir.Delete(loc, "bench.jrn");
		jr := ActorFileJournal.Open(loc, "bench.jrn", CasStore.NewMem(), res);
		PersistRun("file", events);
		jr.Close
	END PersistFile;

	PROCEDURE PersistKv;
	(* Файл базы — в текущем каталоге процесса, а не в /tmp: там Sync
	   ничего не стоит, если /tmp в памяти. *)
		VAR st: KvStore.Store; db: KvDb.Db; res: INTEGER;
	BEGIN
		KvLin.Delete("actor_dev_bench.kv");
		KvLin.Open("actor_dev_bench.kv", st, res); KvDb.Open(st, db, res);
		jr := ActorKvJournal.New(db);
		PersistRun("kv", kvEvents);
		jr.Close; KvLin.Delete("actor_dev_bench.kv")
	END PersistKv;

	PROCEDURE (w: KvWriter) Run;
		VAR i, res: INTEGER; m: ActorJournal.Meta; e: Added; d: ActorJournal.Bytes; len: INTEGER;
	BEGIN
		NEW(e); e.n := 1; ActorCodec.dir.Encode(e, d, len);
		FOR i := 1 TO w.n DO
			m.seq := i; m.author := "bench";
			jr.Append(w.name, i - 1, m, d, len, res); ASSERT(res = ActorJournal.ok, 100)
		END;
		INC(kvDone)
	END Run;

	PROCEDURE KvWriters (k: INTEGER);
	(* Пост: k задач дописали всего kvEvents событий в свои потоки; строка BENCH. *)
		VAR st: KvStore.Store; db: KvDb.Db; res, i: INTEGER; w: KvWriter; t0: LONGINT; s: ARRAY 8 OF CHAR;
	BEGIN
		KvLin.Delete("actor_dev_bench.kv");
		KvLin.Open("actor_dev_bench.kv", st, res); KvDb.Open(st, db, res);
		jr := ActorKvJournal.New(db); kvDone := 0;
		t0 := Now();
		FOR i := 0 TO k - 1 DO
			NEW(w); w.name := "w"; Strings.IntToString(i, s); w.name := w.name + s; w.n := kvEvents DIV k;
			Tasks.Start(w)
		END;
		WHILE kvDone < k DO Tasks.Yield END;
		Strings.IntToString(k, s); Report("persist-kv-" + s + "writers", kvEvents, t0);
		jr.Close; KvLin.Delete("actor_dev_bench.kv")
	END KvWriters;

	PROCEDURE KvGroup;
	BEGIN
		KvWriters(1); KvWriters(8); KvWriters(64)
	END KvGroup;

	PROCEDURE TestSlowKvGroupCommit*;
	BEGIN
		UnitAssert.True(Drive(KvGroup, 300000), "kv writers finished")
	END TestSlowKvGroupCommit;

	PROCEDURE TestSlowPersist*;
	BEGIN
		ActorRun.Start(1);
		UnitAssert.True(Drive(PersistFile, 300000), "file journal finished");
		UnitAssert.EqualInt(events, total, "file: state recovered");
		UnitAssert.True(Drive(PersistMem, 120000), "memory journal finished");
		UnitAssert.EqualInt(events, total, "memory: state recovered");
		UnitAssert.True(Drive(PersistKv, 300000), "kv journal finished");
		UnitAssert.EqualInt(kvEvents, total, "kv: state recovered");
		ActorRun.Stop
	END TestSlowPersist;

	PROCEDURE TenThousand;
	(* Пост: actors акторов созданы и получили по письму; строки BENCH. *)
		VAR refs: POINTER TO ARRAY OF ActorCore.Ref; p: ActorCore.Props; i: INTEGER; t0: LONGINT;
	BEGIN
		NEW(refs, actors); p := ActorCore.NewProps(NewCounter);
		t0 := Now();
		FOR i := 0 TO actors - 1 DO refs[i] := ActorCore.Spawn(NIL, p, "") END;
		WHILE starts < actors DO Tasks.Yield END;
		Report("actor-spawn", actors, t0);
		t0 := Now();
		FOR i := 0 TO actors - 1 DO ActorCore.Tell(refs[i], ball) END;
		WHILE got < actors DO Tasks.Yield END;
		Report("actor-tell", actors, t0);
		FOR i := 0 TO actors - 1 DO ActorCore.StopActor(refs[i]) END
	END TenThousand;

	PROCEDURE SpawnMany (k: INTEGER): LONGINT;
	(* Пост: k акторов создано сверх живущих и каждый обработал Started;
	   результат — наносекунд на актор. *)
		VAR p: ActorCore.Props; i, base: INTEGER; t0: LONGINT;
	BEGIN
		p := ActorCore.NewProps(NewCounter); base := starts;
		t0 := System_devClock.now();
		FOR i := 1 TO k DO
			IF ActorCore.Spawn(NIL, p, "") = NIL THEN END;
			IF i MOD 256 = 0 THEN Tasks.Yield END
		END;
		WHILE starts < base + k DO Tasks.Yield END;
		RETURN (System_devClock.now() - t0) DIV k
	END SpawnMany;

	PROCEDURE DirScale;
	(* Цена создания актора при 20 тыс. и при 400 тыс. живых: каталог имён
	   растёт, поэтому поиск имени в Spawn не зависит от числа акторов. *)
	BEGIN
		Kernel.blockCollect := TRUE;	(* сборка растёт с кучей и к каталогу не относится *)
		smallNs := SpawnMany(20000);
		IF SpawnMany(360000) = 0 THEN END;
		largeNs := SpawnMany(20000);
		Kernel.blockCollect := FALSE
	END DirScale;

	PROCEDURE TestSlowDirectoryScales*;
	(* С каталогом в 4096 корзин без роста актор при 400 тыс. живых создавался
	   в несколько раз дольше, чем при 20 тыс.: Spawn проходил цепочку из ста имён. *)
	BEGIN
		starts := 0;
		ActorRun.Start(4);
		UnitAssert.True(Drive(DirScale, 300000), "bench finished");
		W("BENCH actor-spawn-at-20000 nsPerOp="); N(smallNs); Console.WriteLn;
		W("BENCH actor-spawn-at-400000 nsPerOp="); N(largeNs); Console.WriteLn;
		UnitAssert.True(largeNs < 3 * smallNs, "spawn cost does not grow with the number of live actors");
		ActorRun.Shutdown
	END TestSlowDirectoryScales;

	PROCEDURE (h: Herder) Receive (c: ActorCore.Context; m: Msg);
		VAR i: INTEGER; t0: LONGINT;
	BEGIN
		WITH m: WatchBatch DO
			t0 := System_devClock.now();
			FOR i := m.from TO m.from + m.n - 1 DO c.Watch(herd[i]) END;
			herdNs := System_devClock.now() - t0; INC(herded, m.n)
		ELSE
		END
	END Receive;

	PROCEDURE NewHerder (): ActorCore.Actor;
		VAR h: Herder;
	BEGIN
		NEW(h); RETURN h
	END NewHerder;

	PROCEDURE WatchScale;
	(* Время 20 тыс. Watch у актора, который ещё ни за кем не следит и который
	   следит за 100 тыс. адресов: набор наблюдения раскладывает адреса по
	   корзинам, поэтому Watch не проходит всех, за кем актор уже следит.
	   Пачка в 20 тыс. выбрана под часы i386: там System_devClock считает
	   миллисекундами, и 2 тыс. Watch в одно деление не попадают. *)
		CONST all = watchAll; part = watchPart;
		VAR p: ActorCore.Props; h: ActorCore.Ref; i: INTEGER; b: WatchBatch;
	BEGIN
		Kernel.blockCollect := TRUE;
		NEW(herd, all); p := ActorCore.NewProps(NewCounter); starts := 0;
		FOR i := 0 TO all - 1 DO
			herd[i] := ActorCore.Spawn(NIL, p, "");
			IF i MOD 256 = 0 THEN Tasks.Yield END
		END;
		WHILE starts < all DO Tasks.Yield END;
		h := ActorCore.Spawn(NIL, ActorCore.NewProps(NewHerder), ""); herded := 0;
		NEW(b); b.from := 0; b.n := part; ActorCore.Tell(h, b);
		WHILE herded < part DO Tasks.Yield END;
		smallNs := herdNs;
		NEW(b); b.from := part; b.n := all - 2 * part; ActorCore.Tell(h, b);
		WHILE herded < all - part DO Tasks.Yield END;
		NEW(b); b.from := all - part; b.n := part; ActorCore.Tell(h, b);
		WHILE herded < all DO Tasks.Yield END;
		largeNs := herdNs;
		Kernel.blockCollect := FALSE; herd := NIL
	END WatchScale;

	PROCEDURE TestSlowWatchScales*;
	(* Со списком наблюдаемых без корзин пачка Watch при 100 тыс. наблюдаемых
	   стоит в десятки раз больше первой: каждый Watch проходит весь список.
	   Две миллисекунды сверху — деление часов i386. *)
	BEGIN
		ActorRun.Start(4);
		UnitAssert.True(Drive(WatchScale, 300000), "bench finished");
		W("BENCH actor-watch-first-"); N(watchPart); W(" totalNs="); N(smallNs); Console.WriteLn;
		W("BENCH actor-watch-after-"); N(watchAll - watchPart); W(" totalNs="); N(largeNs); Console.WriteLn;
		UnitAssert.True(largeNs <= 3 * smallNs + 2000000, "watch cost does not grow with the number of watched actors");
		ActorRun.Shutdown
	END TestSlowWatchScales;

	PROCEDURE WatchReport*;
	(** Замер без проверки: строки BENCH actor-watch-… в консоль. *)
	BEGIN
		ActorRun.Start(4);
		IF Drive(WatchScale, 300000) THEN
			W("BENCH actor-watch-first-"); N(watchPart); W(" totalNs="); N(smallNs); Console.WriteLn;
			W("BENCH actor-watch-after-"); N(watchAll - watchPart); W(" totalNs="); N(largeNs); Console.WriteLn
		END;
		ActorRun.Shutdown
	END WatchReport;

	PROCEDURE PingPong;
	(* Пост: два актора обменялись 2 * exchanges письмами; строка BENCH. *)
		VAR a, b: ActorCore.Ref; t0: LONGINT; name: ARRAY 32 OF CHAR; s: ARRAY 8 OF CHAR;
	BEGIN
		hops := 0; limit := 2 * exchanges;
		kickTo := NIL; a := ActorCore.Spawn(NIL, ActorCore.NewProps(NewPinger), "");
		t0 := Now();
		kickTo := a; b := ActorCore.Spawn(NIL, ActorCore.NewProps(NewPinger), "");
		WHILE hops < limit DO Tasks.Yield END;
		Strings.IntToString(pool, s); name := "actor-pingpong-" + s + "exec";
		Report(name, limit, t0);
		ActorCore.StopActor(a); ActorCore.StopActor(b)
	END PingPong;

	PROCEDURE TestSlowTenThousandActors*;
	BEGIN
		NEW(ball); got := 0; starts := 0;
		ActorRun.Start(4);
		UnitAssert.True(Drive(TenThousand, 60000), "bench finished");
		UnitAssert.EqualInt(actors, got, "every actor got its message");
		ActorRun.Stop
	END TestSlowTenThousandActors;

	PROCEDURE TestSlowPingPong*;
	BEGIN
		NEW(ball);
		pool := 1; ActorRun.Start(pool);
		UnitAssert.True(Drive(PingPong, 60000), "1 executor finished");
		ActorRun.Stop;
		pool := 4; ActorRun.Start(pool);
		UnitAssert.True(Drive(PingPong, 60000), "4 executors finished");
		UnitAssert.EqualInt(2 * exchanges, hops, "all exchanges done");
		ActorRun.Stop
	END TestSlowPingPong;

END Actor_devBench.

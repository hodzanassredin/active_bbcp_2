MODULE Actor_devDenseStress;
(** Стресс-тест плотных акторов (ActorDense): сколько их создаётся, сколько
	памяти занимает актор и зависит ли пауза сборки мусора от их числа.

	Одна ступень — один процесс: tools/stress-dense.sh запускает
	Actor_devDenseStress.Run с параметрами командной строки и собирает
	строки STRESS в том же виде, что tools/stress-actors.sh. Состояние
	актора — муравей: три INTEGER. Модуль SYSTEM не импортирует.

	Параметры:
		--N=<число>	сколько акторов создать;
		--ROUNDS=<число>	повторов каждой нагрузки (3);
		--GCROUNDS=<число>	сборок мусора в замере паузы (10);
		--RALLYMS=<мс>	длительность случайных пар (1000);
		--BALLS=<число>	писем в обороте у случайных пар (1000);
		--TICK=0	не мерить «письмо каждому» одной очередью (40 байт на актор);
		--GROW=0	не мерить удвоение участка (ему нужно ещё два объёма ячеек);
		--SAVE=0	не мерить снимок (буфер снимка — объект кучи);
		--HEAPQ=0	не мерить контроль «очередь в куче».

	Фазы и их строки (времена — CLOCK_MONOTONIC):
		gc0	пауза Kernel.FastCollect и Kernel.Collect до создания акторов;
		create	N вызовов Spawn вместе с удвоениями участка;
		mem	резидентная память процесса до и после создания, байт на актор;
		gc	та же пауза при N живых акторах;
		tick	письмо каждому актору (Post) и полный разбор (Run);
		tickb	то же пачками по 65 536 писем: очередь остаётся в кэше;
		gcq	пауза сборки, пока в очереди лежит N писем;
		rally	BALLS писем в обороте: получатель шлёт письмо случайному актору;
		grow	удвоение участка ячеек (Reserve): новый участок, копия, возврат;
		save, load	снимок вида в массив байт и обратно;
		heapq	контроль: массив из N записей по 40 байт в куче — время NEW и
			пауза сборки при нём;
		done	ступень прошла целиком, ok=1 — суммы состояний сошлись. *)

	IMPORT Kernel, Console, Strings, Dialog, ActorDense, Stress := Actor_devVStressUtil;

	CONST
		tick = 1; ball = 2;
		batch = 65536;

	TYPE
		Ant = RECORD (ActorDense.State) x, y, food: INTEGER END;

		Sum = RECORD (ActorDense.Visitor) n, food, hops: LONGINT END;

		Slot = RECORD a: ARRAY 10 OF INTEGER END;	(* 40 байт, как запись очереди ActorDense *)

	VAR
		ants: ActorDense.Kind;
		sample: Ant;
		n, rounds, gcRounds, rallyMs, balls: INTEGER;
		rallying: BOOLEAN;
		parked: INTEGER;
		ticks: LONGINT;	(* писем tick послано каждому актору *)
		hops: LONGINT;	(* писем ball обработано *)
		good: BOOLEAN;
		heapq: POINTER TO ARRAY OF Slot;

	PROCEDURE (VAR s: Ant) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
		VAR to: ActorDense.Ref;
	BEGIN
		IF m.what = tick THEN INC(s.food)
		ELSE
			INC(s.x); INC(hops);
			IF rallying & ActorDense.RefAt(ants, Stress.Rand(n), to) & ActorDense.Post(to, m) THEN
			ELSE INC(parked)
			END
		END
	END Receive;

	PROCEDURE (VAR v: Sum) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		INC(v.n);
		WITH s: Ant DO INC(v.food, s.food); INC(v.hops, s.x) ELSE END
	END Do;

	(* --- вывод -------------------------------------------------------------- *)

	PROCEDURE W (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr(s)
	END W;

	PROCEDURE P (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); W(" "); W(key); W("="); W(s)
	END P;

	PROCEDURE Head (IN phase: ARRAY OF CHAR);
	BEGIN
		W("STRESS mode=dense"); P("n", n); W(" phase="); W(phase)
	END Head;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN RETURN def END;
		Strings.StringToInt(s, x, res);
		IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE PerSec (count, ns: LONGINT): LONGINT;
	BEGIN
		IF ns <= 0 THEN RETURN 0 END;
		RETURN count * 1000000000 DIV ns
	END PerSec;

	(* --- фазы --------------------------------------------------------------- *)

	PROCEDURE Collect (IN phase: ARRAY OF CHAR);
		VAR r: INTEGER; t, fast, full: LONGINT;
	BEGIN
		Kernel.Collect;
		FOR r := 1 TO gcRounds DO
			t := Stress.Now(); Kernel.FastCollect; fast := Stress.Now() - t;
			t := Stress.Now(); Kernel.Collect; full := Stress.Now() - t;
			Head(phase); P("fastUs", fast DIV 1000); P("fullUs", full DIV 1000); P("fullNs", full); Console.WriteLn
		END
	END Collect;

	PROCEDURE Create;
		VAR r: ActorDense.Ref; t0, ns, rss0, rss1: LONGINT; i: INTEGER;
	BEGIN
		rss0 := Stress.RssKb();
		t0 := Stress.Now(); i := 0;
		WHILE (i < n) & ActorDense.Spawn(ants, r) DO INC(i) END;
		ns := Stress.Now() - t0;
		Head("create"); P("created", ants.live); P("ms", ns DIV 1000000); P("nsPerActor", ns DIV MAX(1, ants.live));
		P("grows", ants.grows); P("cells", ants.cap);
		IF ants.live < n THEN W(" stop=memory"); good := FALSE END;
		Console.WriteLn;
		rss1 := Stress.RssKb();
		Head("mem"); P("rssMb", rss1 DIV 1024); P("rssBeforeMb", rss0 DIV 1024);
		P("bytesPerActor", (rss1 - rss0) * 1024 DIV MAX(1, ants.live));
		P("snapshotBytesPerActor", ActorDense.SnapshotLen(ants) DIV MAX(1, ants.live));
		P("heapUsedMb", Kernel.Used() DIV 1048576); P("heapAllocatedKb", Kernel.Allocated() DIV 1024);
		Console.WriteLn
	END Create;

	PROCEDURE PostRange (from, to: INTEGER);
	(* Письмо tick акторам ячеек from .. to-1. *)
		VAR i: INTEGER; r: ActorDense.Ref; m: ActorDense.Msg;
	BEGIN
		m.what := tick; m.a := 0; m.b := 0; m.c := 0; ActorDense.Clear(m.from);
		FOR i := from TO to - 1 DO
			IF ~ActorDense.RefAt(ants, i, r) OR ~ActorDense.Post(r, m) THEN good := FALSE END
		END
	END PostRange;

	PROCEDURE Tick;
		VAR r, k: INTEGER; t0, postNs, runNs: LONGINT;
	BEGIN
		FOR r := 1 TO rounds DO
			t0 := Stress.Now();
			PostRange(0, n);
			postNs := Stress.Now() - t0;
			IF r = 1 THEN Collect("gcq") END;	(* сборка при N письмах в очереди; в время круга не входит *)
			t0 := Stress.Now();
			k := ActorDense.Run(ants, -1);
			runNs := Stress.Now() - t0;
			INC(ticks);
			IF k # n THEN good := FALSE END;
			Head("tick"); P("postMs", postNs DIV 1000000); P("runMs", runNs DIV 1000000);
			P("roundMs", (postNs + runNs) DIV 1000000); P("nsPerLetter", (postNs + runNs) DIV n);
			P("lettersPerSec", PerSec(n, postNs + runNs)); P("rssMb", Stress.RssKb() DIV 1024); Console.WriteLn
		END;
		ActorDense.Trim(ants)
	END Tick;

	PROCEDURE TickBatched;
		VAR r, i, k, got: INTEGER; t0, ns: LONGINT;
	BEGIN
		FOR r := 1 TO rounds DO
			t0 := Stress.Now(); i := 0; got := 0;
			WHILE i < n DO
				k := MIN(batch, n - i);
				PostRange(i, i + k); INC(i, k);
				INC(got, ActorDense.Run(ants, -1))
			END;
			ns := Stress.Now() - t0;
			INC(ticks);
			IF got # n THEN good := FALSE END;
			Head("tickb"); P("roundMs", ns DIV 1000000); P("nsPerLetter", ns DIV n);
			P("lettersPerSec", PerSec(n, ns)); P("rssMb", Stress.RssKb() DIV 1024); Console.WriteLn
		END
	END TickBatched;

	PROCEDURE Rally;
		VAR r, i, k: INTEGER; t0, ns, h0: LONGINT; to: ActorDense.Ref; m: ActorDense.Msg;
	BEGIN
		k := MIN(balls, n);
		m.what := ball; m.a := 0; m.b := 0; m.c := 0; ActorDense.Clear(m.from);
		FOR r := 1 TO rounds DO
			parked := 0; h0 := hops; rallying := TRUE;
			t0 := Stress.Now();
			FOR i := 1 TO k DO
				IF ~ActorDense.RefAt(ants, Stress.Rand(n), to) OR ~ActorDense.Post(to, m) THEN good := FALSE END
			END;
			REPEAT i := ActorDense.Run(ants, 4096) UNTIL Stress.Now() - t0 >= LONG(rallyMs) * 1000000;
			ns := Stress.Now() - t0;
			rallying := FALSE;
			i := ActorDense.Run(ants, -1);
			IF parked # k THEN good := FALSE END;
			Head("rally"); P("balls", k); P("ms", ns DIV 1000000); P("letters", hops - h0);
			P("nsPerLetter", ns DIV MAX(1, hops - h0)); P("lettersPerSec", PerSec(hops - h0, ns)); Console.WriteLn
		END
	END Rally;

	PROCEDURE Grow;
		VAR t0, ns, bytes: LONGINT; cap: INTEGER; ok: BOOLEAN;
	BEGIN
		cap := ants.cap; bytes := ActorDense.SnapshotLen(ants);
		t0 := Stress.Now();
		ok := ActorDense.Reserve(ants, cap + 1);
		ns := Stress.Now() - t0;
		Head("grow"); P("cellsBefore", cap); P("cellsAfter", ants.cap); P("ms", ns DIV 1000000);
		P("us", ns DIV 1000); P("movedMb", bytes DIV 1048576); P("mbPerSec", PerSec(bytes, ns) DIV 1048576);
		P("rssMb", Stress.RssKb() DIV 1024);
		IF ~ok THEN W(" stop=memory"); good := FALSE END;
		Console.WriteLn
	END Grow;

	PROCEDURE Check (IN phase: ARRAY OF CHAR);
	(* Сумма состояний равна числу доставленных писем. *)
		VAR s: Sum;
	BEGIN
		s.n := 0; s.food := 0; s.hops := 0;
		ActorDense.ForEach(ants, s);
		IF (s.n # ants.live) OR (s.food # ticks * ants.live) OR (s.hops # hops) THEN
			good := FALSE;
			Head("check"); W(" at="); W(phase); P("actors", s.n); P("food", s.food); P("wantFood", ticks * ants.live);
			P("hops", s.hops); P("wantHops", hops); Console.WriteLn
		END
	END Check;

	PROCEDURE SaveLoad;
		VAR buf: POINTER TO ARRAY OF BYTE; len, res: INTEGER; t0, ns, want: LONGINT;
	BEGIN
		want := ActorDense.SnapshotLen(ants);
		IF want > MAX(INTEGER) THEN Head("save"); W(" stop=tooBig"); P("bytes", want); Console.WriteLn; RETURN END;
		t0 := Stress.Now();
		NEW(buf, SHORT(want));
		ns := Stress.Now() - t0;
		Head("savebuf"); P("allocMs", ns DIV 1000000); P("mb", want DIV 1048576); Console.WriteLn;
		t0 := Stress.Now();
		ActorDense.Save(ants, buf, len, res);
		ns := Stress.Now() - t0;
		IF res # ActorDense.ok THEN good := FALSE END;
		Head("save"); P("res", res); P("ms", ns DIV 1000000); P("mb", len DIV 1048576);
		P("mbPerSec", PerSec(len, ns) DIV 1048576); Console.WriteLn;
		PostRange(0, MIN(n, 1000)); IF ActorDense.Run(ants, -1) # MIN(n, 1000) THEN good := FALSE END;	(* вид ушёл от снимка *)
		t0 := Stress.Now();
		ActorDense.Load(ants, buf, len, res);
		ns := Stress.Now() - t0;
		IF res # ActorDense.ok THEN good := FALSE END;
		Head("load"); P("res", res); P("ms", ns DIV 1000000); P("mb", len DIV 1048576);
		P("mbPerSec", PerSec(len, ns) DIV 1048576); P("rssMb", Stress.RssKb() DIV 1024); Console.WriteLn;
		buf := NIL; Kernel.Collect;
		Check("load")
	END SaveLoad;

	PROCEDURE HeapQueue;
	(* Контроль: очередь того же размера одним объектом кучи. *)
		VAR t0, ns: LONGINT; r: INTEGER;
	BEGIN
		t0 := Stress.Now();
		NEW(heapq, n);
		ns := Stress.Now() - t0;
		heapq[n - 1].a[0] := 1;
		Head("heapq"); P("allocMs", ns DIV 1000000); P("mb", LONG(n) * 40 DIV 1048576);
		P("heapUsedMb", Kernel.Used() DIV 1048576); Console.WriteLn;
		FOR r := 1 TO gcRounds DO
			t0 := Stress.Now(); Kernel.Collect; ns := Stress.Now() - t0;
			Head("heapqgc"); P("fullUs", ns DIV 1000); Console.WriteLn
		END;
		heapq := NIL; Kernel.Collect
	END HeapQueue;

	PROCEDURE Run*;
	(** Одна ступень; параметры — в описании модуля. Код завершения 0. *)
		VAR res: INTEGER;
	BEGIN
		n := GetInt("N", 100000); ASSERT(n > 0, 20);
		rounds := GetInt("ROUNDS", 3); gcRounds := GetInt("GCROUNDS", 10);
		rallyMs := GetInt("RALLYMS", 1000); balls := GetInt("BALLS", 1000);
		good := TRUE; ticks := 0; hops := 0;
		Stress.SetSeed(20261201);
		Collect("gc0");
		ActorDense.Register(sample, ants, res); ASSERT(res = ActorDense.ok, 100);
		Create;
		IF ants.live = n THEN
			Collect("gc");
			IF GetInt("TICK", 1) # 0 THEN Tick; Check("tick") END;
			TickBatched; Check("tickb");
			Rally; Check("rally");
			Collect("gc");
			IF GetInt("GROW", 1) # 0 THEN Grow; Check("grow") END;
			IF GetInt("SAVE", 1) # 0 THEN SaveLoad END;
			IF GetInt("HEAPQ", 1) # 0 THEN HeapQueue END;
			Head("done"); IF good THEN P("ok", 1) ELSE P("ok", 0) END;
			P("delivered", ants.delivered); P("dead", ants.dead); P("failed", ants.failed); P("refused", ants.refused);
			P("grows", ants.grows); P("rssMb", Stress.RssKb() DIV 1024); P("heapUsedMb", Kernel.Used() DIV 1048576);
			Console.WriteLn
		END;
		ActorDense.Close(ants);
		Kernel.Quit(0)
	END Run;

END Actor_devDenseStress.

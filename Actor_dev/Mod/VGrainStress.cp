MODULE Actor_devVGrainStress;
(** Стресс-тест виртуальных акторов ActorVGrain: сколько поднятых
	виртуальных акторов держит процесс, цена подъёма, выгрузки со снимком
	и подъёма из снимка, пауза сборки, письма в секунду. Одна ступень —
	один процесс (tools/stress-vgrain.sh); строки STRESS как у
	tools/stress-v.sh. Модуль SYSTEM не импортирует.

	Параметры: --N=<число> ключей; --ROUNDS, --GCROUNDS, --RALLYMS, --BALLS.

	Фазы:
		gc0, gc	пауза Kernel.FastCollect/Collect до подъёма и при N поднятых;
		act, mem	первое письмо N ключам (подъём: ячейка, таблица, Started и
			письмо), байт на актор;
		tell	письмо каждому поднятому (поиск по ключу и ActorV.Tell) и Run;
		rally	BALLS писем в обороте: получатель пишет случайному ключу;
		pass	выгрузка всех (Tick при idle = 1: снимок в MemStore и Stop);
		react	письмо каждому выгруженному: подъём из снимка;
		allocs	объектов кучи за tell, rally, pass и react;
		done	ok=1 — суммы сошлись. *)

	IMPORT Kernel, Console, Strings, Dialog, ActorV, VG := ActorVGrain, Stress := Actor_devVStressUtil;

	TYPE
		Tick = RECORD (ActorV.Msg) x: INTEGER END;
		Ball = RECORD (ActorV.Msg) hops: INTEGER END;

		Ant = RECORD (VG.State) food, hops, k1, k2: INTEGER END;
		Tmp = RECORD (VG.Temp) seen: INTEGER END;

	VAR
		ants: VG.Kind;
		store: VG.MemStore;
		sample: Ant; tmp: Tmp;
		n, rounds, gcRounds, rallyMs, balls: INTEGER;
		rallying, good: BOOLEAN;
		hops, food, printAllocs: LONGINT;

	PROCEDURE Key (i: INTEGER): LONGINT;
	(* ключи вразброс, как хеши имён *)
	BEGIN
		RETURN (LONG(i) + 1) * 2862933555777941757 + 3037000493
	END Key;

	PROCEDURE (VAR s: Ant) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR b: Ball; id: VG.Id; ok: BOOLEAN;
	BEGIN
		WITH m: Tick DO INC(s.food); INC(food)
		| m: Ball DO
			INC(s.hops); INC(hops);
			IF rallying THEN b.hops := m.hops + 1; VG.IdOf(ants, Key(Stress.Rand(n)), id); ok := VG.Tell(id, b) END
		ELSE
		END
	END Handle;

	PROCEDURE W (IN s: ARRAY OF CHAR);
		VAR a: LONGINT;
	BEGIN
		a := Kernel.AllocCount(); Console.WriteStr(s); INC(printAllocs, Kernel.AllocCount() - a)
	END W;

	PROCEDURE Ln;
		VAR a: LONGINT;
	BEGIN
		a := Kernel.AllocCount(); Console.WriteLn; INC(printAllocs, Kernel.AllocCount() - a)
	END Ln;

	PROCEDURE P (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR; a: LONGINT;
	BEGIN
		a := Kernel.AllocCount(); Strings.IntToString(x, s); INC(printAllocs, Kernel.AllocCount() - a);
		W(" "); W(key); W("="); W(s)
	END P;

	PROCEDURE Head (IN phase: ARRAY OF CHAR);
	BEGIN
		W("STRESS mode=vgrain"); P("n", n); W(" phase="); W(phase)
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

	PROCEDURE Collect (IN phase: ARRAY OF CHAR);
		VAR r: INTEGER; t, fast, full: LONGINT;
	BEGIN
		Kernel.Collect;
		FOR r := 1 TO gcRounds DO
			t := Stress.Now(); Kernel.FastCollect; fast := Stress.Now() - t;
			t := Stress.Now(); Kernel.Collect; full := Stress.Now() - t;
			Head(phase); P("fastUs", fast DIV 1000); P("fullUs", full DIV 1000); Ln
		END
	END Collect;

	PROCEDURE TellAll (OUT ns: LONGINT): INTEGER;
	(* Письмо Tick каждому ключу и Run; результат — писем разобрано. *)
		VAR i, k: INTEGER; t0: LONGINT; m: Tick; id: VG.Id;
	BEGIN
		m.x := 1; t0 := Stress.Now(); k := 0;
		FOR i := 0 TO n - 1 DO
			VG.IdOf(ants, Key(i), id);
			IF ~VG.Tell(id, m) THEN good := FALSE END;
			IF i MOD 65536 = 65535 THEN INC(k, ActorV.Run(-1)) END
		END;
		INC(k, ActorV.Run(-1));
		ns := Stress.Now() - t0;
		RETURN k
	END TellAll;

	PROCEDURE Activate;
		VAR ns, rss0, rss1, heap0, a0: LONGINT; k: INTEGER;
	BEGIN
		rss0 := Stress.RssKb(); heap0 := Kernel.Used(); a0 := ants.activations;
		k := TellAll(ns);
		IF (ants.active # n) OR (k # 2 * n) THEN good := FALSE END;
		Head("act"); P("active", ants.active); P("ms", ns DIV 1000000); P("nsPerActor", ns DIV n);
		P("actPerSec", PerSec(n, ns)); Ln;
		rss1 := Stress.RssKb();
		Head("mem"); P("rssMb", rss1 DIV 1024); P("bytesPerActor", (rss1 - rss0) * 1024 DIV n);
		P("heapGrowMb", (Kernel.Used() - heap0) DIV 1048576); Ln
	END Activate;

	PROCEDURE Tells;
		VAR r, k: INTEGER; ns, a0: LONGINT;
	BEGIN
		FOR r := 1 TO rounds DO
			a0 := ants.activations;
			k := TellAll(ns);
			IF (k # n) OR (ants.activations # a0) THEN good := FALSE END;
			Head("tell"); P("nsPerLetter", ns DIV n); P("lettersPerSec", PerSec(n, ns)); Ln
		END
	END Tells;

	PROCEDURE Rally;
		VAR r, i, k: INTEGER; t0, ns, h0: LONGINT; b: Ball; id: VG.Id;
	BEGIN
		k := MIN(balls, n);
		FOR r := 1 TO rounds DO
			h0 := hops; rallying := TRUE; b.hops := 0;
			t0 := Stress.Now();
			FOR i := 1 TO k DO VG.IdOf(ants, Key(Stress.Rand(n)), id); IF ~VG.Tell(id, b) THEN good := FALSE END END;
			REPEAT i := ActorV.Run(4096) UNTIL Stress.Now() - t0 >= LONG(rallyMs) * 1000000;
			ns := Stress.Now() - t0;
			rallying := FALSE; i := ActorV.Run(-1);
			Head("rally"); P("balls", k); P("letters", hops - h0);
			P("nsPerLetter", ns DIV MAX(1, hops - h0)); P("lettersPerSec", PerSec(hops - h0, ns)); Ln
		END
	END Rally;

	PROCEDURE PassReact;
		VAR r, k, x: INTEGER; t0, ns, p0, l0, a0: LONGINT;
	BEGIN
		FOR r := 1 TO rounds DO
			p0 := ants.passivations;
			t0 := Stress.Now();
			k := VG.Tick(ants, -1);	(* idle = 1: все без писем с прошлого прохода *)
			x := ActorV.Run(-1);	(* Stopping каждому, ячейки свободны *)
			ns := Stress.Now() - t0;
			IF (k # n) OR (ants.active # 0) THEN good := FALSE END;
			Head("pass"); P("passivated", k); P("nsPerActor", ns DIV n); P("perSec", PerSec(n, ns));
			P("storeMb", store.bytes DIV 1048576); P("rssMb", Stress.RssKb() DIV 1024); Ln;
			l0 := ants.loads; a0 := ants.activations;
			k := TellAll(ns);
			IF (ants.loads - l0 # n) OR (ants.activations - a0 # n) OR (k # 2 * n) THEN good := FALSE END;
			Head("react"); P("nsPerActor", ns DIV n); P("perSec", PerSec(n, ns)); Ln
		END
	END PassReact;

	PROCEDURE Run*;
		VAR res, k: INTEGER; a0, a1, p0, p1: LONGINT; b: Ball; t: Tick;
	BEGIN
		n := GetInt("N", 100000); ASSERT(n > 0, 20);
		rounds := GetInt("ROUNDS", 3); gcRounds := GetInt("GCROUNDS", 10);
		rallyMs := GetInt("RALLYMS", 1000); balls := GetInt("BALLS", 1000);
		good := TRUE; hops := 0; food := 0;
		Stress.SetSeed(20261201);
		Collect("gc0");
		store := VG.NewMemStore();
		VG.RegisterKind("ant", sample, tmp, store, ants, res); ASSERT(res = VG.ok, 100);
		VG.SetIdle(ants, 1);
		ActorV.RegisterMsg(b, res); ActorV.RegisterMsg(t, res);
		Activate;
		IF good THEN
			Collect("gc");
			a0 := Kernel.AllocCount(); p0 := printAllocs;
			Tells; Rally; PassReact;
			a1 := Kernel.AllocCount(); p1 := printAllocs;
			Head("allocs"); P("objects", a1 - a0 - (p1 - p0)); P("printObjects", p1 - p0); Ln;
			Collect("gc");
			IF food # LONG(n) * (1 + rounds + rounds) THEN good := FALSE END;
			Head("done"); IF good THEN P("ok", 1) ELSE P("ok", 0) END;
			P("active", ants.active); P("activations", ants.activations); P("passivations", ants.passivations);
			P("food", food); P("dead", ActorV.dead); P("refused", ActorV.refused);
			P("rssMb", Stress.RssKb() DIV 1024); P("heapUsedMb", Kernel.Used() DIV 1048576);
			Ln
		ELSE Head("done"); P("ok", 0); P("active", ants.active); Ln
		END;
		Kernel.Quit(0)
	END Run;

END Actor_devVGrainStress.

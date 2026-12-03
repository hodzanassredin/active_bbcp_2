MODULE Actor_devVStress;
(** Стресс-тест ядра местных акторов ActorV: сколько акторов создаётся,
	сколько памяти занимает актор, зависит ли пауза сборки от их числа,
	скорость писем, запросов и таймеров. Одна ступень — один процесс
	(tools/stress-v.sh); строки STRESS в том же виде, что у
	tools/stress-dense.sh. Модуль SYSTEM не импортирует.

	Параметры:
		--N=<число>	акторов;
		--PTR=1	состояние с указателем (вид в куче), иначе без указателей;
		--ROUNDS, --GCROUNDS, --RALLYMS, --BALLS — как у Actor_devDenseStress;
		--TICK=0	не мерить «письмо каждому» одной волной (64 байта блока на актор).

	Фазы:
		gc0, gc	пауза Kernel.FastCollect/Collect до и после создания;
		create, mem	создание, байт на актор (резидентная память);
		tick	Tell каждому и Run до пустой очереди;
		gcq	пауза сборки, пока у каждого актора письмо в ящике;
		tickb	то же пачками по 65 536;
		rally	BALLS писем в обороте между случайными акторами;
		ask	запрос-ответ: BALLS пар «Request — Reply — ответ», круги;
		timer	BALLS таймеров After(1 мс) за круг, ждём срабатывания всех;
		done	ok=1 — суммы сошлись. *)

	IMPORT Kernel, Console, Strings, Dialog, Services, ActorV, Stress := Actor_devVStressUtil;

	CONST
		batch = 65536;

	TYPE
		Tick = RECORD (ActorV.Msg) x: INTEGER END;
		Ball = RECORD (ActorV.Msg) hops: INTEGER END;
		Ask = RECORD (ActorV.Msg) x: INTEGER END;
		Go = RECORD (ActorV.Msg) to: ActorV.Ref END;
		Ans = RECORD (ActorV.Msg) x: INTEGER END;
		Ring = RECORD (ActorV.Msg) END;

		Ant = RECORD (ActorV.State) food, hops, asked, answered, rings: INTEGER END;
		Leaf = POINTER TO RECORD a: INTEGER END;
		PAnt = RECORD (ActorV.State) food, hops, asked, answered, rings: INTEGER; p: Leaf END;

		Sum = RECORD (ActorV.Visitor) n, food, hops, answered, rings: LONGINT END;

	VAR
		ants: ActorV.Kind;
		sample: Ant; psample: PAnt;
		refs: POINTER TO ARRAY OF ActorV.Ref;
		n, rounds, gcRounds, rallyMs, balls: INTEGER;
		rallying: BOOLEAN;
		hops, answers, rings, printAllocs: LONGINT;
		ticks: LONGINT;
		good, ptr: BOOLEAN;

	PROCEDURE Handle (IN self: ActorV.Ref; IN m: ActorV.Msg; VAR food, hp, asked, answered, rg: INTEGER);
		VAR b: Ball; a: Ans; q: Ask; id: INTEGER; ok: BOOLEAN;
	BEGIN
		WITH m: Tick DO INC(food)
		| m: Ball DO
			INC(hp); INC(hops);
			IF rallying THEN b.hops := m.hops + 1; ok := ActorV.Tell(refs[Stress.Rand(n)], b) END
		| m: Go DO q.x := 1; ok := ActorV.Request(m.to, q, 10000, id); INC(asked)
		| m: Ask DO a.x := m.x + 1; ok := ActorV.Reply(a)
		| m: Ans DO INC(answered); INC(answers)
		| m: Ring DO INC(rg); INC(rings)
		ELSE
		END
	END Handle;

	PROCEDURE (VAR s: Ant) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		Handle(self, m, s.food, s.hops, s.asked, s.answered, s.rings)
	END Receive;

	PROCEDURE (VAR s: PAnt) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		IF m IS ActorV.Started THEN NEW(s.p); s.p.a := 1 END;	(* у каждого свой маленький объект кучи *)
		Handle(self, m, s.food, s.hops, s.asked, s.answered, s.rings)
	END Receive;

	PROCEDURE (VAR v: Sum) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		INC(v.n);
		WITH s: Ant DO INC(v.food, s.food); INC(v.hops, s.hops); INC(v.answered, s.answered); INC(v.rings, s.rings)
		| s: PAnt DO INC(v.food, s.food); INC(v.hops, s.hops); INC(v.answered, s.answered); INC(v.rings, s.rings)
		ELSE
		END
	END Do;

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
		IF ptr THEN W("STRESS mode=vptr") ELSE W("STRESS mode=v") END;
		P("n", n); W(" phase="); W(phase)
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
			Head(phase); P("fastUs", fast DIV 1000); P("fullUs", full DIV 1000); P("fullNs", full); Ln
		END
	END Collect;

	PROCEDURE Create;
		VAR none: ActorV.Ref; t0, ns, rss0, rss1, heap0: LONGINT; i: INTEGER;
	BEGIN
		ActorV.Clear(none);
		NEW(refs, n);	(* таблица адресов теста: 16 байт на актор, в куче, без указателей *)
		rss0 := Stress.RssKb(); heap0 := Kernel.Used();
		t0 := Stress.Now(); i := 0;
		WHILE (i < n) & ActorV.Spawn(ants, none, refs[i]) DO INC(i) END;
		ns := Stress.Now() - t0;
		Head("create"); P("created", ants.live); P("ms", ns DIV 1000000); P("nsPerActor", ns DIV MAX(1, ants.live));
		IF ants.live < n THEN W(" stop=memory"); good := FALSE END;
		Ln;
		i := ActorV.Run(-1);	(* Started каждому *)
		IF i # n THEN good := FALSE END;
		rss1 := Stress.RssKb();
		Head("mem"); P("rssMb", rss1 DIV 1024); P("rssBeforeMb", rss0 DIV 1024);
		P("bytesPerActor", (rss1 - rss0) * 1024 DIV MAX(1, ants.live) - 16);
		P("heapUsedMb", Kernel.Used() DIV 1048576); P("heapGrowMb", (Kernel.Used() - heap0) DIV 1048576);
		Ln
	END Create;

	PROCEDURE TellRange (from, to: INTEGER);
		VAR i: INTEGER; m: Tick;
	BEGIN
		m.x := 1;
		FOR i := from TO to - 1 DO IF ~ActorV.Tell(refs[i], m) THEN good := FALSE END END
	END TellRange;

	PROCEDURE TickAll;
		VAR r, k: INTEGER; t0, tn, rn: LONGINT;
	BEGIN
		FOR r := 1 TO rounds DO
			t0 := Stress.Now(); TellRange(0, n); tn := Stress.Now() - t0;
			IF r = 1 THEN Collect("gcq") END;
			t0 := Stress.Now(); k := ActorV.Run(-1); rn := Stress.Now() - t0;
			INC(ticks); IF k # n THEN good := FALSE END;
			Head("tick"); P("tellMs", tn DIV 1000000); P("runMs", rn DIV 1000000);
			P("nsPerLetter", (tn + rn) DIV n); P("lettersPerSec", PerSec(n, tn + rn)); P("rssMb", Stress.RssKb() DIV 1024);
			Ln
		END
	END TickAll;

	PROCEDURE TickBatched;
		VAR r, i, k, got: INTEGER; t0, ns: LONGINT;
	BEGIN
		FOR r := 1 TO rounds DO
			t0 := Stress.Now(); i := 0; got := 0;
			WHILE i < n DO k := MIN(batch, n - i); TellRange(i, i + k); INC(i, k); INC(got, ActorV.Run(-1)) END;
			ns := Stress.Now() - t0;
			INC(ticks); IF got # n THEN good := FALSE END;
			Head("tickb"); P("nsPerLetter", ns DIV n); P("lettersPerSec", PerSec(n, ns)); Ln
		END
	END TickBatched;

	PROCEDURE Rally;
		VAR r, i, k: INTEGER; t0, ns, h0: LONGINT; b: Ball;
	BEGIN
		k := MIN(balls, n);
		FOR r := 1 TO rounds DO
			h0 := hops; rallying := TRUE; b.hops := 0;
			t0 := Stress.Now();
			FOR i := 1 TO k DO IF ~ActorV.Tell(refs[Stress.Rand(n)], b) THEN good := FALSE END END;
			REPEAT i := ActorV.Run(4096) UNTIL Stress.Now() - t0 >= LONG(rallyMs) * 1000000;
			ns := Stress.Now() - t0;
			rallying := FALSE; i := ActorV.Run(-1);
			Head("rally"); P("balls", k); P("letters", hops - h0);
			P("nsPerLetter", ns DIV MAX(1, hops - h0)); P("lettersPerSec", PerSec(hops - h0, ns)); Ln
		END
	END Rally;

	PROCEDURE Asks;
	(* balls пар: актор i спрашивает актора j, тот отвечает; три письма на пару. *)
		VAR r, i, k, d: INTEGER; t0, ns, a0: LONGINT; g: Go;
	BEGIN
		k := MIN(balls, n);
		FOR r := 1 TO rounds DO
			a0 := answers; t0 := Stress.Now(); d := 0;
			WHILE d < 100 DO
				FOR i := 1 TO k DO g.to := refs[Stress.Rand(n)]; IF ~ActorV.Tell(refs[Stress.Rand(n)], g) THEN good := FALSE END END;
				i := ActorV.Run(-1); INC(d)
			END;
			ns := Stress.Now() - t0;
			IF answers - a0 # 100 * k THEN good := FALSE END;
			Head("ask"); P("pairs", answers - a0); P("nsPerPair", ns DIV MAX(1, answers - a0));
			P("pairsPerSec", PerSec(answers - a0, ns)); P("timers", ActorV.Timers()); Ln
		END
	END Asks;

	PROCEDURE Timers;
		VAR r, i, k, id: INTEGER; t0, ns, r0: LONGINT; m: Ring; ok: BOOLEAN;
	BEGIN
		k := MIN(balls * 100, n);
		FOR r := 1 TO rounds DO
			r0 := rings; t0 := Stress.Now();
			FOR i := 0 TO k - 1 DO ok := ActorV.After(refs[i], 1 + i MOD 7, m, id) END;
			ns := Stress.Now() - t0;
			REPEAT i := ActorV.Run(-1) UNTIL (rings - r0 = k) OR (Stress.Now() - t0 > 10000000000);
			IF rings - r0 # k THEN good := FALSE END;
			Head("timer"); P("timers", k); P("afterNs", ns DIV k); P("totalMs", (Stress.Now() - t0) DIV 1000000);
			Ln
		END
	END Timers;

	PROCEDURE Check (IN phase: ARRAY OF CHAR);
		VAR s: Sum; i: INTEGER; ok: BOOLEAN;
	BEGIN
		s.n := 0; s.food := 0; s.hops := 0; s.answered := 0; s.rings := 0;
		FOR i := 0 TO n - 1 DO ok := ActorV.With(refs[i], s) END;
		IF (s.n # n) OR (s.food # ticks * n) OR (s.hops # hops) OR (s.answered # answers) OR (s.rings # rings) THEN
			good := FALSE; Head("check"); W(" at="); W(phase); P("actors", s.n); P("food", s.food);
			P("wantFood", ticks * n); Ln
		END
	END Check;

	PROCEDURE PreRegister;
		VAR b: Ball; q: Ask; g: Go; a: Ans; r: Ring; res: INTEGER;
	BEGIN
		ActorV.RegisterMsg(b, res); ActorV.RegisterMsg(q, res); ActorV.RegisterMsg(g, res);
		ActorV.RegisterMsg(a, res); ActorV.RegisterMsg(r, res)
	END PreRegister;

	PROCEDURE Run*;
		VAR res: INTEGER; a0, a1, p0, p1: LONGINT;
	BEGIN
		n := GetInt("N", 100000); ASSERT(n > 0, 20);
		ptr := GetInt("PTR", 0) # 0;
		rounds := GetInt("ROUNDS", 3); gcRounds := GetInt("GCROUNDS", 10);
		rallyMs := GetInt("RALLYMS", 1000); balls := GetInt("BALLS", 1000);
		good := TRUE; ticks := 0; hops := 0; answers := 0; rings := 0;
		Stress.SetSeed(20261201);
		Collect("gc0");
		IF ptr THEN ActorV.RegisterKind(psample, ants, res) ELSE ActorV.RegisterKind(sample, ants, res) END;
		ASSERT(res = ActorV.ok, 100);
		Create;
		IF ants.live = n THEN
			Collect("gc");
			IF GetInt("TICK", 1) # 0 THEN TickAll; Check("tick") END;
			PreRegister;	(* регистрация типа письма — 3 объекта кучи на тип, один раз *)
			a0 := Kernel.AllocCount(); p0 := printAllocs;
			TickBatched; Check("tickb");
			Rally; Check("rally");
			Asks; Check("ask");
			Timers; Check("timer");
			a1 := Kernel.AllocCount(); p1 := printAllocs;
			Head("allocs"); P("objects", a1 - a0 - (p1 - p0)); P("printObjects", p1 - p0); Ln;
			Collect("gc");
			Head("done"); IF good THEN P("ok", 1) ELSE P("ok", 0) END;
			P("delivered", ants.delivered); P("failed", ants.failed); P("dead", ActorV.dead); P("refused", ActorV.refused);
			P("blocks", ActorV.blocksUsed); P("slabs", ActorV.slabs);
			P("rssMb", Stress.RssKb() DIV 1024); P("heapUsedMb", Kernel.Used() DIV 1048576);
			Ln
		END;
		Kernel.Quit(0)
	END Run;

END Actor_devVStress.

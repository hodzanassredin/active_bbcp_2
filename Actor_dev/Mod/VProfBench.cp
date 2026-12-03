MODULE Actor_devVProfBench;
(** Замер накладных расходов профиля акторов и выборочного профилировщика (ADR 0080).

	Кольцо из 256 акторов, 64 жетона по 20000 переходов: на жетон-шаг одно письмо, обработчик — один Tell.
	Печатает «BENCH <режим> <нити> ns/письмо»: Run (нити 0) и StartWorkers(4).
	Режим задают переменные окружения: BENCH_PROF=1 — счётчики профиля акторов включены (подгружается
	Actor_devVProfBenchOn, поэтому модуль собирается и на ActorV без профиля); BENCH_SAMP=1 — выборочный
	профилировщик пишет выборки (DevProfiler__Lin, стек глубины 16, период 1000 мкс), счёт — в ActorV и тестовом модуле.
	Запуск: echo 'Actor_devVProfBench.Run' | tools/run64.sh --kernel active (модули скомпилировать tools/go64.sh). *)

	IMPORT S := SYSTEM, Libc := LinLibc, Console, Strings, Services, ActorV, Kernel;

	CONST ring = 256; tokens = 64; hops = 20000;

	TYPE
		Hop = RECORD (ActorV.Msg) left, pad: INTEGER END;
		Cfg = RECORD (ActorV.Msg) next: ActorV.Ref END;
		Node = RECORD (ActorV.State) next: ActorV.Ref END;

	VAR
		nodes: ActorV.Kind; sNode: Node;
		onProf*: PROCEDURE (on: BOOLEAN);
		hookSamp*: PROCEDURE (on: BOOLEAN);

	PROCEDURE (VAR s: Node) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR h: Hop; ok: BOOLEAN;
	BEGIN
		WITH m: Cfg DO s.next := m.next
		| m: Hop DO
			IF m.left > 0 THEN h.left := m.left - 1; ok := ActorV.Tell(s.next, h) END
		ELSE
		END
	END Receive;

	PROCEDURE Env (name: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR;
	BEGIN
		s := name$;
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(s)));
		RETURN (p # NIL) & (p[0] = "1")
	END Env;

	PROCEDURE Num (x: LONGINT);
		VAR s: ARRAY 24 OF CHAR;
	BEGIN Strings.IntToString(x, s); Console.WriteStr(s)
	END Num;

	PROCEDURE Once (workers: INTEGER);
		VAR refs: POINTER TO ARRAY OF ActorV.Ref; i, k, res: INTEGER; none: ActorV.Ref; ok: BOOLEAN; c: Cfg; h: Hop;
			t0, t1: LONGINT; a0: LONGINT;
	BEGIN
		NEW(refs, ring);
		ActorV.Clear(none);
		FOR i := 0 TO ring - 1 DO ok := ActorV.Spawn(nodes, none, refs[i]) END;
		FOR i := 0 TO ring - 1 DO c.next := refs[(i + 1) MOD ring]; ok := ActorV.Tell(refs[i], c) END;
		IF workers = 0 THEN k := ActorV.Run(-1)
		ELSE ok := ActorV.StartWorkers(workers); ASSERT(ok, 100)
		END;
		h.left := hops;
		a0 := Kernel.AllocCount();
		t0 := Kernel.Time();
		FOR i := 0 TO tokens - 1 DO ok := ActorV.Tell(refs[(i * 4) MOD ring], h) END;
		IF workers = 0 THEN k := ActorV.Run(-1) ELSE ok := ActorV.Quiesce(600000) END;
		t1 := Kernel.Time();
		Console.WriteStr("BENCH");
		IF Env("BENCH_PROF") THEN Console.WriteStr(" prof") ELSE Console.WriteStr(" noprof") END;
		IF Env("BENCH_SAMP") THEN Console.WriteStr(" samp") ELSE Console.WriteStr(" nosamp") END;
		Console.WriteStr(" workers "); Num(workers);
		Console.WriteStr(" ns/msg "); Num((t1 - t0) * 1000000 DIV (tokens * (hops + 1)));
		Console.WriteStr(" ms "); Num(t1 - t0);
		Console.WriteStr(" heap-allocs "); Num(Kernel.AllocCount() - a0); Console.WriteLn;
		FOR i := 0 TO ring - 1 DO ok := ActorV.Stop(refs[i]) END;
		IF workers = 0 THEN k := ActorV.Run(-1) ELSE ok := ActorV.Quiesce(60000); ActorV.StopWorkers END
	END Once;

	PROCEDURE Run*;
		VAR res, w: INTEGER;
	BEGIN
		ActorV.RegisterKind(sNode, nodes, res); ASSERT(res = ActorV.ok, 100);
		IF Env("BENCH_PROF") THEN Kernel.LoadMod("Actor_devVProfBenchOn") END;
		IF Env("BENCH_SAMP") THEN Kernel.LoadMod("Actor_devVProfBenchSamp") END;
		IF onProf # NIL THEN onProf(TRUE) END;
		FOR w := 1 TO 5 DO
			IF hookSamp # NIL THEN hookSamp(TRUE) END;
			Once(0);
			IF hookSamp # NIL THEN hookSamp(FALSE) END;
			IF hookSamp # NIL THEN hookSamp(TRUE) END;
			Once(4);
			IF hookSamp # NIL THEN hookSamp(FALSE) END
		END
	END Run;

END Actor_devVProfBench.

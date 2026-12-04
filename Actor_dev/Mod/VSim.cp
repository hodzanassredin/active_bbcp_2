MODULE Actor_devVSim;
(** Тесты шагового исполнителя ActorVSim (ADR 0105): шаг — одно письмо, пустая очередь, след прогона и зерно:
	один путь — один след, другое зерно или другой порядок — другой след; генератор одинаков на i386 и amd64. *)

	IMPORT ActorV, Sim := ActorVSim, UnitAssert;

	CONST ring = 4;

	TYPE
		Tok = RECORD (ActorV.Msg) hops: INTEGER END;
		Node = RECORD (ActorV.State) n: INTEGER END;
		Get = RECORD (ActorV.Visitor) n: INTEGER END;

	VAR
		node: ActorV.Kind; sample: Node;
		refs: ARRAY ring OF ActorV.Ref;

	PROCEDURE (VAR s: Node) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR t: Tok; ok: BOOLEAN;
	BEGIN
		WITH m: Tok DO
			INC(s.n);
			IF m.hops > 0 THEN t.hops := m.hops - 1; ok := ActorV.Tell(refs[Sim.Rand(ring)], t) END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.n := s(Node).n
	END Do;

	PROCEDURE N (IN r: ActorV.Ref): INTEGER;
		VAR g: Get; ok: BOOLEAN;
	BEGIN
		ok := ActorV.With(r, g); RETURN g.n
	END N;

	PROCEDURE Total (): INTEGER;
		VAR i, t: INTEGER;
	BEGIN
		t := 0; FOR i := 0 TO ring - 1 DO INC(t, N(refs[i])) END; RETURN t
	END Total;

	PROCEDURE Setup*;
		VAR res, i: INTEGER; none: ActorV.Ref; ok: BOOLEAN; n: INTEGER;
	BEGIN
		n := ActorV.Run(-1);
		IF node = NIL THEN ActorV.RegisterKind(sample, node, res); ASSERT(res = ActorV.ok, 100) END;
		ActorV.Clear(none);
		FOR i := 0 TO ring - 1 DO ok := ActorV.Spawn(node, none, refs[i]) END;
		n := ActorV.Run(-1)
	END Setup;

	PROCEDURE Teardown*;
		VAR i, n: INTEGER; ok: BOOLEAN;
	BEGIN
		Sim.Uninstall;
		FOR i := 0 TO ring - 1 DO ok := ActorV.Stop(refs[i]) END;
		n := ActorV.Run(-1)
	END Teardown;

	PROCEDURE Run (seed: LONGINT; hops: INTEGER; OUT steps, trace: LONGINT);
	(* Пост: жетон hops прыжков по кольцу, выбор следующего — по зерну; все шаги выполнены. *)
		VAR t: Tok; ok: BOOLEAN; i: INTEGER;
	BEGIN
		Sim.Seed(seed); Sim.Install;
		t.hops := hops; ok := ActorV.Tell(refs[0], t);
		i := 0; WHILE Sim.Step() & (i < 100000) DO INC(i) END;
		steps := Sim.steps; trace := Sim.trace;
		Sim.Uninstall
	END Run;

	PROCEDURE TestStepIsOneLetter*;
		VAR t: Tok; ok: BOOLEAN; i: INTEGER;
	BEGIN
		Sim.Install;
		t.hops := 0;
		FOR i := 1 TO 3 DO ok := ActorV.Tell(refs[0], t) END;
		UnitAssert.True(~Sim.Idle(), "письма ждут");
		UnitAssert.EqualInt(0, N(refs[0]), "пока не шагали — ничего");
		UnitAssert.True(Sim.Step(), "шаг 1");
		UnitAssert.EqualInt(1, N(refs[0]), "одно письмо за шаг");
		UnitAssert.True(Sim.Step(), "шаг 2");
		UnitAssert.EqualInt(2, N(refs[0]), "два письма");
		UnitAssert.True(Sim.Drain(10), "Drain добрал остаток");
		UnitAssert.EqualInt(3, N(refs[0]), "три письма");
		UnitAssert.True(Sim.Idle() & ~Sim.Step(), "очередь пуста: шага нет")
	END TestStepIsOneLetter;

	PROCEDURE TestDrainLimit*;
		VAR t: Tok; ok: BOOLEAN; i: INTEGER;
	BEGIN
		Sim.Install; t.hops := 0;
		FOR i := 1 TO 5 DO ok := ActorV.Tell(refs[1], t) END;
		UnitAssert.True(~Sim.Drain(2), "после двух шагов работа осталась");
		UnitAssert.EqualInt(2, N(refs[1]), "ровно два письма");
		UnitAssert.True(Sim.Drain(100), "остаток")
	END TestDrainLimit;

	PROCEDURE TestSameSeedSameTrace*;
		VAR s1, s2, t1, t2, s3, t3: LONGINT;
	BEGIN
		Run(7, 200, s1, t1);
		UnitAssert.EqualInt(201, SHORT(Total()), "все прыжки выполнены");
		Run(7, 200, s2, t2);
		UnitAssert.True(t1 # 0, "след не пуст");
		UnitAssert.True(t1 = t2, "то же зерно — тот же след");
		UnitAssert.True(s1 = s2, "то же число шагов");
		Run(8, 200, s3, t3);
		UnitAssert.True(t1 # t3, "другое зерно — другой путь")
	END TestSameSeedSameTrace;

	PROCEDURE TestTraceSeesOrder*;
		VAR t: Tok; ok: BOOLEAN; a, b: LONGINT;
	BEGIN
		t.hops := 0;
		Sim.Install;
		ok := ActorV.Tell(refs[0], t); ok := ActorV.Tell(refs[1], t);
		UnitAssert.True(Sim.Drain(10), "прогон 1"); a := Sim.trace; Sim.Uninstall;
		Sim.Install;
		ok := ActorV.Tell(refs[1], t); ok := ActorV.Tell(refs[0], t);
		UnitAssert.True(Sim.Drain(10), "прогон 2"); b := Sim.trace;
		UnitAssert.True(a # b, "порядок разбора виден в следе")
	END TestTraceSeesOrder;

	PROCEDURE TestRandSequence*;
	(* Значения посчитаны независимо: 31-битный LCG, зерно 1. *)
	BEGIN
		Sim.Seed(1);
		UnitAssert.EqualInt(38, Sim.Rand(100), "1");
		UnitAssert.EqualInt(58, Sim.Rand(100), "2");
		UnitAssert.EqualInt(13, Sim.Rand(100), "3");
		UnitAssert.EqualInt(15, Sim.Rand(100), "4");
		UnitAssert.EqualInt(51, Sim.Rand(100), "5");
		UnitAssert.EqualInt(27, Sim.Rand(100), "6")
	END TestRandSequence;

	PROCEDURE TestUninstallStopsCounting*;
		VAR t: Tok; ok: BOOLEAN; n, s0: LONGINT; r: INTEGER;
	BEGIN
		Sim.Install; t.hops := 0;
		ok := ActorV.Tell(refs[2], t); UnitAssert.True(Sim.Drain(10), "шаги");
		s0 := Sim.steps; UnitAssert.True(s0 > 0, "шаги считались");
		Sim.Uninstall;
		ok := ActorV.Tell(refs[2], t); r := ActorV.Run(-1);
		UnitAssert.True(s0 = Sim.steps, "после Uninstall письма не считаются");
		UnitAssert.True(~Sim.Installed(), "снят")
	END TestUninstallStopsCounting;

END Actor_devVSim.

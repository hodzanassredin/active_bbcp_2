MODULE Actor_devFlow;
(** Тесты стадий со спросом ActorFlow (П3 раздела 5а, ADR 0055): источник,
	поток (цепочка ActorRx внутри — слияние звеньев без границы), приёмник;
	broadcast и слияние источников. SYSTEM — только чтобы прочитать
	переменную среды FLOW_MUT (порча ActorFlow.mutations). Bench — замер. *)

	IMPORT SYSTEM, Kernel, Console, Strings, Libc := LinLibc, ActorV, Flow := ActorFlow, Rx := ActorRx, UnitAssert;

	TYPE
		Num = RECORD (ActorV.Msg) x: INTEGER END;
		SrcArg = RECORD (ActorV.Msg) limit, want: INTEGER END;	(* want — ждать стольких подписчиков *)
		FlowArg = RECORD (ActorV.Msg) up: ActorV.Ref; batch, pad: INTEGER END;
		SinkArg = RECORD (ActorV.Msg) up1, up2: ActorV.Ref; batch, slow: INTEGER END;
		Step = RECORD (ActorV.Msg) k: INTEGER END;

		Src = RECORD (ActorV.State)
			out: Flow.Out;
			next, limit, want: INTEGER
		END;

		Even = RECORD (Rx.Pred) END;
		Ten = RECORD (Rx.Mapper) END;
		Fwd = RECORD (Rx.Observer) out: Flow.Out END;	(* выход цепочки — выход стадии *)

		Stage = RECORD (ActorV.State)
			in: Flow.In; fwd: Fwd;
			c: Rx.Chain; even: Even; ten: Ten; num, num2: Num;
			maxBox: INTEGER
		END;

		Sink = RECORD (ActorV.State)
			in: Flow.In;
			n, sum, done, doneAt, maxBox, maxPending, slow: INTEGER
		END;

		GetSrc = RECORD (ActorV.Visitor) s: Src END;
		GetSink = RECORD (ActorV.Visitor) s: Sink END;
		GetStage = RECORD (ActorV.Visitor) maxBox: INTEGER END;

	VAR
		srcs, stages, sinks: ActorV.Kind;
		sSrc: Src; sStage: Stage; sSink: Sink;

	PROCEDURE (VAR p: Even) Test (IN x: ActorV.Msg): BOOLEAN;
	BEGIN RETURN ~ODD(x(Num).x) END Test;

	PROCEDURE (VAR f: Ten) Map (IN x: ActorV.Msg; VAR y: ActorV.Msg);
	BEGIN y(Num).x := x(Num).x * 10 END Map;

	PROCEDURE (VAR o: Fwd) OnNext (IN x: ActorV.Msg);
	BEGIN
		ASSERT(Flow.Emit(o.out, x), 60)	(* стадия просит не больше кредита выхода: место есть всегда *)
	END OnNext;

	PROCEDURE Pump (VAR s: Src; IN self: ActorV.Ref);
		VAR m: Num;
	BEGIN
		IF s.out.n < s.want THEN RETURN END;
		LOOP
			IF s.next > s.limit THEN EXIT END;
			m.x := s.next;
			IF ~Flow.Emit(s.out, m) THEN EXIT END;
			INC(s.next)
		END;
		IF (s.next > s.limit) & ~s.out.finished & (s.out.n > 0) THEN Flow.Finish(s.out, self) END
	END Pump;

	PROCEDURE (VAR s: Src) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR ok: BOOLEAN;
	BEGIN
		WITH m: SrcArg DO s.limit := m.limit; s.want := m.want; s.next := 1
		| m: Flow.Demand DO ok := Flow.OnDemand(s.out, m); Pump(s, self)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Stage) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR ok: BOOLEAN; no: INTEGER;
	BEGIN
		WITH m: FlowArg DO
			Rx.Init(s.c, self, 1, s.num); Rx.Filter(s.c, s.even); Rx.Map(s.c, s.ten, s.num, s.num2);
			no := Rx.Subscribe(s.c, s.fwd);
			ok := Flow.Connect(s.in, self, m.up, m.batch)
		| m: Flow.Demand DO
			ok := Flow.OnDemand(s.fwd.out, m); Flow.Refill(s.in, self, Flow.Credit(s.fwd.out))
		| m: Num DO
			s.maxBox := MAX(s.maxBox, ActorV.Mailbox(self) + 1);
			IF Flow.Got(s.in, m) THEN ok := Rx.Push(s.c, m) END;
			Flow.Refill(s.in, self, Flow.Credit(s.fwd.out))
		| m: Flow.Complete DO
			IF Flow.OnComplete(s.in, m) THEN Rx.Complete(s.c); Flow.Finish(s.fwd.out, self) END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Sink) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR ok: BOOLEAN; none: ActorV.Ref;
	BEGIN
		WITH m: SinkArg DO
			s.slow := m.slow; ActorV.Clear(none);
			ok := Flow.Connect(s.in, self, m.up1, m.batch);
			IF ~ActorV.Same(m.up2, none) THEN ok := Flow.Connect(s.in, self, m.up2, m.batch) END
		| m: Num DO
			s.maxBox := MAX(s.maxBox, ActorV.Mailbox(self) + 1);
			s.maxPending := MAX(s.maxPending, Flow.Pending(s.in));
			IF Flow.Got(s.in, m) THEN INC(s.n); INC(s.sum, m.x) END;
			IF s.slow = 0 THEN Flow.Refill(s.in, self, s.in.batch) END
		| m: Step DO Flow.Refill(s.in, self, m.k)
		| m: Flow.Complete DO
			IF Flow.OnComplete(s.in, m) THEN INC(s.done); s.doneAt := s.n END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR v: GetSrc) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN v.s := s(Src) END Do;

	PROCEDURE (VAR v: GetSink) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN v.s := s(Sink) END Do;

	PROCEDURE (VAR v: GetStage) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN v.maxBox := s(Stage).maxBox END Do;

	(* --- помощники ------------------------------------------------------------------ *)

	PROCEDURE EnvMut (): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := "FLOW_MUT";
		p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		n := ActorV.Run(-1)
	END Drain;

	PROCEDURE NewSrcN (limit, want: INTEGER; OUT r: ActorV.Ref);
		VAR a: SrcArg; none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); a.limit := limit; a.want := want;
		UnitAssert.True(ActorV.SpawnWith(srcs, none, a, NIL, r), "источник")
	END NewSrcN;

	PROCEDURE NewSrc (limit: INTEGER; OUT r: ActorV.Ref);
	BEGIN
		NewSrcN(limit, 1, r)
	END NewSrc;

	PROCEDURE NewStage (IN up: ActorV.Ref; batch: INTEGER; OUT r: ActorV.Ref);
		VAR a: FlowArg; none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); a.up := up; a.batch := batch;
		UnitAssert.True(ActorV.SpawnWith(stages, none, a, NIL, r), "поток")
	END NewStage;

	PROCEDURE NewSink (IN up1, up2: ActorV.Ref; batch, slow: INTEGER; OUT r: ActorV.Ref);
		VAR a: SinkArg; none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); a.up1 := up1; a.up2 := up2; a.batch := batch; a.slow := slow;
		UnitAssert.True(ActorV.SpawnWith(sinks, none, a, NIL, r), "приёмник")
	END NewSink;

	PROCEDURE SinkOf (IN r: ActorV.Ref; OUT s: Sink);
		VAR g: GetSink;
	BEGIN
		UnitAssert.True(ActorV.With(r, g), "приёмник жив"); s := g.s
	END SinkOf;

	PROCEDURE SrcOf (IN r: ActorV.Ref; OUT s: Src);
		VAR g: GetSrc;
	BEGIN
		UnitAssert.True(ActorV.With(r, g), "источник жив"); s := g.s
	END SrcOf;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		Drain;
		Flow.mutations := EnvMut();
		IF srcs = NIL THEN
			ActorV.RegisterKind(sSrc, srcs, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterKind(sStage, stages, res); ASSERT(res = ActorV.ok, 101);
			ActorV.RegisterKind(sSink, sinks, res); ASSERT(res = ActorV.ok, 102)
		END
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Drain; Flow.mutations := {}
	END Teardown;

	(* --- тесты ---------------------------------------------------------------------- *)

	PROCEDURE TestSourceRespectsCredit*;
	(* 1000 элементов приёмнику с batch 8: все дошли, ящик не больше 8 *)
		VAR p, k, none: ActorV.Ref; s: Sink;
	BEGIN
		ActorV.Clear(none);
		NewSrc(1000, p); NewSink(p, none, 8, 0, k); Drain;
		SinkOf(k, s);
		UnitAssert.EqualInt(1000, s.n, "все элементы");
		UnitAssert.EqualInt(500500, s.sum, "сумма");
		UnitAssert.True(s.maxBox <= 8 + 1, "ящик не больше batch (и письма Complete)");
		UnitAssert.True(s.maxPending <= 8, "запрошенного не больше batch");
		UnitAssert.EqualInt(1, s.done, "конец дошёл")
	END TestSourceRespectsCredit;

	PROCEDURE TestLaggingConsumerStopsProducer*;
	(* медленный приёмник: просит только по Step; источник на миллион стоит *)
		VAR p, k, none: ActorV.Ref; s: Sink; src: Src; st: Step; i: INTEGER;
	BEGIN
		ActorV.Clear(none);
		NewSrc(1000000, p); NewSink(p, none, 16, 1, k); Drain;
		SinkOf(k, s); SrcOf(p, src);
		UnitAssert.EqualInt(16, s.n, "пришёл только первый кредит");
		UnitAssert.EqualInt(17, src.next, "источник отправил 16 и встал");
		UnitAssert.True(src.out.refused > 0, "Emit без кредита — отказ, не рост ящика");
		FOR i := 1 TO 10 DO st.k := 16; UnitAssert.True(ActorV.Tell(k, st), "шаг"); Drain END;
		SinkOf(k, s); SrcOf(p, src);
		UnitAssert.EqualInt(16 * 11, s.n, "по кредиту на шаг");
		UnitAssert.True(s.maxBox <= 16, "ящик приёмника не растёт");
		UnitAssert.True(ActorV.Mailbox(k) = 0, "ящик пуст")
	END TestLaggingConsumerStopsProducer;

	PROCEDURE TestBroadcastSlowestSetsPace*;
	(* один источник, два приёмника: быстрый (batch 8) и медленный (batch 4 без
	   новых просьб) — оба получают 4 *)
		VAR p, fast, slow, none: ActorV.Ref; s1, s2: Sink;
	BEGIN
		ActorV.Clear(none);
		NewSrcN(1000, 2, p); NewSink(p, none, 4, 1, slow); NewSink(p, none, 8, 0, fast); Drain;
		SinkOf(fast, s1); SinkOf(slow, s2);
		UnitAssert.EqualInt(4, s2.n, "медленный — свой кредит");
		UnitAssert.True(s2.maxBox <= 4, "ящик медленного не больше его кредита");
		UnitAssert.EqualInt(4, s1.n, "быстрый ждёт медленного (broadcast)")
	END TestBroadcastSlowestSetsPace;

	PROCEDURE TestMergeTwoSources*;
		VAR p1, p2, k: ActorV.Ref; s: Sink;
	BEGIN
		NewSrc(100, p1); NewSrc(50, p2); NewSink(p1, p2, 8, 0, k); Drain;
		SinkOf(k, s);
		UnitAssert.EqualInt(150, s.n, "оба источника");
		UnitAssert.EqualInt(5050 + 1275, s.sum, "сумма");
		UnitAssert.EqualInt(1, s.done, "конец один");
		UnitAssert.EqualInt(150, s.doneAt, "конец — после последнего элемента обоих");
		UnitAssert.True(s.maxBox <= 16 + 2, "ящик — не больше двух кредитов (и двух Complete)")
	END TestMergeTwoSources;

	PROCEDURE TestFusedStage*;
	(* источник -> поток (Filter и Map одной цепочкой ActorRx внутри актора) -> приёмник *)
		VAR p, f, k, none: ActorV.Ref; s: Sink; d0: LONGINT; g: GetStage;
	BEGIN
		ActorV.Clear(none);
		d0 := stages.delivered;
		NewSrc(1000, p); NewStage(p, 32, f); NewSink(f, none, 32, 0, k); Drain;
		SinkOf(k, s);
		UnitAssert.EqualInt(500, s.n, "чётные");
		UnitAssert.EqualInt(2505000, s.sum, "умножены на 10");
		UnitAssert.EqualInt(1, s.done, "конец прошёл через поток");
		UnitAssert.True(stages.delivered - d0 < 1000 + 200, "в потоке письмо на элемент, звенья — без писем");
		UnitAssert.True(ActorV.With(f, g), "поток жив");
		UnitAssert.True(g.maxBox <= 32 + 2, "ящик потока не больше его кредита")
	END TestFusedStage;

	PROCEDURE TestNoAllocations*;
		VAR p, f, k, none: ActorV.Ref; s: Sink; a0, a1: LONGINT;
	BEGIN
		ActorV.Clear(none);
		NewSrc(1000, p); NewStage(p, 32, f); NewSink(f, none, 32, 0, k); Drain;
		NewSrc(40000, p); NewStage(p, 32, f); NewSink(f, none, 32, 0, k);
		a0 := Kernel.AllocCount(); Drain; a1 := Kernel.AllocCount();
		SinkOf(k, s);
		UnitAssert.EqualInt(20000, s.n, "все чётные");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "ноль выделений на 40 000 элементов")
	END TestNoAllocations;

	(* --- замер ---------------------------------------------------------------------- *)

	PROCEDURE PerSec (IN key: ARRAY OF CHAR; t0: LONGINT; n: INTEGER);
		VAR s: ARRAY 32 OF CHAR; dt: LONGINT;
	BEGIN
		dt := Kernel.Time() - t0; IF dt = 0 THEN dt := 1 END;
		Strings.IntToString(n * 1000 DIV dt, s); Console.WriteStr(" "); Console.WriteStr(key);
		Console.WriteStr("PerSec="); Console.WriteStr(s)
	END PerSec;

	PROCEDURE Bench*;
	(** Замер: элементов в секунду источник -> приёмник (batch 8 и 64) и
		источник -> поток (Filter, Map) -> приёмник (batch 64). *)
		CONST n = 2000000;
		VAR p, f, k, none: ActorV.Ref; t0, a0: LONGINT; sa: ARRAY 32 OF CHAR;
	BEGIN
		Setup; ActorV.Clear(none);
		Console.WriteStr("FLOW bench"); a0 := Kernel.AllocCount();
		NewSrc(n, p); NewSink(p, none, 8, 0, k); t0 := Kernel.Time(); Drain; PerSec("batch8", t0, n);
		NewSrc(n, p); NewSink(p, none, 64, 0, k); t0 := Kernel.Time(); Drain; PerSec("batch64", t0, n);
		NewSrc(n, p); NewStage(p, 64, f); NewSink(f, none, 64, 0, k); t0 := Kernel.Time(); Drain; PerSec("stage64", t0, n);
		Strings.IntToString(Kernel.AllocCount() - a0, sa); Console.WriteStr(" allocs="); Console.WriteStr(sa); Console.WriteLn
	END Bench;

END Actor_devFlow.

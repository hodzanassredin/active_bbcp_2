MODULE Actor_devRx;
(** Тесты Rx-цепочек ActorRx внутри актора ActorV (П2 раздела 5а, ADR 0054).
	SYSTEM — только чтобы прочитать переменную среды RX_MUT (порча
	ActorRx.mutations). Bench — замер, не тест. *)

	IMPORT SYSTEM, Kernel, Console, Strings, Services, Libc := LinLibc, ActorV, Rx := ActorRx, UnitAssert;

	CONST
		mBasic = 1; mDistinct = 2; mThrottle = 3; mDebounce = 4; mBuffer = 5; mWindow = 6; mDelay = 7;
		mMerge = 8; mRelay = 9; mUnsub = 10; mBench = 11;
		cDone = 1; cFail = 2; cUnsub = 3;

	TYPE
		Num = RECORD (ActorV.Msg) x, ch: INTEGER END;
		Big = RECORD (ActorV.Msg) v: INTEGER END;
		Total = RECORD (ActorV.Msg) s: INTEGER END;
		Tag = RECORD (ActorV.Msg) to: ActorV.Ref; mode, pad: INTEGER END;
		Ctl = RECORD (ActorV.Msg) op, a: INTEGER END;
		WithPtr = RECORD (ActorV.Msg) p: ANYPTR END;

		Even = RECORD (Rx.Pred) END;
		Square = RECORD (Rx.Mapper) END;	(* Num -> Big *)
		Ten = RECORD (Rx.Mapper) END;	(* Num -> Num, x * 10 *)
		SumAcc = RECORD (Rx.Acc) s: INTEGER END;	(* Big -> Total *)
		CountAcc = RECORD (Rx.Acc) n: INTEGER END;	(* Num -> Total *)

		Obs = RECORD (Rx.Observer)
			n, done, errs, code: INTEGER;
			v: ARRAY 32 OF INTEGER
		END;

		Host = RECORD (ActorV.State)
			mode, sub1, sub2: INTEGER;
			c, c2, m: Rx.Chain;
			o1, o2: Obs;
			even: Even; sq: Square; ten: Ten; sum: SumAcc; cnt: CountAcc;
			seen: Rx.Seen; b: Rx.Batch;
			hold, num, num2: Num; big: Big; tot: Total;
			to: ActorV.Ref
		END;

		Sink = RECORD (ActorV.State) n, sum, done, batches: INTEGER END;

		GetH = RECORD (ActorV.Visitor) o1, o2: Obs; dropped, pushed: LONGINT; res, subs: INTEGER END;
		GetS = RECORD (ActorV.Visitor) s: Sink END;

	VAR
		hosts, sinks: ActorV.Kind; sampleH: Host; sampleS: Sink;

	PROCEDURE (VAR p: Even) Test (IN x: ActorV.Msg): BOOLEAN;
	BEGIN RETURN ~ODD(x(Num).x) END Test;

	PROCEDURE (VAR f: Square) Map (IN x: ActorV.Msg; VAR y: ActorV.Msg);
	BEGIN y(Big).v := x(Num).x * x(Num).x END Map;

	PROCEDURE (VAR f: Ten) Map (IN x: ActorV.Msg; VAR y: ActorV.Msg);
	BEGIN y(Num).x := x(Num).x * 10 END Map;

	PROCEDURE (VAR a: SumAcc) Add (IN x: ActorV.Msg);
	BEGIN INC(a.s, x(Big).v) END Add;

	PROCEDURE (VAR a: SumAcc) Get (VAR y: ActorV.Msg);
	BEGIN y(Total).s := a.s END Get;

	PROCEDURE (VAR a: CountAcc) Add (IN x: ActorV.Msg);
	BEGIN INC(a.n) END Add;

	PROCEDURE (VAR a: CountAcc) Get (VAR y: ActorV.Msg);
	BEGIN y(Total).s := a.n END Get;

	PROCEDURE (VAR a: CountAcc) Reset;
	BEGIN a.n := 0 END Reset;

	PROCEDURE (VAR o: Obs) OnNext (IN x: ActorV.Msg);
		VAR v: INTEGER;
	BEGIN
		WITH x: Num DO v := x.x
		| x: Total DO v := x.s
		| x: Rx.Batch DO v := x.n
		ELSE v := -1
		END;
		IF o.n < LEN(o.v) THEN o.v[o.n] := v END;
		INC(o.n)
	END OnNext;

	PROCEDURE (VAR o: Obs) OnDone;
	BEGIN INC(o.done) END OnDone;

	PROCEDURE (VAR o: Obs) OnError (code: INTEGER);
	BEGIN INC(o.errs); o.code := code END OnError;

	PROCEDURE Build (VAR s: Host; IN self: ActorV.Ref);
		VAR no: INTEGER;
	BEGIN
		Rx.Init(s.c, self, 1, s.num);
		CASE s.mode OF
		| mBasic:
			Rx.Filter(s.c, s.even); Rx.Map(s.c, s.sq, s.num, s.big); Rx.Scan(s.c, s.sum, s.big, s.tot); Rx.Take(s.c, 3)
		| mDistinct: Rx.Distinct(s.c, s.seen)
		| mThrottle: Rx.Throttle(s.c, 300)
		| mDebounce: Rx.Debounce(s.c, 150, s.hold)
		| mBuffer: Rx.Buffer(s.c, 60, 3, s.b)
		| mWindow: Rx.Window(s.c, 60, s.cnt, s.num, s.tot)
		| mDelay: Rx.Delay(s.c, 40, s.b)
		| mMerge:
			Rx.Init(s.c2, self, 2, s.num); Rx.Init(s.m, self, 3, s.num);
			Rx.Filter(s.c, s.even); Rx.Map(s.c2, s.ten, s.num, s.num2);
			no := Rx.Pipe(s.c, s.m); no := Rx.Pipe(s.c2, s.m);
			s.sub1 := Rx.Subscribe(s.m, s.o1);
			RETURN
		| mRelay: Rx.Filter(s.c, s.even); s.sub1 := Rx.ObserveOn(s.c, s.to); RETURN
		| mBench: Rx.Filter(s.c, s.even); Rx.Map(s.c, s.sq, s.num, s.big); Rx.Buffer(s.c, 0, 50, s.b); s.sub1 := Rx.ObserveOn(s.c, s.to); RETURN
		| mUnsub:
		END;
		s.sub1 := Rx.Subscribe(s.c, s.o1); s.sub2 := Rx.Subscribe(s.c, s.o2)
	END Build;

	PROCEDURE (VAR s: Host) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR ok: BOOLEAN;
	BEGIN
		WITH m: Tag DO s.mode := m.mode; s.to := m.to; Build(s, self)
		| m: Num DO
			IF m.ch = 0 THEN ok := Rx.Push(s.c, m) ELSE ok := Rx.Push(s.c2, m) END
		| m: Rx.Tick DO
			IF ~Rx.OnTick(s.c, m) & ~Rx.OnTick(s.c2, m) & ~Rx.OnTick(s.m, m) THEN END
		| m: Ctl DO
			CASE m.op OF
			| cDone: Rx.Complete(s.c)
			| cFail: Rx.Fail(s.c, m.a)
			| cUnsub: ok := Rx.Unsubscribe(s.c, s.sub1)
			END
		| m: Big DO ok := Rx.Push(s.c, m)	(* письмо не того типа *)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Sink) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Num DO INC(s.n); INC(s.sum, m.x)
		| m: Rx.Batch DO INC(s.batches); INC(s.n, m.n)
		| m: Rx.Done DO INC(s.done)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR v: GetH) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: Host DO
			v.o1 := s.o1; v.o2 := s.o2; v.dropped := s.c.dropped; v.pushed := s.c.pushed; v.res := s.c.res;
			v.subs := Rx.Subscribers(s.c);
			IF s.mode = mMerge THEN v.res := s.m.res END
		END
	END Do;

	PROCEDURE (VAR v: GetS) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN v.s := s(Sink) END Do;

	(* --- помощники ------------------------------------------------------------------ *)

	PROCEDURE EnvMut (): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := "RX_MUT";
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

	PROCEDURE WaitMs (ms: INTEGER);
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks() + ms;
		WHILE Services.Ticks() < t DO Drain END;
		Drain
	END WaitMs;

	PROCEDURE NewHost (mode: INTEGER; IN to: ActorV.Ref; OUT r: ActorV.Ref);
		VAR t: Tag; none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); t.mode := mode; t.to := to;
		UnitAssert.True(ActorV.Spawn(hosts, none, r), "хозяин создан");
		UnitAssert.True(ActorV.Tell(r, t), "сборка"); Drain
	END NewHost;

	PROCEDURE Host0 (mode: INTEGER; OUT r: ActorV.Ref);
		VAR none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); NewHost(mode, none, r)
	END Host0;

	PROCEDURE Push (IN r: ActorV.Ref; x, ch: INTEGER);
		VAR m: Num;
	BEGIN
		m.x := x; m.ch := ch; UnitAssert.True(ActorV.Tell(r, m), "письмо принято")
	END Push;

	PROCEDURE Pushes (IN r: ActorV.Ref; IN xs: ARRAY OF INTEGER; n: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO Push(r, xs[i], 0) END;
		Drain
	END Pushes;

	PROCEDURE Ctl0 (IN r: ActorV.Ref; op, a: INTEGER);
		VAR m: Ctl;
	BEGIN
		m.op := op; m.a := a; UnitAssert.True(ActorV.Tell(r, m), "письмо принято"); Drain
	END Ctl0;

	PROCEDURE State (IN r: ActorV.Ref; OUT g: GetH);
	BEGIN
		UnitAssert.True(ActorV.With(r, g), "хозяин жив")
	END State;

	PROCEDURE Seq (IN o: Obs; IN want: ARRAY OF INTEGER; n: INTEGER; IN msg: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		UnitAssert.EqualInt(n, o.n, msg);
		FOR i := 0 TO MIN(n, o.n) - 1 DO UnitAssert.EqualInt(want[i], o.v[i], msg) END
	END Seq;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		Drain;
		Rx.mutations := EnvMut();
		IF hosts = NIL THEN
			ActorV.RegisterKind(sampleH, hosts, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterKind(sampleS, sinks, res); ASSERT(res = ActorV.ok, 101)
		END
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Drain; Rx.mutations := {}
	END Teardown;

	(* --- тесты ---------------------------------------------------------------------- *)

	PROCEDURE TestFilterMapScanTake*;
	(* 1..10: чётные, квадрат (Num -> Big), нарастающая сумма (Big -> Total), три — и конец *)
		VAR r: ActorV.Ref; g: GetH; xs, want: ARRAY 10 OF INTEGER; i: INTEGER;
	BEGIN
		Host0(mBasic, r);
		FOR i := 0 TO 9 DO xs[i] := i + 1 END;
		Pushes(r, xs, 10);
		State(r, g);
		want[0] := 4; want[1] := 20; want[2] := 56;
		Seq(g.o1, want, 3, "суммы квадратов чётных");
		Seq(g.o2, want, 3, "второй подписчик — то же");
		UnitAssert.EqualInt(1, g.o1.done, "Take(3) завершил цепочку");
		UnitAssert.EqualInt(6, SHORT(g.pushed), "после конца Push отвергнут");
		UnitAssert.EqualInt(4, SHORT(g.dropped), "четыре письма после конца")
	END TestFilterMapScanTake;

	PROCEDURE TestTypesChecked*;
		VAR r: ActorV.Ref; g: GetH; c: Rx.Chain; none: ActorV.Ref; n: Num; b: Big; t: Total; sq: Square; w: WithPtr;
	BEGIN
		ActorV.Clear(none);
		Rx.Init(c, none, 1, n); Rx.Map(c, sq, b, t);
		UnitAssert.EqualInt(Rx.badType, c.res, "вход Map не того типа");
		Rx.Init(c, none, 1, w);
		UnitAssert.EqualInt(Rx.hasPointers, c.res, "элемент с указателем");
		Host0(mDistinct, r);
		b.v := 5; UnitAssert.True(ActorV.Tell(r, b), "письмо"); Drain;
		State(r, g);
		UnitAssert.EqualInt(0, g.o1.n, "Push письма не того типа — отвергнут");
		UnitAssert.EqualInt(1, SHORT(g.dropped), "и посчитан")
	END TestTypesChecked;

	PROCEDURE TestDistinct*;
		VAR r: ActorV.Ref; g: GetH; xs, want: ARRAY 8 OF INTEGER;
	BEGIN
		Host0(mDistinct, r);
		xs[0] := 1; xs[1] := 2; xs[2] := 1; xs[3] := 3; xs[4] := 2; xs[5] := 3; xs[6] := 4;
		Pushes(r, xs, 7);
		State(r, g);
		want[0] := 1; want[1] := 2; want[2] := 3; want[3] := 4;
		Seq(g.o1, want, 4, "без повторов")
	END TestDistinct;

	PROCEDURE TestThrottle*;
		VAR r: ActorV.Ref; g: GetH; xs, want: ARRAY 4 OF INTEGER;
	BEGIN
		Host0(mThrottle, r);
		xs[0] := 1; xs[1] := 2; xs[2] := 3; Pushes(r, xs, 3);
		WaitMs(350); xs[0] := 4; Pushes(r, xs, 1);
		State(r, g);
		want[0] := 1; want[1] := 4;
		Seq(g.o1, want, 2, "первый, затем после паузы")
	END TestThrottle;

	PROCEDURE TestDebounce*;
	(* 1, через 90 мс 2, через 90 мс 3: при паузе 150 мс ничего до тишины,
	   затем одно 3 *)
		VAR r: ActorV.Ref; g: GetH; xs, want: ARRAY 4 OF INTEGER;
	BEGIN
		Host0(mDebounce, r);
		xs[0] := 1; Pushes(r, xs, 1); WaitMs(90);
		xs[0] := 2; Pushes(r, xs, 1); WaitMs(90);
		State(r, g);
		UnitAssert.EqualInt(0, g.o1.n, "пока элементы идут чаще паузы — тишина");
		xs[0] := 3; Pushes(r, xs, 1); WaitMs(300);
		State(r, g);
		want[0] := 3;
		Seq(g.o1, want, 1, "один, последний")
	END TestDebounce;

	PROCEDURE TestBufferCountTimeAndDone*;
		VAR r: ActorV.Ref; g: GetH; xs, want: ARRAY 8 OF INTEGER; i: INTEGER;
	BEGIN
		Host0(mBuffer, r);
		FOR i := 0 TO 6 DO xs[i] := i + 1 END;
		Pushes(r, xs, 7);
		State(r, g);
		want[0] := 3; want[1] := 3; want[2] := 1; want[3] := 1;
		Seq(g.o1, want, 2, "две полные пачки сразу");
		WaitMs(150); State(r, g);
		Seq(g.o1, want, 3, "остаток — по сроку");
		Pushes(r, xs, 1); Ctl0(r, cDone, 0);
		State(r, g);
		Seq(g.o1, want, 4, "Done сбрасывает начатую пачку");
		UnitAssert.EqualInt(1, g.o1.done, "и завершает")
	END TestBufferCountTimeAndDone;

	PROCEDURE TestWindow*;
		VAR r: ActorV.Ref; g: GetH; xs, want: ARRAY 4 OF INTEGER;
	BEGIN
		Host0(mWindow, r);
		xs[0] := 1; xs[1] := 2; xs[2] := 3; Pushes(r, xs, 3);
		WaitMs(150);
		Pushes(r, xs, 2); WaitMs(150);
		State(r, g);
		want[0] := 3; want[1] := 2;
		Seq(g.o1, want, 2, "счёт по окнам")
	END TestWindow;

	PROCEDURE TestDelayKeepsOrder*;
		VAR r: ActorV.Ref; g: GetH; xs, want: ARRAY 4 OF INTEGER;
	BEGIN
		Host0(mDelay, r);
		xs[0] := 1; xs[1] := 2; xs[2] := 3; Pushes(r, xs, 3);
		State(r, g);
		UnitAssert.EqualInt(0, g.o1.n, "сразу — ничего");
		WaitMs(200); State(r, g);
		want[0] := 1; want[1] := 2; want[2] := 3;
		Seq(g.o1, want, 3, "все, в порядке прихода")
	END TestDelayKeepsOrder;

	PROCEDURE TestMergeInOneActor*;
		VAR r: ActorV.Ref; g: GetH; want: ARRAY 8 OF INTEGER;
	BEGIN
		Host0(mMerge, r);
		Push(r, 1, 0); Push(r, 2, 0); Push(r, 3, 1); Push(r, 4, 0); Push(r, 5, 1); Drain;
		State(r, g);
		UnitAssert.EqualInt(Rx.ok, g.res, "сборка");
		want[0] := 2; want[1] := 30; want[2] := 4; want[3] := 50;
		Seq(g.o1, want, 4, "обе цепочки в одну, порядок писем")
	END TestMergeInOneActor;

	PROCEDURE TestObserveOnLetters*;
		VAR r, s: ActorV.Ref; gs: GetS; none: ActorV.Ref; i: INTEGER;
	BEGIN
		ActorV.Clear(none); UnitAssert.True(ActorV.Spawn(sinks, none, s), "приёмник");
		NewHost(mRelay, s, r);
		FOR i := 1 TO 10 DO Push(r, i, 0) END; Drain;
		Ctl0(r, cDone, 0);
		UnitAssert.True(ActorV.With(s, gs), "приёмник жив");
		UnitAssert.EqualInt(5, gs.s.n, "чётные дошли письмами");
		UnitAssert.EqualInt(30, gs.s.sum, "их сумма");
		UnitAssert.EqualInt(1, gs.s.done, "конец — письмом Done")
	END TestObserveOnLetters;

	PROCEDURE TestUnsubscribeByNumber*;
		VAR r: ActorV.Ref; g: GetH; xs: ARRAY 2 OF INTEGER;
	BEGIN
		Host0(mUnsub, r);
		xs[0] := 7; Pushes(r, xs, 1);
		Ctl0(r, cUnsub, 0);
		Pushes(r, xs, 1);
		State(r, g);
		UnitAssert.EqualInt(1, g.subs, "подписчик один");
		UnitAssert.EqualInt(1, g.o1.n, "отписанный получил только до отписки");
		UnitAssert.EqualInt(2, g.o2.n, "второй — оба");
		Ctl0(r, cFail, 42); State(r, g);
		UnitAssert.EqualInt(1, g.o2.errs, "ошибка — OnError");
		UnitAssert.EqualInt(42, g.o2.code, "с кодом");
		UnitAssert.EqualInt(0, g.o1.errs, "отписанному — нет")
	END TestUnsubscribeByNumber;

	PROCEDURE TestNoAllocations*;
	(* Filter, Map, Buffer по числу, ObserveOn письмами приёмнику: 20 000 элементов *)
		VAR r, s: ActorV.Ref; gs: GetS; none: ActorV.Ref; i: INTEGER; a0, a1: LONGINT;
	BEGIN
		ActorV.Clear(none); UnitAssert.True(ActorV.Spawn(sinks, none, s), "приёмник");
		NewHost(mBench, s, r);
		FOR i := 1 TO 22000 DO
			IF i = 2001 THEN Drain; a0 := Kernel.AllocCount() END;
			Push(r, i, 0); IF i MOD 100 = 0 THEN Drain END
		END;
		Drain; a1 := Kernel.AllocCount();
		UnitAssert.True(ActorV.With(s, gs), "приёмник жив");
		UnitAssert.EqualInt(11000, gs.s.n, "все чётные");
		UnitAssert.EqualInt(220, gs.s.batches, "пачками по 50");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "ноль выделений на 20 000 элементов")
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
	(** Замер: элементов в секунду — цепочка Filter→Map→Scan вызовом Push (без
		писем); то же письмами актору; граница ObserveOn пачками по 50. *)
		CONST n = 5000000; nm = 1000000;
		VAR c: Rx.Chain; o: Obs; none, r, s: ActorV.Ref; ev: Even; sq: Square; sum: SumAcc; num: Num; big: Big; tot: Total;
			i, no: INTEGER; t0, a0: LONGINT; ok: BOOLEAN; sa: ARRAY 32 OF CHAR;
	BEGIN
		Setup; ActorV.Clear(none);
		Rx.Init(c, none, 1, num); Rx.Filter(c, ev); Rx.Map(c, sq, num, big); Rx.Scan(c, sum, big, tot);
		no := Rx.Subscribe(c, o);
		Console.WriteStr("RX bench"); a0 := Kernel.AllocCount();
		t0 := Kernel.Time(); FOR i := 1 TO n DO num.x := i; ok := Rx.Push(c, num) END; PerSec("push", t0, n);
		UnitAssert.True(ActorV.Spawn(sinks, none, s), "приёмник");
		NewHost(mBench, s, r);
		t0 := Kernel.Time(); FOR i := 1 TO nm DO num.x := i; num.ch := 0; ok := ActorV.Tell(r, num); IF i MOD 1000 = 0 THEN Drain END END;
		Drain; PerSec("lettersBuffer50Relay", t0, nm);
		Strings.IntToString(Kernel.AllocCount() - a0, sa); Console.WriteStr(" allocs="); Console.WriteStr(sa); Console.WriteLn
	END Bench;

END Actor_devRx.

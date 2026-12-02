MODULE Actor_devVWindow;
(** Тесты окон по ключу ActorVWindow (П5 раздела 5а, ADR 0057): счёт событий
	по ключу за окно на виртуальных акторах, окна встык и скользящие,
	опоздавшие, пустые окна, напоминания ActorVRemind на конец окна,
	контрольная точка и подъём после падения. Часы — свои (FakeClock).
	SYSTEM — для переменной среды VWIN_MUT (порча ActorVWindow.mutations). *)

	IMPORT SYSTEM, Kernel, Console, Strings, Libc := LinLibc,
		ActorV, VG := ActorVGrain, VR := ActorVRemind, VW := ActorVWindow, UnitAssert;

	CONST maxRes = 64;

	TYPE
		Ev = RECORD (ActorV.Msg) t, v: LONGINT END;

		Counter = RECORD (VG.State) w: VW.Windows END;
		Sink = RECORD (VG.State)
			n, dups: INTEGER;
			key, end, count, sum: ARRAY maxRes OF LONGINT
		END;
		GetSink = RECORD (ActorV.Visitor) s: Sink END;
		GetCnt = RECORD (ActorV.Visitor) w: VW.Windows END;

		FakeClock = POINTER TO RECORD (VR.Clock) t: LONGINT END;

		Batch = POINTER TO ARRAY OF BYTE;
		MemLog = POINTER TO RECORD (VG.Log)
			b: ARRAY 512 OF Batch; len: ARRAY 512 OF INTEGER; n, base: INTEGER
		END;

	VAR
		cnts, sinks: VG.Kind; st, rs: VG.MemStore; ml: MemLog; clock: FakeClock;
		sampleC: Counter; sampleS: Sink; noTemp: VG.NoTemp;
		size, slide: INTEGER; sink: VG.Id; nextKey: LONGINT;

	PROCEDURE (c: FakeClock) Now (): LONGINT;
	BEGIN RETURN c.t END Now;

	PROCEDURE (VAR s: Counter) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR ok: BOOLEAN; n: INTEGER;
	BEGIN
		WITH m: Ev DO
			IF s.w.size = 0 THEN VW.Init(s.w, size, slide) END;
			ok := VW.Add(s.w, m.t, m.v); ok := VW.Arm(s.w, self, 1)
		| m: VR.Reminder DO n := VW.Due(s.w, self, sink, 1)
		ELSE
		END
	END Handle;

	PROCEDURE (VAR s: Sink) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR i: INTEGER;
	BEGIN
		WITH m: VW.Result DO
			i := 0; WHILE (i < s.n) & ~((s.key[i] = m.key) & (s.end[i] = m.end)) DO INC(i) END;
			IF i < s.n THEN INC(s.dups)	(* хотя бы раз: повтор окна отсекается по (ключ, конец) *)
			ELSIF s.n < maxRes THEN
				s.key[i] := m.key; s.end[i] := m.end; s.count[i] := m.count; s.sum[i] := m.sum; INC(s.n)
			END
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: GetSink) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN v.s := s(Sink) END Do;

	PROCEDURE (VAR v: GetCnt) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN v.w := s(Counter).w END Do;

	PROCEDURE (l: MemLog) Append (IN b: ARRAY OF BYTE; len: INTEGER; OUT seq: LONGINT): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF l.n = LEN(l.b) THEN RETURN FALSE END;
		NEW(l.b[l.n], len); FOR i := 0 TO len - 1 DO l.b[l.n][i] := b[i] END; l.len[l.n] := len;
		INC(l.n); seq := l.n;
		RETURN TRUE
	END Append;

	PROCEDURE (l: MemLog) Read (r: VG.LogReader): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := l.base;
		WHILE (i < l.n) & r.Batch(i + 1, l.b[i]^, l.len[i]) DO INC(i) END;
		RETURN TRUE
	END Read;

	PROCEDURE (l: MemLog) Trim (upto: LONGINT): BOOLEAN;
	BEGIN
		IF upto > l.base THEN l.base := SHORT(upto) END;
		RETURN TRUE
	END Trim;

	(* --- помощники ------------------------------------------------------------------ *)

	PROCEDURE EnvMut (): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := "VWIN_MUT";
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
		REPEAT n := ActorV.Run(-1) UNTIL ActorV.Ready() = 0
	END Drain;

	PROCEDURE Pass;
	(* проход узла: письма, пачка, напоминания, их письма, пачка *)
		VAR n: INTEGER; ok: BOOLEAN;
	BEGIN
		Drain; ok := VG.Flush(); n := VR.Fire(-1); Drain; ok := VG.Flush()
	END Pass;

	PROCEDURE At (t: LONGINT);
	(* часы узла := t, проход *)
	BEGIN
		clock.t := t; Pass
	END At;

	PROCEDURE Key (OUT id: VG.Id);
	BEGIN
		INC(nextKey); VG.IdOf(cnts, nextKey, id)
	END Key;

	PROCEDURE Send (IN id: VG.Id; t, v: LONGINT);
		VAR e: Ev;
	BEGIN
		e.t := t; e.v := v; UnitAssert.True(VG.Tell(id, e), "событие")
	END Send;

	PROCEDURE SinkOf (OUT s: Sink);
		VAR g: GetSink;
	BEGIN
		IF ~VG.With(sink, g) THEN g.s.n := 0; g.s.dups := 0 END;
		s := g.s
	END SinkOf;

	PROCEDURE Find (IN s: Sink; key, end: LONGINT; OUT count, sum: LONGINT): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		count := -1; sum := -1;
		FOR i := 0 TO s.n - 1 DO
			IF (s.key[i] = key) & (s.end[i] = end) THEN count := s.count[i]; sum := s.sum[i]; RETURN TRUE END
		END;
		RETURN FALSE
	END Find;

	PROCEDURE Expect (key, end, count, sum: LONGINT; IN msg: ARRAY OF CHAR);
		VAR s: Sink; c, m: LONGINT;
	BEGIN
		SinkOf(s);
		UnitAssert.True(Find(s, key, end, c, m), msg);
		UnitAssert.EqualInt(count, c, msg); UnitAssert.EqualInt(sum, m, msg)
	END Expect;

	PROCEDURE Windows (IN id: VG.Id; OUT w: VW.Windows);
		VAR g: GetCnt;
	BEGIN
		UnitAssert.True(VG.With(id, g), "актор ключа поднят"); w := g.w
	END Windows;

	PROCEDURE NewSink;
	BEGIN
		INC(nextKey); VG.IdOf(sinks, nextKey, sink)
	END NewSink;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		Drain;
		VW.mutations := EnvMut();
		IF cnts = NIL THEN
			st := VG.NewMemStore(); rs := VG.NewMemStore(); NEW(ml); NEW(clock);
			VG.RegisterKind("wcnt", sampleC, noTemp, st, cnts, res); ASSERT(res = VG.ok, 100);
			VG.RegisterKind("wsink", sampleS, noTemp, NIL, sinks, res); ASSERT(res = VG.ok, 101);
			VG.SetIdle(cnts, 0); VG.SetIdle(sinks, 0);
			VR.SetWheel(10, 8);
			nextKey := 100
		END;
		VG.SetLog(ml);
		VR.Abandon; rs := VG.NewMemStore(); clock.t := 1000; VR.Open(rs, clock);
		size := 100; slide := 100; NewSink
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Pass; VW.mutations := {}
	END Teardown;

	(* --- тесты ---------------------------------------------------------------------- *)

	PROCEDURE TestTumblingCountPerKey*;
		VAR a, b: VG.Id; s: Sink; w: VW.Windows;
	BEGIN
		clock.t := 1000; Key(a); Key(b);
		Send(a, 1000, 1); Send(a, 1010, 1); Send(a, 1050, 1); Send(b, 1020, 5); Send(a, 1120, 1);
		Pass;
		SinkOf(s); UnitAssert.EqualInt(0, s.n, "до конца окна — ничего");
		At(1100);
		Expect(a.key, 1100, 3, 3, "A: три события в [1000, 1100)");
		Expect(b.key, 1100, 1, 5, "B: одно");
		SinkOf(s); UnitAssert.EqualInt(2, s.n, "по окну на ключ");
		At(1200);
		Expect(a.key, 1200, 1, 1, "A: окно [1100, 1200)");
		SinkOf(s); UnitAssert.EqualInt(3, s.n, "три окна");
		Windows(a, w);
		UnitAssert.EqualInt(0, SHORT(VW.NextEnd(w)), "у A ждать нечего: доли освобождены")
	END TestTumblingCountPerKey;

	PROCEDURE TestSlidingWindows*;
	(* окно 300, шаг 100: события 1000 (1), 1150 (2), 1250 (4) *)
		VAR a: VG.Id; s: Sink;
	BEGIN
		size := 300; slide := 100; clock.t := 1000; Key(a);
		Send(a, 1000, 1); Send(a, 1150, 2); Send(a, 1250, 4); Pass;
		At(1100); At(1200); At(1300); At(1400); At(1500); At(1600);
		Expect(a.key, 1100, 1, 1, "[800, 1100)");
		Expect(a.key, 1200, 2, 3, "[900, 1200)");
		Expect(a.key, 1300, 3, 7, "[1000, 1300)");
		Expect(a.key, 1400, 2, 6, "[1100, 1400)");
		Expect(a.key, 1500, 1, 4, "[1200, 1500)");
		SinkOf(s); UnitAssert.EqualInt(5, s.n, "пять окон, шестое пустое")
	END TestSlidingWindows;

	PROCEDURE TestLateEventDropped*;
		VAR a: VG.Id; s: Sink; w: VW.Windows;
	BEGIN
		clock.t := 1000; Key(a);
		Send(a, 1000, 1); Pass; At(1100);
		Send(a, 1050, 100); Send(a, 1150, 1); Pass;
		Windows(a, w); UnitAssert.EqualInt(1, SHORT(w.late), "событие ушедшего окна — опоздавшее");
		At(1200);
		Expect(a.key, 1100, 1, 1, "первое окно");
		Expect(a.key, 1200, 1, 1, "второе — без опоздавшего");
		SinkOf(s); UnitAssert.EqualInt(2, s.n, "два окна")
	END TestLateEventDropped;

	PROCEDURE TestEmptyWindowsSkipped*;
		VAR a: VG.Id; s: Sink;
	BEGIN
		clock.t := 1000; Key(a);
		Send(a, 1000, 1); Send(a, 1500, 1); Pass;
		At(1600);
		SinkOf(s); UnitAssert.EqualInt(2, s.n, "два окна с данными, пустые не уходят");
		Expect(a.key, 1600, 1, 1, "окно [1500, 1600)")
	END TestEmptyWindowsSkipped;

	PROCEDURE TestOverflowKeepsPending*;
	(* событие на кольцо дальше (тот же слот доли) не затирает ждущую долю *)
		VAR a: VG.Id; w: VW.Windows;
	BEGIN
		clock.t := 1000; Key(a);
		Send(a, 1000, 1); Send(a, 1000 + VW.maxPanes * 100, 9); Pass;
		Windows(a, w); UnitAssert.EqualInt(1, SHORT(w.overflow), "дальше кольца — overflow");
		At(1100);
		Expect(a.key, 1100, 1, 1, "ждущая доля цела")
	END TestOverflowKeepsPending;

	PROCEDURE TestReminderRearmed*;
	(* второе окно уходит по новому напоминанию, без нового события *)
		VAR a: VG.Id; s: Sink;
	BEGIN
		clock.t := 1000; Key(a);
		Send(a, 1000, 1); Send(a, 1150, 1); Pass;
		At(1100); SinkOf(s); UnitAssert.EqualInt(1, s.n, "первое окно");
		At(1200); SinkOf(s); UnitAssert.EqualInt(2, s.n, "второе — по напоминанию")
	END TestReminderRearmed;

	PROCEDURE TestCheckpointAndRecover*;
	(* контрольная точка посреди окна, ещё события, падение: подъём из снимка и
	   хвоста журнала, напоминание из хранилища — окно полное, без повторов *)
		VAR a, b: VG.Id; s: Sink; res: INTEGER;
	BEGIN
		clock.t := 1000; Key(a); Key(b);
		Send(a, 1000, 1); Send(a, 1010, 2); Pass;
		UnitAssert.True(VG.Checkpoint(), "контрольная точка");
		Send(a, 1050, 4); Send(b, 1060, 8); Pass;
		VG.Abandon; VR.Abandon; VR.Open(rs, clock); VG.Recover(res);
		UnitAssert.EqualInt(VG.ok, res, "Recover");
		At(1100);
		Expect(a.key, 1100, 3, 7, "A: снимок (2) + хвост журнала (1)");
		Expect(b.key, 1100, 1, 8, "B: из журнала");
		SinkOf(s); UnitAssert.EqualInt(2, s.n, "два окна"); UnitAssert.EqualInt(0, s.dups, "без повторов")
	END TestCheckpointAndRecover;

	PROCEDURE TestNoAllocations*;
	(* окна 10 ключей, 100 проходов по 100 событий: ни одного объекта кучи
	   (журнал выключен: MemLog теста копирует записи в кучу) *)
		VAR ids: ARRAY 10 OF VG.Id; i, j: INTEGER; a0, a1: LONGINT; s: Sink;
	BEGIN
		VG.SetLog(NIL);
		clock.t := 1000; FOR i := 0 TO 9 DO Key(ids[i]) END;
		FOR j := 0 TO 119 DO
			IF j = 20 THEN a0 := Kernel.AllocCount() END;
			FOR i := 0 TO 99 DO Send(ids[i MOD 10], clock.t + i, 1) END;
			At(clock.t + 100)
		END;
		a1 := Kernel.AllocCount();
		SinkOf(s); UnitAssert.True(s.dups >= 0, "приёмник жив");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "ноль выделений на 10 000 событий и 1000 окон");
		VG.SetLog(ml)
	END TestNoAllocations;

	(* --- замер ---------------------------------------------------------------------- *)

	PROCEDURE Bench*;
	(** Замер: событий в секунду в окна по ключу (10 000 ключей, окно 100 мс
		встык; без журнала и с журналом в памяти), окон в секунду. *)
		CONST keys = 10000; rounds = 50; per = 20000;
		VAR i, j: INTEGER; t0, a0, dt: LONGINT; id: VG.Id; sa: ARRAY 32 OF CHAR;
	BEGIN
		Setup; VG.SetLog(NIL); VG.SetIdle(sinks, 0);
		Console.WriteStr("VWIN bench");
		a0 := Kernel.AllocCount(); t0 := Kernel.Time();
		FOR j := 1 TO rounds DO
			FOR i := 0 TO per - 1 DO VG.IdOf(cnts, 1000000 + i MOD keys, id); Send(id, clock.t + i MOD 100, 1); IF i MOD 1000 = 0 THEN Drain END END;
			At(clock.t + 100)
		END;
		dt := Kernel.Time() - t0; IF dt = 0 THEN dt := 1 END;
		Strings.IntToString(rounds * per * 1000 DIV dt, sa); Console.WriteStr(" eventsPerSec="); Console.WriteStr(sa);
		Strings.IntToString(rounds * keys * 1000 DIV dt, sa); Console.WriteStr(" windowsPerSec="); Console.WriteStr(sa);
		Strings.IntToString(Kernel.AllocCount() - a0, sa); Console.WriteStr(" allocs="); Console.WriteStr(sa);
		VG.SetLog(ml); t0 := Kernel.Time();
		FOR j := 1 TO 10 DO
			FOR i := 0 TO per - 1 DO VG.IdOf(cnts, 2000000 + i MOD keys, id); Send(id, clock.t + i MOD 100, 1); IF i MOD 1000 = 0 THEN Drain END END;
			At(clock.t + 100)
		END;
		dt := Kernel.Time() - t0; IF dt = 0 THEN dt := 1 END;
		Strings.IntToString(10 * per * 1000 DIV dt, sa); Console.WriteStr(" journaledEventsPerSec="); Console.WriteStr(sa);
		Console.WriteLn
	END Bench;

END Actor_devVWindow.

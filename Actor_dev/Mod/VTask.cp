MODULE Actor_devVTask;
(** Тесты актор-задач ActorVTask (ADR 0091): ожидание письма, тайм-ауты, Ask без остановки остальных задач, остановка,
	трап, ответ на запрос, многонитевой режим. *)

	IMPORT Kernel, Services, Tasks, ActorV, VT := ActorVTask, UnitAssert;

	TYPE
		Num = RECORD (ActorV.Msg) x: INTEGER END;
		Ans = RECORD (ActorV.Msg) x: INTEGER END;

		(* Суммирует письма Num; x = 0 кончает *)
		Summer = POINTER TO RECORD (VT.Task) sum, n, bad, last, res: INTEGER; done: BOOLEAN END;
		(* Спрашивает Num и ждёт Ans или Num в ответ *)
		Asker = POINTER TO RECORD (VT.Task)
			to: ActorV.Ref; ms, res, got, tail: INTEGER; wantNum, done: BOOLEAN; afterAsk: BOOLEAN
		END;
		(* Отвечает 2x на запросы *)
		Echo = POINTER TO RECORD (VT.Task) served: INTEGER; done: BOOLEAN END;
		(* Ждёт без срока; кончается по stopped *)
		Idle = POINTER TO RECORD (VT.Task) res: INTEGER; done: BOOLEAN END;
		Waiter = POINTER TO RECORD (VT.Task) res, res0: INTEGER; done: BOOLEAN; ms: INTEGER END;
		Crasher = POINTER TO RECORD (VT.Task) END;
		Counter = POINTER TO RECORD (Tasks.Task) n: INTEGER; quit: BOOLEAN END;

	VAR
		none: ActorV.Ref;

	PROCEDURE (t: Summer) Main-;
		VAR n: Num; r: INTEGER;
	BEGIN
		LOOP
			r := t.Wait(2000);
			IF r # VT.ok THEN t.res := r; EXIT END;
			IF t.Get(n) THEN
				IF n.x = 0 THEN EXIT END;
				INC(t.sum, n.x); INC(t.n);
				IF n.x # t.last + 1 THEN INC(t.bad) END;
				t.last := n.x
			END
		END;
		t.done := TRUE
	END Main;

	PROCEDURE (t: Asker) Main-;
		VAR q, n: Num; a: Ans; r: INTEGER;
	BEGIN
		q.x := 21;
		IF t.wantNum THEN t.res := t.Ask(t.to, q, t.ms, n); t.got := n.x
		ELSE t.res := t.Ask(t.to, q, t.ms, a); t.got := a.x
		END;
		IF t.afterAsk THEN
			r := t.Wait(500);
			IF (r = VT.ok) & t.Get(n) THEN t.tail := n.x END
		END;
		t.done := TRUE
	END Main;

	PROCEDURE (t: Echo) Main-;
		VAR n: Num; a: Ans; r: INTEGER;
	BEGIN
		LOOP
			r := t.Wait(-1);
			IF r # VT.ok THEN EXIT END;
			IF t.Get(n) & (t.RequestId() # 0) THEN a.x := 2 * n.x; IF t.Reply(a) THEN INC(t.served) END END
		END;
		t.done := TRUE
	END Main;

	PROCEDURE (t: Idle) Main-;
	BEGIN
		REPEAT t.res := t.Wait(-1) UNTIL t.res # VT.ok;
		t.done := TRUE
	END Main;

	PROCEDURE (t: Waiter) Main-;
	BEGIN
		t.res0 := t.Wait(0);
		t.res := t.Wait(t.ms); t.done := TRUE
	END Main;

	PROCEDURE (t: Crasher) Main-;
		VAR r: INTEGER;
	BEGIN
		r := t.Wait(20);
		HALT(77)
	END Main;

	PROCEDURE (c: Counter) Run*;
	BEGIN
		WHILE ~c.quit DO INC(c.n); Tasks.Sleep(1) END
	END Run;

	(* ---- вспомогательное ---- *)

	PROCEDURE Spin;
	BEGIN
		IF ActorV.Workers() = 0 THEN IF ActorV.Drain() >= 0 THEN END END;
		Services.actionHook.Step
	END Spin;

	PROCEDURE Settle (ms: INTEGER);
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks() + ms;
		WHILE Services.Ticks() < t DO Spin END
	END Settle;

	PROCEDURE Fresh (): INTEGER;
	BEGIN
		RETURN Tasks.Count()
	END Fresh;

	PROCEDURE StartTask (t: VT.Task; cap: INTEGER);
	BEGIN
		UnitAssert.True(VT.Start(t, none, cap), "задача пущена")
	END StartTask;

	PROCEDURE Setup*;
	BEGIN
		ActorV.Clear(none); Settle(5)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Settle(20)
	END Teardown;

	PROCEDURE SendNums (to: ActorV.Ref; n: INTEGER);
		VAR i: INTEGER; m: Num;
	BEGIN
		FOR i := 1 TO n DO m.x := i; UnitAssert.True(ActorV.Tell(to, m), "принято") END;
		m.x := 0; UnitAssert.True(ActorV.Tell(to, m), "конец")
	END SendNums;

	(* ---- тесты ---- *)

	PROCEDURE TestWaitGetsLettersInOrder*;
		VAR s: Summer; r: ActorV.Ref; t: LONGINT;
	BEGIN
		NEW(s); StartTask(s, 64); s.Self(r);
		SendNums(r, 50);
		t := Services.Ticks() + 3000; WHILE ~s.done & (Services.Ticks() < t) DO Spin END;
		UnitAssert.True(s.done, "задача дошла до конца");
		UnitAssert.EqualInt(1275, s.sum, "сумма");
		UnitAssert.EqualInt(50, s.n, "число писем");
		UnitAssert.EqualInt(0, s.bad, "порядок");
		Settle(30);
		UnitAssert.True(~ActorV.Alive(r), "ящик остановлен после Main")
	END TestWaitGetsLettersInOrder;

	PROCEDURE TestWaitTimesOut*;
		VAR w: Waiter; t0, t: LONGINT;
	BEGIN
		NEW(w); w.ms := 60; StartTask(w, 8); t0 := Services.Ticks();
		t := t0 + 3000; WHILE ~w.done & (Services.Ticks() < t) DO Spin END;
		UnitAssert.True(w.done, "Wait вернулся");
		UnitAssert.EqualInt(VT.timeout, w.res0, "Wait(0) без письма — сразу timeout");
		UnitAssert.EqualInt(VT.timeout, w.res, "Wait(60) — timeout");
		UnitAssert.True(Services.Ticks() - t0 >= 55, "не раньше срока")
	END TestWaitTimesOut;

	PROCEDURE TestAskGetsAnswer*;
		VAR e: Echo; a: Asker; er: ActorV.Ref; t: LONGINT;
	BEGIN
		NEW(e); StartTask(e, 8); e.Self(er);
		NEW(a); a.to := er; a.ms := 1000; StartTask(a, 8);
		t := Services.Ticks() + 3000; WHILE ~a.done & (Services.Ticks() < t) DO Spin END;
		UnitAssert.True(a.done, "Ask вернулся");
		UnitAssert.EqualInt(VT.ok, a.res, "ответ получен");
		UnitAssert.EqualInt(42, a.got, "ответ — 2x");
		UnitAssert.EqualInt(1, e.served, "Reply из задачи принят");
		UnitAssert.True(VT.Stop(er), "эхо остановлено")
	END TestAskGetsAnswer;

	PROCEDURE TestAskTimesOut*;
		VAR idle: Idle; a: Asker; ir: ActorV.Ref; t: LONGINT;
	BEGIN
		NEW(idle); StartTask(idle, 8); idle.Self(ir);	(* письма берёт, но не отвечает *)
		NEW(a); a.to := ir; a.ms := 50; StartTask(a, 8);
		t := Services.Ticks() + 3000; WHILE ~a.done & (Services.Ticks() < t) DO Spin END;
		UnitAssert.EqualInt(VT.timeout, a.res, "тайм-аут");
		UnitAssert.True(VT.Stop(ir), "остановлено")
	END TestAskTimesOut;

	PROCEDURE TestAskWrongTypeIsReported*;
		VAR e: Echo; a: Asker; er: ActorV.Ref; t: LONGINT;
	BEGIN
		NEW(e); StartTask(e, 8); e.Self(er);
		NEW(a); a.to := er; a.ms := 1000; a.wantNum := TRUE; StartTask(a, 8);
		t := Services.Ticks() + 3000; WHILE ~a.done & (Services.Ticks() < t) DO Spin END;
		UnitAssert.EqualInt(VT.wrongType, a.res, "ответ Ans, а ждали Num");
		UnitAssert.True(VT.Stop(er), "эхо остановлено")
	END TestAskWrongTypeIsReported;

	PROCEDURE TestAskDoesNotBlockOtherTasks*;
		VAR idle: Idle; a: Asker; c: Counter; ir: ActorV.Ref; n0: INTEGER; t: LONGINT;
	BEGIN
		NEW(idle); StartTask(idle, 8); idle.Self(ir);
		NEW(c); Tasks.Start(c);
		NEW(a); a.to := ir; a.ms := 400; StartTask(a, 8);
		Settle(150);
		UnitAssert.True(~a.done, "Ask ещё ждёт");
		UnitAssert.True(c.n >= 5, "соседняя задача шла всё это время");
		n0 := c.n; Settle(50);
		UnitAssert.True(c.n > n0, "и продолжает");
		t := Services.Ticks() + 3000; WHILE ~a.done & (Services.Ticks() < t) DO Spin END;
		UnitAssert.EqualInt(VT.timeout, a.res, "тайм-аут");
		c.quit := TRUE; Settle(20);
		UnitAssert.True(VT.Stop(ir), "остановлено")
	END TestAskDoesNotBlockOtherTasks;

	PROCEDURE TestLettersDuringAskWaitForWait*;
		VAR e: Echo; a: Asker; er, ar: ActorV.Ref; m: Num; t: LONGINT;
	BEGIN
		NEW(e); StartTask(e, 8); e.Self(er);
		NEW(a); a.to := er; a.ms := 1000; a.afterAsk := TRUE; StartTask(a, 8); a.Self(ar);
		m.x := 7; UnitAssert.True(ActorV.Tell(ar, m), "письмо до Ask");
		t := Services.Ticks() + 3000; WHILE ~a.done & (Services.Ticks() < t) DO Spin END;
		UnitAssert.EqualInt(VT.ok, a.res, "ответ");
		UnitAssert.EqualInt(7, a.tail, "письмо дошло в Wait после Ask");
		UnitAssert.True(VT.Stop(er), "эхо остановлено")
	END TestLettersDuringAskWaitForWait;

	PROCEDURE TestStopEndsWait*;
		VAR idle: Idle; ir: ActorV.Ref; t: LONGINT;
	BEGIN
		NEW(idle); StartTask(idle, 8); idle.Self(ir); Settle(20);
		UnitAssert.True(~idle.done, "ждёт");
		UnitAssert.True(VT.Stop(ir), "Stop принят");
		t := Services.Ticks() + 3000; WHILE ~idle.done & (Services.Ticks() < t) DO Spin END;
		UnitAssert.True(idle.done, "Main кончилась");
		UnitAssert.EqualInt(VT.stopped, idle.res, "Wait вернул stopped");
		UnitAssert.True(idle.Stopped(), "Stopped")
	END TestStopEndsWait;

	PROCEDURE TestTrapInMainStopsTheBox*;
		VAR c: Crasher; r: ActorV.Ref; n0: INTEGER;
	BEGIN
		n0 := Fresh();
		NEW(c); StartTask(c, 8); c.Self(r);
		UnitAssert.True(ActorV.Alive(r), "ящик жив");
		Settle(150);
		UnitAssert.True(~ActorV.Alive(r), "после трапа ящик остановлен");
		UnitAssert.EqualInt(n0, Fresh(), "задача ушла из Tasks")
	END TestTrapInMainStopsTheBox;

	PROCEDURE TestFullMailboxDropsAndCounts*;
		VAR s: Summer; r: ActorV.Ref; m: Num; i: INTEGER;
	BEGIN
		NEW(s); StartTask(s, 4); s.Self(r);
		FOR i := 1 TO 10 DO m.x := i; UnitAssert.True(ActorV.Tell(r, m), "принято ящиком-ячейкой") END;
		IF ActorV.Drain() >= 0 THEN END;
		UnitAssert.EqualInt(6, s.Dropped(), "в кольцо влезло четыре, шесть отброшено");
		Settle(30);
		m.x := 0; UnitAssert.True(ActorV.Tell(r, m), "конец");
		Settle(100);
		UnitAssert.True(s.done, "задача кончилась")
	END TestFullMailboxDropsAndCounts;

	PROCEDURE TestWorkerThreadsDeliverToTask*;
		VAR s: Summer; r: ActorV.Ref; t: LONGINT;
	BEGIN
		UnitAssert.True(ActorV.StartWorkers(2), "нити запущены");
		NEW(s); StartTask(s, 64); s.Self(r);
		Settle(30);	(* задача уже ждёт в Wait: будить её должен опрос главной нити *)
		SendNums(r, 50);
		t := Services.Ticks() + 5000; WHILE ~s.done & (Services.Ticks() < t) DO Spin END;
		UnitAssert.True(s.done, "задача дошла до конца");
		UnitAssert.EqualInt(1275, s.sum, "сумма");
		UnitAssert.EqualInt(0, s.bad, "порядок");
		ActorV.StopWorkers
	END TestWorkerThreadsDeliverToTask;

END Actor_devVTask.

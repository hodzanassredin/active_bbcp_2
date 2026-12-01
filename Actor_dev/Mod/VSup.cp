MODULE Actor_devVSup;
(** Тесты надзора ActorV (пункт 6а docs/vactors-plan.md, ADR 0052): остановка
	родителя ждёт детей, oneForAll и restForOne, задержка перед перезапуском,
	мёртвая почта письмом, Failed — отказ вне Receive. Переменная среды
	VSUP_MUT=n включает порчу ActorV.mutations n (проверка, что тесты её
	видят). SYSTEM — только чтобы читать переменную среды. *)

	IMPORT SYSTEM, Kernel, Console, Strings, Services, Libc := LinLibc, ActorV, UnitAssert;

	CONST
		opBoom = 1; opHold = 2; opRelease = 3; opAsk = 4;

	TYPE
		Num = RECORD (ActorV.Msg) x: INTEGER END;
		Q = RECORD (ActorV.Msg) x: INTEGER END;
		Op = RECORD (ActorV.Msg) to: ActorV.Ref; op, a: INTEGER END;
		Tag = RECORD (ActorV.Msg) tag: INTEGER END;

		Kid = RECORD (ActorV.State)
			tag, n, started, hold, timeouts, answers: INTEGER;
			child: ActorV.Ref
		END;

		Watcher = RECORD (ActorV.State)
			cnt, reason, mtype: INTEGER;
			to, from: ActorV.Ref;
			reasons: ARRAY 10 OF INTEGER
		END;

		GetK = RECORD (ActorV.Visitor) s: Kid END;
		GetW = RECORD (ActorV.Visitor) s: Watcher END;

	VAR
		kids, parents, watchers: ActorV.Kind;
		sampleKid: Kid; sampleW: Watcher;
		order: ARRAY 64 OF INTEGER; nOrder: INTEGER;

	PROCEDURE (VAR s: Kid) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR q: Q; id: INTEGER; ok: BOOLEAN;
	BEGIN
		WITH m: ActorV.Started DO INC(s.started)
		| m: ActorV.Stopping DO IF nOrder < LEN(order) THEN order[nOrder] := s.tag; INC(nOrder) END
		| m: Tag DO s.tag := m.tag
		| m: Num DO INC(s.n, m.x)
		| m: Q DO
			IF s.hold # 0 THEN ActorV.Stash(m) ELSE q.x := m.x; ok := ActorV.Reply(q) END
		| m: ActorV.Timeout DO INC(s.timeouts)
		| m: Op DO
			CASE m.op OF
			| opBoom: HALT(77)
			| opHold: s.hold := 1
			| opRelease: s.hold := 0; ActorV.Unstash(self)
			| opAsk: q.x := 1; ok := ActorV.Request(m.to, q, m.a, id)
			ELSE
			END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Watcher) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: ActorV.DeadLetter DO
			INC(s.cnt); s.reason := m.reason; s.mtype := m.mtype; s.to := m.to; s.from := m.from;
			IF (m.reason >= 0) & (m.reason < LEN(s.reasons)) THEN INC(s.reasons[m.reason]) END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR v: GetK) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.s := s(Kid)
	END Do;

	PROCEDURE (VAR v: GetW) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.s := s(Watcher)
	END Do;

	(* --- помощники ------------------------------------------------------------- *)

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		n := ActorV.Run(-1)
	END Drain;

	PROCEDURE Busy (ms: INTEGER);
	(* ждать ms мс, не разбирая писем *)
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks() + ms;
		WHILE Services.Ticks() < t DO END
	END Busy;

	PROCEDURE WaitMs (ms: INTEGER);
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks() + ms;
		WHILE Services.Ticks() < t DO Drain END;
		Drain
	END WaitMs;

	PROCEDURE K (IN r: ActorV.Ref; OUT s: Kid);
		VAR g: GetK;
	BEGIN
		g.s.n := -1;
		UnitAssert.True(ActorV.With(r, g), "актор есть");
		s := g.s
	END K;

	PROCEDURE W (IN r: ActorV.Ref; OUT s: Watcher);
		VAR g: GetW;
	BEGIN
		UnitAssert.True(ActorV.With(r, g), "наблюдатель есть");
		s := g.s
	END W;

	PROCEDURE Spawn (k: ActorV.Kind; IN parent: ActorV.Ref; tag: INTEGER; OUT r: ActorV.Ref);
		VAR t: Tag;
	BEGIN
		t.tag := tag;
		UnitAssert.True(ActorV.SpawnWith(k, parent, t, NIL, r), "актор создан")
	END Spawn;

	PROCEDURE Root (k: ActorV.Kind; tag: INTEGER; OUT r: ActorV.Ref);
		VAR none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); Spawn(k, none, tag, r)
	END Root;

	PROCEDURE Send (IN to: ActorV.Ref; x: INTEGER);
		VAR m: Num;
	BEGIN
		m.x := x; UnitAssert.True(ActorV.Tell(to, m), "письмо принято")
	END Send;

	PROCEDURE Do (IN to: ActorV.Ref; op, a: INTEGER; IN r: ActorV.Ref);
		VAR m: Op;
	BEGIN
		m.op := op; m.a := a; m.to := r;
		UnitAssert.True(ActorV.Tell(to, m), "команда принята")
	END Do;

	PROCEDURE Boom (IN to: ActorV.Ref);
		VAR none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); Do(to, opBoom, 0, none)
	END Boom;

	PROCEDURE PosOf (tag: INTEGER): INTEGER;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO nOrder - 1 DO IF order[i] = tag THEN RETURN i END END;
		RETURN -1
	END PosOf;

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := name$;
		p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Setup*;
		VAR res: INTEGER; none: ActorV.Ref;
	BEGIN
		Drain;
		ActorV.mutations := EnvMut("VSUP_MUT");
		IF kids = NIL THEN
			ActorV.RegisterKind(sampleKid, kids, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterKind(sampleKid, parents, res); ASSERT(res = ActorV.ok, 101);
			ActorV.RegisterKind(sampleW, watchers, res); ASSERT(res = ActorV.ok, 102)
		END;
		ActorV.SetRootStrategy(ActorV.restart, 3); ActorV.SetRootBackoff(0, 0, 1, 0);
		ActorV.SetStrategy(parents, ActorV.restart, 100); ActorV.SetWindow(parents, 0);
		ActorV.SetBackoff(parents, 0, 0, 1, 0); ActorV.SetStopWait(parents, 5000);
		ActorV.SetStrategy(kids, ActorV.restart, 100); ActorV.SetStopWait(kids, 5000);
		ActorV.Clear(none); ActorV.SetDeadLetters(none, 1000);
		nOrder := 0
	END Setup;

	PROCEDURE Teardown*;
		VAR none: ActorV.Ref;
	BEGIN
		Drain; ActorV.Clear(none); ActorV.SetDeadLetters(none, 1000);
		ActorV.mutations := {}
	END Teardown;

	(* --- остановка: дети первыми ------------------------------------------------ *)

	PROCEDURE TestStopWaitsForChildren*;
	(* P -> C1 (-> G), C2. Stopping: G раньше C1, C1 и C2 раньше P; P, пока
	   ждёт, своих писем не разбирает. *)
		VAR p, c1, c2, g: ActorV.Ref;
	BEGIN
		Root(parents, 1, p); Spawn(kids, p, 2, c1); Spawn(kids, p, 3, c2); Spawn(kids, c1, 4, g);
		Drain; nOrder := 0;
		Send(p, 5);
		UnitAssert.True(ActorV.Stop(p), "Stop родителя");
		Drain;
		UnitAssert.EqualInt(4, nOrder, "четыре Stopping");
		UnitAssert.True(PosOf(4) < PosOf(2), "внук раньше своего родителя");
		UnitAssert.True((PosOf(2) < PosOf(1)) & (PosOf(3) < PosOf(1)), "дети раньше родителя");
		UnitAssert.EqualInt(3, PosOf(1), "родитель последним");
		UnitAssert.True(~ActorV.Alive(p) & ~ActorV.Alive(c1) & ~ActorV.Alive(c2) & ~ActorV.Alive(g), "все кончились");
		UnitAssert.EqualInt(-1, ActorV.Mailbox(p), "ячейка родителя освобождена")
	END TestStopWaitsForChildren;

	PROCEDURE TestParentWaitingDoesNotTakeMail*;
	(* пока дети не кончились, письмо в ящике родителя не разбирается *)
		VAR p, c: ActorV.Ref; s: Kid; n: INTEGER;
	BEGIN
		Root(parents, 1, p); Spawn(kids, p, 2, c); Drain;
		Send(p, 7);
		UnitAssert.True(ActorV.Stop(p), "Stop");
		n := ActorV.Run(1);	(* одно письмо: Stopping ребёнка (родитель стоит в очереди позже или ждёт) *)
		IF ActorV.Mailbox(p) >= 0 THEN K(p, s); UnitAssert.EqualInt(0, s.n, "письмо родителю не разобрано, пока ждёт детей") END;
		Drain;
		UnitAssert.True(~ActorV.Alive(c) & (ActorV.Mailbox(p) = -1), "оба кончились")
	END TestParentWaitingDoesNotTakeMail;

	PROCEDURE TestStopWaitHasLimit*;
	(* дети не разобраны к сроку: родитель получает Stopping по таймеру *)
		VAR p, c: ActorV.Ref; t0: LONGINT;
	BEGIN
		ActorV.SetStopWait(parents, 20);
		Root(parents, 1, p); Spawn(kids, p, 2, c); Drain; nOrder := 0;
		t0 := ActorV.stopTimeouts;
		UnitAssert.True(ActorV.Stop(p), "Stop");
		Busy(40);	(* дети не разбираются; срок прошёл *)
		Drain;
		UnitAssert.EqualInt(t0 + 1, ActorV.stopTimeouts, "срок ожидания детей вышел");
		UnitAssert.EqualInt(2, nOrder, "Stopping родителю пришло один раз, ребёнку — один");
		UnitAssert.True(~ActorV.Alive(p) & ~ActorV.Alive(c), "оба кончились");
		UnitAssert.EqualInt(-1, ActorV.Mailbox(c), "ребёнок освобождён")
	END TestStopWaitHasLimit;

	PROCEDURE TestStopWithoutChildrenIsImmediate*;
		VAR p: ActorV.Ref; t0: LONGINT;
	BEGIN
		Root(parents, 1, p); Drain; t0 := ActorV.Timers();
		UnitAssert.True(ActorV.Stop(p), "Stop");
		UnitAssert.EqualInt(t0, ActorV.Timers(), "без детей таймер не нужен");
		Drain;
		UnitAssert.EqualInt(-1, ActorV.Mailbox(p), "кончился")
	END TestStopWithoutChildrenIsImmediate;

	(* --- oneForAll, restForOne ------------------------------------------------------- *)

	PROCEDURE Family (strategy, max: INTEGER; OUT p, a, b, c: ActorV.Ref);
	BEGIN
		ActorV.SetStrategy(parents, strategy, max);
		Root(parents, 1, p); Spawn(kids, p, 10, a); Spawn(kids, p, 11, b); Spawn(kids, p, 12, c);
		Send(a, 1); Send(b, 2); Send(c, 3); Drain
	END Family;

	PROCEDURE TestOneForAllRestartsSiblings*;
		VAR p, a, b, c: ActorV.Ref; sa, sb, sc: Kid; r0: LONGINT;
	BEGIN
		Family(ActorV.oneForAll, 10, p, a, b, c); r0 := kids.restarts;
		Boom(b); Drain;
		K(a, sa); K(b, sb); K(c, sc);
		UnitAssert.EqualInt(0, sa.n + sb.n + sc.n, "состояния всех братьев обнулены");
		UnitAssert.EqualInt(r0 + 3, kids.restarts, "три перезапуска");
		UnitAssert.EqualInt(1, ActorV.Failures(b), "отказ — только у отказавшего");
		UnitAssert.EqualInt(0, ActorV.Failures(a), "у брата отказа нет")
	END TestOneForAllRestartsSiblings;

	PROCEDURE TestRestForOneRestartsYounger*;
		VAR p, a, b, c: ActorV.Ref; sa, sb, sc: Kid; r0: LONGINT;
	BEGIN
		Family(ActorV.restForOne, 10, p, a, b, c); r0 := kids.restarts;
		Boom(b); Drain;
		K(a, sa); K(b, sb); K(c, sc);
		UnitAssert.EqualInt(1, sa.n, "старший (создан раньше) не тронут");
		UnitAssert.EqualInt(0, sb.n, "отказавший перезапущен");
		UnitAssert.EqualInt(0, sc.n, "младший перезапущен");
		UnitAssert.EqualInt(r0 + 2, kids.restarts, "два перезапуска: отказавший и младший")
	END TestRestForOneRestartsYounger;

	PROCEDURE TestGroupStopsAfterLimit*;
		VAR p, a, b, c: ActorV.Ref;
	BEGIN
		Family(ActorV.oneForAll, 1, p, a, b, c);
		Boom(b); Drain;
		UnitAssert.True(ActorV.Alive(a) & ActorV.Alive(b) & ActorV.Alive(c), "первый отказ — перезапуск");
		Boom(b); Drain;
		UnitAssert.True(~ActorV.Alive(a) & ~ActorV.Alive(b) & ~ActorV.Alive(c), "сверх предела — вся группа остановлена");
		UnitAssert.True(ActorV.Alive(p), "родитель жив")
	END TestGroupStopsAfterLimit;

	(* --- задержка перед перезапуском ------------------------------------------------- *)

	PROCEDURE TestBackoffDelaysRestart*;
		VAR p, c: ActorV.Ref; s: Kid; d0: LONGINT;
	BEGIN
		ActorV.SetBackoff(parents, 30, 300, 2, 10000);
		Root(parents, 1, p); Spawn(kids, p, 2, c); Send(c, 5); Drain;
		d0 := ActorV.delayed;
		Boom(c); Send(c, 1); Drain;
		UnitAssert.EqualInt(d0 + 1, ActorV.delayed, "перезапуск отложен");
		UnitAssert.EqualInt(30, ActorV.Backoff(c), "первая задержка — min");
		UnitAssert.EqualInt(1, ActorV.Mailbox(c), "письмо ждёт в ящике");
		K(c, s);
		UnitAssert.EqualInt(5, s.n, "ещё не перезапущен: состояние прежнее");
		WaitMs(60);
		K(c, s);
		UnitAssert.EqualInt(1, s.n, "состояние обнулено, письмо разобрано после перезапуска");
		UnitAssert.EqualInt(0, ActorV.Mailbox(c), "ящик пуст")
	END TestBackoffDelaysRestart;

	PROCEDURE TestBackoffGrowsCapsAndResets*;
		VAR p, c: ActorV.Ref;
	BEGIN
		ActorV.SetBackoff(parents, 10, 35, 2, 60);
		Root(parents, 1, p); Spawn(kids, p, 2, c); Drain;
		Boom(c); Drain; UnitAssert.EqualInt(10, ActorV.Backoff(c), "10");
		WaitMs(15);
		Boom(c); Drain; UnitAssert.EqualInt(20, ActorV.Backoff(c), "×2");
		WaitMs(25);
		Boom(c); Drain; UnitAssert.EqualInt(35, ActorV.Backoff(c), "не больше max");
		WaitMs(40);
		UnitAssert.EqualInt(3, ActorV.Failures(c), "три отказа");
		WaitMs(80);	(* дольше resetMs без отказов *)
		Boom(c); Drain; UnitAssert.EqualInt(10, ActorV.Backoff(c), "после окна — снова min");
		WaitMs(20)
	END TestBackoffGrowsCapsAndResets;

	PROCEDURE TestStopDuringBackoff*;
		VAR p, c: ActorV.Ref; s: Kid;
	BEGIN
		ActorV.SetBackoff(parents, 1000, 1000, 1, 0);
		Root(parents, 1, p); Spawn(kids, p, 2, c); Drain; nOrder := 0;
		Boom(c); Drain;
		UnitAssert.True(ActorV.Stop(c), "Stop во время задержки");
		Drain;
		UnitAssert.EqualInt(1, nOrder, "Stopping пришло сразу");
		UnitAssert.EqualInt(-1, ActorV.Mailbox(c), "ячейка освобождена, таймер перезапуска снят")
	END TestStopDuringBackoff;

	(* --- мёртвая почта письмом ------------------------------------------------------- *)

	PROCEDURE TestDeadLettersComeAsLetters*;
		VAR w, d, f, req, slow, none: ActorV.Ref; ws: Watcher; m: Num; name: ARRAY 64 OF CHAR; dead0, full0: LONGINT;
	BEGIN
		Root(watchers, 0, w); Root(kids, 1, d); Root(kids, 2, f); Root(kids, 3, req); Root(kids, 4, slow);
		Drain; ActorV.SetDeadLetters(w, 1000);
		UnitAssert.True(ActorV.Stop(d), "d остановлен"); Drain;
		dead0 := ActorV.dead;
		m.x := 1; UnitAssert.True(~ActorV.Tell(d, m), "мёртвому — отказ");
		Drain; W(w, ws);
		UnitAssert.EqualInt(1, ws.cnt, "одно письмо наблюдателю");
		UnitAssert.EqualInt(ActorV.deadActor, ws.reason, "причина deadActor");
		UnitAssert.True(ActorV.Same(ws.to, d), "адресат");
		ActorV.TypeName(ws.mtype, name);
		UnitAssert.True(name = "Actor_devVSup.Num", "тип письма по словарю");
		UnitAssert.EqualInt(dead0 + 1, ActorV.dead, "счётчик dead остался");
		(* ящик полон *)
		full0 := ActorV.full;
		UnitAssert.True(ActorV.SetCapacity(f, 1), "предел 1");
		Send(f, 1); UnitAssert.True(~ActorV.Tell(f, m), "второе — отказ");
		Drain; W(w, ws);
		UnitAssert.EqualInt(1, ws.reasons[ActorV.mailboxFull], "причина mailboxFull");
		UnitAssert.EqualInt(full0 + 1, ActorV.full, "счётчик full остался");
		(* письма в ящике кончившегося *)
		ActorV.Clear(none);
		Do(slow, opHold, 0, none); Drain;
		Do(req, opAsk, 1, slow); Drain;
		WaitMs(10);	(* тайм-аут запроса *)
		Do(slow, opRelease, 0, none); Drain;	(* ответ опоздал *)
		W(w, ws);
		UnitAssert.EqualInt(1, ws.reasons[ActorV.lateReply], "причина lateReply");
		UnitAssert.True(ActorV.Same(ws.to, req), "адресат опоздавшего ответа — спросивший");
		UnitAssert.True(ActorV.Same(ws.from, slow), "отправитель — отвечавший");
		Send(slow, 1); Send(slow, 2);
		UnitAssert.True(ActorV.Stop(slow), "Stop с письмами в ящике"); Drain;
		W(w, ws);
		UnitAssert.EqualInt(3, ws.reasons[ActorV.deadActor], "письма кончившегося — deadActor")
	END TestDeadLettersComeAsLetters;

	PROCEDURE TestDeadLettersHaveRateLimit*;
		VAR w, d: ActorV.Ref; ws: Watcher; m: Num; i: INTEGER; dr0: LONGINT;
	BEGIN
		Root(watchers, 0, w); Root(kids, 1, d); Drain;
		ActorV.SetDeadLetters(w, 5);
		UnitAssert.True(ActorV.Stop(d), "Stop"); Drain;
		dr0 := ActorV.deadDropped; m.x := 1;
		FOR i := 1 TO 20 DO UnitAssert.True(~ActorV.Tell(d, m), "отказ") END;
		Drain; W(w, ws);
		UnitAssert.EqualInt(5, ws.cnt, "не больше 5 писем в секунду");
		UnitAssert.EqualInt(dr0 + 15, ActorV.deadDropped, "остальные сосчитаны")
	END TestDeadLettersHaveRateLimit;

	(* --- отказ вне Receive -------------------------------------------------------------- *)

	PROCEDURE TestFailedRunsParentStrategy*;
		VAR p, c, c2: ActorV.Ref; s: Kid; r0: LONGINT;
	BEGIN
		Root(parents, 1, p); Spawn(kids, p, 2, c); Send(c, 4); Drain; r0 := kids.restarts;
		UnitAssert.True(ActorV.Failed(c), "Failed");
		Drain; K(c, s);
		UnitAssert.EqualInt(0, s.n, "перезапущен: состояние обнулено");
		UnitAssert.EqualInt(r0 + 1, kids.restarts, "перезапуск");
		UnitAssert.EqualInt(1, s.started, "Started после перезапуска");
		UnitAssert.EqualInt(2, s.tag, "аргумент создания снова");
		UnitAssert.EqualInt(1, ActorV.Failures(c), "отказ счтён");
		ActorV.SetStrategy(parents, ActorV.stop, 10);
		Spawn(kids, p, 3, c2); Drain;
		UnitAssert.True(ActorV.Failed(c2), "Failed"); Drain;
		UnitAssert.True(~ActorV.Alive(c2), "стратегия stop — остановлен");
		UnitAssert.True(~ActorV.Failed(c2), "мёртвому — FALSE")
	END TestFailedRunsParentStrategy;

	(* --- без выделений ------------------------------------------------------------------- *)

	PROCEDURE Line (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(key); Console.WriteStr(s)
	END Line;

	PROCEDURE TestProcSupervisionNoAllocations*;
	(* отказы (Failed) с задержкой, группа, остановка с детьми и мёртвая почта по кругу:
	   ни одного объекта кучи после прогрева *)
		VAR p, a, b, w, d, none: ActorV.Ref; i: INTEGER; a0, a1: LONGINT; m: Num; ok: BOOLEAN;
	BEGIN
		Root(watchers, 0, w); Drain; ActorV.SetDeadLetters(w, 100000);
		ActorV.SetStrategy(parents, ActorV.oneForAll, 1000000); ActorV.SetBackoff(parents, 1, 2, 2, 1000);
		ActorV.Clear(none); m.x := 1;
		FOR i := 0 TO 1100 DO
			IF i = 100 THEN a0 := Kernel.AllocCount() END;
			Root(parents, 1, p); Spawn(kids, p, 2, a); Spawn(kids, p, 3, b); Drain;
			ok := ActorV.Failed(a); Drain; WaitMs(3);	(* трап ядра на i386 выделяет объект: отказ — через Failed *)
			Root(kids, 4, d); ok := ActorV.Stop(d); Drain; ok := ActorV.Tell(d, m);
			ok := ActorV.Stop(p); Drain
		END;
		a1 := Kernel.AllocCount();
		Line("VSUP allocs=", a1 - a0); Console.WriteLn;
		UnitAssert.EqualInt(0, a1 - a0, "ноль выделений на тысячу кругов надзора")
	END TestProcSupervisionNoAllocations;

	PROCEDURE Ns (IN key: ARRAY OF CHAR; t0: LONGINT; n: INTEGER);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString((Kernel.Time() - t0) * 1000000 DIV n, s); Console.WriteStr(" "); Console.WriteStr(key);
		Console.WriteStr("Ns="); Console.WriteStr(s)
	END Ns;

	PROCEDURE Bench*;
	(** Замер (не тест): цена мёртвого письма без наблюдателя и с ним, отказа с
		перезапуском (Failed, письмо Started), остановки родителя с 10 детьми. *)
		CONST n = 1000000; nf = 200000; np = 20000;
		VAR w, d, p, c, none: ActorV.Ref; i, j: INTEGER; t0: LONGINT; m: Num; ok: BOOLEAN;
	BEGIN
		Setup;
		ActorV.SetStrategy(parents, ActorV.restart, MAX(INTEGER));
		Root(watchers, 0, w); Root(kids, 1, d); Root(parents, 3, p); Spawn(kids, p, 2, c); Drain;
		ok := ActorV.Stop(d); Drain; m.x := 1;
		Console.WriteStr("VSUP bench");
		t0 := Kernel.Time(); FOR i := 1 TO n DO ok := ActorV.Tell(d, m) END; Ns("deadNoWatcher", t0, n);
		ActorV.SetDeadLetters(w, MAX(INTEGER));
		t0 := Kernel.Time(); FOR i := 1 TO n DO ok := ActorV.Tell(d, m); IF i MOD 1000 = 0 THEN Drain END END; Drain; Ns("deadLetter", t0, n);
		ActorV.Clear(none); ActorV.SetDeadLetters(none, 1);
		t0 := Kernel.Time(); FOR i := 1 TO nf DO ok := ActorV.Failed(c); Drain END; Ns("failedRestart", t0, nf);
		t0 := Kernel.Time();
		FOR i := 1 TO np DO
			Root(parents, 1, p); FOR j := 1 TO 10 DO Spawn(kids, p, 2, c) END; ok := ActorV.Stop(p); Drain
		END;
		Ns("spawn11Stop", t0, np); Console.WriteLn;
		Teardown
	END Bench;

END Actor_devVSup.

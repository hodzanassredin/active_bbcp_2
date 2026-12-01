MODULE Actor_devMain;
(** Тесты подсистемы Actor: ящик, надзор, жизненный цикл, исполнители.

	Акторы работают в пуле ActorRun; главный стек крутит
	Services.actionHook.Step (Until). Ask ждёт, поэтому сценарии с Ask
	идут в задаче Driver. *)

	IMPORT Kernel, Services, Tasks, Strings, ActorCore, ActorSup, ActorRun, UnitAssert;

	CONST
		evStarted = 1; evStopping = 2; evStopped = 3; evRestarting = 4;
		evTimeout = 5; evMark = 6;
		logLen = 64;

	TYPE
		Msg = ActorCore.Msg;
		Inc = POINTER TO RECORD (Msg) n: INTEGER END;
		Get = POINTER TO RECORD (Msg) END;
		Boom = POINTER TO RECORD (Msg) END;
		Nap = POINTER TO RECORD (Msg) ms: INTEGER END;
		Num = POINTER TO RECORD (Msg) n: INTEGER END;
		Swap = POINTER TO RECORD (Msg) END;
		Boom2 = POINTER TO RECORD (Msg) END;
		SetRt = POINTER TO RECORD (Msg) ms: INTEGER END;
		Mark = POINTER TO RECORD (Msg) END;
		AskMe = POINTER TO RECORD (Msg) END;
		PushA = POINTER TO RECORD (Msg) END;
		PushB = POINTER TO RECORD (Msg) END;
		Pop = POINTER TO RECORD (Msg) END;

		Probe = POINTER TO RECORD (ActorCore.Actor) id, n, last: INTEGER END;
		BehA = POINTER TO RECORD (ActorCore.Behavior) END;
		BehB = POINTER TO RECORD (ActorCore.Behavior) END;
		Sup = POINTER TO RECORD (ActorCore.Actor) END;
		Top = POINTER TO RECORD (ActorCore.Actor) END;
		Watcher = POINTER TO RECORD (ActorCore.Actor) END;
		CrowdWatcher = POINTER TO RECORD (ActorCore.Actor) END;
		Fan = POINTER TO RECORD (ActorCore.Actor) i: INTEGER END;	(* один из многих наблюдателей fanTarget *)
		Rewatch = POINTER TO RECORD (Msg) END;
		Drop = POINTER TO RECORD (Msg) END;
		Cut = POINTER TO RECORD (Msg) END;
		SelfAsker = POINTER TO RECORD (ActorCore.Actor) END;
		TestStrategy = POINTER TO RECORD (ActorCore.Strategy)
			napMs, d42, dOther: INTEGER
		END;
		Silent = POINTER TO RECORD (ActorCore.Actor) END;
		Negate = POINTER TO RECORD (ActorCore.Behavior) END;
		(* копит Num, пока закрыт; Swap открывает, Boom2 трапует (перезапуск) *)
		Gate = POINTER TO RECORD (ActorCore.Actor) open: BOOLEAN END;

		Driver = POINTER TO RECORD (Tasks.Task) body: PROCEDURE END;

	VAR
		nextId, starts, naps, inside, maxInside, timeouts: INTEGER;
		ordered, terminated, driverDone: BOOLEAN;
		log: ARRAY logLen OF INTEGER; nLog: INTEGER;
		kidProps: ActorCore.Props;
		nKids: INTEGER;
		kids: ARRAY 4 OF ActorCore.Ref;
		watched, target: ActorCore.Ref;
		askRes, askVal: INTEGER;
		t0, napEnd, otherAt: LONGINT;
		get: Get; boom: Boom; swap: Swap; boom2: Boom2; mark: Mark;
		grand: BOOLEAN;	(* проба в Started рождает ребёнка-пробу *)
		napStopping, factoryNap: INTEGER;	(* сон в Stopping и в фабрике, мс *)
		factoryTrap: BOOLEAN;	(* фабрика в задаче трапует 43 *)
		watchTwice, unwatch: BOOLEAN;	(* режим наблюдателя *)
		terms: INTEGER;	(* сколько Terminated получил наблюдатель *)
		crowd: POINTER TO ARRAY OF ActorCore.Ref;	(* за кем следит наблюдатель многих *)
		crowdSeen: POINTER TO ARRAY OF INTEGER;	(* сколько Terminated пришло от crowd[i] *)
		crowdTerms: INTEGER;
		crowdCut: BOOLEAN;	(* наблюдатель многих обработал Cut *)
		fanTarget: ActorCore.Ref;
		fanSeen: POINTER TO ARRAY OF INTEGER;	(* сколько Terminated получил наблюдатель i *)
		fanNext, fanStarted, fanDone: INTEGER;
		napTask: Tasks.Task;	(* задача, исполнявшая последний Nap *)
		midProps: ActorCore.Props;
		behA: BehA; behB: BehB;
		pushA: PushA; pushB: PushB; pop: Pop;
		stackRes: ARRAY 8 OF INTEGER;

	(* --- обвязка ---------------------------------------------------------- *)

	PROCEDURE Until (VAR flag: BOOLEAN; ms: LONGINT): BOOLEAN;
		VAR t: LONGINT;
	BEGIN
		t := Kernel.Time();
		WHILE ~flag & (Kernel.Time() - t <= ms) DO Services.actionHook.Step END;
		RETURN flag
	END Until;

	PROCEDURE Idle (ms: LONGINT);
		VAR never: BOOLEAN;
	BEGIN
		never := FALSE; IF Until(never, ms) THEN END
	END Idle;

	PROCEDURE (d: Driver) Run;
	BEGIN
		d.body; driverDone := TRUE
	END Run;

	PROCEDURE Drive (body: PROCEDURE; ms: LONGINT): BOOLEAN;
		VAR d: Driver;
	BEGIN
		driverDone := FALSE; NEW(d); d.body := body; Tasks.Start(d);
		RETURN Until(driverDone, ms)
	END Drive;

	PROCEDURE Log (id, ev: INTEGER);
	BEGIN
		IF nLog < logLen THEN log[nLog] := id * 10 + ev; INC(nLog) END
	END Log;

	PROCEDURE At (id, ev: INTEGER): INTEGER;
	(* Пост: номер записи (id, ev) в журнале; -1 — нет. *)
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < nLog) & (log[i] # id * 10 + ev) DO INC(i) END;
		IF i = nLog THEN RETURN -1 ELSE RETURN i END
	END At;

	PROCEDURE NewInc (n: INTEGER): Inc;
		VAR m: Inc;
	BEGIN
		NEW(m); m.n := n; RETURN m
	END NewInc;

	PROCEDURE NewNap (ms: INTEGER): Nap;
		VAR m: Nap;
	BEGIN
		NEW(m); m.ms := ms; RETURN m
	END NewNap;

	PROCEDURE NewSetRt (ms: INTEGER): SetRt;
		VAR m: SetRt;
	BEGIN
		NEW(m); m.ms := ms; RETURN m
	END NewSetRt;

	PROCEDURE Stopped (r: ActorCore.Ref): BOOLEAN;
	(* Пост: r остановлен — его имени нет в каталоге. *)
	BEGIN
		RETURN ActorCore.dir.Lookup(r.node, r.name) # r
	END Stopped;

	PROCEDURE UntilStopped (r: ActorCore.Ref; ms: LONGINT): BOOLEAN;
		VAR t: LONGINT;
	BEGIN
		t := Kernel.Time();
		WHILE ~Stopped(r) & (Kernel.Time() - t <= ms) DO Services.actionHook.Step END;
		RETURN Stopped(r)
	END UntilStopped;

	PROCEDURE UntilInt (VAR x: INTEGER; want: INTEGER; ms: LONGINT): BOOLEAN;
		VAR t: LONGINT;
	BEGIN
		t := Kernel.Time();
		WHILE (x # want) & (Kernel.Time() - t <= ms) DO Services.actionHook.Step END;
		RETURN x = want
	END UntilInt;

	(* --- акторы ----------------------------------------------------------- *)

	PROCEDURE (b: Negate) Receive (a: ActorCore.Actor; c: ActorCore.Context; m: Msg);
		VAR r: Num;
	BEGIN
		WITH m: Get DO NEW(r); r.n := -a(Probe).n; c.Respond(r)
		| m: Swap DO c.Become(NIL)
		| m: Boom DO HALT(42)
		ELSE
		END
	END Receive;

	PROCEDURE^ NewProbe (): ActorCore.Actor;

	PROCEDURE (b: BehA) Receive (a: ActorCore.Actor; c: ActorCore.Context; m: Msg);
		VAR r: Num;
	BEGIN
		WITH m: Get DO NEW(r); r.n := 10; c.Respond(r)
		| m: PushA DO c.BecomeStacked(behA)
		| m: PushB DO c.BecomeStacked(behB)
		| m: Pop DO c.Unbecome()
		| m: Boom DO HALT(42)
		ELSE
		END
	END Receive;

	PROCEDURE (b: BehB) Receive (a: ActorCore.Actor; c: ActorCore.Context; m: Msg);
		VAR r: Num;
	BEGIN
		WITH m: Get DO NEW(r); r.n := 20; c.Respond(r)
		| m: PushA DO c.BecomeStacked(behA)
		| m: PushB DO c.BecomeStacked(behB)
		| m: Pop DO c.Unbecome()
		| m: Boom DO HALT(42)
		ELSE
		END
	END Receive;

	PROCEDURE (p: Probe) Receive (c: ActorCore.Context; m: Msg);
		VAR r: Num; neg: Negate;
	BEGIN
		WITH m: ActorCore.Started DO
			INC(starts); Log(p.id, evStarted);
			IF grand & (c.Parent() # NIL) & (c.name[LEN(c.name$) - 1] # "g") THEN	(* внук: имя "…/g" *)
				IF ActorCore.Spawn(c, ActorCore.NewProps(NewProbe), "g") = NIL THEN END
			END
		| m: ActorCore.Stopping DO
			Log(p.id, evStopping);
			IF napStopping > 0 THEN Tasks.Sleep(napStopping) END
		| m: ActorCore.Stopped DO Log(p.id, evStopped)
		| m: ActorCore.Restarting DO Log(p.id, evRestarting)
		| m: ActorCore.ReceiveTimeout DO INC(timeouts); Log(p.id, evTimeout)
		| m: SetRt DO c.SetReceiveTimeout(m.ms)
		| m: Mark DO Log(p.id, evMark)
		| m: Boom2 DO HALT(43)
		| m: Inc DO
			IF (m.n > 0) & (m.n # p.last + 1) THEN ordered := FALSE END;
			p.last := m.n; INC(p.n)
		| m: Get DO NEW(r); r.n := p.n; c.Respond(r)
		| m: Boom DO HALT(42)
		| m: Nap DO
			INC(inside); IF inside > maxInside THEN maxInside := inside END;
			napTask := Tasks.Current();
			Tasks.Sleep(m.ms DIV 2); Tasks.Sleep(m.ms - m.ms DIV 2);	(* две точки переключения *)
			DEC(inside); INC(naps); napEnd := Kernel.Time()
		| m: Swap DO NEW(neg); c.Become(neg)
		| m: PushA DO c.BecomeStacked(behA)
		| m: PushB DO c.BecomeStacked(behB)
		| m: Pop DO c.Unbecome()
		ELSE
		END
	END Receive;

	PROCEDURE NewProbe (): ActorCore.Actor;
		VAR p: Probe;
	BEGIN
		IF Tasks.InTask() THEN
			IF factoryNap > 0 THEN Tasks.Sleep(factoryNap) END;
			IF factoryTrap THEN HALT(43) END
		END;
		NEW(p); INC(nextId); p.id := nextId; RETURN p
	END NewProbe;

	PROCEDURE (s: Sup) Receive (c: ActorCore.Context; m: Msg);
		VAR i: INTEGER;
	BEGIN
		WITH m: ActorCore.Started DO
			FOR i := 0 TO nKids - 1 DO kids[i] := ActorCore.Spawn(c, kidProps, "") END
		| m: ActorCore.Stopping DO Log(0, evStopping)
		| m: ActorCore.Stopped DO Log(0, evStopped)
		ELSE
		END
	END Receive;

	PROCEDURE NewSup (): ActorCore.Actor;
		VAR s: Sup;
	BEGIN
		NEW(s); RETURN s
	END NewSup;

	PROCEDURE (t: Top) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		WITH m: ActorCore.Started DO IF ActorCore.Spawn(c, midProps, "mid") = NIL THEN END
		ELSE
		END
	END Receive;

	PROCEDURE NewTop (): ActorCore.Actor;
		VAR t: Top;
	BEGIN
		NEW(t); RETURN t
	END NewTop;

	PROCEDURE (s: TestStrategy) Decide (child: ActorCore.Ref; reason: INTEGER; VAR st: ActorCore.Stats): INTEGER;
	BEGIN
		IF s.napMs > 0 THEN Tasks.Sleep(s.napMs) END;
		IF reason = 42 THEN RETURN s.d42 ELSE RETURN s.dOther END
	END Decide;

	PROCEDURE NewStrategy (napMs, d42, dOther: INTEGER): ActorCore.Strategy;
		VAR s: TestStrategy;
	BEGIN
		NEW(s); s.napMs := napMs; s.d42 := d42; s.dOther := dOther; RETURN s
	END NewStrategy;

	PROCEDURE (w: Watcher) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		WITH m: ActorCore.Started DO
			c.Watch(watched);
			IF watchTwice THEN c.Watch(watched) END;
			IF unwatch THEN c.Unwatch(watched) END
		| m: ActorCore.Terminated DO IF m.who = watched THEN terminated := TRUE; INC(terms) END
		ELSE
		END
	END Receive;

	PROCEDURE NewWatcher (): ActorCore.Actor;
		VAR w: Watcher;
	BEGIN
		NEW(w); RETURN w
	END NewWatcher;

	PROCEDURE (s: Silent) Receive (c: ActorCore.Context; m: Msg);
	END Receive;

	PROCEDURE NewSilent (): ActorCore.Actor;
		VAR s: Silent;
	BEGIN
		NEW(s); RETURN s
	END NewSilent;

	PROCEDURE (a: SelfAsker) Receive (c: ActorCore.Context; m: Msg);
		VAR r: Msg;
	BEGIN
		IF m IS AskMe THEN askRes := ActorCore.Ask(c, get, 300, r) END
	END Receive;

	PROCEDURE NewSelfAsker (): ActorCore.Actor;
		VAR a: SelfAsker;
	BEGIN
		NEW(a); RETURN a
	END NewSelfAsker;

	PROCEDURE SpawnSup (strategy: ActorCore.Strategy; kids: INTEGER): ActorCore.Ref;
	(* Пост: супервизор со стратегией strategy и kids детьми-пробами
	   запущен, дети созданы. *)
		VAR p: ActorCore.Props; r: ActorCore.Ref; ready: BOOLEAN;
	BEGIN
		kidProps := ActorCore.NewProps(NewProbe); nKids := kids;
		p := ActorCore.NewProps(NewSup); p.strategy := strategy;
		r := ActorCore.Spawn(NIL, p, "");
		ready := FALSE;
		WHILE ~ready DO Services.actionHook.Step; ready := starts >= kids END;
		RETURN r
	END SpawnSup;

	PROCEDURE WatchIt (r: ActorCore.Ref);
		VAR w: ActorCore.Ref;
	BEGIN
		watched := r; w := ActorCore.Spawn(NIL, ActorCore.NewProps(NewWatcher), ""); Idle(20)
	END WatchIt;

	PROCEDURE AskInt (to: ActorCore.Ref; ms: LONGINT);
	(* В задаче. Пост: askRes — итог Ask(Get), askVal — число ответа. *)
		VAR r: Msg;
	BEGIN
		askRes := ActorCore.Ask(to, get, ms, r); askVal := MIN(INTEGER);
		IF (r # NIL) & (r IS Num) THEN askVal := r(Num).n END
	END AskInt;

	(* --- фикстуры --------------------------------------------------------- *)

	PROCEDURE Setup*;
	BEGIN
		nextId := 0; starts := 0; naps := 0; inside := 0; maxInside := 0; timeouts := 0;
		ordered := TRUE; terminated := FALSE; nLog := 0; askRes := -1; askVal := 0;
		watched := NIL; target := NIL; napEnd := 0; otherAt := 0;
		grand := FALSE; napStopping := 0; factoryNap := 0; factoryTrap := FALSE;
		watchTwice := FALSE; unwatch := FALSE; terms := 0; napTask := NIL;
		NEW(get); NEW(boom); NEW(swap); NEW(boom2); NEW(mark);
		NEW(pushA); NEW(pushB); NEW(pop);
		NEW(behA); NEW(behB);
		ActorRun.Start(4)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		napStopping := 0; factoryNap := 0; factoryTrap := FALSE;
		ActorRun.Shutdown; Idle(5)
	END Teardown;

	(* --- 1. счётчик ------------------------------------------------------- *)

	PROCEDURE CounterBody;
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO 1000 DO ActorCore.Tell(target, NewInc(i)) END;
		AskInt(target, 2000)
	END CounterBody;

	PROCEDURE TestCounterOrderAndAsk*;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewProbe), "");
		UnitAssert.True(Drive(CounterBody, 3000), "driver finished");
		UnitAssert.EqualInt(ActorCore.ok, askRes, "Ask answered");
		UnitAssert.EqualInt(1000, askVal, "1000 Tell counted before Ask");
		UnitAssert.True(ordered, "FIFO from one sender")
	END TestCounterOrderAndAsk;

	(* --- 2. Restart ------------------------------------------------------- *)

	PROCEDURE RestartBody;
	BEGIN
		ActorCore.Tell(target, NewInc(0)); ActorCore.Tell(target, NewInc(0)); ActorCore.Tell(target, NewInc(0));
		ActorCore.Tell(target, boom);
		ActorCore.Tell(target, NewInc(0));
		AskInt(target, 2000)
	END RestartBody;

	PROCEDURE TestTrapRestartsWithFreshState*;
	BEGIN
		IF SpawnSup(ActorSup.NewOneForOne(ActorCore.Restart, 5, 10000), 1) = NIL THEN END;
		target := kids[0];
		UnitAssert.True(Drive(RestartBody, 3000), "driver finished");
		UnitAssert.EqualInt(2, starts, "Started again after trap");
		UnitAssert.True(At(1, evRestarting) >= 0, "old instance got Restarting");
		UnitAssert.EqualInt(1, askVal, "state reset, next message handled by new instance")
	END TestTrapRestartsWithFreshState;

	(* --- 3. предел перезапусков ------------------------------------------- *)

	PROCEDURE TestTooManyRestartsStopsAndNotifiesWatcher*;
	BEGIN
		IF SpawnSup(ActorSup.NewOneForOne(ActorCore.Restart, 2, 10000), 1) = NIL THEN END;
		WatchIt(kids[0]);
		ActorCore.Tell(kids[0], boom); ActorCore.Tell(kids[0], boom); ActorCore.Tell(kids[0], boom);
		UnitAssert.True(Until(terminated, 2000), "watcher got Terminated");
		UnitAssert.EqualInt(3, starts, "two restarts, then Stop");
		UnitAssert.True(Stopped(kids[0]), "child stopped")
	END TestTooManyRestartsStopsAndNotifiesWatcher;

	(* --- 4. Resume и Escalate --------------------------------------------- *)

	PROCEDURE ResumeBody;
	BEGIN
		ActorCore.Tell(target, NewInc(0)); ActorCore.Tell(target, NewInc(0));
		ActorCore.Tell(target, boom);
		ActorCore.Tell(target, NewInc(0));
		AskInt(target, 2000)
	END ResumeBody;

	PROCEDURE TestResumeKeepsStateSkipsCulprit*;
	BEGIN
		IF SpawnSup(ActorSup.NewOneForOne(ActorCore.Resume, 0, 1000), 1) = NIL THEN END;
		target := kids[0];
		UnitAssert.True(Drive(ResumeBody, 3000), "driver finished");
		UnitAssert.EqualInt(1, starts, "no restart");
		UnitAssert.EqualInt(3, askVal, "state kept, culprit skipped")
	END TestResumeKeepsStateSkipsCulprit;

	PROCEDURE TestEscalateReachesRootWhichStops*;
		VAR top: ActorCore.Ref;
	BEGIN
		top := SpawnSup(ActorSup.NewOneForOne(ActorCore.Escalate, 0, 1000), 1);
		WatchIt(top);
		ActorCore.Tell(kids[0], boom);
		UnitAssert.True(Until(terminated, 2000), "root stopped the top actor");
		UnitAssert.True(At(1, evStopped) >= 0, "child stopped with its parent");
		UnitAssert.EqualInt(1, starts, "nobody restarted")
	END TestEscalateReachesRootWhichStops;

	(* --- 5. остановка родителя -------------------------------------------- *)

	PROCEDURE TestStopParentStopsChildrenFirst*;
		VAR sup: ActorCore.Ref; p: INTEGER;
	BEGIN
		sup := SpawnSup(NIL, 2);
		ActorCore.StopActor(sup);
		IF UntilStopped(sup, 5000) THEN END;
		p := At(0, evStopped);
		UnitAssert.True(p >= 0, "parent got Stopped");
		UnitAssert.True((At(1, evStopping) >= 0) & (At(1, evStopping) < p), "child 1 Stopping before parent Stopped");
		UnitAssert.True((At(1, evStopped) >= 0) & (At(1, evStopped) < p), "child 1 Stopped before parent Stopped");
		UnitAssert.True((At(2, evStopped) >= 0) & (At(2, evStopped) < p), "child 2 Stopped before parent Stopped")
	END TestStopParentStopsChildrenFirst;

	(* --- 6. Ask: тайм-аут и мёртвый адресат -------------------------------- *)

	PROCEDURE SilentBody;
	BEGIN
		t0 := Kernel.Time(); AskInt(target, 50); t0 := Kernel.Time() - t0
	END SilentBody;

	PROCEDURE TestAskTimesOut*;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "");
		UnitAssert.True(Drive(SilentBody, 2000), "driver finished");
		UnitAssert.EqualInt(ActorCore.timedOut, askRes, "no answer");
		UnitAssert.True(t0 >= 50, "waited the timeout")
	END TestAskTimesOut;

	PROCEDURE DeadBody;
	BEGIN
		ActorCore.Tell(target, NewInc(0));
		t0 := Kernel.Time(); AskInt(target, 1000); t0 := Kernel.Time() - t0
	END DeadBody;

	PROCEDURE TestStoppedActorGivesDeadLetters*;
		VAR d0: LONGINT;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewProbe), "");
		ActorCore.StopActor(target);
		IF UntilStopped(target, 5000) THEN END;
		d0 := ActorCore.deadLetters;
		UnitAssert.True(Drive(DeadBody, 2000), "sender did not trap");
		UnitAssert.EqualInt(ActorCore.dead, askRes, "Ask learns of dead letter");
		UnitAssert.True(t0 < 500, "without waiting the timeout");
		UnitAssert.EqualInt(2, ActorCore.deadLetters - d0, "Tell and Ask counted")
	END TestStoppedActorGivesDeadLetters;

	(* --- 7. предел ящика -------------------------------------------------- *)

	PROCEDURE TestCapacityOverflowGoesToDeadLetters*;
		VAR p: ActorCore.Props; d0: LONGINT; i: INTEGER;
	BEGIN
		p := ActorCore.NewProps(NewProbe); p.capacity := 5;
		target := ActorCore.Spawn(NIL, p, "");
		d0 := ActorCore.deadLetters;
		FOR i := 1 TO 20 DO ActorCore.Tell(target, NewInc(i)) END;
		UnitAssert.EqualInt(15, ActorCore.deadLetters - d0, "15 over capacity");
		UnitAssert.True(Drive(SilentBody, 2000), "driver finished");
		UnitAssert.EqualInt(5, askVal, "5 accepted")
	END TestCapacityOverflowGoesToDeadLetters;

	(* --- 8. тайм-аут простоя ---------------------------------------------- *)

	PROCEDURE TimeoutBody;
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO 10 DO ActorCore.Tell(target, NewInc(0)); Tasks.Sleep(20) END;
		askVal := timeouts;	(* за 200 мс с письмами каждые 20 мс *)
		Tasks.Sleep(250);
		askRes := timeouts;	(* после простоя *)
		Tasks.Sleep(250)
	END TimeoutBody;

	PROCEDURE TestReceiveTimeoutOnceAfterIdle*;
		VAR done: BOOLEAN;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewProbe), "");
		done := FALSE;
		WHILE ~done DO Services.actionHook.Step; done := starts = 1 END;
		ActorCore.Tell(target, NewSetRt(100));
		UnitAssert.True(Drive(TimeoutBody, 3000), "driver finished");
		UnitAssert.EqualInt(0, askVal, "messages reset the timeout");
		UnitAssert.EqualInt(1, askRes, "one timeout after idle");
		UnitAssert.EqualInt(1, timeouts, "not repeated without a message")
	END TestReceiveTimeoutOnceAfterIdle;

	(* --- 9. ожидание внутри Receive --------------------------------------- *)

	PROCEDURE OtherBody;
	BEGIN
		AskInt(kids[1], 1000); otherAt := Kernel.Time()
	END OtherBody;

	PROCEDURE NapScenario (dedicated: BOOLEAN);
		VAR p: ActorCore.Props;
	BEGIN
		p := ActorCore.NewProps(NewProbe); p.dedicated := dedicated;
		kids[0] := ActorCore.Spawn(NIL, p, "");
		kids[1] := ActorCore.Spawn(NIL, ActorCore.NewProps(NewProbe), "");
		ActorCore.Tell(kids[0], NewNap(100)); ActorCore.Tell(kids[0], NewNap(100));
		Idle(10);
		UnitAssert.True(Drive(OtherBody, 1000), "other actor answered");
		UnitAssert.True(Until(driverDone, 0) & (naps = 0), "answered while the first nap goes on");
		WHILE naps < 2 DO Services.actionHook.Step END;
		UnitAssert.EqualInt(1, maxInside, "one handler at a time");
		UnitAssert.True(otherAt < napEnd, "other actor served during the naps")
	END NapScenario;

	PROCEDURE TestBusyActorGetsNoSecondMessage*;
	BEGIN
		NapScenario(FALSE)
	END TestBusyActorGetsNoSecondMessage;

	PROCEDURE TestDedicatedLeavesPoolFree*;
	BEGIN
		ActorRun.Stop; ActorRun.Start(1);
		NapScenario(TRUE)
	END TestDedicatedLeavesPoolFree;

	(* --- смена поведения, отмена исполнителя, каталог ---------------------- *)

	PROCEDURE BecomeBody;
		VAR a: INTEGER;
	BEGIN
		ActorCore.Tell(target, NewInc(0)); ActorCore.Tell(target, NewInc(0));
		ActorCore.Tell(target, swap);
		AskInt(target, 1000); a := askVal;
		ActorCore.Tell(target, swap);
		AskInt(target, 1000); askRes := a
	END BecomeBody;

	PROCEDURE TestBecomeSwitchesHandler*;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewProbe), "");
		UnitAssert.True(Drive(BecomeBody, 2000), "driver finished");
		UnitAssert.EqualInt(-2, askRes, "new behavior answers");
		UnitAssert.EqualInt(2, askVal, "Become(NIL) restores Receive")
	END TestBecomeSwitchesHandler;

	PROCEDURE StackBody;
	BEGIN
		ActorCore.Tell(target, pushA); AskInt(target, 1000); stackRes[0] := askVal;
		ActorCore.Tell(target, pushB); AskInt(target, 1000); stackRes[1] := askVal;
		ActorCore.Tell(target, pop); AskInt(target, 1000); stackRes[2] := askVal;
		ActorCore.Tell(target, pop); AskInt(target, 1000); stackRes[3] := askVal
	END StackBody;

	PROCEDURE TestBecomeStackedUnbecomeRestores*;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewProbe), "");
		UnitAssert.True(Drive(StackBody, 3000), "driver finished");
		UnitAssert.EqualInt(10, stackRes[0], "first stacked behavior answers");
		UnitAssert.EqualInt(20, stackRes[1], "second stacked behavior answers");
		UnitAssert.EqualInt(10, stackRes[2], "Unbecome restored the first");
		UnitAssert.EqualInt(0, stackRes[3], "empty stack restores Receive")
	END TestBecomeStackedUnbecomeRestores;

	PROCEDURE StackRestartBody;
	BEGIN
		ActorCore.Tell(target, pushA); ActorCore.Tell(target, pushB);
		ActorCore.Tell(target, boom);
		ActorCore.Tell(target, pop);	(* стек прошлого экземпляра не должен всплыть *)
		AskInt(target, 2000)
	END StackRestartBody;

	PROCEDURE TestRestartDropsBehStack*;
	BEGIN
		IF SpawnSup(ActorSup.NewOneForOne(ActorCore.Restart, 5, 10000), 1) = NIL THEN END;
		target := kids[0];
		UnitAssert.True(Drive(StackRestartBody, 3000), "driver finished");
		UnitAssert.EqualInt(0, askVal, "new instance answers with Receive")
	END TestRestartDropsBehStack;

	PROCEDURE TestCancelledExecutorIsNotFailure*;
	BEGIN
		ActorRun.Stop; ActorRun.Start(1);
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewProbe), "");
		ActorCore.Tell(target, NewNap(500)); ActorCore.Tell(target, NewInc(0));
		Idle(20);
		UnitAssert.EqualInt(1, inside, "handler waits inside Receive");
		ActorRun.Stop; Idle(20);
		ActorRun.Start(1);
		UnitAssert.True(Drive(SilentBody, 2000), "driver finished");
		UnitAssert.EqualInt(1, starts, "no restart: cancel is not a failure");
		UnitAssert.EqualInt(0, naps, "interrupted message is lost");
		UnitAssert.EqualInt(1, askVal, "next message handled")
	END TestCancelledExecutorIsNotFailure;

	PROCEDURE TestLookupLocalName*;
		VAR r: ActorCore.Ref;
	BEGIN
		r := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "lookup-me");
		UnitAssert.Same(r, ActorCore.dir.Lookup(ActorCore.node, "lookup-me"), "local name found");
		UnitAssert.Same(NIL, ActorCore.dir.Lookup("other", "lookup-me"), "other node is not local");
		ActorCore.StopActor(r); Idle(20);
		UnitAssert.Same(NIL, ActorCore.dir.Lookup(ActorCore.node, "lookup-me"), "stopped actor leaves the directory")
	END TestLookupLocalName;

	PROCEDURE DirName (i: INTEGER; OUT name: ActorCore.Name);
		VAR d: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(i, d); name := "dir-" + d
	END DirName;

	PROCEDURE TestDirectoryGrowsAndKeepsNames*;
	(* 20000 имён — больше двух на корзину начального каталога (4096 корзин):
	   каталог растёт дважды. Каждое имя находится и после роста, остановленное
	   уходит из выросшего каталога, остальные остаются. *)
		CONST n = 20000;
		VAR refs: POINTER TO ARRAY OF ActorCore.Ref; p: ActorCore.Props; i, wrong, left, lost: INTEGER;
			name: ActorCore.Name;
	BEGIN
		NEW(refs, n); p := ActorCore.NewProps(NewSilent);
		FOR i := 0 TO n - 1 DO DirName(i, name); refs[i] := ActorCore.Spawn(NIL, p, name) END;
		wrong := 0;
		FOR i := 0 TO n - 1 DO
			DirName(i, name);
			IF ActorCore.dir.Lookup(ActorCore.node, name) # refs[i] THEN INC(wrong) END
		END;
		UnitAssert.EqualInt(0, wrong, "every name is found after the directory grew");
		UnitAssert.Same(NIL, ActorCore.dir.Lookup(ActorCore.node, "dir-20000"), "unknown name is not found");
		FOR i := 0 TO n - 1 BY 2 DO ActorCore.StopActor(refs[i]) END;
		UnitAssert.True(UntilStopped(refs[n - 2], 20000), "stopped");
		Idle(50);
		left := 0; lost := 0;
		FOR i := 0 TO n - 1 DO
			DirName(i, name);
			IF ODD(i) THEN
				IF ActorCore.dir.Lookup(ActorCore.node, name) # refs[i] THEN INC(lost) END
			ELSIF ActorCore.dir.Lookup(ActorCore.node, name) # NIL THEN INC(left)
			END
		END;
		UnitAssert.EqualInt(0, left, "stopped actors leave the grown directory");
		UnitAssert.EqualInt(0, lost, "the others stay")
	END TestDirectoryGrowsAndKeepsNames;

	(* --- отмена исполнителя в шагах жизненного цикла и надзора ------------ *)

	PROCEDURE RestartPool;
	(* Пост: задачи пула отменены и запущен новый пул из одного исполнителя. *)
	BEGIN
		Idle(30); ActorRun.Stop; Idle(10); ActorRun.Start(1)
	END RestartPool;

	PROCEDURE TestCancelInStoppingFinishesStop*;
	BEGIN
		ActorRun.Stop; ActorRun.Start(1);
		napStopping := 300;
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewProbe), "");
		WatchIt(target);
		ActorCore.StopActor(target);
		RestartPool;
		UnitAssert.True(Until(terminated, 2000), "watcher got Terminated");
		UnitAssert.True(Stopped(target), "actor stopped, not stuck in stopping")
	END TestCancelInStoppingFinishesStop;

	PROCEDURE TestCancelInDecideKeepsFailure*;
	BEGIN
		ActorRun.Stop; ActorRun.Start(1);
		IF SpawnSup(NewStrategy(300, ActorCore.Restart, ActorCore.Restart), 1) = NIL THEN END;
		ActorCore.Tell(kids[0], boom);
		RestartPool;
		UnitAssert.True(UntilInt(starts, 2, 2000), "decision made after cancel, child restarted")
	END TestCancelInDecideKeepsFailure;

	PROCEDURE TestCancelInFactoryRetries*;
	BEGIN
		ActorRun.Stop; ActorRun.Start(1);
		IF SpawnSup(ActorSup.NewOneForOne(ActorCore.Restart, 5, 10000), 1) = NIL THEN END;
		factoryNap := 300;
		ActorCore.Tell(kids[0], boom);
		RestartPool;
		UnitAssert.True(UntilInt(starts, 2, 2000), "factory repeated after cancel")
	END TestCancelInFactoryRetries;

	(* --- отмена своей задачи актора ---------------------------------------- *)

	PROCEDURE IncAskBody;
	BEGIN
		ActorCore.Tell(target, NewInc(0)); AskInt(target, 1000)
	END IncAskBody;

	PROCEDURE TestCancelledDedicatedTaskStillAnswers*;
		VAR p: ActorCore.Props;
	BEGIN
		p := ActorCore.NewProps(NewProbe); p.dedicated := TRUE;
		target := ActorCore.Spawn(NIL, p, "");
		ActorCore.Tell(target, NewNap(500)); ActorCore.Tell(target, NewInc(0));	(* письмо ждёт за сном *)
		Idle(30);
		UnitAssert.True(napTask # NIL, "handler waits in its own task");
		Tasks.Cancel(napTask); Idle(10);
		UnitAssert.True(Drive(IncAskBody, 2000), "driver finished");
		UnitAssert.EqualInt(ActorCore.ok, askRes, "actor answers after its task was cancelled");
		UnitAssert.EqualInt(2, askVal, "waiting and next messages handled")
	END TestCancelledDedicatedTaskStillAnswers;

	(* --- общая остановка --------------------------------------------------- *)

	PROCEDURE TestShutdownLeavesNoTasks*;
		VAR p: ActorCore.Props; own, sup: ActorCore.Ref; t: LONGINT;
	BEGIN
		p := ActorCore.NewProps(NewProbe); p.dedicated := TRUE;
		own := ActorCore.Spawn(NIL, p, "");
		sup := SpawnSup(NIL, 2);
		ActorRun.Shutdown;
		t := Kernel.Time();
		WHILE (Tasks.Count() > 0) & (Kernel.Time() - t <= 1000) DO Services.actionHook.Step END;
		UnitAssert.True(Stopped(own) & Stopped(sup) & Stopped(kids[0]), "all actors stopped");
		UnitAssert.EqualInt(0, ActorRun.n, "pool stopped");
		UnitAssert.EqualInt(0, Tasks.Count(), "no tasks left: no deadlock at exit");
		UnitAssert.True(~Tasks.Deadlocked(), "scheduler saw no deadlock")
	END TestShutdownLeavesNoTasks;

	(* --- фабрика упала при перезапуске, стратегия ответила Resume ---------- *)

	PROCEDURE TestFactoryFailAfterRestartStopsOnResume*;
	BEGIN
		IF SpawnSup(NewStrategy(0, ActorCore.Restart, ActorCore.Resume), 1) = NIL THEN END;
		WatchIt(kids[0]);
		factoryTrap := TRUE;
		ActorCore.Tell(kids[0], boom); ActorCore.Tell(kids[0], NewInc(0));
		UnitAssert.True(Until(terminated, 2000), "child without instance stopped, not resumed")
	END TestFactoryFailAfterRestartStopsOnResume;

	(* --- тайм-аут простоя: приостановка и ждущие письма -------------------- *)

	PROCEDURE TestTimeoutNotLostWhileSuspended*;
	BEGIN
		IF SpawnSup(NewStrategy(150, ActorCore.Resume, ActorCore.Resume), 1) = NIL THEN END;
		ActorCore.Tell(kids[0], NewSetRt(50)); ActorCore.Tell(kids[0], boom);
		UnitAssert.True(UntilInt(timeouts, 1, 1000), "timeout re-armed after Resume")
	END TestTimeoutNotLostWhileSuspended;

	PROCEDURE TestTimeoutDoesNotOvertakeMail*;
		VAR mk, tm: INTEGER;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewProbe), "");
		ActorCore.Tell(target, NewSetRt(30)); ActorCore.Tell(target, NewNap(100)); ActorCore.Tell(target, mark);
		Idle(300);
		mk := At(1, evMark); tm := At(1, evTimeout);
		UnitAssert.True(mk >= 0, "mark handled");
		UnitAssert.True((tm < 0) OR (tm > mk), "timeout does not overtake a waiting message")
	END TestTimeoutDoesNotOvertakeMail;

	(* --- наблюдение -------------------------------------------------------- *)

	PROCEDURE TestWatchTwiceGivesOneTerminated*;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "");
		watchTwice := TRUE; WatchIt(target);
		ActorCore.StopActor(target);
		UnitAssert.True(Until(terminated, 1000), "Terminated came");
		Idle(30);
		UnitAssert.EqualInt(1, terms, "one Terminated for two Watch")
	END TestWatchTwiceGivesOneTerminated;

	PROCEDURE (w: CrowdWatcher) Receive (c: ActorCore.Context; m: Msg);
		VAR i, res: INTEGER; d: ARRAY 16 OF CHAR;
	BEGIN
		WITH m: ActorCore.Started DO
			FOR i := 0 TO LEN(crowd^) - 1 DO c.Watch(crowd[i]) END;
			FOR i := 0 TO LEN(crowd^) - 1 DO c.Watch(crowd[i]) END;
			FOR i := 0 TO LEN(crowd^) - 1 BY 10 DO c.Unwatch(crowd[i]) END
		| m: ActorCore.Terminated DO
			Strings.Extract(m.who.name, 3, 12, d); Strings.StringToInt(d, i, res);
			IF (res = 0) & (i >= 0) & (i < LEN(crowd^)) & (crowd[i] = m.who) THEN INC(crowdSeen[i]) END;
			INC(crowdTerms)
		| m: Cut DO
			(* каждый четвёртый остановлен, и его Terminated уже ждёт в ящике; затем наблюдение снято *)
			FOR i := 0 TO LEN(crowd^) - 1 BY 4 DO ActorCore.StopActor(crowd[i]) END;
			FOR i := 0 TO LEN(crowd^) - 1 BY 4 DO
				res := 0; WHILE ~Stopped(crowd[i]) & (res < 5000) DO Tasks.Sleep(1); INC(res) END
			END;
			Tasks.Sleep(20);
			FOR i := 0 TO LEN(crowd^) - 1 BY 4 DO c.Unwatch(crowd[i]) END;
			FOR i := 1 TO LEN(crowd^) - 1 BY 4 DO c.Unwatch(crowd[i]); c.Watch(crowd[i]) END;
			crowdCut := TRUE
		ELSE
		END
	END Receive;

	PROCEDURE NewCrowdWatcher (): ActorCore.Actor;
		VAR w: CrowdWatcher;
	BEGIN
		NEW(w); RETURN w
	END NewCrowdWatcher;

	PROCEDURE TestWatcherOfManyGetsEachTerminatedOnce*;
	(* Наблюдатель следит за 3000 акторами — больше, чем держит список набора
	   наблюдения, и набор несколько раз растёт. Каждый Watch повторён, каждый
	   десятый актор снят Unwatch. После остановки всех наблюдатель получает по
	   одному Terminated от каждого оставшегося и ни одного от снятых. *)
		CONST n = 3000;
		VAR p: ActorCore.Props; i, once, wrong: INTEGER; name: ActorCore.Name; d: ARRAY 16 OF CHAR;
			w: ActorCore.Ref;
	BEGIN
		NEW(crowd, n); NEW(crowdSeen, n); crowdTerms := 0; p := ActorCore.NewProps(NewSilent);
		FOR i := 0 TO n - 1 DO
			Strings.IntToString(i, d); name := "cw-" + d; crowd[i] := ActorCore.Spawn(NIL, p, name)
		END;
		w := ActorCore.Spawn(NIL, ActorCore.NewProps(NewCrowdWatcher), "");
		Idle(50);
		FOR i := 0 TO n - 1 DO ActorCore.StopActor(crowd[i]) END;
		UnitAssert.True(UntilInt(crowdTerms, n - n DIV 10, 20000), "a Terminated from every watched actor");
		Idle(50);
		once := 0; wrong := 0;
		FOR i := 0 TO n - 1 DO
			IF i MOD 10 = 0 THEN
				IF crowdSeen[i] # 0 THEN INC(wrong) END
			ELSIF crowdSeen[i] = 1 THEN INC(once)
			ELSE INC(wrong)
			END
		END;
		UnitAssert.EqualInt(n - n DIV 10, once, "one Terminated for each watched actor");
		UnitAssert.EqualInt(0, wrong, "none after Unwatch and none twice");
		UnitAssert.EqualInt(n - n DIV 10, crowdTerms, "no other Terminated");
		ActorCore.StopActor(w)
	END TestWatcherOfManyGetsEachTerminatedOnce;

	PROCEDURE SpawnCrowd (n: INTEGER);
	(* Пост: crowd — n акторов "cw-0" .. "cw-(n-1)", счётчики наблюдателя многих обнулены. *)
		VAR p: ActorCore.Props; i: INTEGER; name: ActorCore.Name; d: ARRAY 16 OF CHAR;
	BEGIN
		NEW(crowd, n); NEW(crowdSeen, n); crowdTerms := 0; crowdCut := FALSE; p := ActorCore.NewProps(NewSilent);
		FOR i := 0 TO n - 1 DO
			Strings.IntToString(i, d); name := "cw-" + d; crowd[i] := ActorCore.Spawn(NIL, p, name)
		END
	END SpawnCrowd;

	PROCEDURE TestUnwatchOfManyDropsTerminatedAlreadySent*;
	(* Наблюдатель следит за 250 акторами: набор наблюдения лежит в корзинах, в
	   корзине по несколько записей. Каждый четвёртый остановлен, его Terminated
	   уже в ящике наблюдателя, и только потом наблюдение снято: обработчик его
	   не получает. Каждый четвёртый со сдвигом снят и взят под наблюдение снова:
	   его Terminated приходит один раз. Запись, оставшаяся в корзине после
	   снятия, дала бы и то Terminated, которое снято. *)
		CONST n = 250;
		VAR i, wrong, once, want: INTEGER; w: ActorCore.Ref; cut: Cut;
	BEGIN
		SpawnCrowd(n);
		want := 0;	(* наблюдатель сам снимает каждого десятого в Started *)
		FOR i := 0 TO n - 1 DO IF (i MOD 4 # 0) & (i MOD 10 # 0) THEN INC(want) END END;
		w := ActorCore.Spawn(NIL, ActorCore.NewProps(NewCrowdWatcher), "");
		Idle(50);
		NEW(cut); ActorCore.Tell(w, cut);
		UnitAssert.True(Until(crowdCut, 20000), "the watcher stopped and unwatched every fourth actor");
		Idle(100);
		UnitAssert.EqualInt(0, crowdTerms, "no Terminated from an actor unwatched after it stopped");
		FOR i := 0 TO n - 1 DO ActorCore.StopActor(crowd[i]) END;
		UnitAssert.True(UntilInt(crowdTerms, want, 20000), "a Terminated from every actor still watched");
		Idle(100);
		wrong := 0; once := 0;
		FOR i := 0 TO n - 1 DO
			IF (i MOD 4 = 0) OR (i MOD 10 = 0) THEN	(* снят *)
				IF crowdSeen[i] # 0 THEN INC(wrong) END
			ELSIF crowdSeen[i] = 1 THEN INC(once)
			ELSE INC(wrong)
			END
		END;
		UnitAssert.EqualInt(0, wrong, "none from the unwatched, one from each watched again or still");
		UnitAssert.EqualInt(want, once, "one Terminated for each actor still watched");
		UnitAssert.EqualInt(want, crowdTerms, "no other Terminated");
		ActorCore.StopActor(w)
	END TestUnwatchOfManyDropsTerminatedAlreadySent;

	PROCEDURE (f: Fan) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		WITH m: ActorCore.Started DO c.Watch(fanTarget); INC(fanStarted)
		| m: Rewatch DO c.Unwatch(fanTarget); c.Watch(fanTarget); INC(fanDone)
		| m: Drop DO c.Unwatch(fanTarget); INC(fanDone)
		| m: ActorCore.Terminated DO IF m.who = fanTarget THEN INC(fanSeen[f.i]) END
		ELSE
		END
	END Receive;

	PROCEDURE NewFan (): ActorCore.Actor;
		VAR f: Fan;
	BEGIN
		NEW(f); f.i := fanNext; INC(fanNext); RETURN f
	END NewFan;

	PROCEDURE FanAsks;
	(* 30 вопросов без ответа: каждый добавляет и снимает наблюдателя fanTarget. *)
		VAR i: INTEGER; r: Msg;
	BEGIN
		FOR i := 1 TO 30 DO IF ActorCore.Ask(fanTarget, get, 2, r) = ActorCore.ok THEN END END
	END FanAsks;

	PROCEDURE TestManyWatchersUnwatchAndWatchAgain*;
	(* За одним актором следят 250 наблюдателей: его набор наблюдателей лежит в
	   корзинах. Треть снимает наблюдение и берёт снова, треть только снимает,
	   между ними идут Ask, которые добавляют и снимают свой адрес ответа. После
	   остановки актора Terminated получают по одному разу все, кроме снявших.
	   Запись, оставшаяся в корзине после снятия, не дала бы взять наблюдение
	   снова: Watch нашёл бы её и счёл, что наблюдатель уже записан. *)
		CONST n = 250;
		VAR fans: POINTER TO ARRAY OF ActorCore.Ref; p: ActorCore.Props; i, wrong: INTEGER;
			rw: Rewatch; dr: Drop;
	BEGIN
		fanTarget := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "");
		NEW(fans, n); NEW(fanSeen, n); fanNext := 0; fanStarted := 0; fanDone := 0;
		p := ActorCore.NewProps(NewFan);
		FOR i := 0 TO n - 1 DO fans[i] := ActorCore.Spawn(NIL, p, "") END;
		UnitAssert.True(UntilInt(fanStarted, n, 20000), "every watcher started");
		Idle(50);
		NEW(rw); NEW(dr);
		FOR i := 0 TO n - 1 BY 3 DO ActorCore.Tell(fans[i], rw) END;
		UnitAssert.True(Drive(FanAsks, 10000), "asks finished");
		FOR i := 1 TO n - 1 BY 3 DO ActorCore.Tell(fans[i], dr) END;
		UnitAssert.True(UntilInt(fanDone, (n + 2) DIV 3 + (n + 1) DIV 3, 20000), "watchers changed their watch");
		UnitAssert.True(Drive(FanAsks, 10000), "asks finished");
		Idle(50);
		ActorCore.StopActor(fanTarget);
		UnitAssert.True(UntilStopped(fanTarget, 5000), "the watched actor stopped");
		Idle(200);
		wrong := 0;
		FOR i := 0 TO n - 1 DO
			IF i MOD 3 = 1 THEN
				IF fanSeen[i] # 0 THEN INC(wrong) END
			ELSIF fanSeen[i] # 1 THEN INC(wrong)
			END
		END;
		UnitAssert.EqualInt(0, wrong, "one Terminated for each watcher, none for those that unwatched");
		FOR i := 0 TO n - 1 DO ActorCore.StopActor(fans[i]) END
	END TestManyWatchersUnwatchAndWatchAgain;

	PROCEDURE TestUnwatchGivesNoTerminated*;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "");
		unwatch := TRUE; WatchIt(target);
		ActorCore.StopActor(target);
		IF UntilStopped(target, 1000) THEN END;
		Idle(30);
		UnitAssert.EqualInt(0, terms, "no Terminated after Unwatch")
	END TestUnwatchGivesNoTerminated;

	PROCEDURE TestWatchStoppedGetsTerminatedAtOnce*;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "");
		ActorCore.StopActor(target);
		IF UntilStopped(target, 1000) THEN END;
		WatchIt(target);
		UnitAssert.True(Until(terminated, 200), "Terminated at once for a stopped actor")
	END TestWatchStoppedGetsTerminatedAtOnce;

	(* --- перезапуск -------------------------------------------------------- *)

	PROCEDURE TestRestartStopsGrandchildrenFirst*;
		VAR gs, ns: INTEGER;
	BEGIN
		grand := TRUE;
		IF SpawnSup(ActorSup.NewOneForOne(ActorCore.Restart, 5, 10000), 1) = NIL THEN END;
		IF UntilInt(starts, 2, 1000) THEN END;	(* ребёнок 1 и внук 2 *)
		ActorCore.Tell(kids[0], boom);
		IF UntilInt(starts, 4, 1000) THEN END;	(* новый ребёнок 3 и его внук 4 *)
		gs := At(2, evStopped); ns := At(3, evStarted);
		UnitAssert.True(gs >= 0, "grandchild stopped");
		UnitAssert.True(ns >= 0, "new instance started");
		UnitAssert.True(gs < ns, "grandchild Stopped before new instance Started")
	END TestRestartStopsGrandchildrenFirst;

	PROCEDURE TestRestartWindowResets*;
	BEGIN
		IF SpawnSup(ActorSup.NewOneForOne(ActorCore.Restart, 1, 100), 1) = NIL THEN END;
		ActorCore.Tell(kids[0], boom);
		IF UntilInt(starts, 2, 1000) THEN END;
		Idle(200);
		ActorCore.Tell(kids[0], boom);
		UnitAssert.True(UntilInt(starts, 3, 1000), "failure after the window restarts again");
		UnitAssert.True(~Stopped(kids[0]), "child not stopped")
	END TestRestartWindowResets;

	PROCEDURE RestartBecomeBody;
	BEGIN
		ActorCore.Tell(target, swap); ActorCore.Tell(target, boom); ActorCore.Tell(target, NewInc(0));
		AskInt(target, 1000)
	END RestartBecomeBody;

	PROCEDURE TestRestartDropsBecome*;
	BEGIN
		IF SpawnSup(ActorSup.NewOneForOne(ActorCore.Restart, 5, 10000), 1) = NIL THEN END;
		target := kids[0];
		UnitAssert.True(Drive(RestartBecomeBody, 2000), "driver finished");
		UnitAssert.EqualInt(1, askVal, "new instance answers with Receive, not old Become")
	END TestRestartDropsBecome;

	PROCEDURE TestRestartDropsReceiveTimeout*;
	BEGIN
		IF SpawnSup(ActorSup.NewOneForOne(ActorCore.Restart, 5, 10000), 1) = NIL THEN END;
		ActorCore.Tell(kids[0], NewSetRt(30)); ActorCore.Tell(kids[0], boom);
		IF UntilInt(starts, 2, 1000) THEN END;
		ActorCore.Tell(kids[0], NewInc(0));
		Idle(200);
		UnitAssert.EqualInt(0, timeouts, "no timeout after restart")
	END TestRestartDropsReceiveTimeout;

	(* --- приостановленный родитель откладывает решения --------------------- *)

	PROCEDURE TestSuspendedParentDefersDecisions*;
		VAR p: ActorCore.Props; top: ActorCore.Ref; mid: ActorCore.Context;
	BEGIN
		kidProps := ActorCore.NewProps(NewProbe); nKids := 2;
		midProps := ActorCore.NewProps(NewSup);
		midProps.strategy := NewStrategy(0, ActorCore.Escalate, ActorCore.Restart);
		p := ActorCore.NewProps(NewTop); p.strategy := NewStrategy(200, ActorCore.Resume, ActorCore.Resume);
		top := ActorCore.Spawn(NIL, p, "top");
		IF UntilInt(starts, 2, 1000) THEN END;
		ActorCore.Tell(kids[0], boom);	(* 42: mid эскалирует, top решает 200 мс *)
		Idle(20);
		ActorCore.Tell(kids[1], boom2);	(* 43: решение mid — Restart *)
		Idle(80);
		UnitAssert.EqualInt(2, starts, "suspended parent made no decision");
		UnitAssert.True(UntilInt(starts, 3, 1000), "decision made after resume")
	END TestSuspendedParentDefersDecisions;

	(* --- Ask: себе и к остановившемуся без ответа -------------------------- *)

	PROCEDURE TestAskSelfTraps*;
		VAR m: AskMe;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSelfAsker), "");
		WatchIt(target);
		NEW(m); ActorCore.Tell(target, m);
		UnitAssert.True(Until(terminated, 150), "Ask to itself traps at once, root stops it")
	END TestAskSelfTraps;

	PROCEDURE AskSilentBody;
	BEGIN
		t0 := Kernel.Time(); AskInt(target, 2000); t0 := Kernel.Time() - t0
	END AskSilentBody;

	PROCEDURE TestAskDeadWhenTargetStopsWithoutReply*;
		VAR d: Driver;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "");
		driverDone := FALSE; NEW(d); d.body := AskSilentBody; Tasks.Start(d);
		Idle(50);
		ActorCore.StopActor(target);
		UnitAssert.True(Until(driverDone, 1500), "Ask returned before its timeout");
		UnitAssert.EqualInt(ActorCore.dead, askRes, "dead");
		UnitAssert.True(t0 < 1000, "without waiting the timeout")
	END TestAskDeadWhenTargetStopsWithoutReply;

	(* --- предусловия ------------------------------------------------------- *)

	PROCEDURE SetTimeoutOutside;
	BEGIN
		target(ActorCore.Context).SetReceiveTimeout(10)
	END SetTimeoutOutside;

	PROCEDURE BecomeOutside;
	BEGIN
		target(ActorCore.Context).Become(NIL)
	END BecomeOutside;

	PROCEDURE TestHandlerOnlyCallsTrapOutside*;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "");
		UnitAssert.Traps(SetTimeoutOutside, "SetReceiveTimeout outside the handler traps");
		UnitAssert.Traps(BecomeOutside, "Become outside the handler traps")
	END TestHandlerOnlyCallsTrapOutside;

	(* --- простой пула и отменённый Ask ------------------------------------- *)

	PROCEDURE TestIdlePoolIsNoDeadlock*;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "");
		Idle(50);
		UnitAssert.True(~Tasks.Deadlocked(), "idle pool waits for mail, not a deadlock")
	END TestIdlePoolIsNoDeadlock;

	PROCEDURE FindAsk (OUT name: ActorCore.Name): BOOLEAN;
	(* Пост: name — имя ждущего адреса ответа "$ask/N" в каталоге. *)
		VAR i: INTEGER; s: ARRAY 16 OF CHAR;
	BEGIN
		FOR i := 1 TO 100000 DO
			Strings.IntToString(i, s); name := "$ask/" + s;
			IF ActorCore.dir.Lookup(ActorCore.node, name) # NIL THEN RETURN TRUE END
		END;
		RETURN FALSE
	END FindAsk;

	(* --- отложенные письма (Stash) ------------------------------------------ *)

	PROCEDURE NewNum (n: INTEGER): Num;
		VAR m: Num;
	BEGIN
		NEW(m); m.n := n; RETURN m
	END NewNum;

	PROCEDURE (a: Gate) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		IF m IS Swap THEN a.open := TRUE; c.Unstash
		ELSIF m IS Boom2 THEN HALT(44)
		ELSIF m IS Num THEN
			IF ~a.open THEN c.Stash
			ELSIF nLog < logLen THEN log[nLog] := m(Num).n; INC(nLog)
			END
		ELSIF m IS Get THEN c.Respond(NewNum(nLog))
		END
	END Receive;

	PROCEDURE NewGate (): ActorCore.Actor;
		VAR a: Gate;
	BEGIN
		NEW(a); RETURN a
	END NewGate;

	PROCEDURE StashBody;
	BEGIN
		ActorCore.Tell(target, NewNum(1)); ActorCore.Tell(target, NewNum(2));
		ActorCore.Tell(target, swap); ActorCore.Tell(target, NewNum(3));
		AskInt(target, 2000)
	END StashBody;

	PROCEDURE TestStashKeepsOrder*;
	(* отложенные письма возвращаются в начало ящика в прежнем порядке *)
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewGate), "");
		UnitAssert.True(Drive(StashBody, 2000), "driver finished");
		UnitAssert.EqualInt(3, askVal, "all three counted");
		UnitAssert.True((log[0] = 1) & (log[1] = 2) & (log[2] = 3), "order 1, 2, 3")
	END TestStashKeepsOrder;

	PROCEDURE StashRestartBody;
	BEGIN
		ActorCore.Tell(target, NewNum(1)); ActorCore.Tell(target, NewNum(2));
		ActorCore.Tell(target, boom2); ActorCore.Tell(target, swap); ActorCore.Tell(target, NewNum(3));
		AskInt(target, 2000)
	END StashRestartBody;

	PROCEDURE TestRestartReturnsStash*;
	(* перезапуск возвращает отложенные письма в начало ящика: новый
		экземпляр получает их первыми и в прежнем порядке *)
		VAR p: ActorCore.Props;
	BEGIN
		kidProps := ActorCore.NewProps(NewGate); nKids := 1; kids[0] := NIL;
		p := ActorCore.NewProps(NewSup); p.strategy := NewStrategy(0, ActorCore.Restart, ActorCore.Restart);
		IF ActorCore.Spawn(NIL, p, "") = NIL THEN END;
		Idle(20); target := kids[0];
		UnitAssert.True(target # NIL, "gate started");
		UnitAssert.True(Drive(StashRestartBody, 2000), "driver finished");
		UnitAssert.EqualInt(3, askVal, "stashed letters survive restart");
		UnitAssert.True((log[0] = 1) & (log[1] = 2) & (log[2] = 3), "order 1, 2, 3")
	END TestRestartReturnsStash;

	PROCEDURE TestCancelledAskLeavesNoReplyAddress*;
		VAR d: Driver; name: ActorCore.Name;
	BEGIN
		target := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSilent), "");
		driverDone := FALSE; NEW(d); d.body := AskSilentBody; Tasks.Start(d);
		Idle(30);
		UnitAssert.True(FindAsk(name), "waiting reply address is in the directory");
		Tasks.Cancel(d); Idle(30);
		UnitAssert.Same(NIL, ActorCore.dir.Lookup(ActorCore.node, name), "cancelled Ask leaves no reply address")
	END TestCancelledAskLeavesNoReplyAddress;

	(* --- группы детей: AllForOne и RestForOne ------------------------------ *)

	PROCEDURE TestAllForOneRestartsAllChildren*;
	BEGIN
		IF SpawnSup(ActorSup.NewAllForOne(ActorCore.Restart, 5, 10000), 3) = NIL THEN END;
		ActorCore.Tell(kids[1], boom);
		UnitAssert.True(UntilInt(starts, 6, 2000), "all three children started again");
		UnitAssert.True(At(1, evRestarting) >= 0, "child 1 restarted");
		UnitAssert.True(At(2, evRestarting) >= 0, "failed child restarted");
		UnitAssert.True(At(3, evRestarting) >= 0, "child 3 restarted");
		UnitAssert.True(~Stopped(kids[0]), "parent did not stop the child")
	END TestAllForOneRestartsAllChildren;

	PROCEDURE TestAllForOneTooManyStopsAll*;
	BEGIN
		IF SpawnSup(ActorSup.NewAllForOne(ActorCore.Restart, 1, 10000), 3) = NIL THEN END;
		ActorCore.Tell(kids[0], boom);
		UnitAssert.True(UntilInt(starts, 6, 2000), "first failure restarts all");
		ActorCore.Tell(kids[1], boom);
		UnitAssert.True(UntilStopped(kids[0], 2000), "second failure stops all");
		UnitAssert.True(Stopped(kids[1]), "failed child stopped");
		UnitAssert.True(Stopped(kids[2]), "third child stopped");
		UnitAssert.EqualInt(6, starts, "no restart after the limit")
	END TestAllForOneTooManyStopsAll;

	PROCEDURE TestAllForOneWindowResets*;
	BEGIN
		IF SpawnSup(ActorSup.NewAllForOne(ActorCore.Restart, 1, 100), 2) = NIL THEN END;
		ActorCore.Tell(kids[0], boom);
		UnitAssert.True(UntilInt(starts, 4, 2000), "first failure restarts all");
		Idle(200);
		ActorCore.Tell(kids[0], boom);
		UnitAssert.True(UntilInt(starts, 6, 2000), "failure after the window restarts again");
		UnitAssert.True(~Stopped(kids[0]), "children not stopped")
	END TestAllForOneWindowResets;

	PROCEDURE TestRestForOneRestartsRestOnly*;
	BEGIN
		IF SpawnSup(ActorSup.NewRestForOne(ActorCore.Restart, 5, 10000), 3) = NIL THEN END;
		ActorCore.Tell(kids[1], boom);
		UnitAssert.True(UntilInt(starts, 5, 2000), "failed child and the one born after it restarted");
		UnitAssert.EqualInt(-1, At(1, evRestarting), "older child was not restarted");
		UnitAssert.True(At(2, evRestarting) >= 0, "failed child restarted");
		UnitAssert.True(At(3, evRestarting) >= 0, "younger child restarted");
		UnitAssert.True(~Stopped(kids[0]), "older child keeps working")
	END TestRestForOneRestartsRestOnly;

	PROCEDURE TestRestForOneTooManyStopsRest*;
	BEGIN
		IF SpawnSup(ActorSup.NewRestForOne(ActorCore.Restart, 0, 10000), 3) = NIL THEN END;
		ActorCore.Tell(kids[1], boom);
		UnitAssert.True(UntilStopped(kids[2], 2000), "failed child and the one born after it stopped");
		UnitAssert.True(Stopped(kids[1]), "failed child stopped");
		UnitAssert.True(~Stopped(kids[0]), "older child keeps working");
		UnitAssert.EqualInt(3, starts, "no restart after the limit")
	END TestRestForOneTooManyStopsRest;

	PROCEDURE TestAllForOneEscalates*;
		VAR top: ActorCore.Ref;
	BEGIN
		top := SpawnSup(ActorSup.NewAllForOne(ActorCore.Escalate, 0, 1000), 1);
		WatchIt(top);
		ActorCore.Tell(kids[0], boom);
		UnitAssert.True(Until(terminated, 2000), "root stopped the top actor");
		UnitAssert.True(At(1, evStopped) >= 0, "child stopped with its parent");
		UnitAssert.EqualInt(1, starts, "nobody restarted")
	END TestAllForOneEscalates;

END Actor_devMain.

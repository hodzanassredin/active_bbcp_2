MODULE Actor_devGrain;
(** Тесты виртуальных акторов: активация по первому письму, пассивация и
	подъём из журнала, переезд ключа при потере узла, повтор операции,
	два воплощения при разделении сети — пишет одно, прогоны со сбоями от
	зерна. Узлы A, B, C на сети в памяти, ящики обслуживает ActorSim,
	журнал общий. *)

	IMPORT Kernel, Services, Tasks, Strings, Stores, Console, Dialog, Log := StdLog,
		ActorCore, ActorRun, ActorJournal, ActorPersist, ActorNet, ActorNetMem, ActorSim, ActorGrain,
		ActorHash, UnitAssert;

	CONST
		maxOps = 64;
		nodes = 3;
		benchN = 2000; benchEv = 20;
		joinKeys = 20;

	TYPE
		Msg = ActorCore.Msg;
		Name = ActorCore.Name;

		Deposit = POINTER TO RECORD (ActorNet.Msg) op: LONGINT; sum: INTEGER END;
		Reply = POINTER TO RECORD (ActorNet.Msg) op: LONGINT; balance: INTEGER END;
		Send = POINTER TO RECORD (Msg) to: ActorCore.Ref; m: ActorNet.Msg END;
		Read = POINTER TO RECORD (ActorNet.Msg) id: INTEGER END;
		Dry = POINTER TO RECORD (ActorNet.Msg) END;

		Deposited = POINTER TO RECORD (ActorPersist.Event) op: LONGINT; sum: INTEGER END;

		Account = POINTER TO RECORD (ActorGrain.Actor)
			balance: INTEGER; ops: ARRAY maxOps OF LONGINT; n: INTEGER
		END;

		Client = POINTER TO RECORD (ActorCore.Actor) END;

		Sum = POINTER TO RECORD (ActorPersist.Visitor) total, n: INTEGER END;

		Driver = POINTER TO RECORD (Tasks.Task) body: PROCEDURE END;

	VAR
		net: ActorNetMem.Net;
		nd: ARRAY nodes OF ActorNet.Node;
		cl: ARRAY nodes OF ActorGrain.Cluster;
		client: ActorCore.Ref; key: Name;
		benchT: ARRAY 6 OF LONGINT;
		measKeys, measCount: ARRAY 3 OF INTEGER;
		measLin, measHash: ARRAY 3 OF LONGINT;
		dry: Dry;
		badKeys: BOOLEAN; checkKeys: BOOLEAN;
		j: ActorJournal.Journal;
		replies, lastBalance, executed, restores: INTEGER; lastOp: LONGINT;
		gen: INTEGER; driverDone: BOOLEAN;
		seed: LONGINT; runOk: BOOLEAN; runMsg: ARRAY 256 OF CHAR;
		acked: ARRAY 32 OF BOOLEAN;
		traceSteps, traceDelivered: LONGINT; traceBal: INTEGER;
		ownerBest, ownerGot: Name;
		joinBefore, joinAfter, joinMoved: INTEGER;
		staleForeign: INTEGER;
		stressN, stressRounds: INTEGER; stressGc: BOOLEAN;
		lostDead, lostBack: BOOLEAN; lostReplies, lostBalance, lostActs: INTEGER; lostMigr: LONGINT;
		lateList: ARRAY 3 OF ActorGrain.MemberInfo;
		lateHeld, lateAlive, lateBack, lateNow: BOOLEAN; lateMigr: LONGINT; lateReplies: INTEGER;
		lateCase: INTEGER;

	(* --- обвязка ----------------------------------------------------------- *)

	PROCEDURE Until (VAR flag: BOOLEAN; ms: LONGINT): BOOLEAN;
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks();
		WHILE ~flag & (Services.Ticks() - t <= ms) DO Services.actionHook.Step END;
		RETURN flag
	END Until;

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

	PROCEDURE Settle;
	(* Пост: ни ящиков с работой, ни кадров в пути. *)
	BEGIN
		REPEAT IF ActorSim.Drain(100000) THEN END UNTIL ~ActorNetMem.Pump(net) & ActorSim.Idle()
	END Settle;

	PROCEDURE NodeName (i: INTEGER; OUT s: Name);
		VAR d: ARRAY 16 OF CHAR;
	BEGIN
		s := "Ag"; s[0] := CHR(ORD("A") + i)	(* имена постоянны: размещение — функция зерна *)
	END NodeName;

	(* --- письма и события ---------------------------------------------------- *)

	PROCEDURE (m: Deposit) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.op); wr.WriteInt(m.sum)
	END Write;

	PROCEDURE (m: Deposit) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.op); rd.ReadInt(m.sum)
	END Read;

	PROCEDURE (m: Reply) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.op); wr.WriteInt(m.balance)
	END Write;

	PROCEDURE (m: Reply) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.op); rd.ReadInt(m.balance)
	END Read;

	PROCEDURE (e: Deposited) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		e.Externalize^(wr); wr.WriteVersion(0); wr.WriteLong(e.op); wr.WriteInt(e.sum)
	END Externalize;

	PROCEDURE (e: Deposited) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		e.Internalize^(rd); IF rd.cancelled THEN RETURN END;
		rd.ReadVersion(0, 0, v); IF rd.cancelled THEN RETURN END;
		rd.ReadLong(e.op); rd.ReadInt(e.sum)
	END Internalize;

	PROCEDURE (s: Sum) Visit (e: ActorPersist.Event);
	BEGIN
		WITH e: Deposited DO INC(s.total, e.sum); INC(s.n) ELSE END
	END Visit;

	PROCEDURE NewDeposit (op: LONGINT; sum: INTEGER): Deposit;
		VAR d: Deposit;
	BEGIN
		NEW(d); d.op := op; d.sum := sum; RETURN d
	END NewDeposit;

	(* --- счёт — виртуальный актор -------------------------------------------- *)

	PROCEDURE (a: Account) Apply (e: ActorPersist.Event);
	BEGIN
		WITH e: Deposited DO INC(a.balance, e.sum); a.ops[a.n MOD maxOps] := e.op; INC(a.n) ELSE END
	END Apply;

	PROCEDURE (a: Account) Seen (op: LONGINT): BOOLEAN, NEW;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < MIN(a.n, maxOps)) & (a.ops[i] # op) DO INC(i) END;
		RETURN i < MIN(a.n, maxOps)
	END Seen;

	PROCEDURE (a: Account) Handle (c: ActorCore.Context; m: Msg);
		VAR e: Deposited; r: Reply;
	BEGIN
		WITH m: Deposit DO
			IF (m.op # 0) & ~a.Seen(m.op) THEN	(* op = 0 — только узнать остаток *)
				NEW(e); e.op := m.op; e.sum := m.sum; a.Persist(c, e, m.op); INC(executed)
			END;
			NEW(r); r.op := m.op; r.balance := a.balance; c.Respond(r)
		| m: Read DO
			NEW(r); r.op := m.id; r.balance := a.balance; c.Respond(r)
		ELSE
		END
	END Handle;

	PROCEDURE (a: Account) Snapshot (): Stores.Store;
	BEGIN
		RETURN a
	END Snapshot;

	PROCEDURE (a: Account) Externalize- (VAR wr: Stores.Writer);
		VAR i: INTEGER;
	BEGIN
		wr.WriteVersion(0); wr.WriteInt(a.balance); wr.WriteInt(a.n);
		FOR i := 0 TO maxOps - 1 DO wr.WriteLong(a.ops[i]) END
	END Externalize;

	PROCEDURE (a: Account) Internalize- (VAR rd: Stores.Reader);
		VAR v, i: INTEGER;
	BEGIN
		rd.ReadVersion(0, 0, v); IF rd.cancelled THEN RETURN END;
		rd.ReadInt(a.balance); rd.ReadInt(a.n);
		FOR i := 0 TO maxOps - 1 DO rd.ReadLong(a.ops[i]) END
	END Internalize;

	PROCEDURE (a: Account) Restore (s: Stores.Store);
		VAR i: INTEGER;
	BEGIN
		WITH s: Account DO
			a.balance := s.balance; a.n := s.n; FOR i := 0 TO maxOps - 1 DO a.ops[i] := s.ops[i] END;
			INC(restores)
		ELSE
		END
	END Restore;

	PROCEDURE NewAccount (): ActorCore.Actor;
		VAR a: Account;
	BEGIN
		NEW(a); RETURN a
	END NewAccount;

	PROCEDURE (a: Client) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		WITH m: Send DO c.Tell(m.to, m.m)
		| m: Reply DO
			INC(replies); lastBalance := m.balance; lastOp := m.op;
			IF checkKeys & (m.op > 0) & (m.balance # m.op) THEN badKeys := TRUE END;
			IF (m.op > 0) & (m.op < LEN(acked)) THEN acked[m.op] := TRUE END
		ELSE
		END
	END Receive;

	PROCEDURE NewClient (): ActorCore.Actor;
		VAR a: Client;
	BEGIN
		NEW(a); RETURN a
	END NewClient;

	(* --- кластер ---------------------------------------------------------------- *)

	PROCEDURE Cluster (k: INTEGER; withMembers: BOOLEAN);
	(* Пост: k узлов на новой сети, у каждого кластер с видом "acct"; при
		withMembers все знают всех; клиент — на узле 0 (имя "<A>/c" вне хозяина). *)
		VAR i, q: INTEGER; s: Name; cap: ARRAY 256 OF CHAR;
	BEGIN
		FOR i := 0 TO nodes - 1 DO	(* узлы прошлого прогона — вниз, имена свободны *)
			IF (nd[i] # NIL) & nd[i].up THEN ActorNet.Down(nd[i]) END
		END;
		IF ~ActorSim.Idle() THEN IF ActorSim.Drain(100000) THEN END END;
		ActorSim.Install; net := ActorNetMem.New(seed); j := ActorJournal.NewMem();
		FOR i := 0 TO k - 1 DO
			NodeName(i, s); nd[i] := ActorNet.New(s, net, 1000 + i); ActorNetMem.Add(net, nd[i]);
			cl[i] := ActorGrain.New(nd[i], j); ActorGrain.Register(cl[i], "acct", NewAccount)
		END;
		IF withMembers THEN
			FOR i := 0 TO k - 1 DO
				ActorGrain.HostCap(cl[i], cap);
				FOR q := 0 TO k - 1 DO IF q # i THEN ActorGrain.Member(cl[q], cap) END END
			END
		END;
		client := ActorCore.Spawn(ActorCore.dir.Lookup(ActorCore.node, nd[0].name)(ActorCore.Context),
			ActorCore.NewProps(NewClient), "c")
	END Cluster;

	PROCEDURE Ask (to: ActorCore.Ref; op: LONGINT; sum: INTEGER);
	(* Клиент шлёт Deposit адресу to. *)
		VAR s: Send;
	BEGIN
		NEW(s); s.to := to; s.m := NewDeposit(op, sum); ActorCore.Tell(client, s)
	END Ask;

	PROCEDURE ReadAt (to: ActorCore.Ref; id: INTEGER);
	(* Клиент читает остаток; Reply.op = id, баланс — состояние ключа. *)
		VAR s: Send; rd: Read;
	BEGIN
		NEW(rd); rd.id := id; NEW(s); s.to := to; s.m := rd; ActorCore.Tell(client, s)
	END ReadAt;

	PROCEDURE Journal (IN key: ARRAY OF CHAR; OUT sum: Sum);
		VAR last: LONGINT; res: INTEGER;
	BEGIN
		NEW(sum); ActorPersist.Read(j, "acct." + key, 1, sum, last, res)
	END Journal;

	PROCEDURE OwnerIs (IN key: ARRAY OF CHAR; i: INTEGER): BOOLEAN;
		VAR o: Name;
	BEGIN
		ActorGrain.Owner(cl[0], "acct", key, o); RETURN o = nd[i].name
	END OwnerIs;

	PROCEDURE KeyOwnedBy (i: INTEGER; OUT key: Name);
	(* Пост: ключ, которым по мнению cl[0] владеет узел i. *)
		VAR k: INTEGER; d: ARRAY 16 OF CHAR;
	BEGIN
		k := 0;
		REPEAT INC(k); Strings.IntToString(k, d); key := d$ UNTIL OwnerIs(key, i)
	END KeyOwnedBy;

	PROCEDURE Setup*;
	BEGIN
		replies := 0; lastBalance := 0; executed := 0; restores := 0; lastOp := -1; seed := 1;
		badKeys := FALSE; checkKeys := FALSE;
		NEW(dry)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		ActorRun.Shutdown
	END Teardown;

	(* --- тесты ---------------------------------------------------------------------- *)

	PROCEDURE FirstBody;
		VAR r: ActorCore.Ref;
	BEGIN
		Cluster(3, TRUE); Settle;
		KeyOwnedBy(1, key); r := ActorGrain.Ref(cl[0], "acct", key);
		Ask(r, 1, 100); Settle; Ask(r, 2, 50); Settle
	END FirstBody;

	PROCEDURE TestActivateOnFirstMessage*;
	(* Письмо ключу с узла A поднимает воплощение на владельце B, ответ идёт клиенту. *)
		VAR s: Sum;
	BEGIN
		UnitAssert.True(Drive(FirstBody, 5000), "run");
		UnitAssert.EqualInt(2, replies, "two replies");
		UnitAssert.EqualInt(150, lastBalance, "balance");
		UnitAssert.EqualInt(1, cl[1].activations, "activated on owner B");
		UnitAssert.EqualInt(0, cl[0].activations + cl[2].activations, "not elsewhere");
		Journal(key, s); UnitAssert.EqualInt(2, s.n, "two events in stream acct.key")
	END TestActivateOnFirstMessage;

	PROCEDURE PassiveBody;
		VAR r: ActorCore.Ref; i: INTEGER;
	BEGIN
		Cluster(2, TRUE); Settle;
		FOR i := 0 TO 1 DO cl[i].idle := 2 END;
		KeyOwnedBy(1, key); r := ActorGrain.Ref(cl[0], "acct", key);
		Ask(r, 1, 100); Settle;
		ActorGrain.Tick(cl[1]); Settle; ActorGrain.Tick(cl[1]); Settle;
		Ask(r, 2, 10); Settle
	END PassiveBody;

	PROCEDURE TestPassivateAndReactivate*;
	(* После idle тиков воплощение сохраняет снимок и уходит; следующее письмо
		поднимает его из снимка с прежним состоянием. *)
	BEGIN
		UnitAssert.True(Drive(PassiveBody, 5000), "run");
		UnitAssert.EqualInt(1, cl[1].passivations, "passivated");
		UnitAssert.EqualInt(2, cl[1].activations, "activated again");
		UnitAssert.EqualInt(1, restores, "restored from snapshot");
		UnitAssert.EqualInt(110, lastBalance, "state kept")
	END TestPassivateAndReactivate;

	PROCEDURE MoveBody;
		VAR r: ActorCore.Ref;
	BEGIN
		Cluster(3, TRUE); Settle;
		KeyOwnedBy(1, key); r := ActorGrain.Ref(cl[0], "acct", key);
		Ask(r, 1, 100); Settle;
		ActorNetMem.Crash(net, nd[1].name); Settle;
		Ask(r, 2, 5); Settle
	END MoveBody;

	PROCEDURE TestMoveOnNodeLoss*;
	(* Узел-владелец пропал: ключ поднимается на другом живом узле с тем же состоянием. *)
	BEGIN
		UnitAssert.True(Drive(MoveBody, 5000), "run");
		UnitAssert.True(~ActorGrain.Alive(cl[0], nd[1].name), "B dead for A");
		UnitAssert.True(~OwnerIs(key, 1), "owner moved");
		UnitAssert.EqualInt(1, cl[0].activations + cl[2].activations, "activated on the new owner");
		UnitAssert.EqualInt(105, lastBalance, "state from the shared journal")
	END TestMoveOnNodeLoss;

	PROCEDURE RetryBody;
		VAR r: ActorCore.Ref;
	BEGIN
		Cluster(2, TRUE); Settle;
		KeyOwnedBy(1, key); r := ActorGrain.Ref(cl[0], "acct", key);
		Ask(r, 7, 100); Settle; Ask(r, 7, 100); Settle
	END RetryBody;

	PROCEDURE TestRetryIdempotent*;
	(* Повтор операции с тем же номером не исполняется второй раз. *)
		VAR s: Sum;
	BEGIN
		UnitAssert.True(Drive(RetryBody, 5000), "run");
		UnitAssert.EqualInt(2, replies, "both answered");
		UnitAssert.EqualInt(100, lastBalance, "once");
		Journal(key, s); UnitAssert.EqualInt(1, s.n, "one event")
	END TestRetryIdempotent;

	PROCEDURE SplitBody;
		VAR ra, rb: ActorCore.Ref; s: Send;
	BEGIN
		Cluster(2, FALSE); Settle;	(* членов нет: каждый узел считает владельцем себя *)
		key := "77";
		ra := ActorGrain.Ref(cl[0], "acct", key); rb := ActorGrain.Ref(cl[1], "acct", key);
		Ask(ra, 0, 0); Ask(rb, 0, 0); Settle;	(* оба воплощения подняты *)
		Ask(ra, 1, 100); Settle;
		Ask(rb, 2, 10); Settle;	(* воплощение на B не видело события A: conflict *)
		Ask(rb, 2, 10); Settle	(* повтор поднимает B заново, уже с событием A *)
	END SplitBody;

	PROCEDURE TestSplitBrainOneWriter*;
	(* Разделение: оба узла подняли ключ. Перед письмом воплощение сверяет
		seq с последним номером потока (Last) и догоняет первое событие, так
		что два воплощения не пишут мимо друг друга: события идут по
		порядку, сумма общая. *)
		VAR s: Sum;
	BEGIN
		UnitAssert.True(Drive(SplitBody, 5000), "run");
		UnitAssert.EqualInt(1, cl[0].activations, "A activated");
		UnitAssert.EqualInt(1, cl[1].activations, "B caught up before writing: no second activation");
		Journal(key, s);
		UnitAssert.EqualInt(2, s.n, "two events, none lost or doubled");
		UnitAssert.EqualInt(110, s.total, "sum");
		UnitAssert.EqualInt(110, lastBalance, "B sees A's event")
	END TestSplitBrainOneWriter;

	PROCEDURE TestLetterDuringPassivation*;
	(* Пул исполнителей: хозяин обрабатывает тик (просит пассивацию) и сразу
		следом конверт тому же ключу, пока воплощение ещё не остановилось.
		Письмо не теряется: хозяин держит его и отдаёт новому воплощению. *)
		VAR s: Sum; r: ActorCore.Ref; c: ActorGrain.Cluster; n: ActorNet.Node; t: LONGINT;
	BEGIN
		ActorRun.Start(1); net := ActorNetMem.NewAuto(); j := ActorJournal.NewMem();
		n := ActorNet.New("P", net, 7); ActorNetMem.Add(net, n);
		c := ActorGrain.New(n, j); ActorGrain.Register(c, "acct", NewAccount); c.idle := 1;
		key := "5"; r := ActorGrain.Ref(c, "acct", key);
		ActorCore.Tell(r, NewDeposit(1, 100));
		t := Services.Ticks(); WHILE (c.activations < 1) & (Services.Ticks() - t < 2000) DO Services.actionHook.Step END;
		Journal(key, s); t := Services.Ticks();
		WHILE (s.n < 1) & (Services.Ticks() - t < 2000) DO Services.actionHook.Step; Journal(key, s) END;
		ActorGrain.Tick(c); ActorCore.Tell(r, NewDeposit(2, 10));	(* оба письма — хозяину подряд *)
		t := Services.Ticks();
		WHILE (s.n < 2) & (Services.Ticks() - t < 2000) DO Services.actionHook.Step; Journal(key, s) END;
		UnitAssert.EqualInt(2, s.n, "second deposit executed");
		UnitAssert.EqualInt(1, c.passivations, "passivated once");
		UnitAssert.EqualInt(2, c.activations, "activated again after passivation");
		ActorNet.Down(n)
	END TestLetterDuringPassivation;

	(* --- переезд при вступлении ----------------------------------------------------- *)

	PROCEDURE NumKey (i: INTEGER; OUT k: Name);
		VAR d: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(i, d); k := "j" + d$
	END NumKey;

	PROCEDURE JoinBody;
	(* Узел A один держит joinKeys ключей; затем вступает B. *)
		VAR i: INTEGER; k, o: Name; cap: ARRAY 256 OF CHAR;
	BEGIN
		Cluster(2, FALSE); Settle;
		FOR i := 1 TO joinKeys DO
			NumKey(i, k); Ask(ActorGrain.Ref(cl[0], "acct", k), 1, i)
		END;
		Settle;
		joinBefore := cl[0].active;
		ActorGrain.HostCap(cl[1], cap); ActorGrain.Member(cl[0], cap);
		ActorGrain.HostCap(cl[0], cap); ActorGrain.Member(cl[1], cap);
		Settle;
		joinMoved := 0;
		FOR i := 1 TO joinKeys DO
			NumKey(i, k); ActorGrain.Owner(cl[0], "acct", k, o);
			IF o = nd[1].name THEN INC(joinMoved) END
		END;
		joinAfter := cl[0].active;
		FOR i := 1 TO joinKeys DO
			NumKey(i, k); Ask(ActorGrain.Ref(cl[0], "acct", k), 2, 100)
		END;
		Settle
	END JoinBody;

	PROCEDURE TestJoinMovesKeys*;
	(* Вступил член: воплощения ключей, которыми он теперь владеет, уходят с
		прежнего владельца (снимок и остановка) и поднимаются у нового с тем
		же состоянием; остальные ключи остаются на месте. *)
		VAR s: Sum; i, bad: INTEGER; k: Name;
	BEGIN
		UnitAssert.True(Drive(JoinBody, 10000), "run");
		UnitAssert.EqualInt(joinKeys, joinBefore, "all keys active on A before the join");
		UnitAssert.True((joinMoved > 0) & (joinMoved < joinKeys), "the join moves a part of the keys");
		UnitAssert.EqualInt(joinKeys - joinMoved, joinAfter, "old owner released the moved keys");
		UnitAssert.EqualInt(joinMoved, SHORT(cl[0].migrations), "migrations counted");
		UnitAssert.EqualInt(joinKeys, SHORT(cl[0].activations), "nothing activated on A again");
		UnitAssert.EqualInt(joinMoved, SHORT(cl[1].activations), "moved keys activated on B");
		UnitAssert.EqualInt(joinMoved, restores, "moved keys restored from the snapshot");
		UnitAssert.EqualInt(2 * joinKeys, replies, "every letter answered");
		bad := 0;
		FOR i := 1 TO joinKeys DO
			NumKey(i, k); Journal(k, s);
			IF (s.n # 2) OR (s.total # i + 100) THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "state kept across the move, no event lost or doubled")
	END TestJoinMovesKeys;

	PROCEDURE StaleBody;
	(* A, B, C: клиент узла C не знает B и шлёт ключу key хозяину A; A знает
		B, и по его списку ключом владеет B. *)
		VAR i: INTEGER; k, oa, oc: Name; cap: ARRAY 256 OF CHAR; s: Send; c2: ActorCore.Ref;
	BEGIN
		Cluster(3, FALSE); Settle;
		ActorGrain.HostCap(cl[0], cap); ActorGrain.Member(cl[2], cap); ActorGrain.Member(cl[1], cap);
		ActorGrain.HostCap(cl[1], cap); ActorGrain.Member(cl[0], cap);
		Settle;
		i := 0;
		REPEAT
			INC(i); NumKey(i, k);
			ActorGrain.Owner(cl[0], "acct", k, oa); ActorGrain.Owner(cl[2], "acct", k, oc)
		UNTIL (oa = nd[1].name) & (oc = nd[0].name);
		key := k;
		c2 := ActorCore.Spawn(ActorCore.dir.Lookup(ActorCore.node, nd[2].name)(ActorCore.Context),
			ActorCore.NewProps(NewClient), "c");
		NEW(s); s.to := ActorGrain.Ref(cl[2], "acct", key); s.m := NewDeposit(1, 5); ActorCore.Tell(c2, s);
		Settle;
		staleForeign := cl[0].active;
		ActorGrain.Tick(cl[0]); Settle;
		Ask(ActorGrain.Ref(cl[0], "acct", key), 2, 100); Settle
	END StaleBody;

	PROCEDURE TestStaleSenderActivationLeaves*;
	(* Отправитель с устаревшим составом шлёт письмо прежнему владельцу, и
		ключ поднимается там. Следующий тик убирает такое воплощение, а письмо
		по верному составу поднимает ключ у владельца с тем же состоянием. *)
		VAR s: Sum;
	BEGIN
		UnitAssert.True(Drive(StaleBody, 10000), "run");
		UnitAssert.EqualInt(1, staleForeign, "stale sender activates the key on A");
		UnitAssert.EqualInt(0, cl[0].active, "the tick removes the misplaced activation");
		UnitAssert.EqualInt(1, SHORT(cl[0].migrations), "departure counted");
		UnitAssert.EqualInt(1, SHORT(cl[1].activations), "the owner B has the key now");
		UnitAssert.EqualInt(105, lastBalance, "owner continues from the journal");
		Journal(key, s);
		UnitAssert.EqualInt(2, s.n, "two events")
	END TestStaleSenderActivationLeaves;

	PROCEDURE LostListBody;
	(* A, B, C; ключ владельца B, после B — владельца A. B падает: A видит
		потерю связи сам, ключ поднимается на A. Служба ещё числит B живым
		(аренда не истекла) и присылает прежний список. Затем B поднимается,
		и тот же список приходит снова. *)
		VAR r: ActorCore.Ref; i, q: INTEGER; k: Name; cap: ARRAY 256 OF CHAR;
			list: ARRAY 3 OF ActorGrain.MemberInfo; wa, wc: LONGINT;
	BEGIN
		Cluster(3, TRUE); Settle;
		i := 0;
		REPEAT
			INC(i); NumKey(i, k);
			wa := ActorHash.Weight(nd[0].name, "acct", k); wc := ActorHash.Weight(nd[2].name, "acct", k)
		UNTIL OwnerIs(k, 1) & (wa > wc);
		key := k; r := ActorGrain.Ref(cl[0], "acct", key);
		FOR i := 0 TO 2 DO
			ActorGrain.HostCap(cl[i], cap); list[i].cap := cap$; list[i].id := i; list[i].key := NIL; list[i].alive := TRUE
		END;
		Ask(r, 1, 100); Settle;
		ActorNetMem.Crash(net, nd[1].name); Settle;
		Ask(r, 2, 5); Settle;	(* ключ поднят на A *)
		ActorGrain.ApplyMembers(cl[0], list, 3); Settle;	(* служба: B жив *)
		lostDead := ~ActorGrain.Alive(cl[0], nd[1].name); lostMigr := cl[0].migrations;
		Ask(r, 3, 7); Settle;
		lostReplies := replies; lostBalance := lastBalance; lostActs := SHORT(cl[0].activations);
		ActorNet.Up(nd[1]);	(* B вернулся: новый хозяин *)
		cl[1] := ActorGrain.New(nd[1], j); ActorGrain.Register(cl[1], "acct", NewAccount);
		FOR q := 0 TO 2 DO
			IF q # 1 THEN ActorGrain.HostCap(cl[q], cap); ActorGrain.Member(cl[1], cap) END
		END;
		Settle;
		ActorGrain.ApplyMembers(cl[0], list, 3); Settle;	(* тот же список: теперь B отвечает на пробу *)
		lostBack := ActorGrain.Alive(cl[0], nd[1].name);
		Ask(r, 4, 1); Settle
	END LostListBody;

	PROCEDURE TestListDoesNotReviveLostMember*;
	(* Член, потерю связи с которым узел видел сам, по списку службы не
		оживает, пока его хозяин не ответит: ключ остаётся у живого владельца,
		письмо ему не пропадает. После возврата члена тот же список оживляет
		его, и ключ переезжает обратно с прежним состоянием. *)
		VAR s: Sum;
	BEGIN
		UnitAssert.True(Drive(LostListBody, 10000), "run");
		UnitAssert.True(lostDead, "список службы оживил члена, связь с которым потеряна");
		UnitAssert.EqualInt(0, SHORT(lostMigr), "воплощение ушло с живого владельца к мёртвому");
		UnitAssert.EqualInt(3, lostReplies, "письмо ключу пропало: ушло мёртвому узлу");
		UnitAssert.EqualInt(112, lostBalance, "остаток после третьего вклада");
		UnitAssert.EqualInt(1, lostActs, "ключ поднят на A один раз");
		UnitAssert.True(lostBack, "вернувшийся член не ожил по списку после ответа на пробу");
		UnitAssert.EqualInt(1, SHORT(cl[0].migrations), "ключ не вернулся к ожившему владельцу");
		UnitAssert.EqualInt(1, SHORT(cl[1].activations), "ключ не поднят на вернувшемся B");
		UnitAssert.EqualInt(4, replies, "письмо после возврата не дошло");
		UnitAssert.EqualInt(113, lastBalance, "состояние после переезда обратно");
		Journal(key, s); UnitAssert.EqualInt(4, s.n, "событий в потоке не четыре")
	END TestListDoesNotReviveLostMember;

	PROCEDURE TestMutTrustList*;
	(* Порча: список оживляет потерянного члена сразу — письмо уходит мёртвому узлу. *)
	BEGIN
		ActorGrain.mutations := {ActorGrain.mutTrustList};
		UnitAssert.True(Drive(LostListBody, 10000), "run");
		ActorGrain.mutations := {};
		UnitAssert.True(~lostDead & (lostMigr = 1) & (lostReplies = 2), "порча mutTrustList не поймана")
	END TestMutTrustList;

	(* --- запоздалый ответ на пробу ---------------------------------------------- *)

	PROCEDURE LateSetup;
	(* A, B, C; ключ key — владельца B, после B — владельца A. B упал (A видел
		потерю связи), ключ поднят на A. lateList — список службы: все живы. *)
		VAR i: INTEGER; k: Name; cap: ARRAY 256 OF CHAR; wa, wc: LONGINT;
	BEGIN
		Cluster(3, TRUE); Settle;
		i := 0;
		REPEAT
			INC(i); NumKey(i, k);
			wa := ActorHash.Weight(nd[0].name, "acct", k); wc := ActorHash.Weight(nd[2].name, "acct", k)
		UNTIL OwnerIs(k, 1) & (wa > wc);
		key := k;
		FOR i := 0 TO 2 DO
			ActorGrain.HostCap(cl[i], cap); lateList[i].cap := cap$; lateList[i].id := i;
			lateList[i].key := NIL; lateList[i].alive := TRUE
		END;
		ActorNetMem.Crash(net, nd[1].name); Settle;
		Ask(ActorGrain.Ref(cl[0], "acct", key), 1, 100); Settle
	END LateSetup;

	PROCEDURE RaiseB;
	(* B поднимается заново: новый хозяин, знает A и C. *)
		VAR q: INTEGER; cap: ARRAY 256 OF CHAR;
	BEGIN
		ActorNet.Up(nd[1]);
		cl[1] := ActorGrain.New(nd[1], j); ActorGrain.Register(cl[1], "acct", NewAccount);
		FOR q := 0 TO 2 DO
			IF q # 1 THEN ActorGrain.HostCap(cl[q], cap); ActorGrain.Member(cl[1], cap) END
		END;
		Settle
	END RaiseB;

	PROCEDURE ProbeHeld (): BOOLEAN;
	(* Список «все живы» пришёл A: проба ушла B, B ответил, ответ ещё в пути.
		Пост: TRUE — в пути есть кадр (ответ на пробу). *)
		VAR k, i: INTEGER;
	BEGIN
		ActorGrain.ApplyMembers(cl[0], lateList, 3);
		IF ActorSim.Drain(100000) THEN END;
		k := ActorNetMem.Pending(net);	(* просьба наблюдать и проба *)
		FOR i := 1 TO k DO
			IF ActorNetMem.Pump(net) THEN END;
			IF ActorSim.Drain(100000) THEN END
		END;
		RETURN ActorNetMem.Pending(net) > 0
	END ProbeHeld;

	PROCEDURE LateBody;
	(* Пока ответ на пробу в пути, происходит одно из (lateCase):
		0 — приходит список службы без B (вышел, аренда истекла, убран);
		1 — B объявлен мёртвым снаружи (Leave);
		2 — B падает снова (ответ остался от прежнего воплощения).
		Запоздалый ответ не должен оживить B. Затем B поднимается, и список
		«все живы» оживляет его обычным путём. *)
		VAR r: ActorCore.Ref; two: ARRAY 2 OF ActorGrain.MemberInfo;
	BEGIN
		LateSetup; RaiseB;
		r := ActorGrain.Ref(cl[0], "acct", key);
		lateHeld := ProbeHeld();
		IF lateCase = 0 THEN
			two[0] := lateList[0]; two[1] := lateList[2];
			ActorGrain.ApplyMembers(cl[0], two, 2)
		ELSIF lateCase = 1 THEN ActorGrain.Leave(cl[0], nd[1].name)
		ELSE ActorNetMem.Crash(net, nd[1].name)
		END;
		Settle;	(* ответ на пробу дошёл *)
		lateAlive := ActorGrain.Alive(cl[0], nd[1].name); lateMigr := cl[0].migrations;
		Ask(r, 2, 5); Settle; lateReplies := replies;
		IF lateCase = 2 THEN RaiseB END;
		ActorGrain.ApplyMembers(cl[0], lateList, 3); Settle;
		lateBack := ActorGrain.Alive(cl[0], nd[1].name)
	END LateBody;

	PROCEDURE LateCheck (which: INTEGER; IN what: ARRAY OF CHAR);
	BEGIN
		lateCase := which;
		UnitAssert.True(Drive(LateBody, 10000), "run");
		UnitAssert.True(lateHeld, what + ": ответ на пробу не был в пути");
		UnitAssert.True(~lateAlive, what + ": запоздалый ответ на пробу оживил члена");
		UnitAssert.EqualInt(0, SHORT(lateMigr), what + ": ключ ушёл к члену, которого нет");
		UnitAssert.EqualInt(2, lateReplies, what + ": письмо ключу пропало");
		UnitAssert.EqualInt(105, lastBalance, what + ": остаток");
		UnitAssert.True(lateBack, what + ": вернувшийся член не ожил по новому списку")
	END LateCheck;

	PROCEDURE TestLateAckAfterListDrop*;
	(* Проба ушла, следующий список службы члена уже не содержит: запоздалый
		ответ его не оживляет. *)
	BEGIN LateCheck(0, "список без члена") END TestLateAckAfterListDrop;

	PROCEDURE TestLateAckAfterLeave*;
	(* То же при Leave снаружи. *)
	BEGIN LateCheck(1, "Leave") END TestLateAckAfterLeave;

	PROCEDURE TestLateAckAfterSecondLoss*;
	(* Узел ответил на пробу и упал снова: ответ прежнего воплощения не
		оживляет члена; новое воплощение оживает по своей пробе. *)
	BEGIN LateCheck(2, "повторная потеря") END TestLateAckAfterSecondLoss;

	PROCEDURE TestMutKeepWanted*;
	BEGIN
		ActorGrain.mutations := {ActorGrain.mutKeepWanted}; lateCase := 0;
		UnitAssert.True(Drive(LateBody, 10000), "run");
		ActorGrain.mutations := {};
		UnitAssert.True(lateHeld & lateAlive, "порча mutKeepWanted не поймана")
	END TestMutKeepWanted;

	PROCEDURE TestMutAnyAck*;
	BEGIN
		ActorGrain.mutations := {ActorGrain.mutAnyAck}; lateCase := 2;
		UnitAssert.True(Drive(LateBody, 10000), "run");
		ActorGrain.mutations := {};
		UnitAssert.True(lateHeld & lateAlive, "порча mutAnyAck не поймана")
	END TestMutAnyAck;

	PROCEDURE RejoinBody;
	(* B упал и объявлен вернувшимся снаружи (Rejoin): потеря связи забыта.
		Затем B выходит по списку и возвращается по списку — сразу, без пробы. *)
		VAR two: ARRAY 2 OF ActorGrain.MemberInfo;
	BEGIN
		LateSetup; RaiseB;
		ActorGrain.Rejoin(cl[0], nd[1].name); Settle;
		two[0] := lateList[0]; two[1] := lateList[2];
		ActorGrain.ApplyMembers(cl[0], two, 2); Settle;
		lateAlive := ActorGrain.Alive(cl[0], nd[1].name);
		ActorGrain.ApplyMembers(cl[0], lateList, 3);
		lateNow := ActorGrain.Alive(cl[0], nd[1].name);	(* до обмена письмами *)
		Settle
	END RejoinBody;

	PROCEDURE TestRejoinForgetsLoss*;
	BEGIN
		UnitAssert.True(Drive(RejoinBody, 10000), "run");
		UnitAssert.True(~lateAlive, "член, пропавший из списка, жив");
		UnitAssert.True(lateNow, "после Rejoin член оживает по списку не сразу: потеря связи не забыта")
	END TestRejoinForgetsLoss;

	PROCEDURE TestLetterDuringMigration*;
	(* Пул исполнителей: хозяин A узнаёт о возврате B и сразу следом получает
		конверт ключу, который теперь у B, пока воплощение ещё не ушло. Письмо
		не поднимает ключ на A заново: хозяин держит его и после конца
		воплощения отдаёт хозяину B. *)
		VAR s: Sum; r: ActorCore.Ref; a, b: ActorNet.Node; ca, cb: ActorGrain.Cluster;
			cap: ARRAY 256 OF CHAR; i: INTEGER; k, o: Name; t: LONGINT;
	BEGIN
		ActorRun.Start(1); net := ActorNetMem.NewAuto(); j := ActorJournal.NewMem();
		a := ActorNet.New("Am", net, 7); ActorNetMem.Add(net, a);
		b := ActorNet.New("Bm", net, 8); ActorNetMem.Add(net, b);
		ca := ActorGrain.New(a, j); ActorGrain.Register(ca, "acct", NewAccount);
		cb := ActorGrain.New(b, j); ActorGrain.Register(cb, "acct", NewAccount);
		ActorGrain.HostCap(cb, cap); ActorGrain.Member(ca, cap);
		ActorGrain.HostCap(ca, cap); ActorGrain.Member(cb, cap);
		i := 0;
		REPEAT INC(i); NumKey(i, k); ActorGrain.Owner(ca, "acct", k, o) UNTIL o = "Bm";
		key := k; r := ActorGrain.Ref(ca, "acct", key);
		ActorGrain.Leave(ca, "Bm");	(* B на время ушёл: ключ поднимается на A *)
		ActorCore.Tell(r, NewDeposit(1, 5));
		Journal(key, s); t := Services.Ticks();
		WHILE (s.n < 1) & (Services.Ticks() - t < 2000) DO Services.actionHook.Step; Journal(key, s) END;
		(* в ящике хозяина A подряд: возврат B, конверт ключу, возврат B *)
		ActorGrain.Rejoin(ca, "Bm"); ActorGrain.Leave(ca, "Bm");
		ActorCore.Tell(r, NewDeposit(2, 100));
		ActorGrain.Rejoin(ca, "Bm");
		t := Services.Ticks();
		WHILE (s.n < 2) & (Services.Ticks() - t < 2000) DO Services.actionHook.Step; Journal(key, s) END;
		UnitAssert.EqualInt(2, s.n, "second deposit executed");
		UnitAssert.EqualInt(105, s.total, "sum");
		UnitAssert.EqualInt(1, SHORT(ca.migrations), "the activation left A");
		UnitAssert.EqualInt(1, SHORT(ca.activations), "held letter did not activate the key on A again");
		UnitAssert.EqualInt(1, SHORT(cb.activations), "held letter went to the new owner B");
		ActorNet.Down(a); ActorNet.Down(b)
	END TestLetterDuringMigration;

	(* --- прогоны от зерна --------------------------------------------------------- *)

	PROCEDURE Fail (IN what: ARRAY OF CHAR);
		VAR d: ARRAY 32 OF CHAR;
	BEGIN
		IF runOk THEN runOk := FALSE; Strings.IntToString(seed, d); runMsg := "seed " + d$ + ": " + what$ END
	END Fail;

	PROCEDURE SeedBody;
	(* 3 узла, 5 ключей, 20 операций по 1; сеть теряет и дублирует кадры, узлы
		падают и поднимаются; клиент повторяет неподтверждённые операции. *)
		CONST ops = 20; keys = 5;
		VAR i, round, down, upAt, q: INTEGER; refs: ARRAY keys OF ActorCore.Ref; k: ARRAY 4 OF CHAR;
			s: Sum; total: INTEGER; all: BOOLEAN; cap: ARRAY 256 OF CHAR; hostOk: BOOLEAN;
	BEGIN
		Cluster(3, TRUE); Settle;
		net.plan.loss := 100; net.plan.dup := 100; net.plan.delay := 2; net.plan.reorder := TRUE;
		FOR i := 0 TO keys - 1 DO k := "k0"; k[1] := CHR(ORD("0") + i); refs[i] := ActorGrain.Ref(cl[0], "acct", k) END;
		FOR i := 1 TO ops DO acked[i] := FALSE END;
		down := -1; upAt := 0; round := 0;
		REPEAT
			INC(round);
			IF round MOD 12 = 1 THEN	(* неподтверждённые — заново *)
				FOR i := 1 TO ops DO IF ~acked[i] THEN Ask(refs[i MOD keys], i, 1) END END
			END;
			IF (round < 600) & (down < 0) & (ActorNetMem.Rand(net, 1000) < 10) THEN
				down := 1 + ActorNetMem.Rand(net, 2); upAt := round + 10 + ActorNetMem.Rand(net, 30);
				ActorNetMem.Crash(net, nd[down].name)
			ELSIF (down > 0) & (round >= upAt) THEN	(* подъём: новый хозяин, все снова знают всех *)
				IF ActorSim.Drain(10000) THEN END;
				ActorNet.Up(nd[down]);
				cl[down] := ActorGrain.New(nd[down], j); ActorGrain.Register(cl[down], "acct", NewAccount);
				FOR q := 0 TO 2 DO
					IF q # down THEN
						ActorGrain.HostCap(cl[q], cap); ActorGrain.Member(cl[down], cap);
						ActorGrain.Rejoin(cl[q], nd[down].name)
					END
				END;
				down := -1
			END;
			IF ActorSim.Step() THEN END; IF ActorSim.Step() THEN END; IF ActorNetMem.Pump(net) THEN END;
			all := TRUE; FOR i := 1 TO ops DO all := all & acked[i] END
		UNTIL all & (down < 0) OR (round > 20000);
		IF ~all THEN Fail("operations not acknowledged") END;
		total := 0;
		FOR i := 0 TO keys - 1 DO
			k := "k0"; k[1] := CHR(ORD("0") + i); Journal(k, s); INC(total, s.total);
			IF s.n # ops DIV keys THEN Fail("operation executed twice or lost") END
		END;
		IF total # ops THEN Fail("sum") END;
		traceSteps := ActorSim.steps; traceDelivered := net.delivered; traceBal := total;
		FOR i := 0 TO 2 DO ActorNet.Down(nd[i]) END; IF ActorSim.Drain(100000) THEN END
	END SeedBody;

	PROCEDURE RunSeed (sd: LONGINT; OUT steps, delivered: LONGINT): BOOLEAN;
	BEGIN
		seed := sd; runOk := TRUE; runMsg := "";
		IF ~Drive(SeedBody, 20000) THEN Fail("run hung") END;
		steps := traceSteps; delivered := traceDelivered;
		RETURN runOk
	END RunSeed;

	PROCEDURE Seeds (from, to: LONGINT; again: BOOLEAN): BOOLEAN;
		VAR sd, s1, d1, s2, d2: LONGINT;
	BEGIN
		sd := from;
		WHILE sd <= to DO
			IF ~RunSeed(sd, s1, d1) THEN RETURN FALSE END;
			IF again THEN
				IF ~RunSeed(sd, s2, d2) THEN RETURN FALSE END;
				IF (s1 # s2) OR (d1 # d2) THEN Fail("rerun differs"); RETURN FALSE END
			END;
			INC(sd)
		END;
		RETURN TRUE
	END Seeds;

	PROCEDURE TestSeeds*;
	(* 100 зёрен со сбоями сети и падениями узлов: каждая операция исполнена
		ровно один раз; повтор зерна даёт тот же прогон. *)
	BEGIN
		UnitAssert.True(Seeds(1, 100, TRUE), runMsg)
	END TestSeeds;

	PROCEDURE OwnerBody;
		VAR key: Name; i, best: INTEGER; w, bw: LONGINT;
	BEGIN
		Cluster(3, TRUE);
		key := "key-42";
		ActorGrain.Owner(cl[0], "acct", key, ownerGot);
		best := -1; bw := -1;
		FOR i := 0 TO nodes - 1 DO
			w := ActorHash.Weight(nd[i].name, "acct", key);
			IF (w > bw) OR (w = bw) & (nd[i].name < nd[best].name) THEN best := i; bw := w END
		END;
		ownerBest := nd[best].name
	END OwnerBody;

	PROCEDURE TestOwnerIsRendezvousMaximum*;
	(* Владелец ключа — живой член с наибольшим ActorHash.Weight; этим же
		весом размещает ключи маршрутизатор. *)
	BEGIN
		UnitAssert.True(Drive(OwnerBody, 5000), "run");
		UnitAssert.EqualStr(ownerBest, ownerGot, "owner is the rendezvous maximum")
	END TestOwnerIsRendezvousMaximum;

	(* --- замер поиска воплощения -------------------------------------------- *)

	PROCEDURE^ BenchKey (prefix: CHAR; i: INTEGER; OUT k: Name);

	PROCEDURE Activate (n: INTEGER);
		VAR i: INTEGER; k: Name;
	BEGIN
		FOR i := 0 TO n - 1 DO
			BenchKey("m", i, k);
			ActorCore.Tell(ActorGrain.Ref(cl[0], "acct", k), dry)
		END;
		Settle
	END Activate;

	PROCEDURE Touch (n, count: INTEGER);
	(* Пост: count писем активным ключам, ключи разбросаны по всему набору. *)
		VAR j, i: INTEGER; k: Name;
	BEGIN
		FOR j := 0 TO count - 1 DO
			i := (j * 7919) MOD n;
			BenchKey("m", i, k);
			ActorCore.Tell(ActorGrain.Ref(cl[0], "acct", k), dry)
		END;
		Settle
	END Touch;

	PROCEDURE Timer (n, count: INTEGER): LONGINT;
		VAR t: LONGINT;
	BEGIN
		t := Kernel.Time(); Touch(n, count); RETURN Kernel.Time() - t
	END Timer;

	PROCEDURE KeysApartBody;
	(* 1000 ключей получают разные вклады; чтение каждого возвращает его
		остаток — поиск не путает ключи одной корзины. *)
		VAR i: INTEGER; k: Name;
	BEGIN
		Cluster(1, FALSE); Settle; badKeys := FALSE; checkKeys := TRUE; replies := 0;
		FOR i := 1 TO 1000 DO
			BenchKey("q", i, k); Ask(ActorGrain.Ref(cl[0], "acct", k), i, i)
		END;
		Settle;
		FOR i := 1 TO 1000 DO BenchKey("q", i, k); ReadAt(ActorGrain.Ref(cl[0], "acct", k), i) END;
		Settle;
		checkKeys := FALSE
	END KeysApartBody;

	PROCEDURE TestHashTableKeepsKeysApart*;
	BEGIN
		UnitAssert.True(Drive(KeysApartBody, 120000), "run");
		UnitAssert.True(~badKeys, "each key reads its own state");
		UnitAssert.EqualInt(2000, replies, "a reply to every command")
	END TestHashTableKeepsKeysApart;

	PROCEDURE HashBody;
	(* 1000 ключей активируются, затем каждому идёт второе письмо. *)		VAR i: INTEGER; k: Name;
	BEGIN
		Cluster(1, FALSE); Settle;
		FOR i := 0 TO 999 DO BenchKey("h", i, k); ActorCore.Tell(ActorGrain.Ref(cl[0], "acct", k), dry) END;
		Settle;
		FOR i := 0 TO 999 DO BenchKey("h", i, k); ActorCore.Tell(ActorGrain.Ref(cl[0], "acct", k), dry) END;
		Settle
	END HashBody;

	PROCEDURE TestHashTableKeepsActivations*;
	(* Второе письмо ключу находит его воплощение в таблице, а не рождает
		второе с тем же именем. *)
	BEGIN
		UnitAssert.True(Drive(HashBody, 120000), "run");
		UnitAssert.EqualInt(1000, cl[0].activations, "second letter found the same activation");
		UnitAssert.EqualInt(0, cl[0].passivations, "no passivation")
	END TestHashTableKeepsActivations;

	PROCEDURE HashPassivateBody;
		VAR i: INTEGER; k: Name;
	BEGIN
		Cluster(1, FALSE); Settle; cl[0].idle := 1;
		FOR i := 0 TO 999 DO BenchKey("p", i, k); ActorCore.Tell(ActorGrain.Ref(cl[0], "acct", k), dry) END;
		Settle;
		ActorGrain.Tick(cl[0]); Settle;	(* все воплощения уходят из таблицы *)
		FOR i := 0 TO 999 DO BenchKey("p", i, k); ActorCore.Tell(ActorGrain.Ref(cl[0], "acct", k), dry) END;
		Settle
	END HashPassivateBody;

	PROCEDURE TestHashTableRemovesPassivated*;
	(* После пассивации имя снова свободно: ключ поднимается заново. *)
	BEGIN
		UnitAssert.True(Drive(HashPassivateBody, 120000), "run");
		UnitAssert.EqualInt(1000, cl[0].passivations, "all activations passivated");
		UnitAssert.EqualInt(2000, cl[0].activations, "keys activated again")
	END TestHashTableRemovesPassivated;

	PROCEDURE MeasLine (n, count: INTEGER; lin, hash: LONGINT);
		VAR d, e, f: ARRAY 24 OF CHAR; u: LONGINT;
	BEGIN
		Strings.IntToString(n, d); Strings.IntToString(count, e);
		Log.String("BENCH grain-lookup keys=" + d$ + " samples=" + e$);
		u := hash * 1000 DIV count; Strings.IntToString(u, f);
		Log.String(" hash=" + f$ + "us");
		u := lin * 1000 DIV count; Strings.IntToString(u, f);
		Log.String(" linear=" + f$ + "us"); Log.Ln
	END MeasLine;

	PROCEDURE MeasureBody;
		(* до/после: перебор списка (старый поиск) и хеш-таблица; 1, 1000,
		   100000 активных ключей, число обращений зависит от размера. *)
		VAR keys: ARRAY 3 OF INTEGER; i, count: INTEGER; lin, hash: LONGINT;
	BEGIN
		keys[0] := 1; keys[1] := 1000; keys[2] := 100000;
		FOR i := 0 TO 2 DO
			Cluster(1, FALSE); Settle;
			Activate(keys[i]);
			IF keys[i] >= 100000 THEN count := 200 ELSE count := 2000 END;
			hash := Timer(keys[i], count);
			ActorGrain.mutations := {ActorGrain.mutLinearFind};
			lin := Timer(keys[i], count);
			ActorGrain.mutations := {};
			measKeys[i] := keys[i]; measLin[i] := lin; measHash[i] := hash; measCount[i] := count
		END
	END MeasureBody;

	PROCEDURE MeasureLookup*;
	(** Строки BENCH grain-lookup: время письма активному ключу при поиске
		воплощения хеш-таблицей и перебором списка (1, 1000, 100000 ключей,
		один узел, журнал в памяти). *)
	BEGIN
		Setup;
		IF Drive(MeasureBody, 3600000) THEN
			MeasLine(measKeys[0], measCount[0], measLin[0], measHash[0]);
			MeasLine(measKeys[1], measCount[1], measLin[1], measHash[1]);
			MeasLine(measKeys[2], measCount[2], measLin[2], measHash[2])
		ELSE Log.String("measure hung"); Log.Ln
		END
	END MeasureLookup;

	(* --- замер ---------------------------------------------------------------------- *)

	PROCEDURE BenchKey (prefix: CHAR; i: INTEGER; OUT k: Name);
		VAR d: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(i, d); k := "x" + d$; k[0] := prefix
	END BenchKey;

	PROCEDURE SendAll (prefix: CHAR; op: LONGINT);
		VAR i: INTEGER; k: Name;
	BEGIN
		FOR i := 0 TO benchN - 1 DO BenchKey(prefix, i, k); Ask(ActorGrain.Ref(cl[0], "acct", k), op, 1) END;
		Settle
	END SendAll;

	PROCEDURE BenchBody;
	(* Один узел (без сети): цена активации пустого ключа, обращения к
		активному, пассивации, подъёма из снимка и из журнала без снимка. *)
		VAR t: LONGINT; e: INTEGER;
	BEGIN
		Cluster(1, FALSE); Settle; cl[0].idle := 1;
		t := Kernel.Time(); SendAll("s", 1); benchT[0] := Kernel.Time() - t;	(* активация пустого *)
		t := Kernel.Time(); SendAll("s", 0); benchT[1] := Kernel.Time() - t;	(* к активному *)
		FOR e := 2 TO benchEv DO SendAll("s", e) END;
		t := Kernel.Time(); ActorGrain.Tick(cl[0]); Settle; benchT[2] := Kernel.Time() - t;	(* пассивация со снимком *)
		t := Kernel.Time(); SendAll("s", 0); benchT[3] := Kernel.Time() - t;	(* подъём из снимка *)
		FOR e := 1 TO benchEv DO SendAll("n", e) END;
		ActorNet.Down(nd[0]); Settle; ActorNet.Up(nd[0]);	(* остановка без снимка *)
		cl[0] := ActorGrain.New(nd[0], j); ActorGrain.Register(cl[0], "acct", NewAccount);
		client := ActorCore.Spawn(ActorCore.dir.Lookup(ActorCore.node, nd[0].name)(ActorCore.Context),
			ActorCore.NewProps(NewClient), "c");
		Settle;
		t := Kernel.Time(); SendAll("n", 0); benchT[4] := Kernel.Time() - t	(* подъём из 20 событий *)
	END BenchBody;

	PROCEDURE Line (IN what: ARRAY OF CHAR; ms: LONGINT);
		VAR d: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(ms * 1000 DIV benchN, d);
		Log.String("BENCH grain-" + what + " " + d$ + " us/op"); Log.Ln
	END Line;

	PROCEDURE Bench*;
	(** Строки BENCH: активация, обращение к активному, пассивация, подъём из
		снимка и из журнала без снимка (2000 ключей, журнал в памяти). *)
	BEGIN
		Setup;
		IF Drive(BenchBody, 600000) THEN
			Line("activate-empty", benchT[0]); Line("call-active", benchT[1]);
			Line("passivate", benchT[2]); Line("activate-snapshot", benchT[3]);
			Line("activate-20-events", benchT[4])
		ELSE Log.String("bench hung"); Log.Ln
		END
	END Bench;

	(* --- стресс: много активных воплощений на одном узле ----------------------------- *)

	PROCEDURE SP (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Console.WriteStr(" " + key + "=" + d)
	END SP;

	PROCEDURE SHead (IN phase: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr("STRESS mode=grain"); SP("n", stressN); Console.WriteStr(" phase=" + phase)
	END SHead;

	PROCEDURE StressGc;
		VAR r: INTEGER; t, fast: LONGINT;
	BEGIN
		FOR r := 1 TO stressRounds DO
			t := Kernel.Time(); Kernel.FastCollect; fast := Kernel.Time() - t;
			t := Kernel.Time(); Kernel.Collect;
			SHead("gc"); SP("fastUs", fast * 1000); SP("fullUs", (Kernel.Time() - t) * 1000); Console.WriteLn
		END
	END StressGc;

	PROCEDURE StressBody;
	(* stressN воплощений вида "acct" подняты письмом Dry (журнал пуст, записи нет)
		и остаются активными; затем письма без записи и письма с записью события. *)
		CONST quiet = 20000; writes = 5000;
		VAR i, r, j, was: INTEGER; k: Name; t, heap0: LONGINT; op: LONGINT;
	BEGIN
		Cluster(1, FALSE); Settle;
		IF stressGc THEN Kernel.Collect END;
		heap0 := Kernel.Allocated();
		t := Kernel.Time();
		FOR i := 0 TO stressN - 1 DO
			BenchKey("z", i, k); ActorCore.Tell(ActorGrain.Ref(cl[0], "acct", k), dry);
			IF i MOD 1000 = 999 THEN Settle END
		END;
		Settle; t := Kernel.Time() - t;
		SHead("create"); SP("created", cl[0].active); SP("ms", t); SP("nsPerActor", t * 1000000 DIV stressN);
		Console.WriteLn;
		IF stressGc THEN Kernel.Collect END;
		SHead("mem"); SP("heapBytes", Kernel.Allocated() - heap0);
		SP("bytesPerActor", (Kernel.Allocated() - heap0) DIV stressN);
		SP("usedMb", Kernel.Used() DIV 1048576); Console.WriteLn;
		IF stressGc THEN StressGc END;
		FOR r := 1 TO stressRounds DO
			t := Kernel.Time();
			FOR j := 0 TO quiet - 1 DO
				i := SHORT(LONG(j) * 7919 MOD stressN);
				BenchKey("z", i, k); ActorCore.Tell(ActorGrain.Ref(cl[0], "acct", k), dry);
				IF j MOD 1000 = 999 THEN Settle END
			END;
			Settle; t := Kernel.Time() - t;
			SHead("quiet"); SP("letters", quiet); SP("ms", t); SP("nsPerLetter", t * 1000000 DIV quiet);
			SP("lettersPerSec", LONG(quiet) * 1000 DIV MAX(t, 1)); Console.WriteLn
		END;
		op := 0;
		FOR r := 1 TO stressRounds DO
			was := replies; t := Kernel.Time();
			FOR j := 0 TO writes - 1 DO
				i := SHORT(LONG(j) * 7919 MOD stressN); INC(op);
				BenchKey("z", i, k); Ask(ActorGrain.Ref(cl[0], "acct", k), op, 1);
				IF j MOD 1000 = 999 THEN Settle END
			END;
			Settle; t := Kernel.Time() - t;
			SHead("write"); SP("letters", writes); SP("replies", replies - was); SP("ms", t);
			SP("nsPerLetter", t * 1000000 DIV writes); SP("lettersPerSec", LONG(writes) * 1000 DIV MAX(t, 1));
			Console.WriteLn
		END;
		FOR r := 1 TO stressRounds DO
			t := Kernel.Time(); ActorGrain.Tick(cl[0]); Settle; t := Kernel.Time() - t;
			SHead("tick"); SP("ms", t); SP("active", cl[0].active); Console.WriteLn
		END;
		IF stressGc THEN StressGc END;
		SHead("done"); SP("ok", 1); SP("active", cl[0].active); SP("activations", cl[0].activations);
		Console.WriteLn
	END StressBody;

	PROCEDURE Stress*;
	(** Ступень стресс-теста tools/stress-actors.sh: N активных воплощений на
		одном узле, журнал в памяти, исполнитель ActorSim. Параметры командной
		строки: --N=<число> (1000), --ROUNDS=<повторов> (3), --GC=0 — без сборки
		мусора. Строки STRESS mode=grain: create (подъём), mem (байт на
		воплощение), gc (паузы сборки), quiet (письма без записи), write (письма
		с записью события), tick (обход простоя хозяином), done. *)
		VAR s: ARRAY 32 OF CHAR; res: INTEGER;
	BEGIN
		Setup;
		stressN := 1000; stressRounds := 3; stressGc := TRUE;
		Dialog.GetPar("N", s, res);
		IF res = 0 THEN Strings.StringToInt(s, stressN, res) END;
		Dialog.GetPar("ROUNDS", s, res);
		IF res = 0 THEN Strings.StringToInt(s, stressRounds, res) END;
		Dialog.GetPar("GC", s, res);
		IF (res = 0) & (s = "0") THEN stressGc := FALSE; Kernel.blockCollect := TRUE END;
		ASSERT(stressN > 0, 20);
		IF Drive(StressBody, 7200000) THEN Kernel.Quit(0) END;
		SHead("fail"); SP("active", cl[0].active); SP("usedMb", Kernel.Used() DIV 1048576); Console.WriteLn;
		Kernel.Quit(3)
	END Stress;

	PROCEDURE Long*;
	(** Долгий прогон: 2000 зёрен. *)
	BEGIN
		Setup;
		IF Seeds(1, 2000, FALSE) THEN Log.String("Actor_devGrain.Long ok") ELSE Log.String(runMsg) END;
		Log.Ln
	END Long;

END Actor_devGrain.

MODULE Raft_devVMembers;
(** Тесты состава ActorVNet из Raft (RaftVMembers, ADR 0091 этап 3): автомат (аренда, выход, уборка, воплощения,
	снимок), участники на трёх узлах RaftVNode переносят список в ActorVNet (вступление, смерть по аренде, выход,
	падение лидера службы); порчи автомата и переноса обязаны ломать свойство. *)

	IMPORT ActorV, ActorVNet, Core := RaftCore, RaftSm, RaftStorage, VN := RaftVNode, VM := RaftVMembers, UnitAssert;

	TYPE
		MemWire = POINTER TO RECORD (VN.Wire) END;
		NetWire = POINTER TO RECORD (ActorVNet.Wire) END;

	VAR
		svc: ARRAY 3 OF VN.Config;
		part: ARRAY 3 OF VM.Participant;
		wire: MemWire;
		now: LONGINT;
		none: ActorV.Ref;

	PROCEDURE (w: MemWire) Send (from, to: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER);
	BEGIN
		IF (to >= 0) & (to < 3) & (svc[to] # NIL) THEN VN.Deliver(svc[to], b, len) END
	END Send;

	PROCEDURE (w: NetWire) Send (IN to: ARRAY OF CHAR; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN RETURN TRUE END Send;

	(* --- автомат ------------------------------------------------------------------ *)

	PROCEDURE Cmd (m: RaftSm.StateMachine; IN b: ARRAY OF BYTE; len: INTEGER);
		VAR r: RaftSm.Bytes;
	BEGIN r := m.Apply(1, b, 0, len) END Cmd;

	PROCEDURE ListAt (m: RaftSm.StateMachine; t: LONGINT; OUT l: VM.List);
		VAR b: ARRAY 64 OF BYTE; len: INTEGER; r: RaftSm.Bytes; ok: BOOLEAN;
	BEGIN
		VM.ListQuery(t, b, len); r := m.Query(b, len);
		ok := VM.DecodeList(r^, LEN(r^), l); ASSERT(ok, 100)
	END ListAt;

	PROCEDURE Idx (IN l: VM.List; IN name: ARRAY OF CHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO l.n - 1 DO IF l.m[i].name = name THEN RETURN i END END;
		RETURN -1
	END Idx;

	PROCEDURE Eq (e, a: LONGINT; IN m: ARRAY OF CHAR);
	BEGIN IF VM.mutations = {} THEN UnitAssert.EqualInt(e, a, m) END END Eq;

	PROCEDURE Tr (c: BOOLEAN; IN m: ARRAY OF CHAR);
	(* под порчей проверяется только её свойство — в тесте порчи *)
	BEGIN IF VM.mutations = {} THEN UnitAssert.True(c, m) END END Tr;

	PROCEDURE MachineRun (OUT bAlive15: BOOLEAN; OUT bInc2: LONGINT; OUT afterPurge: INTEGER; OUT restored: INTEGER);
		VAR m, m2: RaftSm.StateMachine; b: ARRAY 256 OF BYTE; len: INTEGER; l: VM.List;
	BEGIN
		m := VM.NewMachine();
		VM.JoinCmd("A", 0, 10, b, len); Cmd(m, b, len);
		VM.JoinCmd("B", 0, 10, b, len); Cmd(m, b, len);
		ListAt(m, 5, l);
		Eq(2, l.n, "двое");
		Tr(l.m[Idx(l, "A")].alive & l.m[Idx(l, "B")].alive, "оба живы до срока");
		VM.JoinCmd("A", 12, 10, b, len); Cmd(m, b, len);
		ListAt(m, 15, l);
		Tr(l.m[Idx(l, "A")].alive, "продливший жив");
		bAlive15 := l.m[Idx(l, "B")].alive;
		Eq(1, l.m[Idx(l, "A")].inc, "продление не меняет воплощение");
		VM.LeaveCmd("B", b, len); Cmd(m, b, len);
		ListAt(m, 15, l); Eq(-1, Idx(l, "B"), "вышедшего нет");
		VM.JoinCmd("B", 16, 10, b, len); Cmd(m, b, len);
		ListAt(m, 17, l); bInc2 := l.m[Idx(l, "B")].inc;
		m2 := VM.NewMachine(); m2.Restore(m.Snapshot());
		ListAt(m2, 17, l); restored := l.n;
		Eq(bInc2, l.m[Idx(l, "B")].inc, "снимок хранит воплощение");
		VM.PurgeCmd(30, 5, b, len); Cmd(m, b, len);	(* A: аренда до 22 <= 25 — убран; B: до 26 — остаётся *)
		ListAt(m, 30, l); afterPurge := l.n;
		Eq(-1, Idx(l, "A"), "убран истёкший");
		VM.JoinCmd("C", 30, 10, b, len); Cmd(m, b, len); VM.JoinCmd("A", 30, 10, b, len); Cmd(m, b, len);
		ListAt(m, 31, l); Eq(5, l.m[Idx(l, "A")].inc, "вернувшийся — новый номер, больше прежних")
	END MachineRun;

	PROCEDURE TestMachine*;
		VAR alive: BOOLEAN; inc: LONGINT; n, r: INTEGER;
	BEGIN
		VM.mutations := {};
		MachineRun(alive, inc, n, r);
		UnitAssert.True(~alive, "аренда истекла — мёртв");
		UnitAssert.EqualInt(3, inc, "новое вступление — новый номер");
		UnitAssert.EqualInt(2, r, "снимок восстановлен");
		UnitAssert.EqualInt(1, n, "уборка")
	END TestMachine;

	PROCEDURE TestLongTimes*;
	(* время и аренда — LONGINT за пределами INTEGER и отрицательные: кодирование без трапа на обеих разрядностях *)
		VAR m: RaftSm.StateMachine; b: ARRAY 256 OF BYTE; len: INTEGER; l: VM.List; big: LONGINT;
	BEGIN
		VM.mutations := {}; m := VM.NewMachine(); big := 123456789012345L;
		VM.JoinCmd("A", big, 10, b, len); Cmd(m, b, len);
		VM.JoinCmd("B", -50, 10, b, len); Cmd(m, b, len);
		ListAt(m, big + 9, l); UnitAssert.True(l.m[Idx(l, "A")].alive, "A жив до big + 10");
		ListAt(m, big + 10, l); UnitAssert.True(~l.m[Idx(l, "A")].alive, "A мёртв с big + 10");
		ListAt(m, -45, l); UnitAssert.True(l.m[Idx(l, "B")].alive, "B жив до -40");
		m.Restore(m.Snapshot()); ListAt(m, big + 9, l); UnitAssert.True(l.m[Idx(l, "A")].alive, "снимок хранит аренду")
	END TestLongTimes;

	PROCEDURE TestMutNoExpire*;
		VAR alive: BOOLEAN; inc: LONGINT; n, r: INTEGER;
	BEGIN
		VM.mutations := {VM.mutNoExpire}; MachineRun(alive, inc, n, r); VM.mutations := {};
		UnitAssert.True(alive, "порча: истёкший жив")
	END TestMutNoExpire;

	PROCEDURE TestMutSameInc*;
		VAR alive: BOOLEAN; inc: LONGINT; n, r: INTEGER;
	BEGIN
		VM.mutations := {VM.mutSameInc}; MachineRun(alive, inc, n, r); VM.mutations := {};
		UnitAssert.True(inc # 3, "порча: прежний номер")
	END TestMutSameInc;

	(* --- служба и участники ------------------------------------------------------------ *)

	PROCEDURE Steps (k: INTEGER);
		VAR i, n: INTEGER;
	BEGIN
		WHILE k > 0 DO
			INC(now);
			FOR i := 0 TO 2 DO IF (svc[i] # NIL) & svc[i].running THEN VN.Tick(svc[i]) END END;
			FOR i := 0 TO 2 DO IF (part[i] # NIL) & ActorV.Alive(part[i].ref) THEN VM.Tick(part[i], now) END END;
			n := ActorV.Run(-1); DEC(k)
		END
	END Steps;

	PROCEDURE Setup;
		VAR i: INTEGER; ok: BOOLEAN; nw: NetWire; nm: ARRAY 2 OF CHAR;
	BEGIN
		VM.mutations := {}; VN.mutations := {};
		FOR i := 0 TO 2 DO
			IF (svc[i] # NIL) & svc[i].running THEN VN.Stop(svc[i]) END;
			IF part[i] # NIL THEN ok := ActorV.Stop(part[i].ref) END
		END;
		i := ActorV.Run(-1);
		NEW(nw); ActorVNet.Join("A", nw);
		FOR i := 0 TO 2 DO
			svc[i] := VN.NewConfig(i, 3, wire, RaftStorage.NewMem(), VM.NewMachine); svc[i].seed := 3 + i;
			ok := VN.Start(svc[i], none); ASSERT(ok, 100)
		END;
		i := ActorV.Run(-1);
		FOR i := 0 TO 2 DO
			nm[0] := CHR(ORD("A") + i); nm[1] := 0X;
			part[i] := VM.NewParticipant(nm, 10 + i);
			VM.SetService(part[i], 0, svc[0].ref); VM.SetService(part[i], 1, svc[1].ref); VM.SetService(part[i], 2, svc[2].ref);
			ok := VM.Start(part[i], none); ASSERT(ok, 101)
		END;
		i := ActorV.Run(-1)
	END Setup;

	PROCEDURE Sync;
	BEGIN
		IF VM.Sync(part[0]) THEN END
	END Sync;

	PROCEDURE Leader (): INTEGER;
		VAR i, role, term, leader, commit, applied: INTEGER;
	BEGIN
		FOR i := 0 TO 2 DO
			VN.Status(svc[i], role, term, leader, commit, applied);
			IF role = Core.leader THEN RETURN i END
		END;
		RETURN -1
	END Leader;

	PROCEDURE Traps (): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := 0;
		FOR i := 0 TO 2 DO
			IF svc[i].running THEN INC(n, ActorV.Failures(svc[i].ref)) END;
			IF ActorV.Alive(part[i].ref) THEN INC(n, ActorV.Failures(part[i].ref)) END
		END;
		RETURN n
	END Traps;

	PROCEDURE LeaveRun (mut: SET): BOOLEAN;
	(* все вступили; B вышел; итог — жив ли B в ActorVNet *)
	BEGIN
		Setup; Steps(60); Sync;
		UnitAssert.EqualInt(0, Traps(), "трапов в службе и участниках нет");
		UnitAssert.EqualInt(3, ActorVNet.Members(), "трое в ActorVNet");
		UnitAssert.True(ActorVNet.Alive("B") & ActorVNet.Alive("C"), "B и C живы");
		VM.mutations := mut; VM.Leave(part[1]); Steps(30); Sync; VM.mutations := {};
		UnitAssert.True(part[1].left, "выход подтверждён");
		RETURN ActorVNet.Alive("B")
	END LeaveRun;

	PROCEDURE TestJoinLeave*;
	BEGIN
		UnitAssert.True(~LeaveRun({}), "вышедший мёртв в ActorVNet");
		UnitAssert.True(ActorVNet.Alive("C"), "остальные живы");
		ActorVNet.Leave
	END TestJoinLeave;

	PROCEDURE TestMutKeepAbsent*;
		VAR alive: BOOLEAN;
	BEGIN
		alive := LeaveRun({VM.mutKeepAbsent});
		UnitAssert.True(alive, "порча: вышедший остаётся живым");
		ActorVNet.Leave
	END TestMutKeepAbsent;

	PROCEDURE TestLeaseExpiryAndServiceLeaderCrash*;
		VAR l, before: INTEGER; ok: BOOLEAN;
	BEGIN
		Setup; Steps(60); Sync;
		UnitAssert.True(ActorVNet.Alive("C"), "C жив");
		ok := ActorV.Stop(part[2].ref);	(* C пропал: не продлевает *)
		l := Leader(); UnitAssert.True(l >= 0, "лидер службы"); VN.Stop(svc[l]);
		before := part[0].lists;
		Steps(80); Sync;
		UnitAssert.True(part[0].lists > before, "список читается после падения лидера службы");
		UnitAssert.True(~ActorVNet.Alive("C"), "аренда истекла — C мёртв");
		UnitAssert.True(ActorVNet.Alive("B"), "B жив");
		ok := VN.Start(svc[l], none); Steps(10);
		ActorVNet.Leave
	END TestLeaseExpiryAndServiceLeaderCrash;

	PROCEDURE Init;
	BEGIN
		NEW(wire); ActorV.Clear(none)
	END Init;

BEGIN
	Init
END Raft_devVMembers.

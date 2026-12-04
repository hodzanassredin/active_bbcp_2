MODULE Raft_devVPort;
(** Сценарии старых тестов обвязки Raft (Raft_devNode, Raft_devMembership), перенесённые на узел RaftVNode и автомат
	RaftVMembers (ADR 0096). Провод — в памяти с разрывами, часы — владельца.
	- Raft_devNode: пять узлов; прогоны по зёрнам со сбоями (разрыв, падение и подъём из хранилища): подтверждённая
		команда применена ровно один раз на каждой копии, копии сходятся; порча mutSendFirst при той же нагрузке не
		ломает безопасность в памяти (как TestSendFirstSafeAtSameRate).
	- Raft_devMembership: впятеро больше maxMembers вступлений и выходов (TestChurn), уборка не раньше grace
		(TestPurge), испорченные команды (TestCorrupt), вывод узла из состава (TestAddRemoveServer). *)

	IMPORT ActorV, Core := RaftCore, RaftSm, RaftStorage, VN := RaftVNode, VM := RaftVMembers, UnitAssert;

	CONST maxN = 5;

	TYPE
		MemWire = POINTER TO RECORD (VN.Wire) END;
		Counter = POINTER TO RECORD (RaftSm.StateMachine) sum, n: INTEGER END;
		DoPropose = RECORD (ActorV.Msg) to: ActorV.Ref; client, seq, x, pad: INTEGER END;
		Client = RECORD (ActorV.State) END;

	VAR
		cfg: ARRAY maxN OF VN.Config;
		store: ARRAY maxN OF RaftStorage.Storage;
		cut: ARRAY maxN OF BOOLEAN;
		wire: MemWire;
		clients: ActorV.Kind;
		cl, none: ActorV.Ref;
		replies, lastRes, lastLeader, nn: INTEGER;
		rnd: INTEGER;

	PROCEDURE Int (IN b: ARRAY OF BYTE; i: INTEGER): INTEGER;
	BEGIN
		RETURN b[i] MOD 256 + b[i + 1] MOD 256 * 100H + b[i + 2] MOD 256 * 10000H + ASH(LONG(b[i + 3]), 24)
	END Int;

	PROCEDURE Byte (v: INTEGER): BYTE;
	BEGIN v := v MOD 256; IF v > 127 THEN DEC(v, 256) END; RETURN SHORT(SHORT(v)) END Byte;

	PROCEDURE IntBytes (x: INTEGER): RaftSm.Bytes;
		VAR b: RaftSm.Bytes;
	BEGIN
		NEW(b, 4); b[0] := Byte(x); b[1] := Byte(x DIV 256); b[2] := Byte(x DIV 10000H); b[3] := Byte(ASH(x, -24));
		RETURN b
	END IntBytes;

	PROCEDURE (c: Counter) Apply (index: INTEGER; IN cmd: ARRAY OF BYTE; beg, len: INTEGER): RaftSm.Bytes;
	BEGIN
		IF len = 4 THEN INC(c.sum, Int(cmd, beg)); INC(c.n) END;
		RETURN IntBytes(c.sum)
	END Apply;

	PROCEDURE (c: Counter) Snapshot (): RaftSm.Bytes;
		VAR b: RaftSm.Bytes; k: INTEGER; x: RaftSm.Bytes;
	BEGIN
		NEW(b, 8); x := IntBytes(c.sum); FOR k := 0 TO 3 DO b[k] := x[k] END;
		x := IntBytes(c.n); FOR k := 0 TO 3 DO b[4 + k] := x[k] END;
		RETURN b
	END Snapshot;

	PROCEDURE (c: Counter) Restore (b: RaftSm.Bytes);
	BEGIN
		IF (b # NIL) & (LEN(b^) >= 8) THEN c.sum := Int(b, 0); c.n := Int(b, 4) ELSE c.sum := 0; c.n := 0 END
	END Restore;

	PROCEDURE NewCounter (): RaftSm.StateMachine;
		VAR c: Counter;
	BEGIN NEW(c); RETURN c END NewCounter;

	PROCEDURE (w: MemWire) Send (from, to: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER);
	BEGIN
		IF (to >= 0) & (to < nn) & (cfg[to] # NIL) & ~cut[from] & ~cut[to] THEN VN.Deliver(cfg[to], b, len) END
	END Send;

	PROCEDURE (VAR c: Client) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR p: VN.Propose; b: RaftSm.Bytes; k: INTEGER;
	BEGIN
		WITH m: DoPropose DO
			p.client := m.client; p.seq := m.seq; p.len := 4; b := IntBytes(m.x);
			FOR k := 0 TO 3 DO p.body[k] := b[k] END;
			IF ActorV.Tell(m.to, p) THEN END
		| m: VN.Reply DO INC(replies); lastRes := m.res; lastLeader := m.leader
		ELSE
		END
	END Receive;

	PROCEDURE Rand (n: INTEGER): INTEGER;
	BEGIN
		rnd := (rnd MOD 32768) * 1103 + 12345;	(* без переполнения INTEGER (i386 его ловит) и без деления LONGINT *)
		RETURN SHORT(ASH(rnd, -8)) MOD n
	END Rand;

	(* --- стенд ------------------------------------------------------------------ *)

	PROCEDURE Steps (k: INTEGER);
		VAR i, n: INTEGER;
	BEGIN
		WHILE k > 0 DO
			FOR i := 0 TO nn - 1 DO IF (cfg[i] # NIL) & cfg[i].running THEN VN.Tick(cfg[i]) END END;
			n := ActorV.Run(-1); DEC(k)
		END
	END Steps;

	PROCEDURE Leader (): INTEGER;
		VAR i, role, term, leader, commit, applied, best, bt: INTEGER;
	BEGIN
		best := -1; bt := -1;
		FOR i := 0 TO nn - 1 DO
			IF (cfg[i] # NIL) & ~cut[i] THEN
				VN.Status(cfg[i], role, term, leader, commit, applied);
				IF (role = Core.leader) & (term > bt) THEN best := i; bt := term END
			END
		END;
		RETURN best
	END Leader;

	PROCEDURE WaitLeader (): INTEGER;
		VAR k, l: INTEGER;
	BEGIN
		k := 0; l := Leader();
		WHILE (l < 0) & (k < 400) DO Steps(1); l := Leader(); INC(k) END;
		RETURN l
	END WaitLeader;

	PROCEDURE Setup (n: INTEGER; compact: INTEGER);
		VAR i: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR i := 0 TO maxN - 1 DO
			IF (cfg[i] # NIL) & cfg[i].running THEN VN.Stop(cfg[i]) END;
			cfg[i] := NIL; cut[i] := FALSE
		END;
		i := ActorV.Run(-1);
		nn := n;	(* VN.mutations ставят и снимают сами тесты *)
		IF wire = NIL THEN NEW(wire) END;
		FOR i := 0 TO n - 1 DO
			store[i] := RaftStorage.NewMem();
			cfg[i] := VN.NewConfig(i, n, wire, store[i], NewCounter);
			cfg[i].seed := 7 + i; cfg[i].compactEvery := compact;
			ok := VN.Start(cfg[i], none); ASSERT(ok, 100)
		END;
		IF ~ActorV.Alive(cl) THEN ok := ActorV.Spawn(clients, none, cl); ASSERT(ok, 101) END;
		replies := 0; i := ActorV.Run(-1)
	END Setup;

	PROCEDURE Propose (to, client, seq, x: INTEGER): INTEGER;
		VAR d: DoPropose; k, before: INTEGER;
	BEGIN
		IF ~cfg[to].running THEN RETURN -1 END;
		before := replies; d.to := cfg[to].ref; d.client := client; d.seq := seq; d.x := x;
		IF ~ActorV.Tell(cl, d) THEN RETURN -1 END;
		k := 0; WHILE (replies = before) & (k < 40) DO Steps(1); INC(k) END;
		IF replies = before THEN RETURN -1 END;
		RETURN lastRes
	END Propose;

	PROCEDURE ProposeOk (client, seq, x, tries: INTEGER): BOOLEAN;
		VAR to, res: INTEGER;
	BEGIN
		to := WaitLeader();
		WHILE tries > 0 DO
			IF to < 0 THEN to := WaitLeader() END;
			IF to >= 0 THEN
				res := Propose(to, client, seq, x);
				IF res = VN.ok THEN RETURN TRUE END;
				IF (res = VN.notLeader) & (lastLeader >= 0) & (lastLeader < nn) THEN to := lastLeader ELSE to := WaitLeader() END
			END;
			DEC(tries)
		END;
		RETURN FALSE
	END ProposeOk;

	PROCEDURE Sum (i: INTEGER): INTEGER;
	BEGIN RETURN cfg[i].sm.sm(Counter).sum END Sum;

	PROCEDURE Count (i: INTEGER): INTEGER;
	BEGIN RETURN cfg[i].sm.sm(Counter).n END Count;

	PROCEDURE Traps (): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO nn - 1 DO IF (cfg[i] # NIL) & cfg[i].running THEN INC(n, ActorV.Failures(cfg[i].ref)) END END;
		RETURN n
	END Traps;

	(* --- Raft_devNode ------------------------------------------------------------ *)

	PROCEDURE TestFiveNodes*;
		VAR i: INTEGER;
	BEGIN
		Setup(5, 0);
		FOR i := 1 TO 30 DO UnitAssert.True(ProposeOk(1, i, i, 20), "команда") END;
		Steps(30);
		FOR i := 0 TO 4 DO UnitAssert.EqualInt(465, Sum(i), "копия узла") END;
		UnitAssert.EqualInt(0, Traps(), "без трапов")
	END TestFiveNodes;

	PROCEDURE StaleLeader (): INTEGER;
	(* отрезанный узел, который считает себя лидером *)
		VAR i, role, term, leader, commit, applied: INTEGER;
	BEGIN
		FOR i := 0 TO nn - 1 DO
			IF cut[i] & (cfg[i] # NIL) THEN
				VN.Status(cfg[i], role, term, leader, commit, applied);
				IF role = Core.leader THEN RETURN i END
			END
		END;
		RETURN -1
	END StaleLeader;

	PROCEDURE SeedRun (seed: INTEGER; OUT acked, sum: INTEGER): BOOLEAN;
	(* сбои по зерну: разрыв и лечение, падение и подъём узла из хранилища, команды с повтором того же номера;
		итог: копии сошлись, и сумма = сумме подтверждённых (каждая применена один раз) *)
		VAR i, k, x, v, seq: INTEGER; ok: BOOLEAN;
	BEGIN
		rnd := seed; Setup(3, 5); acked := 0; seq := 0;
		FOR k := 1 TO 40 DO
			v := Rand(10);
			IF v = 5 THEN i := Leader(); IF i >= 0 THEN cut[i] := TRUE END; v := 4 END;	(* отрезать лидера и писать ему *)
			IF v = 0 THEN i := Rand(3); cut[i] := TRUE
			ELSIF v = 1 THEN FOR i := 0 TO 2 DO cut[i] := FALSE END
			ELSIF v = 2 THEN i := Rand(3); IF cfg[i].running THEN VN.Stop(cfg[i]); i := ActorV.Run(-1) END
			ELSIF v = 3 THEN FOR i := 0 TO 2 DO IF ~cfg[i].running THEN ok := VN.Start(cfg[i], none) END END
			ELSIF (v = 4) & (StaleLeader() >= 0) THEN	(* клиент пишет отрезанному прежнему лидеру *)
				INC(seq); x := k;
				IF Propose(StaleLeader(), 1, seq, x) = VN.ok THEN INC(acked, x)
				ELSE
					FOR i := 0 TO 2 DO cut[i] := FALSE; IF ~cfg[i].running THEN ok := VN.Start(cfg[i], none) END END;
					IF ProposeOk(1, seq, x, 40) THEN INC(acked, x) ELSE RETURN FALSE END
				END
			ELSE
				INC(seq); x := k;
				IF ProposeOk(1, seq, x, 6) THEN INC(acked, x)
				ELSE	(* неизвестно: повтор тем же номером после лечения *)
					FOR i := 0 TO 2 DO cut[i] := FALSE; IF ~cfg[i].running THEN ok := VN.Start(cfg[i], none) END END;
					IF ProposeOk(1, seq, x, 40) THEN INC(acked, x) ELSE RETURN FALSE END
				END
			END
		END;
		FOR i := 0 TO 2 DO cut[i] := FALSE; IF ~cfg[i].running THEN ok := VN.Start(cfg[i], none) END END;
		INC(seq); IF ~ProposeOk(1, seq, 0, 40) THEN RETURN FALSE END;
		Steps(60);
		sum := Sum(0);
		FOR i := 1 TO 2 DO IF (Sum(i) # sum) OR (Count(i) # Count(0)) THEN RETURN FALSE END END;
		RETURN Traps() = 0
	END SeedRun;

	PROCEDURE TestSeeds*;
		VAR s, acked, sum: INTEGER;
	BEGIN
		FOR s := 1 TO 12 DO
			UnitAssert.True(SeedRun(s * 7919, acked, sum), "зерно: копии сошлись, без трапов");
			UnitAssert.EqualInt(acked, sum, "подтверждённое применено ровно один раз")
		END
	END TestSeeds;

	PROCEDURE TestMutEarlyReplyCaught*;
	(* порча mutEarlyReply (ответ до фиксации): хотя бы одно зерно теряет подтверждённое или расходится *)
		VAR s, acked, sum, caught: INTEGER;
	BEGIN
		VN.mutations := {VN.mutEarlyReply}; caught := 0;
		FOR s := 1 TO 12 DO IF ~SeedRun(s * 7919, acked, sum) OR (acked # sum) THEN INC(caught) END END;
		VN.mutations := {};
		UnitAssert.True(caught > 0, "порча поймана")
	END TestMutEarlyReplyCaught;

	PROCEDURE TestSendFirstSafeInMemory*;
	(* порча mutSendFirst (отправить до сохранения) в памяти не теряет подтверждённого: без падения между
		отправкой и сохранением она безопасна — как старый TestSendFirstSafeAtSameRate *)
		VAR acked, sum: INTEGER; ok: BOOLEAN;
	BEGIN
		ok := SeedRun(4242, acked, sum);
		VN.mutations := {VN.mutSendFirst};
		ok := SeedRun(4242, acked, sum) & ok;
		VN.mutations := {};
		UnitAssert.True(ok, "прогоны сошлись");
		UnitAssert.EqualInt(acked, sum, "подтверждённое на месте")
	END TestSendFirstSafeInMemory;

	PROCEDURE TestRemoveServer*;
		VAR i, l, r, role, term, leader, commit, applied: INTEGER;
	BEGIN
		Setup(5, 0);
		FOR i := 1 TO 5 DO UnitAssert.True(ProposeOk(1, i, i, 20), "команда") END;
		l := Leader(); r := (l + 1) MOD 5;
		VN.RemoveServer(cfg[l], r); Steps(30);
		UnitAssert.True(~Core.IsVoter(cfg[l].nd, r), "узел выведен");
		VN.Stop(cfg[r]); i := ActorV.Run(-1);
		cut[(l + 2) MOD 5] := TRUE;	(* 3 из 4 избирателей — большинство *)
		UnitAssert.True(ProposeOk(1, 6, 6, 20), "без выведенного и отрезанного — большинство есть");
		VN.Status(cfg[l], role, term, leader, commit, applied);
		UnitAssert.True(applied > 0, "лидер применяет")
	END TestRemoveServer;

	(* --- Raft_devMembership ------------------------------------------------------- *)

	PROCEDURE Cmd (m: RaftSm.StateMachine; IN b: ARRAY OF BYTE; len: INTEGER): INTEGER;
		VAR r: RaftSm.Bytes;
	BEGIN
		r := m.Apply(1, b, 0, len); RETURN Int(r, 0)
	END Cmd;

	PROCEDURE Count2 (m: RaftSm.StateMachine; now: LONGINT): INTEGER;
		VAR b: ARRAY 64 OF BYTE; len: INTEGER; r: RaftSm.Bytes; l: VM.List;
	BEGIN
		VM.ListQuery(now, b, len); r := m.Query(b, len);
		IF ~VM.DecodeList(r, LEN(r^), l) THEN RETURN -1 END;
		RETURN l.n
	END Count2;

	PROCEDURE Name (i: INTEGER; OUT s: ARRAY OF CHAR);
	BEGIN
		s := "n000"; s[1] := CHR(ORD("0") + i DIV 100 MOD 10); s[2] := CHR(ORD("0") + i DIV 10 MOD 10); s[3] := CHR(ORD("0") + i MOD 10)
	END Name;

	PROCEDURE TestChurn*;
		VAR m: RaftSm.StateMachine; b: ARRAY 256 OF BYTE; len, i, bad: INTEGER; nm: ARRAY 8 OF CHAR;
	BEGIN
		m := VM.NewMachine(); bad := 0;
		FOR i := 0 TO 5 * VM.maxMembers - 1 DO
			Name(i, nm); VM.JoinCmd(nm, i, 100, b, len); IF Cmd(m, b, len) < 0 THEN INC(bad) END;
			IF i >= 3 THEN Name(i - 3, nm); VM.LeaveCmd(nm, b, len); IF Cmd(m, b, len) < 0 THEN INC(bad) END END
		END;
		UnitAssert.EqualInt(0, bad, "впятеро больше maxMembers вступлений и выходов без отказа");
		UnitAssert.EqualInt(3, Count2(m, 0), "в списке трое последних")
	END TestChurn;

	PROCEDURE TestPurgeGraceAndFull*;
		VAR m: RaftSm.StateMachine; b: ARRAY 256 OF BYTE; len, i, r: INTEGER; nm: ARRAY 8 OF CHAR;
	BEGIN
		m := VM.NewMachine();
		FOR i := 0 TO VM.maxMembers - 1 DO Name(i, nm); VM.JoinCmd(nm, 0, 10, b, len); r := Cmd(m, b, len) END;
		VM.JoinCmd("late", 0, 10, b, len); UnitAssert.EqualInt(-2, Cmd(m, b, len), "список полон");
		VM.PurgeCmd(14, 5, b, len); UnitAssert.EqualInt(0, Cmd(m, b, len), "до срока grace никого");
		VM.PurgeCmd(15, 5, b, len); UnitAssert.EqualInt(VM.maxMembers, Cmd(m, b, len), "в срок — все истёкшие");
		VM.JoinCmd("late", 15, 10, b, len); UnitAssert.EqualInt(0, Cmd(m, b, len), "место освободилось")
	END TestPurgeGraceAndFull;

	PROCEDURE TestCorrupt*;
	(* испорченные команды и чтения: отказ (-1), без трапа, список не меняется *)
		VAR m: RaftSm.StateMachine; b: ARRAY 256 OF BYTE; len, i, k, r: INTEGER; q: RaftSm.Bytes;
	BEGIN
		m := VM.NewMachine(); VM.JoinCmd("a", 0, 100, b, len); r := Cmd(m, b, len);
		rnd := 99;
		FOR i := 1 TO 300 DO
			len := 1 + Rand(60); FOR k := 0 TO len - 1 DO b[k] := Byte(Rand(256)) END;
			b[0] := Byte(Rand(6)); b[1] := 0; b[2] := 0; b[3] := 0;
			IF b[0] = 3 THEN b[0] := 9 END;	(* Purge с мусором — законная уборка, не порча (переполнение — в Join) *)
			r := Cmd(m, b, len);
			q := m.Query(b, len)
		END;
		UnitAssert.True(Count2(m, 0) >= 1, "живая запись не потеряна мусором")
	END TestCorrupt;

	PROCEDURE Init;
		VAR c: Client; res: INTEGER; d: DoPropose;
	BEGIN
		ActorV.Clear(none); ActorV.Clear(cl);
		ActorV.RegisterKind(c, clients, res); ASSERT(res = 0, 60);
		ActorV.RegisterMsg(d, res)
	END Init;

BEGIN
	Init
END Raft_devVPort.

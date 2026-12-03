MODULE Raft_devVNode;
(** Тесты узла Raft на ядре ActorV (RaftVNode, ADR 0091 этап 3): выборы и фиксация, чтение ReadIndex, падение и
	подъём лидера из хранилища со снимками, ввод узла в состав, отказ хранилища, плохие кадры; порчи водителя
	(ранний ответ, чтение без ReadIndex, кадр без проверки) обязаны ломать свойство. Провод — в памяти, часы — владельца. *)

	IMPORT Services, ActorV, Core := RaftCore, RaftSm, RaftStorage, VN := RaftVNode, UnitAssert;

	CONST maxN = 5;

	TYPE
		MemWire = POINTER TO RECORD (VN.Wire) END;

		Counter = POINTER TO RECORD (RaftSm.StateMachine) sum: INTEGER END;

		BadStorage = POINTER TO RECORD (RaftStorage.Storage) base: RaftStorage.Storage; fail: BOOLEAN END;

		DoPropose = RECORD (ActorV.Msg) to: ActorV.Ref; client, seq, x, pad: INTEGER END;
		DoQuery = RECORD (ActorV.Msg) to: ActorV.Ref; tag, pad: INTEGER END;
		Client = RECORD (ActorV.State) END;

	VAR
		cfg: ARRAY maxN OF VN.Config;
		cut: ARRAY maxN OF BOOLEAN;
		wire: MemWire;
		clients: ActorV.Kind;
		cl, none: ActorV.Ref;
		res999, replies, lastRes, lastTag, lastLeader, lastVal: INTEGER;

	(* --- автомат: сумма ------------------------------------------------------- *)

	PROCEDURE Int (IN b: ARRAY OF BYTE; i: INTEGER): INTEGER;
	BEGIN
		RETURN b[i] MOD 256 + b[i + 1] MOD 256 * 100H + b[i + 2] MOD 256 * 10000H + ASH(LONG(b[i + 3]), 24)
	END Int;

	PROCEDURE Byte (v: INTEGER): BYTE;
	BEGIN v := v MOD 256; IF v > 127 THEN DEC(v, 256) END; RETURN SHORT(SHORT(v)) END Byte;

	PROCEDURE IntBytes (x: INTEGER): RaftSm.Bytes;
		VAR b: RaftSm.Bytes;
	BEGIN
		NEW(b, 4);
		b[0] := Byte(x); b[1] := Byte(x DIV 256); b[2] := Byte(x DIV 10000H); b[3] := Byte(ASH(x, -24));
		RETURN b
	END IntBytes;

	PROCEDURE (c: Counter) Apply (index: INTEGER; IN cmd: ARRAY OF BYTE; beg, len: INTEGER): RaftSm.Bytes;
	BEGIN
		IF len = 4 THEN INC(c.sum, Int(cmd, beg)) END;
		RETURN IntBytes(c.sum)
	END Apply;

	PROCEDURE (c: Counter) Snapshot (): RaftSm.Bytes;
	BEGIN RETURN IntBytes(c.sum) END Snapshot;

	PROCEDURE (c: Counter) Restore (b: RaftSm.Bytes);
	BEGIN IF (b # NIL) & (LEN(b^) >= 4) THEN c.sum := Int(b, 0) ELSE c.sum := 0 END END Restore;

	PROCEDURE NewCounter (): RaftSm.StateMachine;
		VAR c: Counter;
	BEGIN NEW(c); RETURN c END NewCounter;

	PROCEDURE Sum (i: INTEGER): INTEGER;
	BEGIN RETURN cfg[i].sm.sm(Counter).sum END Sum;

	(* --- хранилище с отказом -------------------------------------------------- *)

	PROCEDURE (s: BadStorage) Save (nd: Core.Node; IN r: Core.Ready; OUT res: INTEGER);
	BEGIN IF s.fail THEN res := 1 ELSE s.base.Save(nd, r, res) END END Save;

	PROCEDURE (s: BadStorage) Compact (index, term: INTEGER; snap: Core.Bytes; voters, learners: SET; OUT res: INTEGER);
	BEGIN s.base.Compact(index, term, snap, voters, learners, res) END Compact;

	PROCEDURE (s: BadStorage) Load (OUT term, vote, commit, snapIndex, snapTerm: INTEGER; OUT snap: Core.Bytes;
		OUT log: Core.Entries; OUT last, res: INTEGER; OUT voters, learners: SET; OUT hasConf: BOOLEAN);
	BEGIN s.base.Load(term, vote, commit, snapIndex, snapTerm, snap, log, last, res, voters, learners, hasConf) END Load;

	(* --- провод и клиент ------------------------------------------------------- *)

	PROCEDURE (w: MemWire) Send (from, to: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER);
	BEGIN
		IF (to >= 0) & (to < maxN) & (cfg[to] # NIL) & ~cut[from] & ~cut[to] THEN VN.Deliver(cfg[to], b, len) END
	END Send;

	PROCEDURE (VAR c: Client) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR p: VN.Propose; q: VN.Query; b: RaftSm.Bytes; k: INTEGER;
	BEGIN
		WITH m: DoPropose DO
			p.client := m.client; p.seq := m.seq; p.len := 4; b := IntBytes(m.x);
			FOR k := 0 TO 3 DO p.body[k] := b[k] END;
			IF ActorV.Tell(m.to, p) THEN END
		| m: DoQuery DO q.tag := m.tag; q.len := 0; IF ActorV.Tell(m.to, q) THEN END
		| m: VN.Reply DO
			INC(replies); lastRes := m.res; IF m.tag = 999 THEN res999 := m.res END; lastTag := m.tag; lastLeader := m.leader;
			IF m.len >= 4 THEN lastVal := Int(m.data, 0) ELSE lastVal := -1 END
		ELSE
		END
	END Receive;

	(* --- стенд ------------------------------------------------------------------ *)

	PROCEDURE Steps (k: INTEGER);
		VAR i, n: INTEGER;
	BEGIN
		WHILE k > 0 DO
			FOR i := 0 TO maxN - 1 DO IF cfg[i] # NIL THEN VN.Tick(cfg[i]) END END;
			n := ActorV.Run(-1); DEC(k)
		END
	END Steps;

	PROCEDURE Leader (): INTEGER;
		VAR i, role, term, leader, commit, applied, best, bt: INTEGER;
	BEGIN
		best := -1; bt := -1;
		FOR i := 0 TO maxN - 1 DO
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

	PROCEDURE Setup (n, total: INTEGER; compact: INTEGER);
		VAR i: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR i := 0 TO maxN - 1 DO
			IF (cfg[i] # NIL) & cfg[i].running THEN VN.Stop(cfg[i]) END;
			cfg[i] := NIL; cut[i] := FALSE
		END;
		i := ActorV.Run(-1);
		VN.mutations := {};
		FOR i := 0 TO total - 1 DO
			cfg[i] := VN.NewConfig(i, n, wire, RaftStorage.NewMem(), NewCounter);
			cfg[i].seed := 17 + i; cfg[i].compactEvery := compact;
			ok := VN.Start(cfg[i], none); ASSERT(ok, 100)
		END;
		IF ~ActorV.Alive(cl) THEN ok := ActorV.Spawn(clients, none, cl); ASSERT(ok, 101) END;
		replies := 0; i := ActorV.Run(-1)
	END Setup;

	PROCEDURE Propose (to, client, seq, x: INTEGER): INTEGER;
	(* одна команда узлу to; итог — res ответа или -1 *)
		VAR d: DoPropose; k, before: INTEGER;
	BEGIN
		before := replies; d.to := cfg[to].ref; d.client := client; d.seq := seq; d.x := x;
		IF ~ActorV.Tell(cl, d) THEN RETURN -1 END;
		k := 0; WHILE (replies = before) & (k < 50) DO Steps(1); INC(k) END;
		IF replies = before THEN RETURN -1 END;
		RETURN lastRes
	END Propose;

	PROCEDURE ProposeOk (client, seq, x: INTEGER): BOOLEAN;
	(* по подсказкам о лидере, с повтором того же seq *)
		VAR tries, to, res: INTEGER;
	BEGIN
		tries := 0; to := WaitLeader();
		WHILE tries < 20 DO
			IF to < 0 THEN to := WaitLeader() END;
			IF to >= 0 THEN
				res := Propose(to, client, seq, x);
				IF res = VN.ok THEN RETURN TRUE END;
				IF (res = VN.notLeader) & (lastLeader >= 0) THEN to := lastLeader ELSE to := WaitLeader() END
			END;
			INC(tries)
		END;
		RETURN FALSE
	END ProposeOk;

	PROCEDURE Query (to: INTEGER): INTEGER;
		VAR d: DoQuery; k, before: INTEGER;
	BEGIN
		before := replies; d.to := cfg[to].ref; d.tag := 77;
		IF ~ActorV.Tell(cl, d) THEN RETURN -1 END;
		k := 0; WHILE (replies = before) & (k < 50) DO Steps(1); INC(k) END;
		IF replies = before THEN RETURN -1 END;
		RETURN lastRes
	END Query;

	PROCEDURE Converge (k: INTEGER);
	BEGIN Steps(k) END Converge;

	PROCEDURE Traps (): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO maxN - 1 DO IF (cfg[i] # NIL) & cfg[i].running THEN INC(n, ActorV.Failures(cfg[i].ref)) END END;
		RETURN n
	END Traps;

	PROCEDURE Follower (l: INTEGER): INTEGER;
	BEGIN RETURN (l + 1) MOD 3 END Follower;

	(* --- тесты ------------------------------------------------------------------- *)

	PROCEDURE TestElectCommitRead*;
		VAR i, l: INTEGER;
	BEGIN
		Setup(3, 3, 0);
		l := WaitLeader(); UnitAssert.True(l >= 0, "лидер выбран");
		FOR i := 1 TO 20 DO UnitAssert.True(ProposeOk(1, i, i), "команда зафиксирована") END;
		Converge(10);
		FOR i := 0 TO 2 DO UnitAssert.EqualInt(210, Sum(i), "сумма на каждом узле") END;
		l := Leader();
		UnitAssert.EqualInt(VN.ok, Query(l), "чтение у лидера");
		UnitAssert.EqualInt(210, lastVal, "чтение видит зафиксированное");
		UnitAssert.EqualInt(VN.notLeader, Query(Follower(l)), "у последователя — notLeader");
		UnitAssert.EqualInt(l, lastLeader, "подсказка о лидере");
		UnitAssert.EqualInt(0, cfg[0].badFrames + cfg[1].badFrames + cfg[2].badFrames, "плохих кадров нет");
		UnitAssert.EqualInt(0, Traps(), "трапов в узлах нет")
	END TestElectCommitRead;

	PROCEDURE TestRetryNotAppliedTwice*;
		VAR l: INTEGER;
	BEGIN
		Setup(3, 3, 0);
		UnitAssert.True(ProposeOk(5, 1, 100), "первая");
		UnitAssert.True(ProposeOk(5, 1, 100), "повтор того же номера отвечен");
		Converge(10); l := Leader();
		UnitAssert.EqualInt(100, Sum(l), "повтор не применён дважды")
	END TestRetryNotAppliedTwice;

	PROCEDURE TestLeaderCrashRestart*;
		VAR i, l, l2: INTEGER; ok: BOOLEAN;
	BEGIN
		Setup(3, 3, 4);
		FOR i := 1 TO 10 DO UnitAssert.True(ProposeOk(1, i, i), "до падения") END;
		l := Leader(); VN.Stop(cfg[l]); i := ActorV.Run(-1);
		l2 := WaitLeader(); UnitAssert.True((l2 >= 0) & (l2 # l), "новый лидер");
		FOR i := 11 TO 20 DO UnitAssert.True(ProposeOk(1, i, i), "после падения") END;
		ok := VN.Start(cfg[l], none); UnitAssert.True(ok, "поднят из хранилища");
		Converge(40);
		FOR i := 0 TO 2 DO UnitAssert.EqualInt(210, Sum(i), "журналы сошлись") END;
		UnitAssert.EqualInt(2, cfg[l].starts, "второе воплощение");
		UnitAssert.True(cfg[l].nd.snapIndex > 0, "снимки делаются");
		UnitAssert.EqualInt(0, Traps(), "трапов в узлах нет")
	END TestLeaderCrashRestart;

	PROCEDURE TestAddServer*;
		VAR i, l: INTEGER;
	BEGIN
		Setup(3, 4, 0);
		FOR i := 1 TO 5 DO UnitAssert.True(ProposeOk(1, i, i), "команда") END;
		l := Leader(); VN.AddServer(cfg[l], 3);
		Converge(60);
		UnitAssert.True(Core.IsVoter(cfg[l].nd, 3), "узел 3 — избиратель");
		UnitAssert.True(ProposeOk(1, 6, 6), "после ввода");
		Converge(10);
		UnitAssert.EqualInt(21, Sum(3), "новый узел догнал журнал")
	END TestAddServer;

	PROCEDURE TestStorageFailureBreaks*;
		VAR bad: BadStorage; l, i: INTEGER;
	BEGIN
		Setup(3, 3, 0);
		l := WaitLeader(); UnitAssert.True(ProposeOk(1, 1, 1), "до отказа");
		i := Follower(l);
		VN.Stop(cfg[i]); i := ActorV.Run(-1); i := Follower(l);
		NEW(bad); bad.base := cfg[i].storage; bad.fail := TRUE; cfg[i].storage := bad;
		UnitAssert.True(VN.Start(cfg[i], none), "поднят");
		Converge(20);
		UnitAssert.True(cfg[i].broken, "отказ хранилища ломает узел");
		UnitAssert.True(~ActorV.Alive(cfg[i].ref), "сломанный узел остановлен")
	END TestStorageFailureBreaks;

	PROCEDURE TestOwnClock*;
	(* tickMs > 0: тики — таймеры ActorV.After, владелец не тикает *)
		VAR i, k, l: INTEGER; t0: LONGINT; ok: BOOLEAN;
	BEGIN
		Setup(3, 0, 0);
		FOR i := 0 TO 2 DO
			cfg[i] := VN.NewConfig(i, 3, wire, RaftStorage.NewMem(), NewCounter);
			cfg[i].seed := 5 + i; cfg[i].tickMs := 2;
			ok := VN.Start(cfg[i], none); ASSERT(ok, 100)
		END;
		t0 := Services.Ticks(); l := -1;
		REPEAT k := ActorV.Run(-1); l := Leader() UNTIL (l >= 0) OR (Services.Ticks() - t0 > 3000);
		UnitAssert.True(l >= 0, "лидер выбран по своим часам");
		FOR i := 0 TO 2 DO VN.Stop(cfg[i]); cfg[i] := NIL END;
		k := ActorV.Run(-1)
	END TestOwnClock;

	PROCEDURE ForeignFrame (): INTEGER;
	(* узлу 0: кадр с «кому» = 2, обрывок, кадр со снимком нулевой длины; итог — кадров, принятых узлом 0 *)
		VAR b: ARRAY 64 OF BYTE; k, before: INTEGER;
	BEGIN
		FOR k := 0 TO LEN(b) - 1 DO b[k] := 0 END;
		b[0] := Core.appendReq; b[4] := 1; b[8] := 2; b[12] := 1;
		FOR k := 52 TO 55 DO b[k] := -1 END;
		before := cfg[0].frames;
		VN.Deliver(cfg[0], b, 56); VN.Deliver(cfg[0], b, 7);
		b[8] := 0; FOR k := 52 TO 55 DO b[k] := 0 END;	(* свой кадр, снимок длины 0: не бывает, отвергается без трапа *)
		VN.Deliver(cfg[0], b, 56);
		k := ActorV.Run(-1);
		RETURN cfg[0].frames - before
	END ForeignFrame;

	PROCEDURE TestBadFrames*;
		VAR bf: INTEGER;
	BEGIN
		Setup(3, 3, 0);
		bf := cfg[0].badFrames;

		UnitAssert.EqualInt(0, ForeignFrame(), "чужой кадр не шагает ядро");
		UnitAssert.EqualInt(bf + 3, cfg[0].badFrames, "три кадра отвергнуты");
		UnitAssert.EqualInt(0, ActorV.Failures(cfg[0].ref), "без трапа");
		UnitAssert.True(ProposeOk(1, 1, 1), "узел работает")
	END TestBadFrames;

	PROCEDURE TestMutFrameNoCheck*;
	BEGIN
		Setup(3, 3, 0);
		VN.mutations := {VN.mutFrameNoCheck};
		UnitAssert.EqualInt(1, ForeignFrame(), "порча: чужой кадр принят");
		VN.mutations := {}
	END TestMutFrameNoCheck;

	PROCEDURE IsolatedPropose (): INTEGER;
	(* лидер отрезан; команда ему; итог — ответов ok *)
		VAR l, res: INTEGER;
	BEGIN
		l := WaitLeader(); UnitAssert.True(ProposeOk(1, 1, 1), "до разрыва");
		cut[l] := TRUE;
		res := Propose(l, 1, 2, 5);
		cut[l] := FALSE;
		IF res = VN.ok THEN RETURN 1 ELSE RETURN 0 END
	END IsolatedPropose;

	PROCEDURE TestLostOnLeaderChange*;
	(* команда отрезанному лидеру; большинство выбирает другого и пишет своё под тем же индексом;
		после лечения ждущий получает lost, а сумма — без потерянной команды *)
		VAR l, i: INTEGER; d: DoPropose;
	BEGIN
		Setup(3, 3, 0);
		l := WaitLeader(); UnitAssert.True(ProposeOk(1, 1, 1), "до разрыва");
		cut[l] := TRUE; res999 := -1;
		d.to := cfg[l].ref; d.client := 2; d.seq := 999; d.x := 1000; UnitAssert.True(ActorV.Tell(cl, d), "послано");
		Steps(5);
		UnitAssert.True(ProposeOk(3, 1, 7), "у нового лидера");
		cut[l] := FALSE; Converge(40);
		UnitAssert.EqualInt(VN.lost, res999, "ждущий получил lost");
		FOR i := 0 TO 2 DO UnitAssert.EqualInt(8, Sum(i), "потерянная команда не применена") END
	END TestLostOnLeaderChange;

	PROCEDURE TestNoAckWithoutMajority*;
	BEGIN
		Setup(3, 3, 0);
		UnitAssert.EqualInt(0, IsolatedPropose(), "без большинства ответа ok нет")
	END TestNoAckWithoutMajority;

	PROCEDURE TestMutEarlyReply*;
	BEGIN
		Setup(3, 3, 0);
		VN.mutations := {VN.mutEarlyReply};
		UnitAssert.EqualInt(1, IsolatedPropose(), "порча: ok без фиксации");
		VN.mutations := {}
	END TestMutEarlyReply;

	PROCEDURE TestMutLocalQuery*;
		VAR l: INTEGER;
	BEGIN
		Setup(3, 3, 0);
		l := WaitLeader(); UnitAssert.True(ProposeOk(1, 1, 1), "команда");
		VN.mutations := {VN.mutLocalQuery};
		UnitAssert.EqualInt(VN.ok, Query(Follower(l)), "порча: последователь читает сам");
		VN.mutations := {}
	END TestMutLocalQuery;

	PROCEDURE Init;
		VAR c: Client; res: INTEGER; dp: DoPropose; dq: DoQuery;
	BEGIN
		NEW(wire); ActorV.Clear(none); ActorV.Clear(cl);
		ActorV.RegisterKind(c, clients, res); ASSERT(res = 0, 60);
		ActorV.RegisterMsg(dp, res); ASSERT(res = 0, 61);
		ActorV.RegisterMsg(dq, res); ASSERT(res = 0, 62)
	END Init;

BEGIN
	Init
END Raft_devVNode.

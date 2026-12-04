MODULE Raft_devVNodeTcp;
(** Тесты провода TCP узлов RaftVNode, клиента службы и журнала пачек на Raft (RaftVNodeTcp, RaftVLog, ADR 0096).
	«Процессы» — провода на 127.0.0.1 в одном процессе: у каждого свой слушающий порт и свой узел, кадры и
	запросы идут через сокеты. Часы — владельца (Steps: тик узлов, ActorV.Run, Poll всех проводов). Падение
	процесса — VN.Stop и Shutdown провода. Настоящие процессы — tools/test-raftv-net.sh. Тесты TestTls* — те же
	провода с каналом ActorVTls (TLS 1.3, ADR 0100): узлы a, b, c (Actor_devVTlsData), клиент — с сертификатом a. *)

	IMPORT SYSTEM, Services, Os, ActorV, VG := ActorVGrain, Core := RaftCore, RaftSm, RaftStorage, VN := RaftVNode,
		T := RaftVNodeTcp, VM := RaftVMembers, RL := RaftVLog, ActorVTls, D := Actor_devVTlsData, UnitAssert;

	CONST maxN = 3;

	TYPE
		Counter = POINTER TO RECORD (RaftSm.StateMachine) sum: INTEGER END;
		Acc = RECORD (VG.State) sum: INTEGER END;
		Tmp = RECORD (VG.Temp) END;
		Add = RECORD (ActorV.Msg) x: INTEGER END;
		Get = RECORD (ActorV.Visitor) a: Acc END;

		Collect = POINTER TO RECORD (VG.LogReader) n: INTEGER; seqs: ARRAY 64 OF LONGINT; lens, first: ARRAY 64 OF INTEGER END;

	VAR
		cfg: ARRAY maxN OF VN.Config;
		wire: ARRAY maxN OF T.Wire;
		cw: T.Wire;	(* провод клиента *)
		port: INTEGER;
		newSm: PROCEDURE (): RaftSm.StateMachine;
		store: ARRAY maxN OF RaftStorage.Storage;
		jk: VG.Kind; mem: VG.MemStore;
		tls: INTEGER;	(* 0 — открытый TCP, 1 — TLS (гибрид), 2 — TLS CNSA *)
		sec: ARRAY maxN OF ActorVTls.Config; csec: ActorVTls.Config;	(* каналы узлов и клиента *)
		cname: ARRAY maxN OF ARRAY 4 OF CHAR;	(* имена, которых клиент ждёт от узлов *)
		badNode: INTEGER;	(* узел с плохим сертификатом (-1 — нет); badHow — что с ним не так *)
		badHow: INTEGER;	(* 1 — номер в списке отозванных у остальных, 2 — в CRL корня, 3 — сертификат с истёкшим сроком *)

	(* --- автомат: сумма ------------------------------------------------------- *)

	PROCEDURE Int (IN b: ARRAY OF BYTE; i: INTEGER): INTEGER;
	BEGIN
		RETURN b[i] MOD 256 + b[i + 1] MOD 256 * 100H + b[i + 2] MOD 256 * 10000H + ASH(LONG(b[i + 3]), 24)
	END Int;

	PROCEDURE Byte (v: INTEGER): BYTE;
	BEGIN v := v MOD 256; IF v > 127 THEN DEC(v, 256) END; RETURN SHORT(SHORT(v)) END Byte;

	PROCEDURE PutInt (VAR b: ARRAY OF BYTE; x: INTEGER);
	BEGIN
		b[0] := Byte(x); b[1] := Byte(x DIV 256); b[2] := Byte(x DIV 10000H); b[3] := Byte(ASH(x, -24))
	END PutInt;

	PROCEDURE IntBytes (x: INTEGER): RaftSm.Bytes;
		VAR b: RaftSm.Bytes;
	BEGIN NEW(b, 4); PutInt(b, x); RETURN b END IntBytes;

	PROCEDURE (c: Counter) Apply (index: INTEGER; IN cmd: ARRAY OF BYTE; beg, len: INTEGER): RaftSm.Bytes;
	BEGIN
		IF len = 4 THEN INC(c.sum, Int(cmd, beg)) END;
		RETURN IntBytes(c.sum)
	END Apply;

	PROCEDURE (c: Counter) Snapshot (): RaftSm.Bytes;
	BEGIN RETURN IntBytes(c.sum) END Snapshot;

	PROCEDURE (c: Counter) Restore (b: RaftSm.Bytes);
	BEGIN IF (b # NIL) & (LEN(b^) >= 4) THEN c.sum := Int(b, 0) ELSE c.sum := 0 END END Restore;

	PROCEDURE (c: Counter) Query (IN q: ARRAY OF BYTE; len: INTEGER): RaftSm.Bytes;
	BEGIN RETURN IntBytes(c.sum) END Query;

	PROCEDURE NewCounter (): RaftSm.StateMachine;
		VAR c: Counter;
	BEGIN NEW(c); RETURN c END NewCounter;

	PROCEDURE (c: Collect) Batch (seq: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN
		IF c.n < LEN(c.seqs) THEN c.seqs[c.n] := seq; c.lens[c.n] := len; c.first[c.n] := b[0] MOD 256 END;
		INC(c.n);
		RETURN TRUE
	END Batch;

	(* --- стенд ------------------------------------------------------------------ *)

	PROCEDURE Adr (i: INTEGER; OUT s: ARRAY OF CHAR);
		VAR n: ARRAY 16 OF CHAR; x, k: INTEGER;
	BEGIN
		x := port + i; k := 0;
		REPEAT n[k] := CHR(ORD("0") + x MOD 10); x := x DIV 10; INC(k) UNTIL x = 0;
		s := "127.0.0.1:"; x := LEN(s$);
		WHILE k > 0 DO DEC(k); s[x] := n[k]; INC(x) END; s[x] := 0X
	END Adr;

	PROCEDURE Pump;
		VAR i, n: INTEGER;
	BEGIN
		FOR i := 0 TO maxN - 1 DO IF (cfg[i] # NIL) & cfg[i].running THEN VN.Tick(cfg[i]) END END;
		n := ActorV.Run(-1);
		FOR i := 0 TO maxN - 1 DO IF wire[i] # NIL THEN n := T.Poll(wire[i], 0) END END;
		IF cw # NIL THEN n := T.Poll(cw, 0) END;
		n := ActorV.Run(-1)
	END Pump;

	PROCEDURE Steps (k: INTEGER);
	BEGIN WHILE k > 0 DO Pump; DEC(k) END END Steps;

	PROCEDURE Leader (): INTEGER;
		VAR i, role, term, leader, commit, applied, best, bt: INTEGER;
	BEGIN
		best := -1; bt := -1;
		FOR i := 0 TO maxN - 1 DO
			IF cfg[i] # NIL THEN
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
		WHILE (l < 0) & (k < 2000) DO Steps(1); l := Leader(); INC(k) END;
		RETURN l
	END WaitLeader;

	PROCEDURE Listen (i: INTEGER): BOOLEAN;
		VAR a: ARRAY 32 OF CHAR; res: INTEGER;
	BEGIN
		Adr(i, a); T.New(a, wire[i], res); RETURN res = 0
	END Listen;

	PROCEDURE Name (i: INTEGER; OUT n: ARRAY OF CHAR);
	BEGIN
		n := "a"; n[0] := CHR(ORD("a") + i)
	END Name;

	PROCEDURE Sec (i: INTEGER): ActorVTls.Config;
	(* канал узла i (a, b, c) в режиме tls *)
		VAR c: ActorVTls.Config; res: INTEGER;
	BEGIN
		IF tls = 2 THEN
			CASE i OF
			| 0: ActorVTls.LoadPem(D.Root384, D.ACert384, D.AKey384, TRUE, c, res)
			| 1: ActorVTls.LoadPem(D.Root384, D.BCert384, D.BKey384, TRUE, c, res)
			| 2: ActorVTls.LoadPem(D.Root384, D.CCert384, D.CKey384, TRUE, c, res)
			END
		ELSE
			CASE i OF
			| 0: ActorVTls.LoadPem(D.Root, D.ACert, D.AKey, FALSE, c, res)
			| 1: ActorVTls.LoadPem(D.Root, D.BCert, D.BKey, FALSE, c, res)
			| 2: ActorVTls.LoadPem(D.Root, D.CCert, D.CKey, FALSE, c, res)
			END
		END;
		IF (badHow = 3) & (badNode = i) & (tls = 1) THEN ActorVTls.LoadPem(D.Root, D.BExpiredCert, D.BExpiredKey, FALSE, c, res) END;
		ASSERT(res = ActorVTls.ok, 104);
		RETURN c
	END Sec;

	PROCEDURE Distrust (c: ActorVTls.Config; i: INTEGER);
	(* c (канал узла или клиента) не принимает отозванный узел badNode: по номеру или по CRL корня *)
		VAR hex: ARRAY 64 OF CHAR; res: INTEGER;
	BEGIN
		IF (badNode < 0) OR (i = badNode) THEN RETURN END;
		IF badHow = 1 THEN
			CASE badNode OF
			| 0: ASSERT(ActorVTls.SerialOfPem(D.ACert, hex), 105)
			| 1: ASSERT(ActorVTls.SerialOfPem(D.BCert, hex), 105)
			| 2: ASSERT(ActorVTls.SerialOfPem(D.CCert, hex), 105)
			END;
			ASSERT(ActorVTls.Revoke(c, hex), 106)
		ELSIF badHow = 2 THEN
			CASE badNode OF
			| 0: ActorVTls.RevokeCrl(c, D.CrlA, res)
			| 1: ActorVTls.RevokeCrl(c, D.CrlB, res)
			| 2: ActorVTls.RevokeCrl(c, D.CrlC, res)
			END;
			ASSERT(res = ActorVTls.ok, 107)
		END
	END Distrust;

	PROCEDURE StartNode (i: INTEGER);
		VAR res: INTEGER; a: ARRAY 32 OF CHAR; n: ARRAY 4 OF CHAR; j: INTEGER; ok: BOOLEAN; none: ActorV.Ref;
	BEGIN
		IF wire[i] = NIL THEN Adr(i, a); T.New(a, wire[i], res); ASSERT(res = 0, 100) END;
		IF tls > 0 THEN sec[i] := Sec(i); Distrust(sec[i], i); T.Secure(wire[i], sec[i]) END;
		FOR j := 0 TO maxN - 1 DO IF j # i THEN Adr(j, a); Name(j, n); T.PeerAs(wire[i], j, a, n) END END;
		cfg[i] := VN.NewConfig(i, maxN, wire[i], store[i], newSm);
		cfg[i].seed := 31 + i; T.AddNode(wire[i], cfg[i]);
		ActorV.Clear(none); ok := VN.Start(cfg[i], none); ASSERT(ok, 101)
	END StartNode;

	PROCEDURE Kill (i: INTEGER);
	(* как kill -9 процесса узла i: актор, сокеты; хранилище остаётся *)
	BEGIN
		VN.Stop(cfg[i]); T.Shutdown(wire[i]); wire[i] := NIL;
		Steps(1)
	END Kill;

	PROCEDURE Setup (sm: PROCEDURE (): RaftSm.StateMachine);
		VAR i, res, k: INTEGER; a: ARRAY 32 OF CHAR;
	BEGIN
		FOR i := 0 TO maxN - 1 DO
			IF (cfg[i] # NIL) & cfg[i].running THEN VN.Stop(cfg[i]) END;
			IF wire[i] # NIL THEN T.Shutdown(wire[i]) END;
			cfg[i] := NIL; wire[i] := NIL
		END;
		IF cw # NIL THEN T.Shutdown(cw); cw := NIL END;
		i := ActorV.Run(-1);
		VN.mutations := {}; T.mutations := {}; RL.mutations := {}; VM.mutations := {};
		IF port = 0 THEN port := 10000 + SHORT(Os.hook.NowMs() MOD 20000) ELSE INC(port, 10) END;
		newSm := sm;
		(* порт может быть занят (чужой процесс, исходящее соединение): сдвиг и заново *)
		k := 0; i := -1;
		WHILE i < 0 DO
			i := 0;
			WHILE (i < maxN) & Listen(i) DO INC(i) END;
			IF i < maxN THEN
				WHILE i > 0 DO DEC(i); T.Shutdown(wire[i]); wire[i] := NIL END;
				i := -1; INC(port, 7); INC(k); ASSERT(k < 50, 103)
			END
		END;
		FOR i := 0 TO maxN - 1 DO store[i] := RaftStorage.NewMem(); StartNode(i) END;
		T.New("", cw, res); ASSERT(res = 0, 102);
		IF tls > 0 THEN
			IF csec = NIL THEN csec := Sec(0); Distrust(csec, 0) END;
			T.Secure(cw, csec)
		END;
		FOR i := 0 TO maxN - 1 DO
			Adr(i, a);
			IF cname[i] = "" THEN Name(i, cname[i]) END;
			T.PeerAs(cw, i, a, cname[i])
		END;
		cw.pump := Pump; cw.giveUpMs := 20000
	END Setup;

	PROCEDURE Call (write: BOOLEAN; client, seq, x: INTEGER; OUT val: INTEGER): BOOLEAN;
		VAR b: ARRAY 4 OF BYTE; r: VN.Reply; ok: BOOLEAN;
	BEGIN
		PutInt(b, x);
		IF write THEN ok := T.Call(cw, TRUE, client, seq, b, 4, r) ELSE ok := T.Call(cw, FALSE, 0, seq, b, 0, r) END;
		val := -1; IF ok & (r.len >= 4) THEN val := Int(r.data, 0) END;
		RETURN ok
	END Call;

	PROCEDURE Traps (): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO maxN - 1 DO IF (cfg[i] # NIL) & cfg[i].running THEN INC(n, ActorV.Failures(cfg[i].ref)) END END;
		RETURN n
	END Traps;

	(* --- провод и клиент ---------------------------------------------------------- *)

	PROCEDURE TestElectProposeReadOverTcp*;
		VAR v, i: INTEGER;
	BEGIN
		Setup(NewCounter);
		UnitAssert.True(WaitLeader() >= 0, "лидер выбран по TCP");
		FOR i := 1 TO 10 DO UnitAssert.True(Call(TRUE, 7, i, i, v), "команда принята") END;
		UnitAssert.EqualInt(55, v, "сумма у лидера");
		UnitAssert.True(Call(FALSE, 0, 100, 0, v), "чтение");
		UnitAssert.EqualInt(55, v, "чтение ReadIndex видит все команды");
		Steps(20);
		FOR i := 0 TO maxN - 1 DO UnitAssert.EqualInt(55, cfg[i].sm.sm(Counter).sum, "копия узла") END;
		UnitAssert.True(wire[0].received > 0, "кадры шли через сокеты");
		UnitAssert.EqualInt(0, Traps(), "без трапов")
	END TestElectProposeReadOverTcp;

	PROCEDURE TestRetrySameSeqAppliedOnce*;
		VAR v: INTEGER;
	BEGIN
		Setup(NewCounter);
		UnitAssert.True(Call(TRUE, 9, 1, 5, v), "первая");
		UnitAssert.True(Call(TRUE, 9, 1, 5, v), "повтор тем же номером");
		UnitAssert.EqualInt(5, v, "повтор не применён второй раз")
	END TestRetrySameSeqAppliedOnce;

	PROCEDURE TestLeaderKilledClientFollows*;
		VAR v, l, i: INTEGER;
	BEGIN
		Setup(NewCounter);
		UnitAssert.True(Call(TRUE, 3, 1, 1, v), "до падения");
		l := Leader(); UnitAssert.True(l >= 0, "лидер");
		Kill(l);
		FOR i := 2 TO 6 DO UnitAssert.True(Call(TRUE, 3, i, 1, v), "после падения лидера") END;
		UnitAssert.EqualInt(6, v, "все команды по разу");
		UnitAssert.True(Leader() # l, "новый лидер");
		StartNode(l);
		UnitAssert.True(Call(TRUE, 3, 7, 1, v), "после возвращения");
		Steps(60);
		UnitAssert.EqualInt(7, cfg[l].sm.sm(Counter).sum, "вернувшийся догнал по TCP")
	END TestLeaderKilledClientFollows;

	PROCEDURE SendRaw (i: INTEGER; len, type: INTEGER): INTEGER;
	(* сырое соединение к проводу i: одна запись длиной len вида type; итог — bad провода после *)
		VAR fd, ip, pt, k, b0: INTEGER; a: ARRAY 32 OF CHAR; b: ARRAY 28 OF BYTE;
	BEGIN
		b0 := SHORT(wire[i].bad);
		Adr(i, a); IF ~T.ParseAdr(a, ip, pt) THEN RETURN -1 END;
		fd := Os.hook.NetConnect(ip, pt); IF fd < 0 THEN RETURN -1 END;
		PutInt(b, len); b[4] := Byte(type); b[5] := 0; b[6] := 0; b[7] := 0;
		FOR k := 8 TO 27 DO b[k] := 0 END;
		k := Os.hook.NetSend(fd, SYSTEM.ADR(b[0]), 28);
		Steps(5);
		Os.hook.NetClose(fd); Steps(2);
		RETURN SHORT(wire[i].bad) - b0
	END SendRaw;

	PROCEDURE TestBadRecordsCloseConnection*;
		VAR v: INTEGER;
	BEGIN
		Setup(NewCounter);
		UnitAssert.EqualInt(1, SendRaw(0, 4, 1), "длина меньше заголовка — плохая");
		UnitAssert.EqualInt(1, SendRaw(0, 28, 99), "вид неизвестен — плохая");
		UnitAssert.EqualInt(0, Traps(), "без трапов");
		UnitAssert.True(Call(TRUE, 1, 1, 1, v), "провод работает")
	END TestBadRecordsCloseConnection;

	PROCEDURE TestMutNoRecCheck*;
	BEGIN
		Setup(NewCounter);
		T.mutations := {T.mutNoRecCheck};
		UnitAssert.EqualInt(0, SendRaw(0, 28, 99), "порча: чужая запись принята");
		T.mutations := {}
	END TestMutNoRecCheck;

	(* --- состав из другого процесса ---------------------------------------------- *)

	PROCEDURE TestParticipantViaStubs*;
	(* участники RaftVMembers в «другом процессе»: служба — за заглушками провода клиента; мёртвая запись убирается
		Purge живого участника с наименьшим именем *)
		VAR a, b: VM.Participant; i, t: INTEGER; r: ActorV.Ref; none: ActorV.Ref; ok: BOOLEAN;
	BEGIN
		Setup(VM.NewMachine);
		UnitAssert.True(WaitLeader() >= 0, "лидер");
		a := VM.NewParticipant("na", 11); b := VM.NewParticipant("nb", 12);
		a.lease := 10; a.purgeAfter := 5; b.lease := 10; b.purgeAfter := 5;
		FOR i := 0 TO maxN - 1 DO
			T.StubRef(cw, i, r); VM.SetService(a, i, r); VM.SetService(b, i, r)
		END;
		ActorV.Clear(none); ok := VM.Start(a, none); ok := VM.Start(b, none);
		t := 0;
		WHILE (t < 400) & ((a.list.n < 2) OR (b.list.n < 2)) DO INC(t); VM.Tick(a, t); VM.Tick(b, t); Steps(3) END;
		UnitAssert.EqualInt(2, a.list.n, "a видит двоих");
		UnitAssert.EqualInt(2, b.list.n, "b видит двоих");
		(* b умолкает: его аренда кончается, a убирает запись *)
		WHILE (t < 1200) & (a.list.n # 1) DO INC(t); VM.Tick(a, t); Steps(3) END;
		UnitAssert.EqualInt(1, a.list.n, "запись умолкнувшего убрана");
		UnitAssert.True(a.purges > 0, "Purge послал живой участник");
		UnitAssert.EqualInt(0, Traps(), "без трапов")
	END TestParticipantViaStubs;

	PROCEDURE TestMutNoPurge*;
		VAR a, b: VM.Participant; i, t: INTEGER; r, none: ActorV.Ref; ok: BOOLEAN;
	BEGIN
		Setup(VM.NewMachine);
		UnitAssert.True(WaitLeader() >= 0, "лидер");
		VM.mutations := {VM.mutNoPurge};
		a := VM.NewParticipant("na", 21); b := VM.NewParticipant("nb", 22);
		a.lease := 10; a.purgeAfter := 5; b.lease := 10;
		FOR i := 0 TO maxN - 1 DO T.StubRef(cw, i, r); VM.SetService(a, i, r); VM.SetService(b, i, r) END;
		ActorV.Clear(none); ok := VM.Start(a, none); ok := VM.Start(b, none);
		t := 0;
		WHILE (t < 400) & (a.list.n < 2) DO INC(t); VM.Tick(a, t); VM.Tick(b, t); Steps(3) END;
		WHILE t < 300 DO INC(t); VM.Tick(a, t); Steps(3) END;
		UnitAssert.EqualInt(2, a.list.n, "порча: мёртвая запись осталась");
		VM.mutations := {}
	END TestMutNoPurge;

	(* --- журнал пачек ------------------------------------------------------------ *)

	PROCEDURE Batch (VAR b: ARRAY OF BYTE; len, tag: INTEGER);
		VAR k: INTEGER;
	BEGIN
		b[0] := Byte(tag); FOR k := 1 TO len - 1 DO b[k] := Byte(k * 7 + tag) END
	END Batch;

	PROCEDURE TestLogAppendReadTrim*;
		VAR l: RL.Log; b: POINTER TO ARRAY OF BYTE; seq: LONGINT; c: Collect; k: INTEGER;
	BEGIN
		Setup(RL.NewMachine);
		l := RL.New(cw, 501); NEW(b, 10000);
		Batch(b, 100, 1); UnitAssert.True(l.Append(b, 100, seq), "малая пачка"); UnitAssert.True(seq = 1, "номер 1");
		Batch(b, 10000, 2); UnitAssert.True(l.Append(b, 10000, seq), "большая пачка кусками"); UnitAssert.True(seq = 2, "номер 2");
		Batch(b, 3, 3); UnitAssert.True(l.Append(b, 3, seq), "третья"); UnitAssert.True(seq = 3, "номер 3");
		NEW(c); UnitAssert.True(l.Read(c), "чтение");
		UnitAssert.EqualInt(3, c.n, "три записи");
		UnitAssert.EqualInt(10000, c.lens[1], "большая целиком");
		UnitAssert.EqualInt(2, c.first[1], "её байты");
		UnitAssert.True(l.Trim(2), "срез");
		NEW(c); UnitAssert.True(l.Read(c), "чтение после среза");
		UnitAssert.EqualInt(1, c.n, "после среза — одна");
		UnitAssert.True(c.seqs[0] = 3, "это запись 3");
		Steps(30);
		FOR k := 0 TO maxN - 1 DO UnitAssert.True(cfg[k].sm.sm(RL.Machine).last = 3, "копия узла") END
	END TestLogAppendReadTrim;

	PROCEDURE TestLogSurvivesLeaderKill*;
		VAR l: RL.Log; b: ARRAY 5000 OF BYTE; seq: LONGINT; c: Collect; i, ld: INTEGER;
	BEGIN
		Setup(RL.NewMachine);
		l := RL.New(cw, 601);
		FOR i := 1 TO 5 DO Batch(b, 5000, i); UnitAssert.True(l.Append(b, 5000, seq), "до падения") END;
		ld := Leader(); Kill(ld);
		FOR i := 6 TO 10 DO Batch(b, 5000, i); UnitAssert.True(l.Append(b, 5000, seq), "после падения лидера") END;
		UnitAssert.True(seq = 10, "номера без пропусков");
		l := RL.New(cw, 602);	(* новое воплощение клиента *)
		NEW(c); UnitAssert.True(l.Read(c), "чтение");
		UnitAssert.EqualInt(10, c.n, "все десять");
		FOR i := 0 TO 9 DO UnitAssert.EqualInt(i + 1, c.first[i], "по порядку") END
	END TestLogSurvivesLeaderKill;

	PROCEDURE Frag (m: RL.Machine; index, off: INTEGER): INTEGER;
	(* кусок из 10 байт пятёрок со смещением off у сеанса 77 *)
		VAR b: ARRAY 32 OF BYTE; q: ARRAY 4 OF BYTE; r: RaftSm.Bytes; k: INTEGER;
	BEGIN
		PutInt(q, 1); FOR k := 0 TO 3 DO b[k] := q[k] END;
		PutInt(q, 77); FOR k := 0 TO 3 DO b[4 + k] := q[k] END;
		PutInt(q, off); FOR k := 0 TO 3 DO b[8 + k] := q[k] END;
		FOR k := 12 TO 21 DO b[k] := 5 END;
		r := m.Apply(index, b, 0, 22);
		RETURN LEN(r^)
	END Frag;

	PROCEDURE MachineDup (): INTEGER;
	(* автомат напрямую: второй кусок дважды (повтор без сеанса), Commit на 20 байт; итог — номер записи или -1 *)
		VAR m: RL.Machine; b: ARRAY 16 OF BYTE; q: ARRAY 4 OF BYTE; r: RaftSm.Bytes; k: INTEGER;
	BEGIN
		m := RL.NewMachine()(RL.Machine);
		k := Frag(m, 1, 0); k := Frag(m, 2, 10); k := Frag(m, 3, 10);
		PutInt(q, 2); FOR k := 0 TO 3 DO b[k] := q[k] END;
		PutInt(q, 77); FOR k := 0 TO 3 DO b[4 + k] := q[k] END;
		PutInt(q, 20); FOR k := 0 TO 3 DO b[8 + k] := q[k] END;
		r := m.Apply(4, b, 0, 12);
		IF m.last = 0 THEN RETURN -1 END;
		RETURN SHORT(m.last)
	END MachineDup;

	PROCEDURE TestMutNoOffCheck*;
	BEGIN
		UnitAssert.EqualInt(1, MachineDup(), "повтор куска не дописан");
		RL.mutations := {RL.mutNoOffCheck};
		UnitAssert.EqualInt(-1, MachineDup(), "порча: кусок дописан дважды, длина не сошлась");
		RL.mutations := {}
	END TestMutNoOffCheck;

	PROCEDURE TestMutTrimKeep*;
		VAR l: RL.Log; b: ARRAY 8 OF BYTE; seq: LONGINT; c: Collect;
	BEGIN
		Setup(RL.NewMachine);
		RL.mutations := {RL.mutTrimKeep};
		l := RL.New(cw, 701);
		Batch(b, 8, 1); UnitAssert.True(l.Append(b, 8, seq), "1");
		Batch(b, 8, 2); UnitAssert.True(l.Append(b, 8, seq), "2");
		UnitAssert.True(l.Trim(1), "срез");
		NEW(c); UnitAssert.True(l.Read(c), "чтение");
		UnitAssert.EqualInt(2, c.n, "порча: срезанная запись читается");
		RL.mutations := {}
	END TestMutTrimKeep;

	(* --- журнальный вид ActorVGrain на Raft ---------------------------------------- *)

	PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Add DO INC(s.sum, m.x) ELSE END
	END Handle;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN v.a := s(Acc) END Do;

	PROCEDURE TestGrainJournalOnRaft*;
	(* журнальный вид пишет пачки в RaftVLog; «падение» узла акторов (Abandon) и Recover — состояние из журнала
		Raft; лидер службы убит между пачками *)
		VAR l: RL.Log; id: VG.Id; m: Add; g: Get; i, res, n: INTEGER; sample: Acc; tmp: Tmp;
	BEGIN
		Setup(RL.NewMachine);
		IF jk = NIL THEN
			mem := VG.NewMemStore();
			VG.RegisterKind("rj", sample, tmp, mem, jk, res); ASSERT(res = VG.ok, 100)
		END;
		l := RL.New(cw, 801); VG.SetLog(l);
		VG.IdOf(jk, 4242, id);
		FOR i := 1 TO 10 DO m.x := i; UnitAssert.True(VG.Tell(id, m), "письмо"); n := ActorV.Run(-1) END;
		UnitAssert.True(VG.Flush(), "пачка в Raft");
		Kill(Leader());
		FOR i := 11 TO 20 DO m.x := i; UnitAssert.True(VG.Tell(id, m), "письмо"); n := ActorV.Run(-1) END;
		UnitAssert.True(VG.Flush(), "пачка после падения лидера");
		VG.Abandon; l := RL.New(cw, 802); VG.SetLog(l); VG.Recover(res);
		UnitAssert.EqualInt(VG.ok, res, "Recover из Raft");
		IF ~VG.With(id, g) THEN m.x := 0; UnitAssert.True(VG.Tell(id, m), "подъём"); n := ActorV.Run(-1);
			UnitAssert.True(VG.With(id, g), "поднят")
		END;
		UnitAssert.EqualInt(210, g.a.sum, "состояние из журнала Raft");
		VG.SetLog(NIL)
	END TestGrainJournalOnRaft;

	PROCEDURE TestLogNoMajorityNoConfirm*;
	(* без большинства запись не подтверждается (FALSE за giveUp),
		после подъёма узлов журнал дописывается дальше без дыр *)
		VAR l: RL.Log; b: ARRAY 64 OF BYTE; seq: LONGINT; c: Collect; i, ld: INTEGER;
	BEGIN
		Setup(RL.NewMachine);
		l := RL.New(cw, 901); cw.giveUpMs := 1500;
		Batch(b, 64, 1); UnitAssert.True(l.Append(b, 64, seq), "до разрыва");
		ld := Leader(); Kill((ld + 1) MOD maxN); Kill((ld + 2) MOD maxN);
		Batch(b, 64, 2); UnitAssert.True(~l.Append(b, 64, seq), "без большинства — не подтверждено");
		StartNode((ld + 1) MOD maxN); StartNode((ld + 2) MOD maxN); cw.giveUpMs := 20000;
		l := RL.New(cw, 902);
		Batch(b, 64, 3); UnitAssert.True(l.Append(b, 64, seq), "после подъёма");
		NEW(c); UnitAssert.True(l.Read(c), "чтение");
		UnitAssert.EqualInt(1, c.first[0], "первая на месте");
		UnitAssert.True(c.seqs[c.n - 1] = c.n, "номера подряд без дыр");
		UnitAssert.EqualInt(3, c.first[c.n - 1], "последняя — после подъёма")
	END TestLogNoMajorityNoConfirm;

	PROCEDURE TestGrainJournalSeeds*;
	(* раунды «письма -> Flush -> падение случайного узла службы и подъём из его
		хранилища -> падение узла акторов (Abandon, Recover)»; состояние = сумме сброшенного *)
		VAR l: RL.Log; id: VG.Id; m: Add; g: Get; r, i, res, n, k, want: INTEGER; sample: Acc; tmp: Tmp;
	BEGIN
		Setup(RL.NewMachine);
		IF jk = NIL THEN mem := VG.NewMemStore(); VG.RegisterKind("rj", sample, tmp, mem, jk, res); ASSERT(res = VG.ok, 100) END;
		l := RL.New(cw, 1001); VG.SetLog(l);
		VG.IdOf(jk, 777, id); want := 0;
		FOR r := 1 TO 6 DO
			FOR i := 1 TO 5 DO m.x := r * 10 + i; INC(want, m.x); UnitAssert.True(VG.Tell(id, m), "письмо"); n := ActorV.Run(-1) END;
			UnitAssert.True(VG.Flush(), "пачка в Raft");
			k := (r * 7) MOD maxN; Kill(k); StartNode(k);
			VG.Abandon; l := RL.New(cw, 1001 + r); VG.SetLog(l); VG.Recover(res);
			UnitAssert.EqualInt(VG.ok, res, "Recover")
		END;
		IF ~VG.With(id, g) THEN m.x := 0; UnitAssert.True(VG.Tell(id, m), "подъём"); n := ActorV.Run(-1);
			UnitAssert.True(VG.With(id, g), "поднят")
		END;
		UnitAssert.EqualInt(want, g.a.sum, "каждое письмо применено один раз");
		VG.SetLog(NIL)
	END TestGrainJournalSeeds;

	PROCEDURE Teardown*;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxN - 1 DO
			IF (cfg[i] # NIL) & cfg[i].running THEN VN.Stop(cfg[i]) END;
			IF wire[i] # NIL THEN T.Shutdown(wire[i]); wire[i] := NIL END
		END;
		IF cw # NIL THEN T.Shutdown(cw); cw := NIL END;
		i := ActorV.Run(-1);
		VN.mutations := {}; T.mutations := {}; RL.mutations := {}; VM.mutations := {};
		tls := 0; badNode := -1; badHow := 0; csec := NIL; FOR i := 0 TO maxN - 1 DO cname[i] := ""; sec[i] := NIL END
	END Teardown;

	(* --- TLS ------------------------------------------------------------------------- *)

	PROCEDURE Secured (mode: INTEGER; IN what: ARRAY OF CHAR);
		VAR v, i: INTEGER; ready: LONGINT;
	BEGIN
		tls := mode;
		Setup(NewCounter);
		UnitAssert.True(WaitLeader() >= 0, what + ": лидер выбран по TLS");
		FOR i := 1 TO 10 DO UnitAssert.True(Call(TRUE, 7, i, i, v), what + ": команда принята") END;
		UnitAssert.EqualInt(55, v, what + ": сумма у лидера");
		UnitAssert.True(Call(FALSE, 0, 100, 0, v), what + ": чтение");
		UnitAssert.EqualInt(55, v, what + ": чтение видит все команды");
		Steps(20);
		ready := 0;
		FOR i := 0 TO maxN - 1 DO
			UnitAssert.EqualInt(55, cfg[i].sm.sm(Counter).sum, what + ": копия узла");
			INC(ready, sec[i].ready); UnitAssert.EqualInt(0, SHORT(sec[i].failed), what + ": каналы узла не отвергнуты")
		END;
		UnitAssert.True(ready >= 2 * (maxN - 1), what + ": соединения узлов — по TLS");
		UnitAssert.True(csec.ready > 0, what + ": клиент — по TLS");
		UnitAssert.EqualInt(0, Traps(), what + ": без трапов")
	END Secured;

	PROCEDURE TestTlsHybrid*;
	BEGIN
		Secured(1, "гибрид")
	END TestTlsHybrid;

	PROCEDURE TestTlsCnsa*;
	BEGIN
		Secured(2, "CNSA")
	END TestTlsCnsa;

	PROCEDURE ClientRefused (IN what: ARRAY OF CHAR);
		VAR v: INTEGER; b: ARRAY 4 OF BYTE; r: VN.Reply;
	BEGIN
		tls := 1;
		Setup(NewCounter);
		UnitAssert.True(WaitLeader() >= 0, what + ": лидер выбран");
		cw.giveUpMs := 1500; PutInt(b, 5);
		UnitAssert.True(~T.Call(cw, TRUE, 7, 1, b, 4, r), what + ": команда не прошла");
		UnitAssert.True(csec.failed + sec[0].failed + sec[1].failed + sec[2].failed > 0, what + ": канал отвергнут");
		Steps(20);
		v := cfg[0].sm.sm(Counter).sum;
		UnitAssert.EqualInt(0, v, what + ": автомат не тронут")
	END ClientRefused;

	PROCEDURE TestTlsForeignClient*;
	(* клиент с сертификатом чужого корня *)
		VAR res: INTEGER;
	BEGIN
		ActorVTls.LoadPem(D.Root, D.ForeignACert, D.ForeignAKey, FALSE, csec, res);
		ClientRefused("чужой корень")
	END TestTlsForeignClient;

	PROCEDURE TestTlsStolenKey*;
	(* сертификат a с чужим ключом *)
		VAR res: INTEGER;
	BEGIN
		ActorVTls.LoadPem(D.Root, D.ACert, D.StolenAKey, FALSE, csec, res);
		ClientRefused("чужой ключ")
	END TestTlsStolenKey;

	PROCEDURE TestTlsWrongServerName*;
	(* клиент ждёт от узлов чужих имён: по адресу a — c и т. д. *)
	BEGIN
		cname[0] := "c"; cname[1] := "a"; cname[2] := "b";
		ClientRefused("подмена сервера")
	END TestTlsWrongServerName;

	(* --- узел с плохим сертификатом не входит (ADR 0103, 0104) -------------------------------- *)

	PROCEDURE Excluded (node, how: INTEGER; IN what: ARRAY OF CHAR);
	(* узел node предъявляет сертификат, который остальные отвергают (how): кластер из двух остальных избирает
		лидера и принимает команды, узел не получает ни одной записи и не становится лидером *)
		VAR v, i, revoked, rejected: INTEGER;
	BEGIN
		tls := 1; badNode := node; badHow := how;
		Setup(NewCounter);
		UnitAssert.True(WaitLeader() >= 0, what + ": лидер выбран");
		UnitAssert.True(Leader() # node, what + ": лидер не из исключённого узла");
		FOR i := 1 TO 10 DO UnitAssert.True(Call(TRUE, 7, i, i, v), what + ": команда принята большинством") END;
		UnitAssert.EqualInt(55, v, what + ": сумма у лидера");
		Steps(40);
		rejected := 0;
		FOR i := 0 TO maxN - 1 DO
			IF i = node THEN
				UnitAssert.EqualInt(0, cfg[i].sm.sm(Counter).sum, what + ": узел с плохим сертификатом не получил ни одной записи")
			ELSE
				UnitAssert.EqualInt(55, cfg[i].sm.sm(Counter).sum, what + ": узел в кластере применил все команды");
				INC(rejected, SHORT(sec[i].failed))
			END
		END;
		UnitAssert.True(rejected > 0, what + ": остальные отвергли каналы узла");
		IF how # 3 THEN
			revoked := 0; FOR i := 0 TO maxN - 1 DO INC(revoked, SHORT(sec[i].revoked)) END;
			UnitAssert.True(revoked > 0, what + ": отказы учтены как отзыв")
		END;
		UnitAssert.EqualInt(0, Traps(), what + ": без трапов")
	END Excluded;

	PROCEDURE TestTlsRevokedNodeExcluded*;
	(* номер сертификата узла c — в списке отозванных у a, b и клиента *)
	BEGIN
		Excluded(2, 1, "отозван по номеру")
	END TestTlsRevokedNodeExcluded;

	PROCEDURE TestTlsCrlNodeExcluded*;
	(* сертификат узла c отозван CRL корня, который приняли a, b и клиент *)
	BEGIN
		Excluded(2, 2, "отозван по CRL")
	END TestTlsCrlNodeExcluded;

	PROCEDURE TestTlsExpiredNodeExcluded*;
	(* узел b с истёкшим сертификатом: рукопожатие обрывается, большинство — a и c *)
	BEGIN
		Excluded(1, 3, "срок истёк")
	END TestTlsExpiredNodeExcluded;

	PROCEDURE TestTlsRevokedLive*;
	(* узел c в кластере, затем отозван у a и b: открытые соединения рвутся, команды идут большинством, c застывает *)
		VAR v, i, frozen: INTEGER; hex: ARRAY 64 OF CHAR;
	BEGIN
		tls := 1;
		Setup(NewCounter);
		UnitAssert.True(WaitLeader() >= 0, "отзыв на ходу: лидер выбран");
		FOR i := 1 TO 5 DO UnitAssert.True(Call(TRUE, 7, i, i, v), "отзыв на ходу: команда принята") END;
		Steps(40);
		frozen := cfg[2].sm.sm(Counter).sum;
		UnitAssert.EqualInt(15, frozen, "отзыв на ходу: узел c применил первые команды");
		UnitAssert.True(ActorVTls.SerialOfPem(D.CCert, hex), "отзыв на ходу: номер сертификата c");
		UnitAssert.True(ActorVTls.Revoke(sec[0], hex), "отзыв на ходу: отозван у a");
		UnitAssert.True(ActorVTls.Revoke(sec[1], hex), "отзыв на ходу: отозван у b");
		UnitAssert.True(ActorVTls.Revoke(csec, hex), "отзыв на ходу: отозван у клиента");
		Steps(60);
		FOR i := 6 TO 10 DO UnitAssert.True(Call(TRUE, 7, i, i, v), "отзыв на ходу: большинство принимает команды") END;
		UnitAssert.EqualInt(55, v, "отзыв на ходу: сумма у лидера");
		Steps(60);
		UnitAssert.EqualInt(55, cfg[0].sm.sm(Counter).sum, "отзыв на ходу: узел a применил все команды");
		UnitAssert.EqualInt(55, cfg[1].sm.sm(Counter).sum, "отзыв на ходу: узел b применил все команды");
		UnitAssert.EqualInt(frozen, cfg[2].sm.sm(Counter).sum, "отзыв на ходу: узел c застыл на том, что успел применить");
		UnitAssert.True(sec[0].revoked + sec[1].revoked > 0, "отзыв на ходу: отказы учтены")
	END TestTlsRevokedLive;

	PROCEDURE Init;
		VAR res: INTEGER; a: Add;
	BEGIN
		badNode := -1;
		ActorV.RegisterMsg(a, res)
	END Init;

BEGIN
	Init
END Raft_devVNodeTcp.

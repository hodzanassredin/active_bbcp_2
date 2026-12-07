MODULE Raft_devVSim;
(** Raft на модельной сети (ADR 0141): пять узлов RaftVNode, кадры — через ActorVSim.SendFrame (задержка, потеря, дубль,
	перестановка, разделение), часы узлов — модельные (ActorV.After под ActorVSim.Begin), стойкое состояние — поток журнала
	событиями ActorVPersist (RaftVStore), падение узла — Stop, подъём — Start из того же потока. Клиент пишет команды через
	лидера. Свойства проверяются по ходу прогона и в конце, на многих зёрнах:
	- один лидер на срок (после каждого шага исполнителя);
	- совпадение журналов: у двух узлов запись с одним индексом и сроком — и все записи до неё одинаковы;
	- безопасность автомата: под одним индексом все узлы применяют одну и ту же запись, в том числе после подъёма;
	- коммит не теряется: команда, на которую клиент получил ok, стоит под своим индексом у всех узлов в конце;
	- живость после лечения: все узлы применили одно и то же, не меньше подтверждённого.
	Прогон с тем же зерном повторяется шаг в шаг (ActorVSim.Fingerprint). Порчи RaftCore, RaftVNode и RaftVStore обязаны
	находиться перебором зёрен (ActorVSim.Hunt). *)

	IMPORT Console, Strings, ActorV, ActorJournal, Sim := ActorVSim, Core := RaftCore, RaftSm, VN := RaftVNode,
		Store := RaftVStore, UnitAssert;

	CONST
		n = 5;
		maxIdx = 8192; maxTerm = 8192; maxAck = 4096;
		chaosMs = 4000; healMs = 4000; quietMs = 2000;	(* хаос; после лечения; без новых команд в конце *)

	TYPE
		SimWire = POINTER TO RECORD (VN.Wire) END;
		Trace = POINTER TO RECORD (VN.Tracer) END;
		Counter = POINTER TO RECORD (RaftSm.StateMachine) sum: INTEGER END;

		DoPropose = RECORD (ActorV.Msg) to: ActorV.Ref; seq, pad: INTEGER END;
		Client = RECORD (ActorV.State) END;

	VAR
		cfg: ARRAY n OF VN.Config;
		up: ARRAY n OF BOOLEAN;	(* узел поднят сценарием (cfg.running — только после Started) *)
		journal: ActorJournal.Journal;
		wire: SimWire; trace: Trace;
		clients: ActorV.Kind; cl, none: ActorV.Ref;
		(* таблицы свойств одного прогона *)
		apSet: ARRAY maxIdx OF BOOLEAN; apTerm, apSeq: ARRAY maxIdx OF INTEGER;
		leaderOf: ARRAY maxTerm OF INTEGER;	(* номер лидера + 1; 0 — лидера в сроке не видели *)
		ackIdx, ackSeq: ARRAY maxAck OF INTEGER; nAck: INTEGER;
		bad: INTEGER; why: ARRAY 128 OF CHAR;
		seq, hint: INTEGER;
		burst, compact, lossMax, delayMax, faultEvery: INTEGER;	(* сжатие; наибольшие потери %, задержка мс; сбой раз в faultEvery мс *)
		(* счётчики прогона *)
		terms, crashes, restarts, splits, full: INTEGER;
		(* итог перебора *)
		sumAck, sumTerms, sumCrash, sumRestart, sumSplit, maxCommit: INTEGER;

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
		NEW(b, 4); b[0] := Byte(x); b[1] := Byte(x DIV 256); b[2] := Byte(x DIV 10000H); b[3] := Byte(ASH(x, -24));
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

	(* --- нарушения -------------------------------------------------------------- *)

	PROCEDURE Cat (IN x: ARRAY OF CHAR);
		VAR i, at: INTEGER;
	BEGIN
		at := LEN(why$); i := 0;
		WHILE (x[i] # 0X) & (at < LEN(why) - 1) DO why[at] := x[i]; INC(at); INC(i) END;
		why[at] := 0X
	END Cat;

	PROCEDURE Num (x: INTEGER);
		VAR t: ARRAY 16 OF CHAR;
	BEGIN Strings.IntToString(x, t); Cat(t) END Num;

	PROCEDURE Bad (IN what: ARRAY OF CHAR; a, b: INTEGER);
		VAR s: ARRAY 16 OF CHAR;
	BEGIN
		IF bad = 0 THEN
			why := ""; Cat(what); Strings.IntToString(a, s); Cat(" "); Cat(s); Strings.IntToString(b, s); Cat(" "); Cat(s)
		END;
		INC(bad)
	END Bad;

	(* --- провод, трасса применения, клиент ------------------------------------------ *)

	PROCEDURE (w: SimWire) Send (from, to: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER);
	BEGIN
		IF ~Sim.SendFrame(from, to, b, len) THEN INC(full) END
	END Send;

	PROCEDURE Rx (i: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER);
	BEGIN
		IF (cfg[i] # NIL) & cfg[i].running THEN VN.Deliver(cfg[i], b, len) END
	END Rx;

	PROCEDURE Rx0 (IN b: ARRAY OF BYTE; len: INTEGER); BEGIN Rx(0, b, len) END Rx0;
	PROCEDURE Rx1 (IN b: ARRAY OF BYTE; len: INTEGER); BEGIN Rx(1, b, len) END Rx1;
	PROCEDURE Rx2 (IN b: ARRAY OF BYTE; len: INTEGER); BEGIN Rx(2, b, len) END Rx2;
	PROCEDURE Rx3 (IN b: ARRAY OF BYTE; len: INTEGER); BEGIN Rx(3, b, len) END Rx3;
	PROCEDURE Rx4 (IN b: ARRAY OF BYTE; len: INTEGER); BEGIN Rx(4, b, len) END Rx4;

	PROCEDURE (t: Trace) Applied (id, index: INTEGER; IN e: Core.Entry);
	(* безопасность автомата: под индексом index все применяют одну запись (срок и номер команды) *)
		VAR client, sq: INTEGER;
	BEGIN
		RaftSm.Decode(e.data, client, sq);
		IF (index <= 0) OR (index >= maxIdx) THEN Bad("индекс вне таблицы", id, index)
		ELSIF ~apSet[index] THEN apSet[index] := TRUE; apTerm[index] := e.term; apSeq[index] := sq
		ELSIF (apTerm[index] # e.term) OR (apSeq[index] # sq) THEN Bad("разные записи применены под индексом", index, id)
		END
	END Applied;

	PROCEDURE (VAR c: Client) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR p: VN.Propose; k: INTEGER; b: RaftSm.Bytes;
	BEGIN
		WITH m: DoPropose DO
			p.client := 1; p.seq := m.seq; p.len := 4; b := IntBytes(m.seq);
			FOR k := 0 TO 3 DO p.body[k] := b[k] END;
			IF ActorV.Tell(m.to, p) THEN END
		| m: VN.Reply DO
			IF m.res = VN.ok THEN
				IF nAck < maxAck THEN ackIdx[nAck] := m.index; ackSeq[nAck] := m.tag; INC(nAck) END
			ELSIF m.res = VN.notLeader THEN hint := m.leader
			END
		ELSE
		END
	END Receive;

	(* --- проверки ----------------------------------------------------------------- *)

	PROCEDURE CheckLeaders;
	(* один лидер на срок *)
		VAR i, role, term, leader, commit, applied: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO
			VN.Status(cfg[i], role, term, leader, commit, applied);
			IF (role = Core.leader) & (term > 0) & (term < maxTerm) THEN
				IF leaderOf[term] = 0 THEN leaderOf[term] := i + 1; INC(terms)
				ELSIF leaderOf[term] # i + 1 THEN Bad("два лидера в сроке", term, i)
				END
			END
		END
	END CheckLeaders;

	PROCEDURE SameData (a, b: Core.Bytes): BOOLEAN;
		VAR k: INTEGER;
	BEGIN
		IF (a = NIL) OR (b = NIL) THEN RETURN (a = NIL) & (b = NIL) END;
		IF LEN(a^) # LEN(b^) THEN RETURN FALSE END;
		FOR k := 0 TO LEN(a^) - 1 DO IF a[k] # b[k] THEN RETURN FALSE END END;
		RETURN TRUE
	END SameData;

	PROCEDURE CheckLogs;
	(* совпадение журналов: наибольший общий индекс с одним сроком — и всё до него одинаково *)
		VAR a, b, lo, hi, k, i: INTEGER; x, y: Core.Node; ea, eb: Core.Entry;
	BEGIN
		FOR a := 0 TO n - 2 DO
			FOR b := a + 1 TO n - 1 DO
				IF cfg[a].running & cfg[b].running & (cfg[a].nd # NIL) & (cfg[b].nd # NIL) THEN
					x := cfg[a].nd; y := cfg[b].nd;
					lo := x.snapIndex; IF y.snapIndex > lo THEN lo := y.snapIndex END; INC(lo);
					hi := x.last; IF y.last < hi THEN hi := y.last END;
					k := hi; WHILE (k >= lo) & (Core.TermAt(x, k) # Core.TermAt(y, k)) DO DEC(k) END;
					FOR i := lo TO k DO
						Core.EntryAt(x, i, ea); Core.EntryAt(y, i, eb);
						IF (ea.term # eb.term) OR ~SameData(ea.data, eb.data) THEN Bad("журналы расходятся под индексом", i, a * 10 + b) END
					END
				END
			END
		END
	END CheckLogs;

	(* --- прогон ------------------------------------------------------------------- *)

	PROCEDURE Name (i: INTEGER; OUT s: ARRAY OF CHAR);
	BEGIN s := "raft0"; s[4] := CHR(ORD("0") + i) END Name;

	PROCEDURE Up (i: INTEGER);
		VAR s: ARRAY 8 OF CHAR;
	BEGIN
		Name(i, s); cfg[i].storage := Store.New(journal, s);
		IF VN.Start(cfg[i], none) THEN END;
		up[i] := TRUE
	END Up;

	PROCEDURE Down (i: INTEGER);
	BEGIN
		VN.Stop(cfg[i]); up[i] := FALSE
	END Down;

	PROCEDURE Teardown;
	(* узлы остановлены, письма разобраны, таймеры прошлого прогона отработали: следующий Begin начинает с той же
		кучи таймеров, иначе порядок таймеров с равным сроком зависит от истории и прогон не повторяется *)
		VAR i, k: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO IF cfg[i] # NIL THEN Down(i) END END;
		k := ActorV.Run(-1);
		IF Sim.Installed() & Sim.Settle(100000) THEN END
	END Teardown;

	PROCEDURE Setup (seed: LONGINT);
		VAR i: INTEGER; s: ARRAY 8 OF CHAR;
	BEGIN
		Teardown; Sim.Begin(seed);
		FOR i := 0 TO maxIdx - 1 DO apSet[i] := FALSE END;
		FOR i := 0 TO maxTerm - 1 DO leaderOf[i] := 0 END;
		nAck := 0; bad := 0; why := ""; seq := 0; hint := -1;
		terms := 0; crashes := 0; restarts := 0; splits := 0; full := 0;
		journal := ActorJournal.NewMem();
		FOR i := 0 TO n - 1 DO
			Name(i, s);
			cfg[i] := VN.NewConfig(i, n, wire, Store.New(journal, s), NewCounter);
			cfg[i].tickMs := 10; cfg[i].electionTicks := 10; cfg[i].compactEvery := compact;
			cfg[i].seed := seed * 16 + i; cfg[i].tracer := trace;
			Up(i)
		END;
		Sim.Bind(0, Rx0); Sim.Bind(1, Rx1); Sim.Bind(2, Rx2); Sim.Bind(3, Rx3); Sim.Bind(4, Rx4)
	END Setup;

	PROCEDURE Tick (ms: INTEGER);
	(* модельное время вперёд по 1 мс; после каждого письма — проверка лидеров *)
	BEGIN
		WHILE ms > 0 DO
			Sim.Advance(1);
			WHILE Sim.Step() DO CheckLeaders END;
			DEC(ms)
		END
	END Tick;

	PROCEDURE Propose;
	(* новая команда каждые 10 мс, не дожидаясь ответа на прошлую (burst — сколько подряд): у отрезанного лидера копится
		незафиксированный хвост, который потом откатывается *)
		VAR d: DoPropose; t, k: INTEGER;
	BEGIN
		FOR k := 1 TO burst DO
			IF (hint >= 0) & (hint < n) & cfg[hint].running THEN t := hint ELSE t := Sim.Rand(n) END;
			IF cfg[t].running THEN
				INC(seq); d.to := cfg[t].ref; d.seq := seq;
				IF ActorV.Tell(cl, d) THEN END
			END
		END;
		hint := -1
	END Propose;

	PROCEDURE Fault;
	(* случайный сбой: падение, подъём, разделение, лечение, смена потерь *)
		VAR i, r: INTEGER; g: SET;
	BEGIN
		r := Sim.Rand(10); i := Sim.Rand(n);
		IF r < 2 THEN IF up[i] THEN Down(i); INC(crashes) END
		ELSIF r < 4 THEN IF ~up[i] THEN Up(i); INC(restarts) END
		ELSIF r = 4 THEN
			g := {}; FOR i := 0 TO n - 1 DO IF Sim.Chance(40) THEN INCL(g, i) END END;
			Sim.Heal; Sim.Split(g); INC(splits)
		ELSIF r = 5 THEN Sim.Heal
		ELSIF r = 6 THEN Sim.SetNet(1, 5 + Sim.Rand(delayMax), Sim.Rand(lossMax + 1), Sim.Rand(10))
		END
	END Fault;

	PROCEDURE Final;
	(* после лечения: все применили одно и то же; подтверждённое стоит под своим индексом *)
		VAR i, k, role, term, leader, commit, applied, a0, sum0: INTEGER;
	BEGIN
		CheckLogs;
		a0 := -1; sum0 := 0;
		FOR i := 0 TO n - 1 DO
			VN.Status(cfg[i], role, term, leader, commit, applied);
			IF a0 < 0 THEN a0 := applied; sum0 := cfg[i].sm.sm(Counter).sum
			ELSIF applied # a0 THEN Bad("после лечения применено разное", i, applied - a0)
			ELSIF cfg[i].sm.sm(Counter).sum # sum0 THEN Bad("после лечения разные суммы", i, 0)
			END
		END;
		IF a0 > maxCommit THEN maxCommit := a0 END;
		FOR k := 0 TO nAck - 1 DO
			IF ackIdx[k] > a0 THEN Bad("подтверждённое не применено", ackIdx[k], a0)
			ELSIF (ackIdx[k] <= 0) OR (ackIdx[k] >= maxIdx) OR ~apSet[ackIdx[k]] OR (apSeq[ackIdx[k]] # ackSeq[k]) THEN
				Bad("подтверждённая команда потеряна", ackIdx[k], ackSeq[k])
			END
		END
	END Final;

	PROCEDURE Run (seed: LONGINT; chaos: BOOLEAN): BOOLEAN;
		VAR t, i: INTEGER;
	BEGIN
		Setup(seed);
		IF chaos THEN Sim.SetNet(1, 5 + Sim.Rand(delayMax), Sim.Rand(lossMax + 1), Sim.Rand(10)) ELSE Sim.SetNet(1, 10, 0, 0) END;
		t := 0;
		WHILE t < chaosMs DO
			Tick(10); INC(t, 10);
			Propose;
			IF chaos & (t MOD faultEvery = 0) THEN Fault END;
			IF t MOD 50 = 0 THEN CheckLogs END
		END;
		Sim.Heal; Sim.SetNet(1, 10, 0, 0);
		FOR i := 0 TO n - 1 DO IF ~up[i] THEN Up(i); INC(restarts) END END;
		t := 0;
		WHILE t < healMs DO
			Tick(10); INC(t, 10);
			IF t < healMs - quietMs THEN Propose END;
			IF t MOD 50 = 0 THEN CheckLogs END
		END;
		Final;
		INC(sumAck, nAck); INC(sumTerms, terms); INC(sumCrash, crashes); INC(sumRestart, restarts); INC(sumSplit, splits);
		RETURN bad = 0
	END Run;

	PROCEDURE Chaos (seed: LONGINT): BOOLEAN;
	BEGIN RETURN Run(seed, TRUE) END Chaos;

	PROCEDURE Reset;
	BEGIN
		ActorV.SetRootStrategy(ActorV.stop, 0);	(* трап узла (под порчей) — падение, подъём решает сценарий *)
		Core.mutations := {}; VN.mutations := {}; Store.mutations := {}; Sim.mutations := {};
		compact := 0; lossMax := 20; delayMax := 30; faultEvery := 100; burst := 2;
		sumAck := 0; sumTerms := 0; sumCrash := 0; sumRestart := 0; sumSplit := 0; maxCommit := 0
	END Reset;

	PROCEDURE Line (IN key: ARRAY OF CHAR; x: INTEGER);
		VAR s: ARRAY 16 OF CHAR;
	BEGIN Strings.IntToString(x, s); Console.WriteStr(key); Console.WriteStr(s) END Line;

	PROCEDURE Done;
	BEGIN
		Teardown; Sim.Uninstall; ActorV.SetRootStrategy(ActorV.restart, 3);
		Core.mutations := {}; VN.mutations := {}; Store.mutations := {}; Sim.mutations := {}
	END Done;

	(* --- тесты ----------------------------------------------------------------------- *)

	PROCEDURE TestQuiet*;
	(* без сбоев: лидер выбран, команды подтверждены и применены всеми одинаково *)
		VAR ok: BOOLEAN;
	BEGIN
		Reset; ok := Run(1, FALSE);
		UnitAssert.True(ok, why);
		UnitAssert.True(nAck >= 50, "подтверждено не меньше 50 команд");
		UnitAssert.True(terms >= 1, "лидер выбран");
		UnitAssert.True(Store.saves > 0, "состояние пишется в журнал");
		Done
	END TestQuiet;

	PROCEDURE TestStopStartAtOnce*;
	(* падение и подъём узла без разбора писем между ними: письмо Stopping прежнего воплощения приходит после Started
		нового и не должно глушить новое (раньше снимало cfg.running у нового — узел переставал принимать кадры) *)
		VAR f, i: INTEGER; ok: BOOLEAN;
	BEGIN
		Reset; ok := Run(1, FALSE); UnitAssert.True(ok, why);
		Down(0); Up(0); Tick(200);
		UnitAssert.True(cfg[0].running, "новое воплощение работает");
		f := cfg[0].frames; Tick(200);
		UnitAssert.True(cfg[0].frames > f, "новое воплощение принимает кадры");
		FOR i := 1 TO 3 DO Down(1); Up(1) END; Tick(500);
		UnitAssert.True(cfg[1].running, "после трёх подъёмов подряд работает");
		Teardown; Tick(1000);
		UnitAssert.EqualInt(0, ActorV.Timers(), "после остановки таймеров нет: лишних воплощений не осталось");
		Done
	END TestStopStartAtOnce;

	PROCEDURE TestMutStopAny*;
		VAR i: INTEGER;
	BEGIN
		Reset; VN.mutations := {VN.mutStopAny};
		IF Run(1, FALSE) THEN END;
		FOR i := 1 TO 3 DO Down(1); Up(1) END; Tick(500);
		UnitAssert.True(~cfg[1].running, "порча: Stopping прежнего воплощения глушит новое");
		Done
	END TestMutStopAny;

	PROCEDURE TestRestartAll*;
	(* все пять узлов падают и поднимаются из журнала: применённое восстанавливается, запись продолжается *)
		VAR i, before, role, term, leader, commit, applied: INTEGER; ok: BOOLEAN;
	BEGIN
		Reset; compact := 7;
		ok := Run(3, FALSE); UnitAssert.True(ok, why);
		VN.Status(cfg[0], role, term, leader, before, applied);
		FOR i := 0 TO n - 1 DO Down(i) END;
		Tick(100);
		FOR i := 0 TO n - 1 DO UnitAssert.True(~cfg[i].running, "узел остановлен") END;
		FOR i := 0 TO n - 1 DO Up(i) END;
		Tick(1000);
		FOR i := 0 TO n - 1 DO
			VN.Status(cfg[i], role, term, leader, commit, applied);
			UnitAssert.True(applied >= before, "после подъёма применено не меньше прежнего")
		END;
		Propose; Tick(500);
		Final; UnitAssert.True(bad = 0, why);
		Done
	END TestRestartAll;

	PROCEDURE Behaviour (seed: LONGINT; OUT steps, net, sent, acks, applied: LONGINT);
	(* то, что делает прогон: шагов, хеш решений сети, отправлено, подтверждено, хеш применённого. След Fingerprint сюда
		не входит: он хеширует номера ячеек акторов, а они зависят от истории процесса (какие ячейки освободили прошлые
		прогоны), не от зерна *)
		VAR ok: BOOLEAN; i: INTEGER;
	BEGIN
		ok := Run(seed, TRUE);
		steps := Sim.steps; net := Sim.netTrace; sent := Sim.sent; acks := nAck; applied := 0;
		FOR i := 1 TO maxIdx - 1 DO IF apSet[i] THEN applied := (applied * 31 + i * 7 + apTerm[i] * 131 + apSeq[i]) MOD 1000000007 END END;
		Line("Raft_devVSim повтор зерна ", SHORT(seed)); Line(" шагов=", SHORT(steps)); Line(" отправлено=", SHORT(sent));
		Line(" подтверждено=", SHORT(acks)); Console.WriteLn
	END Behaviour;

	PROCEDURE TestReplay*;
	(* то же зерно — тот же прогон шаг в шаг, и после другого прогона между ними *)
		VAR s1, n1, x1, a1, p1, s2, n2, x2, a2, p2, s3, n3, x3, a3, p3: LONGINT;
	BEGIN
		Reset;
		Behaviour(17, s1, n1, x1, a1, p1);
		Behaviour(17, s2, n2, x2, a2, p2);
		Behaviour(5, s3, n3, x3, a3, p3);
		Behaviour(17, s3, n3, x3, a3, p3);
		UnitAssert.EqualInt(s1, s2, "шагов столько же"); UnitAssert.EqualInt(n1, n2, "решения сети те же");
		UnitAssert.EqualInt(x1, x2, "отправлено столько же"); UnitAssert.EqualInt(a1, a2, "подтверждено столько же");
		UnitAssert.EqualInt(p1, p2, "применено то же");
		UnitAssert.EqualInt(s1, s3, "после другого зерна: шагов столько же"); UnitAssert.EqualInt(n1, n3, "после другого зерна: сеть та же");
		UnitAssert.EqualInt(p1, p3, "после другого зерна: применено то же");
		Done
	END TestReplay;

	PROCEDURE Sweep (from, count: INTEGER; cmp: INTEGER);
	(* Пред: Reset и настройки сценария уже сделаны *)
		VAR failed: LONGINT; s: ARRAY 256 OF CHAR;
	BEGIN
		compact := cmp;
		IF Sim.Hunt(from, count, Chaos, failed) THEN
			Sim.Report(s); UnitAssert.Fail(why); UnitAssert.Fail(s)
		END;
		Console.WriteStr("Raft_devVSim зёрен="); Line("", count); Line(" сжатие=", cmp);
		Line(" подтверждено=", sumAck); Line(" сроков с лидером=", sumTerms); Line(" падений=", sumCrash);
		Line(" подъёмов=", sumRestart); Line(" разделений=", sumSplit); Line(" наиб.применено=", maxCommit);
		Console.WriteLn;
		why := ""; Cat("зёрен "); Num(count); Cat(", подтверждено "); Num(sumAck); Cat(", сроков с лидером "); Num(sumTerms);
		Cat(", падений "); Num(sumCrash); Cat(", разделений "); Num(sumSplit);
		UnitAssert.True(TRUE, why);
		UnitAssert.True(sumAck > count * 20, "команды подтверждаются");
		UnitAssert.True(sumCrash > count, "узлы падали");
		Done
	END Sweep;

	PROCEDURE TestProcSafety*;
	(* хаос на 1000 зёрнах: потери, задержки, дубли, разделение, падения и подъёмы; без снимков *)
	BEGIN Reset; Sweep(1, 1000, 0) END TestProcSafety;

	PROCEDURE TestProcSafetySnap*;
	(* то же со снимками каждые 10 записей: подъём и догон через снимок *)
	BEGIN Reset; Sweep(100001, 1000, 10) END TestProcSafetySnap;

	PROCEDURE TestProcSafetyHarsh*;
	(* жёстче: задержки до 105 мс (дольше тика), сбой каждые 30 мс, по 4 команды за 10 мс *)
	BEGIN Reset; delayMax := 100; faultEvery := 30; burst := 4; Sweep(200001, 300, 10) END TestProcSafetyHarsh;

	PROCEDURE TestProcSafetyNoPreVote*;
	(* без предвыборов (RaftCore.mutNoPreVote — порча живучести, не безопасности): свойства держатся *)
	BEGIN Reset; Core.mutations := {Core.mutNoPreVote}; Sweep(300001, 300, 0) END TestProcSafetyNoPreVote;

	(* --- порчи: перебор зёрен обязан найти нарушение -------------------------------- *)

	PROCEDURE Caught (IN name: ARRAY OF CHAR; seeds: INTEGER): BOOLEAN;
		VAR failed: LONGINT; found: BOOLEAN;
	BEGIN
		found := Sim.Hunt(1, seeds, Chaos, failed);
		IF found THEN Console.WriteStr(name); Line(" поймана на зерне ", SHORT(failed)); Console.WriteStr(" — "); Console.WriteStr(why); Console.WriteLn END;
		Done;
		RETURN found
	END Caught;

	PROCEDURE TestProcMutCore*;
	BEGIN
		Reset; Core.mutations := {Core.mutDoubleVote}; UnitAssert.True(Caught("mutDoubleVote", 60), "два голоса в сроке");
		Reset; Core.mutations := {Core.mutNoUpToDate}; UnitAssert.True(Caught("mutNoUpToDate", 60), "голос без свежести");
		Reset; Core.mutations := {Core.mutApplyUncommitted}; UnitAssert.True(Caught("mutApplyUncommitted", 60), "применение до фиксации");
		Reset; Core.mutations := {Core.mutNoTruncate}; UnitAssert.True(Caught("mutNoTruncate", 300), "хвост не откатан")

		(* mutOldTermCommit (рисунок 8 статьи Raft) хаос не находит и за 400 зёрен при любых задержках и частоте сбоев (замер
			07.12.2026): нужен точный порядок выборов и падений; её ловит направленный сценарий Raft_devSim *)
	END TestProcMutCore;

	PROCEDURE TestProcMutNode*;
	BEGIN
		Reset; VN.mutations := {VN.mutEarlyReply}; UnitAssert.True(Caught("mutEarlyReply", 60), "ответ до фиксации")
	END TestProcMutNode;

	PROCEDURE TestProcMutStore*;
	BEGIN
		Reset; Store.mutations := {Store.mutNoHard}; UnitAssert.True(Caught("mutNoHard", 60), "голос не сохранён");
		Reset; Store.mutations := {Store.mutLeaderNoLog}; UnitAssert.True(Caught("mutLeaderNoLog", 60), "запись лидера не на носителе")
	END TestProcMutStore;

	PROCEDURE TestProcMutNet*;
	(* порча модели: разрыв не действует — разделение не мешает, но свойства безопасности держатся; проверка, что
		сценарий вообще чувствителен к сети: без разрыва сроков с лидером меньше *)
		VAR t0, t1: INTEGER; failed: LONGINT;
	BEGIN
		Reset; IF Sim.Hunt(1, 20, Chaos, failed) THEN END; t0 := sumTerms;
		Reset; Sim.mutations := {Sim.mutNoCut}; IF Sim.Hunt(1, 20, Chaos, failed) THEN END; t1 := sumTerms;
		Done;
		UnitAssert.True(t1 < t0, "разделение сети вызывает перевыборы")
	END TestProcMutNet;

	PROCEDURE Init;
		VAR c: Client; res: INTEGER; dp: DoPropose;
	BEGIN
		NEW(wire); NEW(trace); ActorV.Clear(none);
		ActorV.RegisterKind(c, clients, res); ASSERT(res = 0, 60);
		ActorV.RegisterMsg(dp, res); ASSERT(res = 0, 61);
		IF ActorV.Spawn(clients, none, cl) THEN END
	END Init;

BEGIN
	Init
END Raft_devVSim.

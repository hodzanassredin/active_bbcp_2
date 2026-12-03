MODULE Actor_devVGrainLog;
(** Журнал пачками виртуальных акторов ActorVGrain: замер и падение процесса.

	Bench — замер (tools/stress-vgrain.sh --journal): N ключей, ROUNDS кругов;
	круг — письмо каждому ключу, после каждых BATCH писем ActorV.Run и
	VG.Flush (одна запись журнала на BATCH акторов). Журнал --LOG:
		file	ActorVJournal.FileLog (fdatasync на запись);
		kv	ActorVJournal.JournalLog поверх ActorKvJournal (KvDb, фиксация с fsync);
		raft	три узла RaftCore в процессе, хранилище RaftKvStorage на KvDb с
			fsync (как Raft_devBench): запись — после применения на лидере;
		none	без журнала (основа).
	Строки "STRESS mode=vjournal …": фазы jw (записей/с, писем/с, акторов на
	запись, байт на запись), rec (подъём: Abandon и Recover, только file и kv),
	done (ok=1 — суммы сошлись, объектов кучи на круг).

	Crash — работник проверки убийством процесса (tools/vgrain-crash.sh):
	KEYS ключей, FileLog и FileStore в каталоге запуска; при старте Recover и
	сверка: у всех ключей одно число проходов q, сумма q(q+1)/2, и
	CONF <= q <= CONF + 1, где CONF — последний подтверждённый проход
	прошлого запуска; затем проходы p = q+1, q+2, …: Add(p) каждому ключу,
	Run, Flush; после Flush строка "C p" в файл STATUS (write без буфера).
	Каждые 5 проходов — выгрузка простаивающих, каждые 11 — Checkpoint. *)

	IMPORT S := SYSTEM, Kernel, Console, Strings, Dialog, Libc := LinLibc,
		KvStore, KvLin, KvDb, ActorJournal, ActorKvJournal,
		Core := RaftCore, RaftStorage, RaftKvStorage,
		ActorV, VG := ActorVGrain, VJ := ActorVJournal, Stress := Actor_devVStressUtil;

	CONST
		rn = 3; poolSize = 100000;

	TYPE
		Tick = RECORD (ActorV.Msg) x: INTEGER END;
		Nop = RECORD (ActorV.Msg) END;
		Ant = RECORD (VG.State) food, n: INTEGER; sum: LONGINT END;

		Get = RECORD (ActorV.Visitor) a: Ant END;

		RaftLog = POINTER TO RECORD (VG.Log) END;

	VAR
		ants: VG.Kind;
		sample: Ant; noTemp: VG.NoTemp;
		n, rounds, batch: INTEGER;
		logName: ARRAY 16 OF CHAR;
		good: BOOLEAN;
		statusFd: INTEGER;

		nodes: ARRAY rn OF Core.Node;
		disk: ARRAY rn OF RaftStorage.Storage;
		pool: ARRAY poolSize OF Core.Msg; head, tail: INTEGER;

	PROCEDURE (VAR s: Ant) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Tick DO INC(s.food); INC(s.n); INC(s.sum, m.x)
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.a := s(Ant)
	END Do;

	PROCEDURE Key (i: INTEGER): LONGINT;
	BEGIN
		RETURN (LONG(i) + 1) * 2862933555777941757 + 3037000493
	END Key;

	(* --- вывод ------------------------------------------------------------------- *)

	PROCEDURE P (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(" "); Console.WriteStr(key); Console.WriteStr("="); Console.WriteStr(s)
	END P;

	PROCEDURE Head (IN phase: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr("STRESS mode=vjournal"); P("n", n); Console.WriteStr(" log="); Console.WriteStr(logName);
		P("batch", batch); Console.WriteStr(" phase="); Console.WriteStr(phase)
	END Head;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN RETURN def END;
		Strings.StringToInt(s, x, res);
		IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE GetStr (IN key, def: ARRAY OF CHAR; OUT s: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN s := def$ END
	END GetStr;

	PROCEDURE PerSec (count, ns: LONGINT): LONGINT;
	BEGIN
		IF ns <= 0 THEN RETURN 0 END;
		RETURN count * 1000000000 DIV ns
	END PerSec;

	(* --- Raft в процессе ----------------------------------------------------------- *)

	PROCEDURE Post (m: Core.Msg);
		VAR nx: Core.Msg;
	BEGIN
		WHILE m # NIL DO
			nx := m.next; m.next := NIL;
			IF nodes[m.to] # NIL THEN pool[tail] := m; tail := (tail + 1) MOD poolSize END;
			m := nx
		END
	END Post;

	PROCEDURE Process (i: INTEGER);
		VAR r: Core.Ready; res: INTEGER;
	BEGIN
		WHILE (nodes[i] # NIL) & Core.HasReady(nodes[i]) DO
			Core.GetReady(nodes[i], r);
			IF r.hard OR (r.from <= r.last) OR (r.snap # NIL) THEN disk[i].Save(nodes[i], r, res) END;
			Post(r.msgs);
			Core.Advance(nodes[i], r)
		END
	END Process;

	PROCEDURE Drain;
		VAR m: Core.Msg; end, i: INTEGER;
	BEGIN
		WHILE head # tail DO
			end := tail;
			WHILE head # end DO
				m := pool[head]; pool[head] := NIL; head := (head + 1) MOD poolSize;
				IF nodes[m.to] # NIL THEN Core.Step(nodes[m.to], m) END
			END;
			FOR i := 0 TO rn - 1 DO Process(i) END
		END
	END Drain;

	PROCEDURE Leader (): INTEGER;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO rn - 1 DO IF (nodes[i] # NIL) & (nodes[i].role = Core.leader) THEN RETURN i END END;
		RETURN -1
	END Leader;

	PROCEDURE RaftSetup;
		VAR i, t, v, cm, si, st, last, res: INTEGER; snap: Core.Bytes; log: Core.Entries;
			voters, learners: SET; hasConf: BOOLEAN; ks: KvStore.Store; db: KvDb.Db; path, d: ARRAY 64 OF CHAR;
	BEGIN
		head := 0; tail := 0;
		FOR i := 0 TO rn - 1 DO
			Strings.IntToString(i, d); path := "vjournal-raft-" + d$ + ".db"; KvLin.Delete(path);
			KvLin.Open(path, ks, res); ASSERT(res = KvStore.ok, 60);
			KvDb.Open(ks, db, res); ASSERT(res = KvDb.ok, 61);
			disk[i] := RaftKvStorage.New(db);
			disk[i].Load(t, v, cm, si, st, snap, log, last, res, voters, learners, hasConf);
			nodes[i] := Core.New(i, rn, 1, 10, t, v, si, st, snap, log, last);
			IF hasConf THEN Core.SetConfig(nodes[i], voters, learners) END;
			Core.SetCommit(nodes[i], cm)
		END;
		t := 0;
		WHILE ((Leader() < 0) OR (nodes[Leader()].commit < nodes[Leader()].last)) & (t < 10000) DO
			FOR i := 0 TO rn - 1 DO Core.Tick(nodes[i]); Process(i) END;
			Drain; INC(t)
		END;
		ASSERT(Leader() >= 0, 62)
	END RaftSetup;

	PROCEDURE (l: RaftLog) Append (IN b: ARRAY OF BYTE; len: INTEGER; OUT seq: LONGINT): BOOLEAN;
		VAR d: Core.Bytes; ld, idx: INTEGER;
	BEGIN
		ld := Leader(); IF ld < 0 THEN RETURN FALSE END;
		NEW(d, len); S.MOVE(S.ADR(b[0]), S.ADR(d[0]), len);
		idx := Core.Propose(nodes[ld], d); IF idx = 0 THEN RETURN FALSE END;
		WHILE nodes[ld].applied < idx DO Process(ld); Drain END;
		seq := idx;
		RETURN TRUE
	END Append;

	PROCEDURE (l: RaftLog) Read (r: VG.LogReader): BOOLEAN;
	BEGIN
		RETURN FALSE	(* замер подъёма с Raft не делается *)
	END Read;

	PROCEDURE (l: RaftLog) Trim (upto: LONGINT): BOOLEAN;
	BEGIN
		RETURN TRUE
	END Trim;

	(* --- замер --------------------------------------------------------------------- *)

	PROCEDURE OpenLog (): VG.Log;
		VAR res: INTEGER; ks: KvStore.Store; db: KvDb.Db; rl: RaftLog;
	BEGIN
		IF logName = "file" THEN VJ.Remove("vjournal-bench.log"); RETURN VJ.OpenLog("vjournal-bench.log", res)
		ELSIF logName = "kv" THEN
			KvLin.Delete("vjournal-bench.db");
			KvLin.Open("vjournal-bench.db", ks, res); ASSERT(res = KvStore.ok, 70);
			KvDb.Open(ks, db, res); ASSERT(res = KvDb.ok, 71);
			RETURN VJ.NewJournalLog(ActorKvJournal.New(db), "vgrain")
		ELSIF logName = "raft" THEN RaftSetup; NEW(rl); RETURN rl
		ELSE RETURN NIL
		END
	END OpenLog;

	PROCEDURE Round (OUT ns, flushNs: LONGINT);
		VAR i, k: INTEGER; t0, t1: LONGINT; m: Tick; id: VG.Id;
	BEGIN
		m.x := 1; t0 := Stress.Now(); flushNs := 0;
		FOR i := 0 TO n - 1 DO
			VG.IdOf(ants, Key(i), id);
			IF ~VG.Tell(id, m) THEN good := FALSE END;
			IF (i + 1) MOD batch = 0 THEN
				k := ActorV.Run(-1); t1 := Stress.Now();
				IF ~VG.Flush() THEN good := FALSE END;
				INC(flushNs, Stress.Now() - t1)
			END
		END;
		k := ActorV.Run(-1); t1 := Stress.Now();
		IF ~VG.Flush() THEN good := FALSE END;
		INC(flushNs, Stress.Now() - t1);
		ns := Stress.Now() - t0
	END Round;

	PROCEDURE Check (want: INTEGER);
		VAR i, bad: INTEGER; id: VG.Id; g: Get; m: Nop; k: INTEGER;
	BEGIN
		bad := 0;
		FOR i := 0 TO n - 1 DO
			VG.IdOf(ants, Key(i), id);
			IF ~VG.With(id, g) THEN IF VG.Tell(id, m) THEN END; k := ActorV.Run(-1); IF ~VG.With(id, g) THEN g.a.food := -1 END END;
			IF g.a.food # want THEN INC(bad) END
		END;
		IF bad > 0 THEN good := FALSE END;
		Head("check"); P("want", want); P("bad", bad); Console.WriteLn
	END Check;

	PROCEDURE Bench*;
		VAR res, r: INTEGER; log: VG.Log; ns, fns, b0, r0, by0, a0, allocs, sumNs, sumF: LONGINT;
	BEGIN
		n := GetInt("N", 1000000); rounds := GetInt("ROUNDS", 3); batch := GetInt("BATCH", 100000);
		GetStr("LOG", "file", logName);
		good := TRUE;
		VG.RegisterKind("ants", sample, noTemp, VG.NewMemStore(), ants, res); ASSERT(res = VG.ok, 80);
		VG.SetBatchLimit(64 * 100000H);
		log := OpenLog(); VG.SetLog(log);
		Head("start"); Console.WriteLn;
		allocs := 0; sumNs := 0; sumF := 0;
		FOR r := 0 TO rounds DO	(* круг 0 — подъём, не в счёт *)
			b0 := VG.batches; r0 := VG.records; by0 := VG.logBytes; a0 := Kernel.AllocCount();
			Round(ns, fns);
			IF r > 0 THEN
				INC(allocs, Kernel.AllocCount() - a0); INC(sumNs, ns); INC(sumF, fns);
				Head("jw"); P("round", r); P("ms", ns DIV 1000000); P("flushMs", fns DIV 1000000);
				P("records", VG.batches - b0); P("recPerSec", PerSec(VG.batches - b0, ns));
				P("msgsPerSec", PerSec(n, ns));
				IF VG.batches > b0 THEN
					P("actorsPerRec", (VG.records - r0) DIV (VG.batches - b0));
					P("bytesPerRec", (VG.logBytes - by0) DIV (VG.batches - b0));
					P("flushUsPerRec", fns DIV 1000 DIV (VG.batches - b0))
				END;
				P("allocs", Kernel.AllocCount() - a0); Console.WriteLn
			ELSE Head("act"); P("ms", ns DIV 1000000); P("active", ants.active); Console.WriteLn
			END
		END;
		Head("jwsum"); P("msgsPerSec", PerSec(LONG(n) * rounds, sumNs)); P("flushShare", sumF * 100 DIV MAX(sumNs, 1));
		P("allocsPerRound", allocs DIV rounds); Console.WriteLn;
		IF (logName = "file") OR (logName = "kv") THEN
			ns := Stress.Now(); VG.Abandon; ns := Stress.Now() - ns;
			r0 := VG.replayed; fns := Stress.Now();
			VG.Recover(res); IF res # VG.ok THEN good := FALSE END;
			fns := Stress.Now() - fns;
			Head("rec"); P("abandonMs", ns DIV 1000000); P("recoverMs", fns DIV 1000000);
			P("replayed", VG.replayed - r0); P("lettersPerSec", PerSec(VG.replayed - r0, fns)); P("lost", VG.lost); Console.WriteLn;
			Check(rounds + 1)
		END;
		Head("done"); IF good THEN P("ok", 1) ELSE P("ok", 0) END; Console.WriteLn
	END Bench;

	(* --- работник проверки убийством ---------------------------------------------------- *)

	PROCEDURE Status (IN s: ARRAY OF CHAR);
		VAR u: ARRAY 128 OF SHORTCHAR; i, w: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO u[i] := SHORT(s[i]); INC(i) END; u[i] := 0AX; INC(i);
		w := S.VAL(INTEGER, Libc.write(statusFd, S.ADR(u[0]), i))
	END Status;

	PROCEDURE Crash*;
		VAR res, conf, q, i, bad, p, k: INTEGER; log: VJ.FileLog; st: VJ.FileStore; id: VG.Id; g: Get;
			m: Tick; nop: Nop; s: ARRAY 512 OF CHAR; t: ARRAY 64 OF CHAR; u: ARRAY 1024 OF SHORTCHAR; okc: BOOLEAN;
	BEGIN
		n := GetInt("KEYS", 10000); conf := GetInt("CONF", 0); batch := n; logName := "crash";
		GetStr("STATUS", "vgrain-crash.status", s);
		u := SHORT(s$); statusFd := Libc.open(u, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_APPEND + Libc.O_CLOEXEC, {7, 8});
		log := VJ.OpenLog("vgrain-crash.log", res); ASSERT(res = VJ.ok, 90);
		st := VJ.OpenStore("vgrain-crash.store", res); ASSERT(res = VJ.ok, 91);
		VG.RegisterKind("ants", sample, noTemp, st, ants, res); ASSERT(res = VG.ok, 92);
		VG.SetIdle(ants, 2); VG.SetSnapEvery(ants, 3);
		VG.SetLog(log);
		VG.Recover(res);
		(* сверка: поднять всех (Nop пишется в журнал и ничего не меняет) *)
		q := -1; bad := 0;
		FOR i := 0 TO n - 1 DO
			VG.IdOf(ants, Key(i), id);
			IF ~VG.With(id, g) THEN okc := VG.Tell(id, nop); k := ActorV.Run(-1); okc := VG.With(id, g) END;
			IF q < 0 THEN q := g.a.n END;
			IF (g.a.n # q) OR (g.a.sum # LONG(q) * (q + 1) DIV 2) THEN INC(bad) END
		END;
		okc := VG.Flush();
		Strings.IntToString(q, t); s := "R q=" + t; Strings.IntToString(conf, t); s := s + " conf=" + t;
		Strings.IntToString(bad, t); s := s + " bad=" + t; Strings.IntToString(VG.replayed, t); s := s + " replayed=" + t;
		IF (res = VG.ok) & (bad = 0) & (q >= conf) & (q <= conf + 1) THEN s := s + " ok=1" ELSE s := s + " ok=0" END;
		Status(s); Console.WriteStr("CRASH "); Console.WriteStr(s); Console.WriteLn;
		p := q;
		LOOP
			INC(p); m.x := p;
			FOR i := 0 TO n - 1 DO
				VG.IdOf(ants, Key(i), id); okc := VG.Tell(id, m);
				IF i MOD 1000 = 999 THEN k := ActorV.Run(-1) END
			END;
			k := ActorV.Run(-1);
			IF VG.Flush() THEN Strings.IntToString(p, t); Status("C " + t) ELSE Status("F") END;
			IF p MOD 5 = 0 THEN k := VG.Tick(ants, -1); k := VG.Tick(ants, -1); k := VG.Tick(ants, -1); k := ActorV.Run(-1); okc := VG.Flush() END;
			IF p MOD 11 = 0 THEN okc := VG.Checkpoint() END
		END
	END Crash;

END Actor_devVGrainLog.

MODULE Actor_devVJournal;
(** Тесты журнала пачками виртуальных акторов (ActorVGrain, шаг 4) и
	хранилищ ActorVJournal (опытные модули). Падение процесса в тестах —
	VG.Abandon (несброшенная пачка и поднятые акторы теряются); настоящее
	убийство процесса — tools/vgrain-crash.sh. SYSTEM — чтобы портить файлы
	и читать переменные среды VGRAIN_MUT (порча ActorVGrain.mutations) и
	VJ_MUT (порча ActorVJournal.mutations). Файлы — в каталоге запуска. *)

	IMPORT SYSTEM, Kernel, Console, Strings, Services, Os,
		ActorJournal, ActorV, VG := ActorVGrain, VJ := ActorVJournal, UnitAssert;

	CONST
		lp2 = "vj-test-log2.dat"; sp2 = "vj-test-store2.dat";

	TYPE
		Acc = RECORD (VG.State) n, sum, started, got: INTEGER END;
		Tmp = RECORD (VG.Temp) x: INTEGER END;

		Add = RECORD (ActorV.Msg) x: INTEGER END;
		Fwd = RECORD (ActorV.Msg) to: VG.Id END;
		PassMe = RECORD (ActorV.Msg) END;
		ReqTo = RECORD (ActorV.Msg) ms, pad: INTEGER; to: VG.Id END;
		Q = RECORD (ActorV.Msg) x: INTEGER END;
		Boom = RECORD (ActorV.Msg) END;

		Get = RECORD (ActorV.Visitor) a: Acc END;

		Collect = POINTER TO RECORD (VG.LogReader) n: INTEGER; seqs: ARRAY 16 OF LONGINT; lens: ARRAY 16 OF INTEGER END;

	VAR
		jr, sn, nj: VG.Kind;	(* журнальный; только снимки; без хранилища *)
		mem: VG.MemStore; fs: VJ.FileStore; fl: VJ.FileLog;
		sample: Acc; tmp: Tmp;
		nextKey: LONGINT;
		logPath, storePath: ARRAY 64 OF CHAR;	(* свои у каждого процесса (TestProc — отдельный) *)

	PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR a: Add; ok: BOOLEAN; id: INTEGER; q: Q;
	BEGIN
		WITH m: ActorV.Started DO INC(s.started)
		| m: Add DO INC(s.n); INC(s.sum, m.x)
		| m: Fwd DO INC(s.n); a.x := 1; ok := VG.Tell(m.to, a)
		| m: PassMe DO INC(s.n); ok := VG.Passivate(self); INC(s.sum, 100)
		| m: ReqTo DO q.x := 1; ok := VG.Request(m.to, q, m.ms, id)
		| m: ActorV.Timeout DO s.got := -1
		| m: Boom DO INC(s.n); HALT(79)
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.a := s(Acc)
	END Do;

	PROCEDURE (c: Collect) Batch (seq: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN
		IF c.n < LEN(c.seqs) THEN c.seqs[c.n] := seq; c.lens[c.n] := len END;
		INC(c.n);
		RETURN TRUE
	END Batch;

	(* --- помощники ------------------------------------------------------------------ *)

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		n := ActorV.Run(-1)
	END Drain;

	PROCEDURE NewId (k: VG.Kind; OUT id: VG.Id);
	BEGIN
		INC(nextKey); VG.IdOf(k, nextKey, id)
	END NewId;

	PROCEDURE Send (IN id: VG.Id; x: INTEGER);
		VAR m: Add;
	BEGIN
		m.x := x; UnitAssert.True(VG.Tell(id, m), "письмо принято")
	END Send;

	PROCEDURE State (IN id: VG.Id; OUT a: Acc);
	(* состояние актора: поднимает его письмом Add(0), если нужно *)
		VAR g: Get;
	BEGIN
		IF ~VG.With(id, g) THEN Send(id, 0); Drain; UnitAssert.True(VG.With(id, g), "актор поднят"); DEC(g.a.n) END;
		a := g.a
	END State;

	PROCEDURE Crash;
	(* как kill -9: несброшенное теряется; затем подъём из журнала *)
		VAR res: INTEGER;
	BEGIN
		Drain; VG.Abandon; VG.Recover(res);
		UnitAssert.EqualInt(VG.ok, res, "Recover")
	END Crash;

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR n: LONGINT;
	BEGIN
		n := Os.hook.EnvInt(name);
		IF n < 0 THEN RETURN {} END;
		RETURN {SHORT(n)}
	END EnvMut;

	PROCEDURE Spoil (IN path: ARRAY OF CHAR; back: INTEGER; x: BYTE);
	(* Портит один байт на back байт от конца файла. *)
		VAR fd: INTEGER; len: LONGINT; b: ARRAY 1 OF BYTE;
	BEGIN
		fd := Os.hook.FOpen(path, FALSE); UnitAssert.True(fd >= 0, "файл открыт");
		len := Os.hook.FLength(fd);
		b[0] := x; UnitAssert.True(Os.hook.FWriteAt(fd, len - back, SYSTEM.ADR(b[0]), 1), "байт записан");
		Os.hook.FClose(fd)
	END Spoil;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		Drain;
		VG.mutations := EnvMut("VGRAIN_MUT"); VJ.mutations := EnvMut("VJ_MUT");
		IF jr = NIL THEN
			Strings.IntToString(Services.Ticks() MOD 1000000000, logPath);
			storePath := "vj-test-store-" + logPath + ".dat"; logPath := "vj-test-log-" + logPath + ".dat";
			VJ.Remove(logPath); VJ.Remove(storePath);
			fl := VJ.OpenLog(logPath, res); ASSERT(res = VJ.ok, 100);
			fs := VJ.OpenStore(storePath, res); ASSERT(res = VJ.ok, 101);
			mem := VG.NewMemStore();
			VG.RegisterKind("jr", sample, tmp, fs, jr, res); ASSERT(res = VG.ok, 102);
			VG.SetIdle(jr, 2);
			VG.RegisterKind("sn", sample, tmp, mem, sn, res); ASSERT(res = VG.ok, 103);
			VG.SetIdle(sn, 2); VG.SetJournal(sn, FALSE);
			VG.RegisterKind("nj", sample, tmp, NIL, nj, res); ASSERT(res = VG.ok, 104);
			VG.SetIdle(nj, 1);
			nextKey := 1000
		END;
		VG.SetLog(fl)
	END Setup;

	PROCEDURE Teardown*;
		VAR ok: BOOLEAN;
	BEGIN
		Drain; ok := VG.Flush(); VG.SetSnapEvery(jr, 0);
		VG.mutations := {}; VJ.mutations := {}
	END Teardown;

	(* --- журнал и подъём ------------------------------------------------------------ *)

	PROCEDURE TestFlushedLettersSurviveCrash*;
	(* две пачки (словарь пачки свой у каждой), падение, подъём из журнала *)
		VAR a, b: VG.Id; s: Acc; r0: LONGINT;
	BEGIN
		NewId(jr, a); NewId(jr, b);
		Send(a, 3); Send(b, 10); Drain; UnitAssert.True(VG.Flush(), "Flush 1");
		Send(a, 4); Drain; UnitAssert.True(VG.Flush(), "Flush 2");
		Send(a, 1000); Drain;	(* не сброшено: теряется *)
		r0 := VG.replayed;
		Crash;
		State(a, s); UnitAssert.EqualInt(7, s.sum, "сумма a: подтверждённые пачки, без несброшенной");
		UnitAssert.EqualInt(2, s.n, "два письма a");
		State(b, s); UnitAssert.EqualInt(10, s.sum, "сумма b");
		UnitAssert.True(VG.replayed - r0 >= 3, "письма проиграны")
	END TestFlushedLettersSurviveCrash;

	PROCEDURE TestReplaySkipsLettersInSnapshot*;
		VAR a: VG.Id; s: Acc;
	BEGIN
		NewId(jr, a);
		Send(a, 1); Send(a, 2); Drain; UnitAssert.True(VG.Flush(), "Flush");
		UnitAssert.True(VG.Passivate(a), "выгружен: снимок с номером записи"); Drain;
		Send(a, 4); Drain; UnitAssert.True(VG.Flush(), "Flush");
		Crash;
		State(a, s);
		UnitAssert.EqualInt(7, s.sum, "письма до снимка не проиграны второй раз");
		UnitAssert.EqualInt(3, s.n, "три письма")
	END TestReplaySkipsLettersInSnapshot;

	PROCEDURE TestPassivateFlushesBatchFirst*;
	(* выгрузка с письмами в несброшенной пачке: сначала пачка, потом снимок *)
		VAR a: VG.Id; s: Acc; b0: LONGINT;
	BEGIN
		NewId(jr, a);
		Send(a, 5); Send(a, 6); Drain; b0 := VG.batches;
		UnitAssert.True(VG.Passivate(a), "выгружен"); Drain;
		UnitAssert.True(VG.batches > b0, "пачка записана до снимка");
		UnitAssert.True(VG.Flush(), "Flush");
		Crash;
		State(a, s);
		UnitAssert.EqualInt(11, s.sum, "письма не удвоены")
	END TestPassivateFlushesBatchFirst;

	PROCEDURE TestReplayDoesNotResend*;
	(* обработчик пишет другому ключу; на проигрыше письмо не уходит второй раз *)
		VAR a, b: VG.Id; s: Acc; m: Fwd; m0, l0: LONGINT;
	BEGIN
		NewId(jr, a); NewId(jr, b);
		m.to := b; UnitAssert.True(VG.Tell(a, m), "Fwd"); Drain;
		UnitAssert.True(VG.Flush(), "Flush");
		m0 := VG.muted; l0 := VG.lost;
		Crash;
		State(b, s);
		UnitAssert.EqualInt(1, s.sum, "b получил письмо один раз (его письмо — в журнале)");
		UnitAssert.EqualInt(0, SHORT(VG.lost - l0), "ничего не потеряно");
		UnitAssert.True(VG.muted > m0, "Tell на проигрыше промолчал")
	END TestReplayDoesNotResend;

	PROCEDURE TestRestartReplaysJournalTail*;
	(* трап в обработчике журнального актора: перезапуск — снимок и хвост
	   журнала (записи после снимка и несброшенная пачка); Tell на хвосте
	   молчит; письмо трапа не повторяется; хвост не пишется второй раз *)
		VAR a, b: VG.Id; s: Acc; bm: Boom; fw: Fwd; t0, d0: LONGINT;
	BEGIN
		NewId(jr, a); NewId(jr, b);
		Send(a, 1); Send(a, 2); Drain; UnitAssert.True(VG.Flush(), "Flush");
		Send(a, 4); Drain;	(* в несброшенной пачке *)
		t0 := VG.tails; d0 := VG.tailed;
		UnitAssert.True(VG.Tell(a, bm), "Boom"); Drain;
		UnitAssert.EqualInt(1, SHORT(VG.tails - t0), "один проигрыш хвоста");
		UnitAssert.EqualInt(3, SHORT(VG.tailed - d0), "три письма хвоста");
		State(a, s);
		UnitAssert.EqualInt(7, s.sum, "без снимка: всё из журнала и пачки");
		UnitAssert.EqualInt(3, s.n, "письмо трапа не повторено");
		UnitAssert.True(VG.Passivate(a), "снимок"); Drain;
		Send(a, 8); fw.to := b; UnitAssert.True(VG.Tell(a, fw), "Fwd"); Drain; UnitAssert.True(VG.Flush(), "Flush");
		Send(a, 16); Drain;
		UnitAssert.True(VG.Tell(a, bm), "Boom"); Drain;
		State(a, s);
		UnitAssert.EqualInt(31, s.sum, "снимок + хвост");
		UnitAssert.EqualInt(6, s.n, "3 в снимке + 3 письма хвоста");
		State(b, s);
		UnitAssert.EqualInt(1, s.sum, "Fwd на хвосте не послан второй раз");
		UnitAssert.True(VG.Flush(), "Flush");
		Crash;
		State(a, s);
		UnitAssert.EqualInt(31, s.sum, "после падения то же: хвост в журнал второй раз не попал")
	END TestRestartReplaysJournalTail;

	PROCEDURE TestCheckpointTrimsAndKeepsState*;
		VAR a: VG.Id; s: Acc; c: Collect; r0: LONGINT;
	BEGIN
		NewId(jr, a); Send(a, 9); Drain;
		UnitAssert.True(VG.Checkpoint(), "Checkpoint");
		NEW(c); UnitAssert.True(fl.Read(c), "Read"); UnitAssert.EqualInt(0, c.n, "журнал срезан");
		r0 := VG.replayed;
		Crash;
		UnitAssert.EqualInt(0, SHORT(VG.replayed - r0), "проигрывать нечего");
		State(a, s); UnitAssert.EqualInt(9, s.sum, "состояние из снимка")
	END TestCheckpointTrimsAndKeepsState;

	PROCEDURE TestSnapEveryWritesSnapshotOnFlush*;
		VAR a: VG.Id; b: ARRAY 64 OF BYTE; len: INTEGER; seq: LONGINT; s0: LONGINT;
	BEGIN
		VG.SetSnapEvery(jr, 2);
		NewId(jr, a); s0 := jr.saves;
		Send(a, 1); Drain; UnitAssert.True(VG.Flush(), "Flush");
		UnitAssert.True(~fs.Get(fs.TypeNo("jr"), a.key, b, len), "одно письмо — снимка нет");
		Send(a, 1); Drain; UnitAssert.True(VG.Flush(), "Flush");
		UnitAssert.True(fs.Get(fs.TypeNo("jr"), a.key, b, len), "два письма — снимок");
		SYSTEM.GET(SYSTEM.ADR(b[16]), seq);
		UnitAssert.True(seq = VG.lastSeq, "номер записи в снимке — последняя пачка");
		UnitAssert.EqualInt(1, SHORT(jr.saves - s0), "один снимок")
	END TestSnapEveryWritesSnapshotOnFlush;

	PROCEDURE TestKindWithoutStoreDoesNotJournal*;
		VAR a: VG.Id; r0: LONGINT;
	BEGIN
		NewId(nj, a); r0 := VG.records;
		Send(a, 1); Send(a, 2); Drain;
		UnitAssert.EqualInt(0, SHORT(VG.records - r0), "вид без хранилища в пачку не пишет");
		UnitAssert.EqualInt(0, VG.Pending(), "пачка пуста")
	END TestKindWithoutStoreDoesNotJournal;

	PROCEDURE TestPassivateSelfAfterHandler*;
	(* Passivate(self) из обработчика: выгрузка после письма, снимок с его изменениями *)
		VAR a: VG.Id; s: Acc; m: PassMe;
	BEGIN
		NewId(sn, a); Send(a, 1);
		UnitAssert.True(VG.Tell(a, m), "PassMe"); Drain;
		UnitAssert.True(~VG.Active(a), "выгружен");
		State(a, s);
		UnitAssert.EqualInt(101, s.sum, "изменения после Passivate — в снимке");
		NewId(jr, a);
		UnitAssert.True(VG.Tell(a, m), "PassMe"); Drain;
		UnitAssert.True(VG.Active(a), "журнальный — до Flush поднят");
		UnitAssert.True(VG.Flush(), "Flush");
		UnitAssert.True(~VG.Active(a), "после Flush выгружен");
		Crash;
		State(a, s); UnitAssert.EqualInt(100, s.sum, "одно письмо, без удвоения")
	END TestPassivateSelfAfterHandler;

	PROCEDURE TestRequestHoldsPassivation*;
		VAR a, b: VG.Id; m: ReqTo; n: INTEGER; t: LONGINT; s: Acc;
	BEGIN
		NewId(sn, a); NewId(nj, b);	(* nj на Q не отвечает *)
		m.to := b; m.ms := 300; UnitAssert.True(VG.Tell(a, m), "ReqTo"); Drain;
		n := VG.Tick(sn, -1); n := VG.Tick(sn, -1); n := VG.Tick(sn, -1);
		UnitAssert.True(VG.Active(a), "запрос в пути — не выгружен");
		t := Services.Ticks() + 400; WHILE Services.Ticks() < t DO Drain END;
		State(a, s); UnitAssert.EqualInt(-1, s.got, "тайм-аут дошёл до актора, а не в мёртвые");
		n := VG.Tick(sn, -1); n := VG.Tick(sn, -1); n := VG.Tick(sn, -1); n := VG.Tick(sn, -1);
		UnitAssert.True(~VG.Active(a), "после срока выгружается")
	END TestRequestHoldsPassivation;

	PROCEDURE TestJournalOverActorJournal*;
	(* те же пачки — событиями ActorJournal (память); Trim — снимок потока *)
		VAR jl: VJ.JournalLog; seq: LONGINT; b: ARRAY 32 OF BYTE; c: Collect; i: INTEGER;
	BEGIN
		jl := VJ.NewJournalLog(ActorJournal.NewMem(), "vgrain");
		FOR i := 0 TO 31 DO b[i] := SHORT(SHORT(i)) END;
		UnitAssert.True(jl.Append(b, 10, seq), "1"); UnitAssert.True(seq = 1, "номер 1");
		UnitAssert.True(jl.Append(b, 20, seq), "2"); UnitAssert.True(jl.Append(b, 30, seq), "3");
		UnitAssert.True(seq = 3, "номер 3");
		NEW(c); UnitAssert.True(jl.Read(c), "Read"); UnitAssert.EqualInt(3, c.n, "три записи");
		UnitAssert.EqualInt(20, c.lens[1], "длина второй");
		UnitAssert.True(jl.Trim(2), "Trim");
		NEW(c); UnitAssert.True(jl.Read(c), "Read"); UnitAssert.EqualInt(1, c.n, "после Trim одна");
		UnitAssert.True(c.seqs[0] = 3, "это третья")
	END TestJournalOverActorJournal;

	(* --- файлы --------------------------------------------------------------------- *)

	PROCEDURE TestFileLogSurvivesReopenAndTornTail*;
		VAR l: VJ.FileLog; res: INTEGER; b: ARRAY 100 OF BYTE; seq: LONGINT; c: Collect;
	BEGIN
		VJ.Remove(lp2); l := VJ.OpenLog(lp2, res); UnitAssert.EqualInt(VJ.ok, res, "открыт");
		UnitAssert.True(l.Append(b, 40, seq) & l.Append(b, 48, seq) & l.Append(b, 56, seq), "три записи");
		l.Close;
		Spoil(lp2, 3, 77);	(* порча последней записи *)
		l := VJ.OpenLog(lp2, res); UnitAssert.EqualInt(VJ.ok, res, "открыт снова");
		NEW(c); UnitAssert.True(l.Read(c), "Read");
		UnitAssert.EqualInt(2, c.n, "испорченная последняя отброшена");
		UnitAssert.True(l.Append(b, 70, seq) & (seq = 3), "новая ложится третьей");
		UnitAssert.True(l.Trim(2), "Trim");
		l.Close; l := VJ.OpenLog(lp2, res);
		UnitAssert.True(l.Append(b, 10, seq), "после Trim");
		UnitAssert.True(seq = 4, "номера продолжаются после Trim и переоткрытия");
		NEW(c); UnitAssert.True(l.Read(c), "Read");
		UnitAssert.True(l.base = 2, "основание 2");
		UnitAssert.EqualInt(3, SHORT(c.seqs[0]), "первая после основания — 3");
		UnitAssert.EqualInt(2, c.n, "после основания 2 — записи 3 и 4");
		l.Close; VJ.Remove(lp2)
	END TestFileLogSurvivesReopenAndTornTail;

	PROCEDURE TestFileLogHugeLength*;
	(* длина записи около MAX(INTEGER): head + Pad(len) переполнялось, проверка pos + n > flen проходила —
	   Sum читал 2 Гб за буфером *)
		VAR l: VJ.FileLog; res, fd: INTEGER; b: ARRAY 100 OF BYTE; seq: LONGINT; c: Collect; x: INTEGER;
	BEGIN
		VJ.Remove(lp2); l := VJ.OpenLog(lp2, res); UnitAssert.EqualInt(VJ.ok, res, "открыт");
		UnitAssert.True(l.Append(b, 40, seq) & l.Append(b, 48, seq) & l.Append(b, 56, seq), "три записи");
		l.Close;
		fd := Os.hook.FOpen(lp2, FALSE); UnitAssert.True(fd >= 0, "файл открыт");
		x := MAX(INTEGER) - 3;	(* поле длины третьей записи: 24 + (24 + 40) + (24 + 48) + 4 *)
		UnitAssert.True(Os.hook.FWriteAt(fd, 164, SYSTEM.ADR(x), 4), "длина записана");
		Os.hook.FClose(fd);
		l := VJ.OpenLog(lp2, res); UnitAssert.EqualInt(VJ.ok, res, "открыт снова");
		NEW(c); UnitAssert.True(l.Read(c), "Read");
		UnitAssert.EqualInt(2, c.n, "запись с огромной длиной отброшена");
		l.Close; VJ.Remove(lp2)
	END TestFileLogHugeLength;

	PROCEDURE TestFileStoreHugeLength*;
	(* то же для хранилища: длина первой записи около MAX(INTEGER) *)
		VAR st: VJ.FileStore; res, fd, kn, x: INTEGER; b: ARRAY 64 OF BYTE;
	BEGIN
		VJ.Remove(sp2); st := VJ.OpenStore(sp2, res); UnitAssert.EqualInt(VJ.ok, res, "открыто");
		kn := st.TypeNo("k"); UnitAssert.True(st.Put(kn, 1, b, 8), "Put"); st.Close;
		fd := Os.hook.FOpen(sp2, FALSE); UnitAssert.True(fd >= 0, "файл открыт");
		x := MAX(INTEGER) - 3; UnitAssert.True(Os.hook.FWriteAt(fd, 8, SYSTEM.ADR(x), 4), "длина записана");
		Os.hook.FClose(fd);
		st := VJ.OpenStore(sp2, res);
		UnitAssert.EqualInt(0, st.count, "запись с огромной длиной отброшена");
		st.Close; VJ.Remove(sp2)
	END TestFileStoreHugeLength;

	PROCEDURE TestFileStoreReopenDeleteCompact*;
		VAR st: VJ.FileStore; res, len, i, x, kn: INTEGER; b: ARRAY 64 OF BYTE; g: LONGINT;
	BEGIN
		VJ.Remove(sp2); st := VJ.OpenStore(sp2, res); UnitAssert.EqualInt(VJ.ok, res, "открыто");
		kn := st.TypeNo("k"); st.minGarbage := 0;
		FOR i := 1 TO 100 DO SYSTEM.PUT(SYSTEM.ADR(b[0]), i); UnitAssert.True(st.Put(kn, i, b, 8), "Put") END;
		FOR i := 1 TO 100 DO SYSTEM.PUT(SYSTEM.ADR(b[0]), 1000 + i); UnitAssert.True(st.Put(kn, i, b, 8), "Put 2") END;
		st.Delete(kn, 5);
		UnitAssert.True(st.garbage > 0, "брошенные байты считаются");
		st.Close; st := VJ.OpenStore(sp2, res); st.minGarbage := 0;
		UnitAssert.EqualInt(kn, st.TypeNo("k"), "словарь имён пережил переоткрытие");
		UnitAssert.True(~st.Get(kn, 5, b, len), "удалённая запись не вернулась");
		UnitAssert.True(st.Get(kn, 7, b, len), "запись 7"); SYSTEM.GET(SYSTEM.ADR(b[0]), x);
		UnitAssert.EqualInt(1007, x, "последняя версия");
		g := st.size;
		UnitAssert.True(st.Compact(), "Compact");
		UnitAssert.True((st.garbage = 0) & (st.size < g), "файл короче");
		st.Close; st := VJ.OpenStore(sp2, res);
		UnitAssert.EqualInt(99, st.count, "живых 99");
		UnitAssert.True(st.Get(kn, 100, b, len), "запись 100"); SYSTEM.GET(SYSTEM.ADR(b[0]), x);
		UnitAssert.EqualInt(1100, x, "после Compact");
		SYSTEM.PUT(SYSTEM.ADR(b[0]), 5555); UnitAssert.True(st.Put(kn, 100, b, 8), "Put 3");
		st.Close;
		Spoil(sp2, 30, 1);	(* порча последней записи *)
		st := VJ.OpenStore(sp2, res); UnitAssert.EqualInt(VJ.ok, res, "открыто");
		UnitAssert.True(st.Get(kn, 100, b, len), "запись 100"); SYSTEM.GET(SYSTEM.ADR(b[0]), x);
		UnitAssert.EqualInt(1100, x, "испорченная запись отброшена, прежняя версия");
		st.Close; VJ.Remove(sp2)
	END TestFileStoreReopenDeleteCompact;

	PROCEDURE TestMemStoreCompactKeepsRecords*;
		VAR st: VG.MemStore; i, j, len, x: INTEGER; b: ARRAY 256 OF BYTE; good: BOOLEAN;
	BEGIN
		st := VG.NewMemStore();
		FOR j := 1 TO 3 DO
			FOR i := 1 TO 5000 DO SYSTEM.PUT(SYSTEM.ADR(b[0]), i * j); UnitAssert.True(st.Put(1, i, b, 8 * j + 8), "Put") END
		END;
		FOR i := 1 TO 5000 BY 2 DO st.Delete(1, i) END;
		UnitAssert.True(st.garbage > 0, "брошено");
		UnitAssert.True(st.Compact(), "Compact");
		UnitAssert.True(st.garbage = 0, "убрано");
		good := TRUE;
		FOR i := 2 TO 5000 BY 2 DO
			IF ~st.Get(1, i, b, len) THEN good := FALSE ELSE SYSTEM.GET(SYSTEM.ADR(b[0]), x); IF x # 3 * i THEN good := FALSE END END
		END;
		UnitAssert.True(good, "живые записи на месте после Compact");
		UnitAssert.True(st.Put(1, 2, b, 200), "Put после Compact")
	END TestMemStoreCompactKeepsRecords;

	PROCEDURE Fill (st: VG.Store; kn, n: INTEGER);
	(* n ключей двух видов, разбросанных по всему диапазону: десятки делений кусков таблицы *)
		VAR i: INTEGER; b: ARRAY 16 OF BYTE; key: LONGINT;
	BEGIN
		FOR i := 0 TO n - 1 DO
			key := LONG(i) * 4099 + i MOD 5; SYSTEM.PUT(SYSTEM.ADR(b[0]), i);
			UnitAssert.True(st.Put(kn + i MOD 2, key, b, 8), "Put")
		END
	END Fill;

	PROCEDURE Check (st: VG.Store; kn, n, step: INTEGER; deleted: BOOLEAN);
	(* ключи i с i MOD step = 0 удалены (deleted), остальные на месте со своим значением; обход Next
	   видит ровно живые *)
		VAR i, x, len, pos, seen, want, bad: INTEGER; b: ARRAY 16 OF BYTE; key: LONGINT; kd: INTEGER; live: BOOLEAN;
	BEGIN
		bad := 0; want := 0;
		FOR i := 0 TO n - 1 DO
			key := LONG(i) * 4099 + i MOD 5; live := ~deleted OR (i MOD step # 0);
			IF st.Get(kn + i MOD 2, key, b, len) # live THEN INC(bad)
			ELSIF live THEN
				INC(want); SYSTEM.GET(SYSTEM.ADR(b[0]), x); IF (len # 8) OR (x # i) THEN INC(bad) END
			END
		END;
		UnitAssert.EqualInt(0, bad, "все ключи на месте со своими значениями, удалённых нет");
		seen := 0;
		FOR kd := kn TO kn + 1 DO
			pos := 0; WHILE st.Next(kd, pos, key) DO INC(seen) END
		END;
		UnitAssert.EqualInt(want, seen, "обход видит ровно живые ключи")
	END Check;

	PROCEDURE TestMemStoreGrowsByChunks*;
	(* 60 000 ключей: десятки делений кусков (расширяемое хеширование, ADR 0059); удаление
	   каждого третьего сдвигом назад не теряет остальные; Compact и повторная вставка *)
		CONST n = 60000;
		VAR st: VG.MemStore; i, len: INTEGER; b: ARRAY 16 OF BYTE; key: LONGINT;
	BEGIN
		st := VG.NewMemStore();
		Fill(st, 1, n);
		UnitAssert.EqualInt(n, st.count, "число записей");
		Check(st, 1, n, 3, FALSE);
		FOR i := 0 TO n - 1 BY 3 DO st.Delete(1 + i MOD 2, LONG(i) * 4099 + i MOD 5) END;
		Check(st, 1, n, 3, TRUE);
		UnitAssert.True(st.Compact(), "Compact");
		Check(st, 1, n, 3, TRUE);
		FOR i := 0 TO n - 1 BY 3 DO key := LONG(i) * 4099 + i MOD 5; SYSTEM.PUT(SYSTEM.ADR(b[0]), i); UnitAssert.True(st.Put(1 + i MOD 2, key, b, 8), "Put снова") END;
		Check(st, 1, n, 3, FALSE);
		UnitAssert.True(~st.Get(3, 0, b, len), "чужой вид не находится")
	END TestMemStoreGrowsByChunks;

	PROCEDURE TestFileStoreGrowsByChunks*;
	(* то же для указателя FileStore, и ещё: переоткрытие строит указатель заново, Compact
	   переносит смещения *)
		CONST n = 60000;
		VAR st: VJ.FileStore; res, i, kn: INTEGER;
	BEGIN
		VJ.Remove(sp2); st := VJ.OpenStore(sp2, res); UnitAssert.EqualInt(VJ.ok, res, "открыто");
		kn := st.TypeNo("k"); st.minGarbage := 0;
		Fill(st, kn, n);
		UnitAssert.EqualInt(n, st.count, "число записей");
		Check(st, kn, n, 3, FALSE);
		FOR i := 0 TO n - 1 BY 3 DO st.Delete(kn + i MOD 2, LONG(i) * 4099 + i MOD 5) END;
		Check(st, kn, n, 3, TRUE);
		st.Close; st := VJ.OpenStore(sp2, res); st.minGarbage := 0;
		UnitAssert.EqualInt(n - (n + 2) DIV 3, st.count, "после переоткрытия живых столько же");
		Check(st, kn, n, 3, TRUE);
		UnitAssert.True(st.Compact(), "Compact");
		Check(st, kn, n, 3, TRUE);
		st.Close; VJ.Remove(sp2)
	END TestFileStoreGrowsByChunks;

	(* --- выделения ------------------------------------------------------------------ *)

	PROCEDURE TestProcNoAllocationsWithJournal*;
	(* 10 000 ключей журнального вида, письма и Flush в файл: ни одного объекта кучи *)
		CONST n = 10000;
		VAR ids: POINTER TO ARRAY OF VG.Id; i, j: INTEGER; a0, a1: LONGINT; m: Add; ok: BOOLEAN; s: ARRAY 24 OF CHAR;
	BEGIN
		NEW(ids, n);
		FOR i := 0 TO n - 1 DO NewId(jr, ids[i]) END;
		m.x := 1;
		FOR j := 0 TO 11 DO
			IF j = 2 THEN a0 := Kernel.AllocCount() END;
			FOR i := 0 TO n - 1 DO ok := VG.Tell(ids[i], m) END;
			Drain; ok := VG.Flush()
		END;
		a1 := Kernel.AllocCount();
		Strings.IntToString(a1 - a0, s); Console.WriteStr("VJournal allocs="); Console.WriteStr(s); Console.WriteLn;
		UnitAssert.True(VG.records >= 12 * n, "письма в пачках");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "ноль выделений на 100 тысяч писем в журнал")
	END TestProcNoAllocationsWithJournal;

END Actor_devVJournal.

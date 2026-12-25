MODULE Actor_devVPersist;
(** Тесты персистентного актора ActorVPersist (ADR 0105) и журналов ActorJournal, ActorFileJournal,
	ActorKvJournal: события и снимки, восстановление, конфликт версий потока, трапы вокруг записи,
	повтор команды, читатель, свежесть, журнал с ответом позже (Slow), оборванный хвост файла, фиксация
	пачкой в Kv. Прежний набор Actor_devPersist (ADR 0091) перенесён сценарий в сценарий.

	Счёт — корневой актор вида «account»: любой трап (кроме decodeTrap, где стратегия stop) надзор
	перезапускает, и счёт перечитывает журнал. Команды — Tell; состояние читается ActorV.With. Выполняет
	последовательный исполнитель (Run): время не участвует. SYSTEM — чтобы портить файлы и читать переменную
	среды PERSIST_MUT (порча ActorVPersist.mutations). *)

	IMPORT Kernel, Strings, Services, Tasks, Files, Os, CasStore, ActorV, ActorJournal, VP := ActorVPersist,
		ActorFileJournal, KvStore, KvDb, KvFault, KvLin, ActorKvJournal, UnitAssert;

	CONST
		stream = "bank/acct";
		maxOps = 8;	(* помнятся последние maxOps номеров операций *)

		(* команды *)
		slow = 1;

	TYPE
		(* события и снимок: без указателей, поле LONGINT — после заполнителя (раскладка i386 = amd64) *)
		Deposited = RECORD (VP.Event) sum: INTEGER END;
		Withdrawn = RECORD (VP.Event) sum, pad: INTEGER; op: LONGINT END;
		AccSnap = RECORD (VP.Event) balance, nOps: INTEGER; ops: ARRAY maxOps OF LONGINT END;
		Pointed = RECORD (VP.Event) p: POINTER TO ARRAY OF INTEGER END;
		(* прежние типы вклада (ADR 0130): V0 — рубли, V1 — копейки; нынешний Deposited — тоже копейки; Cyc* — цикл переводов *)
		DepositedV0 = RECORD (VP.Event) rub: INTEGER END;
		DepositedV1 = RECORD (VP.Event) kop: INTEGER END;
		CycA = RECORD (VP.Event) x: INTEGER END;
		CycB = RECORD (VP.Event) x: INTEGER END;

		(* команды *)
		Deposit = RECORD (ActorV.Msg) sum, boomBefore, boomAfter, answer: INTEGER END;
		Withdraw = RECORD (ActorV.Msg) sum, pad: INTEGER; op: LONGINT END;
		Snap = RECORD (ActorV.Msg) END;
		Fwd = RECORD (ActorV.Msg) to: ActorV.Ref; sum, pad: INTEGER; op: LONGINT END;
		Answer = RECORD (ActorV.Msg) bal: INTEGER END;	

		Account = RECORD (VP.State)
			balance: INTEGER;
			ops: ARRAY maxOps OF LONGINT; nOps: INTEGER
		END;

		Clerk = RECORD (ActorV.State) END;	(* пересылает Withdraw счёту от своего имени *)
		Taker = RECORD (ActorV.State) got, bal: INTEGER END;	(* принимает ответы Answer *)

		GetBal = RECORD (ActorV.Visitor) bal, seq: INTEGER; checked, recovering: BOOLEAN END;
		GetTaker = RECORD (ActorV.Visitor) got, bal: INTEGER END;

		Sum = POINTER TO RECORD (VP.Visitor)
			deposits, withdrawals, events: INTEGER;
			lastSeq, lastCause: LONGINT; author: ActorJournal.Name; time: LONGINT
		END;

		Raw = POINTER TO RECORD (ActorJournal.Sink) n: INTEGER END;

		(* журнал с ответом позже: пока hold, запросы копятся; Release отвечает на них по порядку *)
		Op = RECORD
			kind: INTEGER;
			stream: ActorJournal.Name; expected: LONGINT; m: ActorJournal.Meta;
			body: ActorJournal.Bytes; len: INTEGER;
			r: ActorJournal.Request
		END;
		Slow = POINTER TO RECORD (ActorJournal.Journal)
			in: ActorJournal.Journal;
			hold: BOOLEAN;
			ops: ARRAY 64 OF Op; n: INTEGER
		END;

		(* хранилище, считающее Sync; страницы — в KvFault *)
		Counted = POINTER TO RECORD (KvStore.Store) s: KvFault.Store; syncs: INTEGER END;
		Writer = POINTER TO RECORD (Tasks.Task) name: ARRAY 8 OF CHAR; n: INTEGER; res: INTEGER END;

	VAR
		account, clerk, taker: ActorV.Kind;
		sampleAcc: Account; sampleClerk: Clerk; sampleTaker: Taker;
		jr: ActorJournal.Journal;
		snaps: CasStore.Store;
		snapEvery: INTEGER; fresh: BOOLEAN;
		acct: ActorV.Ref;
		replays, applied, restores, handled, persisted, reason, firstMsg: INTEGER;
		writersDone, staleFor: INTEGER;
		dir: ARRAY 256 OF CHAR;
		mut: INTEGER;

	(* --- обвязка ---------------------------------------------------------- *)

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		n := ActorV.Run(-1)
	END Drain;

	PROCEDURE Hook (ev: INTEGER; IN to, from: ActorV.Ref; mtype, x: INTEGER);
	BEGIN
		IF ev = ActorV.evTrap THEN reason := x END
	END Hook;

	PROCEDURE Until (VAR flag: BOOLEAN; ms: LONGINT): BOOLEAN;
		VAR t: LONGINT;
	BEGIN
		t := Kernel.Time();
		WHILE ~flag & (Kernel.Time() - t <= ms) DO Services.actionHook.Step END;
		RETURN flag
	END Until;

	PROCEDURE UntilInt (VAR x: INTEGER; want: INTEGER; ms: LONGINT): BOOLEAN;
		VAR t: LONGINT;
	BEGIN
		t := Kernel.Time();
		WHILE (x < want) & (Kernel.Time() - t <= ms) DO Services.actionHook.Step END;
		RETURN x >= want
	END UntilInt;

	(* --- счёт ------------------------------------------------------------- *)

	PROCEDURE (VAR a: Account) Done (op: LONGINT): BOOLEAN, NEW;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < MIN(a.nOps, maxOps)) & (a.ops[i] # op) DO INC(i) END;
		RETURN i < MIN(a.nOps, maxOps)
	END Done;

	PROCEDURE (VAR a: Account) Apply (IN e: VP.Event; IN m: ActorJournal.Meta);
	BEGIN
		INC(applied);
		WITH e: Deposited DO INC(a.balance, e.sum)
		| e: Withdrawn DO
			DEC(a.balance, e.sum);
			a.ops[a.nOps MOD maxOps] := e.op; INC(a.nOps)	(* отсечение: новый номер вытесняет самый старый *)
		ELSE
		END
	END Apply;

	PROCEDURE (VAR a: Account) Snapshot (VAR f: VP.Frame);
		VAR s: AccSnap; i: INTEGER; ok: BOOLEAN;
	BEGIN
		s.balance := a.balance; s.nOps := a.nOps;
		FOR i := 0 TO MIN(a.nOps, maxOps) - 1 DO s.ops[i] := a.ops[i] END;
		ok := VP.Put(f, s)
	END Snapshot;

	PROCEDURE (VAR a: Account) Restore (IN e: VP.Event);
		VAR i: INTEGER;
	BEGIN
		INC(restores);
		WITH e: AccSnap DO
			a.balance := e.balance; a.nOps := e.nOps;
			FOR i := 0 TO MIN(a.nOps, maxOps) - 1 DO a.ops[i] := e.ops[i] END
		ELSE
		END
	END Restore;

	PROCEDURE (VAR a: Account) Persisted (IN self: ActorV.Ref; IN e: VP.Event; IN m: ActorJournal.Meta;
		IN o: VP.Origin);
		VAR b: Answer; ok: BOOLEAN;
	BEGIN
		INC(persisted);
		WITH e: Deposited DO
			IF o.from.kind # 0 THEN b.bal := a.balance; ok := VP.Reply(self, o, b) END
		ELSE
		END
	END Persisted;

	PROCEDURE (VAR a: Account) Handle (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR w: Withdrawn; d: Deposited; b: Answer; ok: BOOLEAN;
	BEGIN
		IF firstMsg = 0 THEN IF m IS VP.ReplayComplete THEN firstMsg := 1 ELSE firstMsg := 2 END END;
		WITH m: VP.ReplayComplete DO INC(replays)
		| m: Deposit DO
			IF m.boomBefore # 0 THEN HALT(42) END;
			d.sum := m.sum; a.Persist(self, m, d, 0);
			IF m.boomAfter # 0 THEN HALT(42) END
		| m: Withdraw DO
			IF ~a.Done(m.op) THEN	(* повтор той же операции — без второго списания *)
				w.sum := m.sum; w.op := m.op; a.Persist(self, m, w, m.op)
			END
		| m: Snap DO a.SaveSnapshot(self)
		ELSE
		END;
		INC(handled)
	END Handle;

	PROCEDURE (VAR c: Clerk) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR w: Withdraw; ok: BOOLEAN;
	BEGIN
		WITH m: Fwd DO w.sum := m.sum; w.op := m.op; ok := ActorV.Tell(m.to, w)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR t: Taker) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR q: Deposit; ok: BOOLEAN; id: INTEGER;
	BEGIN
		WITH m: Answer DO INC(t.got); t.bal := m.bal
		| m: Deposit DO q := m; q.answer := 1; ok := ActorV.Request(acct, q, 1000, id)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR v: GetBal) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.bal := s(Account).balance; v.seq := SHORT(s(Account).seq);
		v.checked := s(Account).checked; v.recovering := s(Account).recovering
	END Do;

	PROCEDURE (VAR v: GetTaker) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.got := s(Taker).got; v.bal := s(Taker).bal
	END Do;

	PROCEDURE Addr (IN r: ActorV.Ref; OUT s: ARRAY OF CHAR);
	(* «узел.вид.ячейка.поколение», как автор события *)
		VAR t: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(r.node, s); s := s + ".";
		Strings.IntToString(r.kind, t); s := s + t + ".";
		Strings.IntToString(r.i, t); s := s + t + ".";
		Strings.IntToString(r.gen, t); s := s + t
	END Addr;

	PROCEDURE Start (OUT r: ActorV.Ref);
	(* Пост: счёт создан и восстановился (письма ящика разобраны). *)
		VAR none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); replays := 0;
		UnitAssert.True(VP.Spawn(account, none, VP.NewConfig(jr, stream, snapEvery, fresh), r), "актор создан");
		Drain
	END Start;

	PROCEDURE StartBank;
	BEGIN
		Start(acct)
	END StartBank;

	PROCEDURE StartBankNoRun;
		VAR none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); replays := 0;
		UnitAssert.True(VP.Spawn(account, none, VP.NewConfig(jr, stream, snapEvery, fresh), acct), "актор создан")
	END StartBankNoRun;

	PROCEDURE Bal (IN r: ActorV.Ref): INTEGER;
		VAR g: GetBal;
	BEGIN
		Drain;
		UnitAssert.True(ActorV.With(r, g), "актор есть");
		RETURN g.bal
	END Bal;

	PROCEDURE Balance (): INTEGER;
	BEGIN
		RETURN Bal(acct)
	END Balance;

	PROCEDURE Dep (sum: INTEGER; before, after: BOOLEAN);
		VAR d: Deposit;
	BEGIN
		d.sum := sum; d.boomBefore := 0; d.boomAfter := 0; d.answer := 0;
		IF before THEN d.boomBefore := 1 END;
		IF after THEN d.boomAfter := 1 END;
		UnitAssert.True(ActorV.Tell(acct, d), "команда принята")
	END Dep;

	PROCEDURE Wd (sum: INTEGER; op: LONGINT);
		VAR w: Withdraw;
	BEGIN
		w.sum := sum; w.op := op; UnitAssert.True(ActorV.Tell(acct, w), "команда принята")
	END Wd;

	PROCEDURE Restart;
	(* Пост: счёт упал по трапу 42 и восстановлен надзором. *)
	BEGIN
		replays := 0; Dep(0, TRUE, FALSE); Drain;
		UnitAssert.EqualInt(1, replays, "restarted and recovered")
	END Restart;

	PROCEDURE StopBank;
	BEGIN
		IF ActorV.Alive(acct) THEN
			UnitAssert.True(ActorV.Stop(acct), "Stop"); Drain
		END
	END StopBank;

	(* --- журнал: события и читатель ------------------------------------------ *)

	PROCEDURE (s: Sum) Visit (IN e: VP.Event; IN m: ActorJournal.Meta);
	BEGIN
		INC(s.events);
		WITH e: Deposited DO INC(s.deposits, e.sum)
		| e: Withdrawn DO INC(s.withdrawals, e.sum)
		ELSE
		END;
		s.lastSeq := m.seq; s.lastCause := m.cause; s.author := m.author$; s.time := m.time
	END Visit;

	PROCEDURE (r: Raw) Event (IN m: ActorJournal.Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN
		INC(r.n); RETURN TRUE
	END Event;

	PROCEDURE AppendRaw (j: ActorJournal.Journal; IN s: ARRAY OF CHAR; sum: INTEGER; OUT res: INTEGER);
	(* Пост: Deposited(sum) дописано в поток s мимо актора. *)
		VAR d: Deposited;
	BEGIN
		d.sum := sum; VP.Append(j, s, d, "test", res)
	END AppendRaw;

	PROCEDURE ReadSum (j: ActorJournal.Journal; IN s: ARRAY OF CHAR; from: LONGINT; OUT sm: Sum; OUT last: LONGINT;
		OUT res: INTEGER);
	BEGIN
		NEW(sm); VP.Read(j, s, from, sm, last, res)
	END ReadSum;

	(* --- журнал с ответом позже --------------------------------------------------- *)

	PROCEDURE (j: Slow) Last (IN stream: ARRAY OF CHAR): LONGINT;
	BEGIN
		RETURN j.in.Last(stream)
	END Last;

	PROCEDURE (j: Slow) Append (IN stream: ARRAY OF CHAR; expected: LONGINT; IN m: ActorJournal.Meta;
		IN body: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER);
	BEGIN
		j.in.Append(stream, expected, m, body, len, res)
	END Append;

	PROCEDURE (j: Slow) Read (IN stream: ARRAY OF CHAR; from: LONGINT; s: ActorJournal.Sink; OUT res: INTEGER);
	BEGIN
		j.in.Read(stream, from, s, res)
	END Read;

	PROCEDURE (j: Slow) SaveSnapshot (IN stream: ARRAY OF CHAR; seq: LONGINT; IN data: ARRAY OF BYTE; len: INTEGER;
		OUT res: INTEGER);
	BEGIN
		j.in.SaveSnapshot(stream, seq, data, len, res)
	END SaveSnapshot;

	PROCEDURE (j: Slow) LoadSnapshot (IN stream: ARRAY OF CHAR; OUT seq: LONGINT; OUT data: ActorJournal.Bytes;
		OUT len: INTEGER; OUT res: INTEGER);
	BEGIN
		j.in.LoadSnapshot(stream, seq, data, len, res)
	END LoadSnapshot;

	PROCEDURE (j: Slow) Defer (kind: INTEGER; IN stream: ARRAY OF CHAR; expected: LONGINT; IN m: ActorJournal.Meta;
		IN body: ARRAY OF BYTE; len: INTEGER; r: ActorJournal.Request), NEW;
		VAR i: INTEGER;
	BEGIN
		ASSERT(j.n < LEN(j.ops), 100);
		j.ops[j.n].kind := kind; j.ops[j.n].stream := stream$; j.ops[j.n].expected := expected;
		j.ops[j.n].m := m; j.ops[j.n].r := r; j.ops[j.n].len := len;
		NEW(j.ops[j.n].body, MAX(len, 1)); FOR i := 0 TO len - 1 DO j.ops[j.n].body[i] := body[i] END;
		INC(j.n)
	END Defer;

	PROCEDURE (j: Slow) Submit (IN stream: ARRAY OF CHAR; expected: LONGINT; IN m: ActorJournal.Meta;
		IN body: ARRAY OF BYTE; len: INTEGER; r: ActorJournal.Request);
	BEGIN
		IF j.hold THEN j.Defer(0, stream, expected, m, body, len, r) ELSE j.Submit^(stream, expected, m, body, len, r) END
	END Submit;

	PROCEDURE (j: Slow) SubmitSnapshot (IN stream: ARRAY OF CHAR; seq: LONGINT; IN data: ARRAY OF BYTE; len: INTEGER;
		r: ActorJournal.Request);
		VAR m: ActorJournal.Meta;
	BEGIN
		IF j.hold THEN j.Defer(1, stream, seq, m, data, len, r) ELSE j.SubmitSnapshot^(stream, seq, data, len, r) END
	END SubmitSnapshot;

	PROCEDURE (j: Slow) SubmitLast (IN stream: ARRAY OF CHAR; r: ActorJournal.Request);
		VAR m: ActorJournal.Meta; b: ARRAY 1 OF BYTE;
	BEGIN
		IF j.hold THEN j.Defer(2, stream, 0, m, b, 0, r) ELSE j.SubmitLast^(stream, r) END
	END SubmitLast;

	PROCEDURE (j: Slow) Replay (IN stream: ARRAY OF CHAR; r: ActorJournal.Request);
		VAR m: ActorJournal.Meta; b: ARRAY 1 OF BYTE;
	BEGIN
		IF j.hold THEN j.Defer(3, stream, 0, m, b, 0, r) ELSE j.Replay^(stream, r) END
	END Replay;

	PROCEDURE (j: Slow) Release (cnt: INTEGER), NEW;
	(* Ответить на первые k ждущих запросов по порядку (k < 0 — на все). *)
		VAR i, x: INTEGER; o: Op;
	BEGIN
		i := 0;
		WHILE (i < j.n) & ((cnt < 0) OR (i < cnt)) DO
			o := j.ops[i];
			CASE o.kind OF
			| 0: j.Submit^(o.stream, o.expected, o.m, o.body^, o.len, o.r)
			| 1: j.SubmitSnapshot^(o.stream, o.expected, o.body^, o.len, o.r)
			| 2: j.SubmitLast^(o.stream, o.r)
			| 3: j.Replay^(o.stream, o.r)
			END;
			INC(i)
		END;
		FOR x := i TO j.n - 1 DO j.ops[x - i] := j.ops[x] END;
		DEC(j.n, i)
	END Release;

	PROCEDURE NewSlow (): Slow;
		VAR j: Slow;
	BEGIN
		NEW(j); j.in := ActorJournal.NewMem(); RETURN j
	END NewSlow;

	(* --- фикстуры --------------------------------------------------------- *)

	PROCEDURE Setup*;
		VAR res: INTEGER; n: LONGINT;
	BEGIN
		Drain;
		jr := ActorJournal.NewMem(); snaps := CasStore.NewMem(); snapEvery := 0; fresh := FALSE;
		ActorV.Clear(acct);
		replays := 0; applied := 0; restores := 0; handled := 0; persisted := 0; reason := 0; firstMsg := 0;
		staleFor := 0;
		n := Os.hook.EnvInt("PERSIST_MUT");
		IF n >= 0 THEN VP.mutations := {SHORT(n)} ELSE VP.mutations := {} END;
		IF account = NIL THEN
			ActorV.RegisterKind(sampleAcc, account, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterKind(sampleClerk, clerk, res); ASSERT(res = ActorV.ok, 101);
			ActorV.RegisterKind(sampleTaker, taker, res); ASSERT(res = ActorV.ok, 102)
		END;
		ActorV.SetRootStrategy(ActorV.restart, 1000); ActorV.SetRootBackoff(0, 0, 1, 0);
		ActorV.SetDebugHook(Hook);
		Os.hook.TempDir(dir)
	END Setup;

	PROCEDURE Teardown*;
		VAR none: ActorV.Ref;
	BEGIN
		Drain;
		IF ActorV.Alive(acct) THEN IF ActorV.Stop(acct) THEN END END;
		Drain;
		ActorV.SetDebugHook(NIL); VP.mutations := {};
		IF jr # NIL THEN jr.Close; jr := NIL END
	END Teardown;

	(* --- журнал и кадр ------------------------------------------------------ *)

	PROCEDURE TestAppendConflictWritesNothing*;
		VAR res: INTEGER; m: ActorJournal.Meta; r: Raw; d: Deposited; f: VP.Frame; ok: BOOLEAN;
	BEGIN
		AppendRaw(jr, "s", 1, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "first append");
		d.sum := 2; ok := VP.Put(f, d);
		UnitAssert.True(ok & (f.len > 0), "кадр");
		m.seq := 1; m.author := "other";
		jr.Append("s", 0, m, f.b, f.len, res);	(* ожидали пустой поток *)
		UnitAssert.EqualInt(ActorJournal.conflict, res, "stale expected gives conflict");
		UnitAssert.EqualInt(1, SHORT(jr.Last("s")), "nothing written on conflict");
		NEW(r); jr.Read("s", 1, r, res);
		UnitAssert.EqualInt(1, r.n, "one event in the stream")
	END TestAppendConflictWritesNothing;

	PROCEDURE TestFrameRoundTrip*;
		VAR w: Withdrawn; res: INTEGER; sm: Sum; last: LONGINT;
	BEGIN
		w.sum := 7; w.op := 123456789012; VP.Append(jr, "r", w, "t", res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "append");
		ReadSum(jr, "r", 1, sm, last, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "read");
		UnitAssert.EqualInt(7, sm.withdrawals, "sum");
		UnitAssert.True(sm.lastCause = 0, "cause by Append is 0");
		UnitAssert.EqualInt(1, SHORT(last), "last")
	END TestFrameRoundTrip;

	PROCEDURE TestPointerEventRejected*;
	(* Событие с указателем не кодируется: ни Put, ни Persist (трап encodeTrap — отказ актора). *)
		VAR p: Pointed; f: VP.Frame;
	BEGIN
		NEW(p.p, 1);
		UnitAssert.True(~VP.Put(f, p), "указатель в событии отвергнут");
		UnitAssert.EqualInt(0, f.len, "кадр пуст")
	END TestPointerEventRejected;

	PROCEDURE Rename (VAR d: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	(* Пост: в кадре имя типа "Deposited" заменено на "Depositex" (знаки — по два байта). *)
		VAR i, k: INTEGER; pat: ARRAY 16 OF CHAR; ok: BOOLEAN;
	BEGIN
		pat := "Deposited";
		FOR i := 0 TO len - 18 DO
			ok := TRUE;
			FOR k := 0 TO 8 DO IF (d[i + 2 * k] # SHORT(ORD(pat[k]))) OR (d[i + 2 * k + 1] # 0) THEN ok := FALSE END END;
			IF ok THEN d[i + 16] := SHORT(ORD("x")); RETURN TRUE END
		END;
		RETURN FALSE
	END Rename;

	PROCEDURE TestUnknownEventType*;
		VAR f: VP.Frame; d: Deposited; res: INTEGER; sm: Sum; last: LONGINT; m: ActorJournal.Meta; a: ActorV.Ref;
			ok: BOOLEAN;
	BEGIN
		d.sum := 7; ok := VP.Put(f, d);
		UnitAssert.True(Rename(f.b, f.len), "type name found in the frame");
		m.seq := 1; m.author := "test";
		jr.Append(stream, 0, m, f.b, f.len, res);
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(ActorJournal.corrupt, res, "reader reports an unreadable frame");
		UnitAssert.EqualInt(0, SHORT(last), "nothing read");
		ActorV.SetRootStrategy(ActorV.stop, 0);
		StartBank;
		UnitAssert.True(~ActorV.Alive(acct), "account failed and stopped");
		UnitAssert.EqualInt(VP.decodeTrap, reason, "recovery fails with decodeTrap")
	END TestUnknownEventType;

	(* --- версии кадра (ADR 0125) -------------------------------------------- *)

	PROCEDURE Legacy (IN f: VP.Frame; VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	(* Пост: b — кадр f в прежней раскладке (версия 0): заголовок версии вырезан, len — его длина. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO f.len - 5 DO b[i] := f.b[i + 4] END;
		len := f.len - 4
	END Legacy;

	PROCEDURE SetVersion (VAR b: ARRAY OF BYTE; v: INTEGER);
	(* Пост: в заголовке кадра номер версии v (1..127): целое -v, младший байт первым, дополнение до двух. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT((v > 0) & (v < 128), 20);
		b[0] := SHORT(SHORT(-v));
		FOR i := 1 TO 3 DO b[i] := -1 END
	END SetVersion;

	PROCEDURE TestFrameCarriesVersion*;
		VAR f: VP.Frame; d: Deposited; ok: BOOLEAN; old: ARRAY VP.frameMax OF BYTE; n: INTEGER;
	BEGIN
		d.sum := 3; ok := VP.Put(f, d);
		UnitAssert.True(ok, "кадр");
		UnitAssert.EqualInt(VP.frameVersion, VP.FrameVersion(f.b, f.len), "версия в кадре — текущая");
		Legacy(f, old, n);
		UnitAssert.EqualInt(0, VP.FrameVersion(old, n), "кадр без заголовка — версия 0");
		UnitAssert.EqualInt(-1, VP.FrameVersion(f.b, 2), "короче заголовка")
	END TestFrameCarriesVersion;

	PROCEDURE TestLegacyFrameStillReads*;
	(* Кадр версии 0 (журнал, записанный до версий) читается читателем и восстанавливает актор. *)
		VAR f: VP.Frame; d: Deposited; ok: BOOLEAN; m: ActorJournal.Meta; res, n: INTEGER; sm: Sum; last: LONGINT;
			old: ARRAY VP.frameMax OF BYTE;
	BEGIN
		d.sum := 7; ok := VP.Put(f, d); Legacy(f, old, n);
		m.seq := 1; m.author := "test";
		jr.Append(stream, 0, m, old, n, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "append");
		d.sum := 5; ok := VP.Put(f, d);
		m.seq := 2; jr.Append(stream, 1, m, f.b, f.len, res);
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "читатель: старый и новый кадры вперемешку");
		UnitAssert.EqualInt(12, sm.deposits, "сумма обоих");
		StartBank;
		UnitAssert.EqualInt(12, Balance(), "актор восстановился из смешанного журнала")
	END TestLegacyFrameStillReads;

	PROCEDURE TestUnknownFrameVersion*;
	(* Кадр версии новее известной отвергается с причиной «версия»; номер версии доступен. *)
		VAR f: VP.Frame; d: Deposited; ok: BOOLEAN; m: ActorJournal.Meta; res: INTEGER; sm: Sum; last: LONGINT;
			text: ARRAY 100 OF CHAR;
	BEGIN
		d.sum := 7; ok := VP.Put(f, d); SetVersion(f.b, VP.frameVersion + 98);
		m.seq := 1; m.author := "test";
		jr.Append(stream, 0, m, f.b, f.len, res);
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(ActorJournal.corrupt, res, "читатель отказал");
		UnitAssert.EqualInt(VP.whyVersion, VP.lastWhy, "причина — версия кадра");
		UnitAssert.EqualInt(VP.frameVersion + 98, VP.lastBadVersion, "названа версия кадра");
		VP.Why(VP.lastWhy, text);
		UnitAssert.True(text # "", "причина словами");
		UnitAssert.EqualInt(0, SHORT(last), "ничего не прочитано");
		ActorV.SetRootStrategy(ActorV.stop, 0);
		StartBank;
		UnitAssert.True(~ActorV.Alive(acct), "актор не поднялся");
		UnitAssert.EqualInt(VP.decodeTrap, reason, "восстановление — decodeTrap")
	END TestUnknownFrameVersion;

	PROCEDURE TestUnknownTypeHasOwnReason*;
		VAR f: VP.Frame; d: Deposited; ok: BOOLEAN; m: ActorJournal.Meta; res: INTEGER; sm: Sum; last: LONGINT;
	BEGIN
		d.sum := 7; ok := VP.Put(f, d);
		UnitAssert.True(Rename(f.b, f.len), "имя");
		m.seq := 1; m.author := "test"; jr.Append(stream, 0, m, f.b, f.len, res);
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(VP.whyType, VP.lastWhy, "причина — тип, а не версия")
	END TestUnknownTypeHasOwnReason;

	(* --- версии типов событий (ADR 0130) ----------------------------------- *)

	PROCEDURE UpV0 (IN old: VP.Event; VAR new: VP.Event): BOOLEAN;
	BEGIN
		WITH old: DepositedV0 DO
			WITH new: DepositedV1 DO
				IF old.rub < 0 THEN RETURN FALSE END;
				new.kop := old.rub * 100; RETURN TRUE
			END
		END;
		RETURN FALSE
	END UpV0;

	PROCEDURE UpV1 (IN old: VP.Event; VAR new: VP.Event): BOOLEAN;
	BEGIN
		WITH old: DepositedV1 DO
			WITH new: Deposited DO new.sum := old.kop; RETURN TRUE END
		END;
		RETURN FALSE
	END UpV1;

	PROCEDURE UpCycA (IN old: VP.Event; VAR new: VP.Event): BOOLEAN;
	BEGIN
		WITH old: CycA DO WITH new: CycB DO new.x := old.x; RETURN TRUE END END;
		RETURN FALSE
	END UpCycA;

	PROCEDURE UpCycB (IN old: VP.Event; VAR new: VP.Event): BOOLEAN;
	BEGIN
		WITH old: CycB DO WITH new: CycA DO new.x := old.x; RETURN TRUE END END;
		RETURN FALSE
	END UpCycB;

	PROCEDURE Register;
		VAR v0: DepositedV0; v1: DepositedV1; d: Deposited; ca: CycA; cb: CycB; res: INTEGER;
	BEGIN
		VP.Upgrade(v0, v1, UpV0, res); UnitAssert.EqualInt(VP.upOk, res, "перевод V0 -> V1");
		VP.Upgrade(v1, d, UpV1, res); UnitAssert.EqualInt(VP.upOk, res, "перевод V1 -> нынешний");
		VP.Upgrade(ca, cb, UpCycA, res); VP.Upgrade(cb, ca, UpCycB, res)
	END Register;

	PROCEDURE TestUpgradeSingleHop*;
		VAR v1: DepositedV1; d: Deposited; res: INTEGER; sm: Sum; last: LONGINT;
	BEGIN
		Register;
		v1.kop := 250; VP.Append(jr, stream, v1, "test", res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "append V1");
		d.sum := 7; VP.Append(jr, stream, d, "test", res);
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "читатель принял оба кадра");
		UnitAssert.EqualInt(257, sm.deposits, "старый тип прочитан как нынешний");
		UnitAssert.EqualInt(2, sm.events, "два события");
		StartBank;
		UnitAssert.EqualInt(257, Balance(), "актор восстановился: Apply не видел старого типа")
	END TestUpgradeSingleHop;

	PROCEDURE TestUpgradeChain*;
		VAR v0: DepositedV0; v1: DepositedV1; res: INTEGER; sm: Sum; last: LONGINT;
	BEGIN
		Register;
		v0.rub := 5; VP.Append(jr, stream, v0, "test", res);
		v1.kop := 30; VP.Append(jr, stream, v1, "test", res);
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "читатель");
		UnitAssert.EqualInt(530, sm.deposits, "V0 прошёл два перевода: 5 руб = 500 коп, плюс 30");
		StartBank;
		UnitAssert.EqualInt(530, Balance(), "актор из журнала разных версий")
	END TestUpgradeChain;

	PROCEDURE TestUpgradeRefusalHasReason*;
		VAR v0: DepositedV0; res: INTEGER; sm: Sum; last: LONGINT; text: ARRAY 100 OF CHAR;
	BEGIN
		Register;
		v0.rub := -1; VP.Append(jr, stream, v0, "test", res);
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(ActorJournal.corrupt, res, "перевод отказал — кадр не читается");
		UnitAssert.EqualInt(VP.whyUpgrade, VP.lastWhy, "причина — перевод");
		VP.Why(VP.lastWhy, text); UnitAssert.True(text # "", "причина словами");
		ActorV.SetRootStrategy(ActorV.stop, 0);
		StartBank;
		UnitAssert.True(~ActorV.Alive(acct), "актор не поднялся");
		UnitAssert.EqualInt(VP.decodeTrap, reason, "восстановление — decodeTrap")
	END TestUpgradeRefusalHasReason;

	PROCEDURE TestUpgradeCycleRefused*;
		VAR ca: CycA; res: INTEGER; sm: Sum; last: LONGINT;
	BEGIN
		Register;
		ca.x := 1; VP.Append(jr, stream, ca, "test", res);
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(ActorJournal.corrupt, res, "цикл переводов отвергнут");
		UnitAssert.EqualInt(VP.whyUpgrade, VP.lastWhy, "причина — перевод")
	END TestUpgradeCycleRefused;

	PROCEDURE TestUpgradeRegistrationChecks*;
		VAR d: Deposited; res: INTEGER; v0: DepositedV0; v1: DepositedV1;
	BEGIN
		VP.Upgrade(d, d, UpV1, res);
		UnitAssert.EqualInt(VP.upBadType, res, "тип сам в себя не переводится");
		VP.Upgrade(v0, v1, UpV0, res); VP.Upgrade(v0, v1, UpV0, res);
		UnitAssert.EqualInt(VP.upOk, res, "повтор заменяет перевод, а не занимает строку")
	END TestUpgradeRegistrationChecks;

	(* --- восстановление ---------------------------------------------------- *)

	PROCEDURE TestRecoverSameState*;
	BEGIN
		StartBank;
		UnitAssert.EqualInt(1, firstMsg, "ReplayComplete comes first");
		Dep(10, FALSE, FALSE); Dep(20, FALSE, FALSE); Wd(5, 1);
		UnitAssert.EqualInt(25, Balance(), "balance before restart");
		Restart;
		UnitAssert.EqualInt(25, Balance(), "same balance after restart");
		StopBank; StartBank;
		UnitAssert.EqualInt(25, Balance(), "same balance in a new actor")
	END TestRecoverSameState;

	PROCEDURE TestCommandsWaitForReplay*;
	(* Журнал отвечает на Replay позже: письмо, пришедшее во время восстановления, ждёт его конца. *)
		VAR j: Slow; i, res: INTEGER;
	BEGIN
		FOR i := 1 TO 2000 DO AppendRaw(jr, stream, 1, res) END;
		j := NewSlow(); j.in := jr; j.hold := TRUE; jr := j;
		StartBankNoRun; Drain;
		UnitAssert.EqualInt(1, j.n, "Replay ждёт ответа");
		Dep(1, FALSE, FALSE); Drain;	(* письмо приходит во время восстановления *)
		UnitAssert.EqualInt(0, handled, "команда отложена, ReplayComplete не пришёл");
		j.hold := FALSE; j.Release(-1); Drain;
		UnitAssert.EqualInt(1, firstMsg, "ReplayComplete before the command");
		UnitAssert.EqualInt(2001, Balance(), "command saw the recovered state");
		UnitAssert.EqualInt(2001, SHORT(jr.Last(stream)), "команда записана после 2000")
	END TestCommandsWaitForReplay;

	PROCEDURE TestAsyncWriteStashesAndKeepsOrder*;
	(* Запись без ответа: следующие письма откладываются и обрабатываются по порядку после ответа. *)
		VAR j: Slow; sm: Sum; last: LONGINT; res: INTEGER;
	BEGIN
		j := NewSlow(); jr := j;
		StartBank;
		j.hold := TRUE;
		Dep(1, FALSE, FALSE); Dep(2, FALSE, FALSE); Dep(4, FALSE, FALSE); Drain;
		UnitAssert.EqualInt(1, j.n, "одна запись у журнала, остальные письма отложены");
		UnitAssert.EqualInt(2, handled, "ReplayComplete и первая команда; остальные отложены");
		UnitAssert.EqualInt(0, Balance(), "состояние не изменено до ответа");
		j.Release(1); Drain;
		UnitAssert.EqualInt(1, Balance(), "первое событие применено, второе письмо взято");
		UnitAssert.EqualInt(1, j.n, "вторая запись ждёт");
		j.Release(-1); Drain;
		j.Release(-1); Drain;
		UnitAssert.EqualInt(7, Balance(), "все три применены");
		ReadSum(j.in, stream, 1, sm, last, res);
		UnitAssert.EqualInt(3, SHORT(last), "в журнале три события");
		UnitAssert.EqualInt(3, persisted, "Persisted трижды")
	END TestAsyncWriteStashesAndKeepsOrder;

	PROCEDURE TestPersistedRepliesToRequester*;
	(* Ответ на запрос отдаётся в Persisted, после записи, и приходит тому, кто спросил (ActorV.ReplyTo). *)
		VAR j: Slow; t, none: ActorV.Ref; d: Deposit; a: Snap; g: GetTaker; ok: BOOLEAN;
	BEGIN
		j := NewSlow(); jr := j;
		StartBank;
		ActorV.Clear(none); d.sum := 5; d.boomBefore := 0; d.boomAfter := 0; d.answer := 0;
		UnitAssert.True(ActorV.SpawnWith(taker, none, a, NIL, t), "получатель");
		Drain;
		j.hold := TRUE;
		UnitAssert.True(ActorV.Tell(t, d), "получатель спрашивает счёт");
		Drain;
		ok := ActorV.With(t, g);
		UnitAssert.EqualInt(0, g.got, "ответа нет, пока журнал не ответил");
		j.hold := FALSE; j.Release(-1); Drain;
		ok := ActorV.With(t, g);
		UnitAssert.EqualInt(1, g.got, "ответ пришёл после записи");
		UnitAssert.EqualInt(5, g.bal, "ответ видит состояние с событием");
		IF ActorV.Stop(t) THEN END; Drain
	END TestPersistedRepliesToRequester;

	PROCEDURE TestStaleAnswerIgnoredAfterRestart*;
	(* Актор упал с записью без ответа; ответ журнала прежнему воплощению новое не трогает. *)
		VAR j: Slow;
	BEGIN
		j := NewSlow(); jr := j;
		StartBank;
		j.hold := TRUE;
		Dep(5, FALSE, FALSE); Drain;
		UnitAssert.EqualInt(1, j.n, "запись ждёт");
		j.hold := FALSE;
		replays := 0;
		UnitAssert.True(ActorV.Failed(acct), "отказ вне обработчика"); Drain;
		UnitAssert.EqualInt(1, replays, "перезапущен и восстановлен");
		UnitAssert.EqualInt(0, Balance(), "ничего не применено");
		j.Release(-1); Drain;	(* запоздавшая запись прежнего воплощения доходит до журнала, письмо Written — чужое *)
		UnitAssert.EqualInt(0, Balance(), "ответ прежнему воплощению игнорирован");
		UnitAssert.EqualInt(0, persisted, "Persisted не звался")
	END TestStaleAnswerIgnoredAfterRestart;

	PROCEDURE TestSnapshotPlusTailEqualsFull*;
		VAR i, res: INTEGER; sm: Sum; last, seq: LONGINT; d: ActorJournal.Bytes; len: INTEGER;
	BEGIN
		snapEvery := 3; StartBank;
		FOR i := 1 TO 7 DO Dep(i, FALSE, FALSE) END;
		UnitAssert.EqualInt(28, Balance(), "balance");
		jr.LoadSnapshot(stream, seq, d, len, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "snapshot saved");
		UnitAssert.EqualInt(6, SHORT(seq), "snapshot after event 6");
		applied := 0; restores := 0;
		Restart;
		UnitAssert.EqualInt(1, restores, "recovery used the snapshot");
		UnitAssert.EqualInt(1, applied, "only the tail replayed");
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(sm.deposits, Balance(), "snapshot + tail = replay from zero")
	END TestSnapshotPlusTailEqualsFull;

	PROCEDURE TestSnapshotByCommand*;
		VAR s: Snap; res: INTEGER; seq: LONGINT; d: ActorJournal.Bytes; len: INTEGER;
	BEGIN
		StartBank;
		Dep(3, FALSE, FALSE); Dep(4, FALSE, FALSE); Drain;
		UnitAssert.True(ActorV.Tell(acct, s), "Snap"); Drain;
		jr.LoadSnapshot(stream, seq, d, len, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "snapshot saved by command");
		UnitAssert.EqualInt(2, SHORT(seq), "after event 2");
		restores := 0; applied := 0; Restart;
		UnitAssert.EqualInt(7, Balance(), "balance from snapshot");
		UnitAssert.EqualInt(1, restores, "snapshot used");
		UnitAssert.EqualInt(0, applied, "no tail")
	END TestSnapshotByCommand;

	PROCEDURE TestTrapAfterPersistKeepsEvent*;
	BEGIN
		StartBank;
		Dep(10, FALSE, FALSE); Drain;
		replays := 0; Dep(5, FALSE, TRUE); Drain;
		UnitAssert.EqualInt(1, replays, "restarted");
		UnitAssert.EqualInt(42, reason, "failed with the handler's trap");
		UnitAssert.EqualInt(15, Balance(), "event written before the trap survives")
	END TestTrapAfterPersistKeepsEvent;

	PROCEDURE TestTrapBeforePersistLosesEvent*;
	BEGIN
		StartBank;
		Dep(10, FALSE, FALSE); Drain;
		replays := 0; Dep(5, TRUE, FALSE); Drain;
		UnitAssert.EqualInt(1, replays, "restarted");
		UnitAssert.EqualInt(10, Balance(), "no event, no change");
		UnitAssert.EqualInt(1, SHORT(jr.Last(stream)), "journal has one event")
	END TestTrapBeforePersistLosesEvent;

	PROCEDURE TestConflictFailsActor*;
		VAR res: INTEGER;
	BEGIN
		StartBank;
		Dep(10, FALSE, FALSE);
		UnitAssert.EqualInt(10, Balance(), "balance");
		AppendRaw(jr, stream, 100, res);	(* второй писатель *)
		UnitAssert.EqualInt(ActorJournal.ok, res, "foreign append");
		replays := 0; Dep(1, FALSE, FALSE); Drain;
		UnitAssert.EqualInt(1, replays, "restarted after conflict");
		UnitAssert.EqualInt(VP.conflictTrap, reason, "conflict is the failure reason");
		UnitAssert.EqualInt(110, Balance(), "recovery sees the foreign event, the command is not applied");
		UnitAssert.EqualInt(2, SHORT(jr.Last(stream)), "conflicting event not written")
	END TestConflictFailsActor;

	PROCEDURE TestIdempotentRetry*;
		VAR res: INTEGER; sm: Sum; last: LONGINT;
	BEGIN
		StartBank;
		Dep(100, FALSE, FALSE);
		Wd(30, 77); Wd(30, 77);
		UnitAssert.EqualInt(70, Balance(), "withdrawn once");
		Restart;
		Wd(30, 77);
		UnitAssert.EqualInt(70, Balance(), "retry after restart withdraws nothing");
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(30, sm.withdrawals, "one withdrawal event in the journal")
	END TestIdempotentRetry;

	PROCEDURE TestOldOperationsForgotten*;
	(* Таблица повторов помнит последние maxOps номеров: повтор свежей операции не списывает, повтор
	   вытесненной — списывает снова. *)
		VAR i: INTEGER;
	BEGIN
		snapEvery := 3; StartBank;
		Dep(1000, FALSE, FALSE);
		FOR i := 1 TO maxOps + 1 DO Wd(1, i) END;
		UnitAssert.EqualInt(1000 - maxOps - 1, Balance(), "each operation once");
		Restart;
		Wd(1, maxOps + 1);
		UnitAssert.EqualInt(1000 - maxOps - 1, Balance(), "recent retry withdraws nothing");
		Wd(1, 1);
		UnitAssert.EqualInt(1000 - maxOps - 2, Balance(), "forgotten operation withdraws again")
	END TestOldOperationsForgotten;

	PROCEDURE TestReaderCatchesUp*;
		VAR res: INTEGER; sm: Sum; last: LONGINT; x: INTEGER;
	BEGIN
		StartBank;
		Dep(1, FALSE, FALSE); Dep(2, FALSE, FALSE); Dep(3, FALSE, FALSE);
		x := Balance();
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(3, SHORT(last), "reader at 3");
		Dep(4, FALSE, FALSE); Wd(5, 9);
		x := Balance();
		VP.Read(jr, stream, last + 1, sm, last, res);
		UnitAssert.EqualInt(5, SHORT(last), "reader caught up");
		UnitAssert.EqualInt(5, sm.events, "each event seen once");
		UnitAssert.EqualInt(10, sm.deposits, "deposits");
		UnitAssert.EqualInt(5, sm.withdrawals, "withdrawals");
		VP.Read(jr, stream, last + 1, sm, last, res);
		UnitAssert.EqualInt(5, SHORT(last), "nothing new")
	END TestReaderCatchesUp;

	PROCEDURE TestMetadataReadable*;
		VAR res: INTEGER; sm: Sum; last: LONGINT; x: INTEGER; me: ARRAY 64 OF CHAR;
	BEGIN
		StartBank;
		Wd(1, 4242);
		x := Balance();
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(4242, SHORT(sm.lastCause), "cause is the operation number");
		UnitAssert.EqualInt(1, SHORT(sm.lastSeq), "seq");
		UnitAssert.True(sm.time > 20000101000000, "time written");
		UnitAssert.True(sm.author # "", "автор записан");
		Addr(acct, me); UnitAssert.EqualStr(me, sm.author, "автор — сам актор: у команды нет отправителя")
	END TestMetadataReadable;

	PROCEDURE TestAuthorIsSender*;
		VAR res: INTEGER; sm: Sum; last: LONGINT; k, none: ActorV.Ref; f: Fwd; x: INTEGER; me: ARRAY 64 OF CHAR;
	BEGIN
		StartBank;
		ActorV.Clear(none); UnitAssert.True(ActorV.SpawnWith(clerk, none, f, NIL, k), "clerk");
		Drain;
		f.to := acct; f.sum := 1; f.op := 5;
		UnitAssert.True(ActorV.Tell(k, f), "Fwd"); Drain;
		x := Balance();
		ReadSum(jr, stream, 1, sm, last, res);
		Addr(k, me); UnitAssert.EqualStr(me, sm.author, "author is the sender of the command")
	END TestAuthorIsSender;

	(* --- свежесть ----------------------------------------------------------- *)

	PROCEDURE TestFreshSeesForeignEvent*;
	(* fresh: перед письмом актор сверяет seq с последним номером потока и догоняет; без этого (порча
	   mutNoFresh) команда видит старое состояние. *)
		VAR res: INTEGER; w: Withdraw; sm: Sum; last: LONGINT;
	BEGIN
		fresh := TRUE; StartBank;
		Dep(10, FALSE, FALSE);
		UnitAssert.EqualInt(10, Balance(), "balance");
		AppendRaw(jr, stream, 100, res);	(* второй писатель дописал событие 2 *)
		w.sum := 1; w.op := 8; UnitAssert.True(ActorV.Tell(acct, w), "Withdraw");
		UnitAssert.EqualInt(109, Balance(), "актор догнал поток до обработки команды");
		ReadSum(jr, stream, 1, sm, last, res);
		UnitAssert.EqualInt(3, last, "списание записано третьим, без конфликта")
	END TestFreshSeesForeignEvent;

	PROCEDURE TestFreshAsyncJournal*;
	(* fresh на журнале с ответом позже: письмо ждёт и Last, и догона. *)
		VAR j: Slow; res: INTEGER;
	BEGIN
		j := NewSlow(); jr := j; fresh := TRUE;
		StartBank;
		j.hold := TRUE;
		AppendRaw(j.in, stream, 40, res);
		Dep(2, FALSE, FALSE); Drain;
		UnitAssert.EqualInt(1, j.n, "Last ждёт ответа");
		UnitAssert.EqualInt(0, Balance(), "письмо отложено");
		j.Release(-1); Drain;	(* Last -> Replay *)
		j.Release(-1); Drain;	(* Replay -> письмо обработано, запись *)
		j.Release(-1); Drain;
		UnitAssert.EqualInt(42, Balance(), "догнали поток и применили команду");
		UnitAssert.EqualInt(2, SHORT(j.in.Last(stream)), "команда записана вторым событием")
	END TestFreshAsyncJournal;

	(* --- файл ---------------------------------------------------------------- *)

	PROCEDURE FileLoc (): Files.Locator;
	BEGIN
		RETURN Files.dir.This(dir)
	END FileLoc;

	PROCEDURE OpenFile (IN name: Files.Name): ActorJournal.Journal;
		VAR j: ActorJournal.Journal; res: INTEGER;
	BEGIN
		j := ActorFileJournal.Open(FileLoc(), name, snaps, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "file opened");
		RETURN j
	END OpenFile;

	PROCEDURE TestReadFromHugeNumber*;
	(* from > MAX(INTEGER): SHORT(from) давал мусорный номер — 2^32 + 1 читал поток с начала, 2^32 - 5 — трап 135 *)
		VAR res: INTEGER; r: Raw; j: ActorJournal.Journal;
	BEGIN
		AppendRaw(jr, "s", 1, res); AppendRaw(jr, "s", 2, res);
		NEW(r); jr.Read("s", 100000001L, r, res); UnitAssert.EqualInt(0, r.n, "2^32 + 1: событий нет");
		NEW(r); jr.Read("s", 0FFFFFFFBL, r, res); UnitAssert.EqualInt(0, r.n, "2^32 - 5: событий нет");
		Files.dir.Delete(FileLoc(), "hugefrom.jrn"); j := OpenFile("hugefrom.jrn"); AppendRaw(j, "s", 1, res);
		NEW(r); j.Read("s", 100000001L, r, res); UnitAssert.EqualInt(0, r.n, "файл, 2^32 + 1: событий нет");
		NEW(r); j.Read("s", 1, r, res); UnitAssert.EqualInt(1, r.n, "файл: с 1 — одно");
		j.Close; Files.dir.Delete(FileLoc(), "hugefrom.jrn")
	END TestReadFromHugeNumber;

	PROCEDURE Spoil (IN name: Files.Name; pos: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER);
	(* Пост: в файл name с позиции pos (-1 — в конец) записаны b[0 .. len-1]. *)
		VAR f: Files.File; w: Files.Writer;
	BEGIN
		f := Files.dir.Old(FileLoc(), name, Files.exclusive);
		UnitAssert.True(f # NIL, "file exists");
		w := f.NewWriter(NIL);
		IF pos < 0 THEN w.SetPos(f.Length()) ELSE w.SetPos(pos) END;
		w.WriteBytes(b, 0, len); f.Flush; f.Close
	END Spoil;

	PROCEDURE FileLen (IN name: Files.Name): INTEGER;
		VAR f: Files.File; n: INTEGER;
	BEGIN
		f := Files.dir.Old(FileLoc(), name, Files.shared); n := f.Length(); f.Close; RETURN n
	END FileLen;

	PROCEDURE TestFileSurvivesReopen*;
		VAR i, res: INTEGER; sm: Sum; last: LONGINT;
	BEGIN
		Files.dir.Delete(FileLoc(), "reopen.jrn");
		jr := OpenFile("reopen.jrn");
		FOR i := 1 TO 3 DO AppendRaw(jr, "a", i, res) END;
		AppendRaw(jr, "b", 100, res);
		jr.Close; jr := OpenFile("reopen.jrn");
		UnitAssert.EqualInt(3, SHORT(jr.Last("a")), "stream a");
		UnitAssert.EqualInt(1, SHORT(jr.Last("b")), "stream b");
		ReadSum(jr, "a", 1, sm, last, res);
		UnitAssert.EqualInt(6, sm.deposits, "events read back");
		UnitAssert.EqualStr("test", sm.author, "metadata read back")
	END TestFileSurvivesReopen;

	PROCEDURE TestTornTailDropped*;
		VAR i, res, len1: INTEGER; junk: ARRAY 8 OF BYTE; sm: Sum; last: LONGINT;
	BEGIN
		Files.dir.Delete(FileLoc(), "torn.jrn");
		jr := OpenFile("torn.jrn");
		FOR i := 1 TO 3 DO AppendRaw(jr, "a", i, res) END;
		jr.Close; len1 := FileLen("torn.jrn");
		junk[0] := -5BH; junk[1] := 100; junk[2] := 0; junk[3] := 0; junk[4] := 0; junk[5] := 1; junk[6] := 2;
		Spoil("torn.jrn", -1, junk, 7);	(* заголовок записи без тела: обрыв при записи *)
		jr := OpenFile("torn.jrn");
		UnitAssert.EqualInt(3, SHORT(jr.Last("a")), "torn tail dropped");
		AppendRaw(jr, "a", 10, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "append after the dropped tail");
		jr.Close; jr := OpenFile("torn.jrn");
		UnitAssert.EqualInt(4, SHORT(jr.Last("a")), "new event replaced the tail");
		ReadSum(jr, "a", 1, sm, last, res);
		UnitAssert.EqualInt(16, sm.deposits, "all good events");
		jr.Close;
		junk[0] := -1; Spoil("torn.jrn", FileLen("torn.jrn") - 5, junk, 1);	(* порча тела последней записи *)
		jr := OpenFile("torn.jrn");
		UnitAssert.EqualInt(3, SHORT(jr.Last("a")), "record with a bad checksum dropped");
		UnitAssert.True(len1 > 0, "file had data")
	END TestTornTailDropped;

	PROCEDURE TestFileActorRecovers*;
	BEGIN
		Files.dir.Delete(FileLoc(), "acct.jrn");
		jr := OpenFile("acct.jrn"); snapEvery := 2;
		StartBank;
		Dep(10, FALSE, FALSE); Dep(20, FALSE, FALSE); Dep(30, FALSE, FALSE);
		UnitAssert.EqualInt(60, Balance(), "balance");
		StopBank; jr.Close; jr := OpenFile("acct.jrn");
		restores := 0; applied := 0;
		StartBank;
		UnitAssert.EqualInt(60, Balance(), "same balance from the reopened file");
		UnitAssert.EqualInt(1, restores, "snapshot from the Cas store");
		UnitAssert.EqualInt(1, applied, "tail after the snapshot")
	END TestFileActorRecovers;

	(* --- фиксация пачкой в Kv --------------------------------------------------- *)

	PROCEDURE (c: Counted) Read (id: INTEGER; VAR buf: ARRAY OF BYTE; beg: INTEGER; OUT res: INTEGER);
	BEGIN
		c.s.Read(id, buf, beg, res)
	END Read;

	PROCEDURE (c: Counted) Write (id: INTEGER; IN buf: ARRAY OF BYTE; beg: INTEGER; OUT res: INTEGER);
	BEGIN
		c.s.Write(id, buf, beg, res)
	END Write;

	PROCEDURE (c: Counted) Sync (OUT res: INTEGER);
	BEGIN
		INC(c.syncs); c.s.Sync(res)
	END Sync;

	PROCEDURE (c: Counted) Pages (): INTEGER;
	BEGIN
		RETURN c.s.Pages()
	END Pages;

	PROCEDURE (c: Counted) Close;
	BEGIN
		c.s.Close
	END Close;

	PROCEDURE AppendStale (IN s: ARRAY OF CHAR; OUT res: INTEGER);
	(* Пост: дописывание в s с ожидаемым номером 0 (поток уже не пуст). *)
		VAR m: ActorJournal.Meta; d: Deposited; f: VP.Frame; ok: BOOLEAN;
	BEGIN
		d.sum := 9; ok := VP.Put(f, d); m.seq := 1; m.author := "stale";
		jr.Append(s, 0, m, f.b, f.len, res)
	END AppendStale;

	PROCEDURE (w: Writer) Run;
		VAR i, res: INTEGER;
	BEGIN
		w.res := ActorJournal.ok;
		FOR i := 1 TO w.n DO
			IF ORD(w.name[1]) - ORD("0") < staleFor THEN AppendStale(w.name, res)
			ELSE AppendRaw(jr, w.name, i, res)
			END;
			IF res # ActorJournal.ok THEN w.res := res END
		END;
		INC(writersDone)
	END Run;

	PROCEDURE RunWriters (k, n: INTEGER; OUT ws: ARRAY OF Writer);
	(* Пост: k задач дописали по n событий каждая в свой поток "w0", "w1" … *)
		VAR i: INTEGER;
	BEGIN
		writersDone := 0;
		FOR i := 0 TO k - 1 DO
			NEW(ws[i]); ws[i].name := "w0"; ws[i].name[1] := CHR(ORD("0") + i); ws[i].n := n; Tasks.Start(ws[i])
		END;
		IF UntilInt(writersDone, k, 5000) THEN END
	END RunWriters;

	PROCEDURE TestKvGroupCommit*;
	(* Восемь писателей одновременно: одна фиксация на пачку, а не на событие. *)
		VAR c: Counted; db: KvDb.Db; res, i, s0: INTEGER; ws: ARRAY 8 OF Writer;
	BEGIN
		NEW(c); c.s := KvFault.New(); KvDb.Open(c, db, res); jr := ActorKvJournal.New(db);
		s0 := c.syncs;
		RunWriters(8, 4, ws);
		UnitAssert.EqualInt(8, writersDone, "writers finished");
		FOR i := 0 TO 7 DO
			UnitAssert.EqualInt(ActorJournal.ok, ws[i].res, "append ok");
			UnitAssert.EqualInt(4, SHORT(jr.Last(ws[i].name)), "all events written")
		END;
		UnitAssert.True(c.syncs - s0 <= 2 * 4 + 2, "one commit per batch of eight")
	END TestKvGroupCommit;

	PROCEDURE TestKvGroupConflictIsolated*;
	(* В одной пачке: два писателя с устаревшим номером в своих потоках и шесть обычных; конфликт получают
	   только двое, остальные записаны. *)
		VAR db: KvDb.Db; res, i: INTEGER; ws: ARRAY 8 OF Writer;
	BEGIN
		KvDb.Open(KvFault.New(), db, res); jr := ActorKvJournal.New(db);
		AppendRaw(jr, "w0", 1, res); AppendRaw(jr, "w1", 1, res);
		staleFor := 2;	(* w0 и w1 пишут с expected = 0 *)
		RunWriters(8, 1, ws);
		staleFor := 0;
		UnitAssert.EqualInt(ActorJournal.conflict, ws[0].res, "w0 conflict");
		UnitAssert.EqualInt(ActorJournal.conflict, ws[1].res, "w1 conflict");
		FOR i := 2 TO 7 DO UnitAssert.EqualInt(ActorJournal.ok, ws[i].res, "others written") END;
		UnitAssert.EqualInt(1, SHORT(jr.Last("w0")), "nothing added to w0");
		UnitAssert.EqualInt(1, SHORT(jr.Last("w7")), "w7 written")
	END TestKvGroupConflictIsolated;

	PROCEDURE TestKvGroupTorn*;
	(* Обрыв в каждой точке фиксации пачки из четырёх потоков: после питания либо вся пачка есть, либо её нет;
	   ok получил только зафиксированный. *)
		VAR st: KvFault.Store; db: KvDb.Db; k, res, i, n, before, after: INTEGER; ws: ARRAY 8 OF Writer;
			done: BOOLEAN;
	BEGIN
		k := 0; done := FALSE; before := 0; after := 0;
		WHILE ~done & (k < 300) DO
			st := KvFault.New(); KvDb.Open(st, db, res); jr := ActorKvJournal.New(db);
			st.Arm(k, k MOD 100);
			RunWriters(4, 1, ws);
			done := TRUE; FOR i := 0 TO 3 DO done := done & (ws[i].res = ActorJournal.ok) END;
			jr.Close; st.PowerOff(k + 1); KvDb.Open(st, db, res); jr := ActorKvJournal.New(db);
			n := 0; FOR i := 0 TO 3 DO n := n + SHORT(jr.Last(ws[i].name)) END;
			UnitAssert.True((n = 0) OR (n = 4), "the batch is all or nothing");
			IF n = 0 THEN INC(before) ELSE INC(after) END;
			IF done THEN UnitAssert.EqualInt(4, n, "ok means committed") END;
			jr.Close; jr := NIL; INC(k)
		END;
		UnitAssert.True(done, "a batch without a fault in the end");
		UnitAssert.True(before > 0, "faults leave the base as before")
	END TestKvGroupTorn;

	(* --- журнал в Kv ------------------------------------------------------------ *)

	PROCEDURE KvOn (st: KvStore.Store): ActorJournal.Journal;
		VAR db: KvDb.Db; res: INTEGER;
	BEGIN
		KvDb.Open(st, db, res);
		UnitAssert.EqualInt(KvDb.ok, res, "kv opened");
		RETURN ActorKvJournal.New(db)
	END KvOn;

	PROCEDURE TestKvConflictWritesNothing*;
		VAR res: INTEGER; m: ActorJournal.Meta; r: Raw; d: Deposited; f: VP.Frame; ok: BOOLEAN;
	BEGIN
		jr := KvOn(KvFault.New());
		AppendRaw(jr, "s", 1, res);
		UnitAssert.EqualInt(ActorJournal.ok, res, "first append");
		d.sum := 2; ok := VP.Put(f, d); m.seq := 1; m.author := "other";
		jr.Append("s", 0, m, f.b, f.len, res);
		UnitAssert.EqualInt(ActorJournal.conflict, res, "stale expected gives conflict");
		UnitAssert.EqualInt(1, SHORT(jr.Last("s")), "nothing written on conflict");
		AppendRaw(jr, "s2", 5, res);	(* поток, чьё имя продолжает имя "s" *)
		UnitAssert.EqualInt(1, SHORT(jr.Last("s")), "neighbour stream does not move the last number");
		NEW(r); jr.Read("s", 1, r, res);
		UnitAssert.EqualInt(1, r.n, "one event in the stream")
	END TestKvConflictWritesNothing;

	PROCEDURE TestKvActorRecovers*;
		VAR st: KvFault.Store; i: INTEGER;
	BEGIN
		st := KvFault.New(); jr := KvOn(st); snapEvery := 3;
		StartBank;
		FOR i := 1 TO 7 DO Dep(i, FALSE, FALSE) END;
		Wd(5, 1); Wd(5, 1);
		UnitAssert.EqualInt(23, Balance(), "balance");
		StopBank; jr.Close; st.PowerOff(0); jr := KvOn(st);
		restores := 0; applied := 0;
		StartBank;
		UnitAssert.EqualInt(23, Balance(), "same balance after power off and reopen");
		UnitAssert.EqualInt(1, restores, "snapshot from Kv");
		UnitAssert.EqualInt(2, applied, "tail after the snapshot");
		Wd(5, 1);
		UnitAssert.EqualInt(23, Balance(), "retry after reopen withdraws nothing")
	END TestKvActorRecovers;

	PROCEDURE TestKvConflictFailsActor*;
		VAR res: INTEGER;
	BEGIN
		jr := KvOn(KvFault.New());
		StartBank;
		Dep(10, FALSE, FALSE);
		UnitAssert.EqualInt(10, Balance(), "balance");
		AppendRaw(jr, stream, 100, res);
		replays := 0; Dep(1, FALSE, FALSE); Drain;
		UnitAssert.EqualInt(1, replays, "restarted after conflict");
		UnitAssert.EqualInt(VP.conflictTrap, reason, "conflict is the failure reason");
		UnitAssert.EqualInt(110, Balance(), "recovery sees the foreign event")
	END TestKvConflictFailsActor;

	PROCEDURE TestKvTwoActorsOneBase*;
		VAR solo, bank, none: ActorV.Ref; sm: Sum; last: LONGINT; res: INTEGER;
	BEGIN
		jr := KvOn(KvFault.New());
		StartBank; bank := acct;
		ActorV.Clear(none);
		UnitAssert.True(VP.Spawn(account, none, VP.NewConfig(jr, "solo", snapEvery, fresh), solo), "solo");
		Drain;
		acct := solo; Dep(7, FALSE, FALSE); Dep(8, FALSE, FALSE);
		acct := bank; Dep(100, FALSE, FALSE);
		UnitAssert.EqualInt(100, Balance(), "bank account");
		acct := solo; UnitAssert.EqualInt(15, Balance(), "solo account");
		UnitAssert.EqualInt(2, SHORT(jr.Last("solo")), "solo stream");
		UnitAssert.EqualInt(1, SHORT(jr.Last(stream)), "bank stream");
		ReadSum(jr, "solo", 1, sm, last, res);
		UnitAssert.EqualInt(15, sm.deposits, "streams do not mix");
		IF ActorV.Stop(solo) THEN END; Drain; acct := bank
	END TestKvTwoActorsOneBase;

	PROCEDURE TestKvTornAppend*;
	(* Обрыв питания в каждой точке записи третьего события: после открытия поток равен «до» (2 события) или
	   «после» (3), и все события читаются. *)
		VAR st: KvFault.Store; k, res, before, after: INTEGER; sm: Sum; last: LONGINT; done: BOOLEAN;
	BEGIN
		k := 0; before := 0; after := 0; done := FALSE;
		WHILE ~done & (k < 200) DO
			st := KvFault.New(); jr := KvOn(st);
			AppendRaw(jr, "a", 1, res); AppendRaw(jr, "a", 2, res);
			st.Arm(k, k MOD 100);
			AppendRaw(jr, "a", 4, res);
			done := res = ActorJournal.ok;	(* ok — событие зафиксировано: оно обязано пережить питание *)
			jr.Close; st.PowerOff(k + 1); jr := KvOn(st);
			ReadSum(jr, "a", 1, sm, last, res);
			UnitAssert.EqualInt(ActorJournal.ok, res, "stream readable");
			IF done THEN UnitAssert.EqualInt(3, SHORT(last), "append answered ok: the event survived") END;
			IF last = 2 THEN INC(before); UnitAssert.EqualInt(3, sm.deposits, "before")
			ELSE INC(after); UnitAssert.EqualInt(3, SHORT(last), "after"); UnitAssert.EqualInt(7, sm.deposits, "after")
			END;
			jr.Close; jr := NIL; INC(k)
		END;
		UnitAssert.True(done, "write finished without a fault in the end");
		UnitAssert.True(before > 0, "some faults leave the stream as before")
	END TestKvTornAppend;

	PROCEDURE TestKvFileReopen*;
		VAR st: KvStore.Store; res, i: INTEGER; sm: Sum; last: LONGINT; path: ARRAY 300 OF CHAR;
	BEGIN
		path := dir + "/actor_dev_vpersist_kv.db";
		KvLin.Delete(path);
		KvLin.Open(path, st, res); jr := KvOn(st);
		FOR i := 1 TO 3 DO AppendRaw(jr, "a", i, res) END;
		jr.Close;
		KvLin.Open(path, st, res); jr := KvOn(st);
		UnitAssert.EqualInt(3, SHORT(jr.Last("a")), "events kept in the file");
		ReadSum(jr, "a", 1, sm, last, res);
		UnitAssert.EqualInt(6, sm.deposits, "events read back");
		UnitAssert.EqualStr("test", sm.author, "metadata read back");
		jr.Close; jr := NIL; KvLin.Delete(path)
	END TestKvFileReopen;

END Actor_devVPersist.

MODULE Actor_devVDebug;
(** Тесты отладчика акторов ActorVDebug (ADR 0083): трасса писем без выделений, нулевая цена выключенной,
	список живых акторов, последние письма актора, мёртвая почта, трапы со стеком, граф «кто кому пишет»,
	зависшие. Переменная среды VDBG_MUT=n включает порчу ActorVDebug.mutations n (проверка, что тесты
	её видят). SYSTEM — только чтобы читать переменную среды. *)

	IMPORT SYSTEM, Kernel, Console, Strings, Services, Libc := LinLibc, TextModels, TextMappers, ActorV, ActorVGrain, ActorVDebug, ActorVDebugView, UnitAssert;

	CONST
		opBoom = 1; opPeek = 2;

	TYPE
		Num = RECORD (ActorV.Msg) x: INTEGER END;
		Fwd = RECORD (ActorV.Msg) to: ActorV.Ref; n, pad: INTEGER END;	(* Ref — 16 байт: первым, размер кратен 8 *)
		Op = RECORD (ActorV.Msg) op: INTEGER END;

		Echo = RECORD (ActorV.State)
			n, peeked, pflags, pworker: INTEGER
		END;

		Get = RECORD (ActorV.Visitor) e: Echo END;

		GAcc = RECORD (ActorVGrain.State) n: INTEGER END;
		GTmp = RECORD (ActorVGrain.Temp) seen: INTEGER END;

	VAR
		echoes: ActorV.Kind;
		sample: Echo;
		gk: ActorVGrain.Kind; gsample: GAcc; gtmp: GTmp;

	PROCEDURE Crash2;
	BEGIN
		HALT(77)
	END Crash2;

	PROCEDURE Crash1;
	BEGIN
		Crash2
	END Crash1;

	PROCEDURE (VAR s: Echo) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR n: Num; inf: ActorV.Info;
	BEGIN
		WITH m: Num DO INC(s.n)
		| m: Fwd DO n.x := 1; IF ActorV.Tell(m.to, n) THEN END
		| m: Op DO
			IF m.op = opBoom THEN Crash1
			ELSIF m.op = opPeek THEN
				IF ActorV.Peek(echoes, self.i, inf) THEN s.pflags := ORD(inf.flags); s.pworker := inf.worker; s.peeked := 1 END
			END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: Echo DO v.e := s ELSE END
	END Do;

	PROCEDURE (VAR s: GAcc) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Num DO INC(s.n) ELSE END
	END Handle;

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		IF ActorV.Workers() > 0 THEN IF ActorV.Quiesce(20000) THEN END ELSE n := ActorV.Run(-1) END
	END Drain;

	PROCEDURE WaitMs (ms: INTEGER);
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks() + ms;
		WHILE Services.Ticks() < t DO Drain END;
		Drain
	END WaitMs;

	PROCEDURE Sleep (ms: INTEGER);
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks() + ms;
		WHILE Services.Ticks() < t DO END
	END Sleep;

	PROCEDURE New (OUT r: ActorV.Ref);
		VAR none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none);
		UnitAssert.True(ActorV.Spawn(echoes, none, r), "актор создан")
	END New;

	PROCEDURE SendNum (IN to: ActorV.Ref; x: INTEGER): BOOLEAN;
		VAR m: Num;
	BEGIN
		m.x := x; RETURN ActorV.Tell(to, m)
	END SendNum;

	PROCEDURE SendOp (IN to: ActorV.Ref; op: INTEGER);
		VAR m: Op;
	BEGIN
		m.op := op; UnitAssert.True(ActorV.Tell(to, m), "команда принята")
	END SendOp;

	PROCEDURE SendFwd (IN to, dst: ActorV.Ref);
		VAR m: Fwd;
	BEGIN
		m.to := dst; m.n := 0; m.pad := 0; UnitAssert.True(ActorV.Tell(to, m), "команда принята")
	END SendFwd;

	PROCEDURE Snap (IN r: ActorV.Ref; OUT e: Echo);
		VAR g: Get;
	BEGIN
		g.e.n := -1;
		UnitAssert.True(ActorV.With(r, g), "актор есть");
		e := g.e
	END Snap;

	PROCEDURE Line (IN key: ARRAY OF CHAR; x: INTEGER);
		VAR s: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(key); Console.WriteStr(s)
	END Line;

	PROCEDURE TextOf (t: TextModels.Model; OUT s: ARRAY OF CHAR);
		VAR rd: TextModels.Reader; ch: CHAR; i: INTEGER;
	BEGIN
		rd := t.NewReader(NIL); i := 0; rd.ReadChar(ch);
		WHILE ~rd.eot & (i < LEN(s) - 1) DO
			IF ch = 0DX THEN s[i] := "|" ELSE s[i] := ch END;
			INC(i); rd.ReadChar(ch)
		END;
		s[i] := 0X
	END TextOf;

	PROCEDURE Has (IN s, sub: ARRAY OF CHAR): BOOLEAN;
		VAR i, j: INTEGER;
	BEGIN
		i := 0;
		WHILE s[i] # 0X DO
			j := 0;
			WHILE (sub[j] # 0X) & (s[i + j] = sub[j]) DO INC(j) END;
			IF sub[j] = 0X THEN RETURN TRUE END;
			INC(i)
		END;
		RETURN FALSE
	END Has;

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := name$;
		p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		Drain;
		ActorVDebug.mutations := EnvMut("VDBG_MUT");
		IF echoes = NIL THEN
			ActorV.RegisterKind(sample, echoes, res); ASSERT(res = ActorV.ok, 100);
			ActorVGrain.RegisterKind("dbgacc", gsample, gtmp, ActorVGrain.NewMemStore(), gk, res); ASSERT(res = ActorVGrain.ok, 101)
		END;
		ActorV.SetRootStrategy(ActorV.restart, 3);
		ActorV.SetRootBackoff(0, 0, 1, 0);
		ActorV.SetRootWindow(0);
		ActorVDebug.Free
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		ActorVDebug.Disable; Drain;
		IF ActorV.Workers() > 0 THEN ActorV.StopWorkers END;
		ActorV.SetRootBackoff(0, 0, 1, 0);
		ActorVDebug.Free;
		ActorVDebug.mutations := {}
	END Teardown;

	(* --- трасса ------------------------------------------------------------------------------ *)

	PROCEDURE TestTraceRecordsSendAndReceive*;
		VAR r: ActorV.Ref; ev: ARRAY 32 OF ActorVDebug.Event; n, i, sends, recvs: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		UnitAssert.True(ActorVDebug.Enable(1024), "трасса включена");
		New(r);
		FOR i := 1 TO 3 DO UnitAssert.True(SendNum(r, i), "принято") END;
		Drain;
		ActorVDebug.Letters(r, 32, ev, n);
		sends := 0; recvs := 0;
		FOR i := 0 TO n - 1 DO
			IF ev[i].ev = ActorV.evSend THEN INC(sends) ELSIF ev[i].ev = ActorV.evRecv THEN INC(recvs) END
		END;
		UnitAssert.EqualInt(3, sends, "три отправки в ящик");
		UnitAssert.EqualInt(4, recvs, "Started и три письма разобраны");
		UnitAssert.EqualInt(ActorV.evRecv, ev[0].ev, "самое новое — разбор последнего письма");
		ActorV.TypeName(ev[0].mtype, name);
		UnitAssert.EqualStr("Actor_devVDebug.Num", name, "тип письма в трассе");
		UnitAssert.EqualInt(ActorV.evSend, ev[n - 1].ev, "самое старое — первая отправка")
	END TestTraceRecordsSendAndReceive;

	PROCEDURE TestRingKeepsLastEvents*;
		VAR r: ActorV.Ref; i: INTEGER; e0, e1: ActorVDebug.Event; last: INTEGER;
	BEGIN
		UnitAssert.True(ActorVDebug.Enable(64), "трасса включена");
		New(r);
		FOR i := 1 TO 500 DO UnitAssert.True(SendNum(r, i), "принято"); Drain END;
		UnitAssert.True(ActorVDebug.Recorded() >= 1000, "событий записано больше кольца");
		UnitAssert.EqualInt(64, ActorVDebug.Capacity(), "кольцо 64 места");
		UnitAssert.True(ActorVDebug.Get(0, e0), "новейшее есть");
		UnitAssert.True(ActorVDebug.Get(63, e1), "самое старое в кольце есть");
		UnitAssert.True(~ActorVDebug.Get(64, e1), "за кольцом событий нет");
		UnitAssert.EqualInt(ActorV.evRecv, e0.ev, "последнее событие — разбор");
		last := e0.seq;
		FOR i := 1 TO 63 DO
			UnitAssert.True(ActorVDebug.Get(i, e1), "событие есть");
			UnitAssert.EqualInt(last - 1, e1.seq, "номера идут подряд, новые первыми");
			last := e1.seq
		END
	END TestRingKeepsLastEvents;

	PROCEDURE TestOffRecordsNothing*;
		VAR r: ActorV.Ref; i: INTEGER; before: LONGINT;
	BEGIN
		UnitAssert.True(ActorVDebug.Enable(256), "трасса включена");
		New(r);
		FOR i := 1 TO 10 DO UnitAssert.True(SendNum(r, i), "принято") END;
		Drain;
		ActorVDebug.Disable;
		UnitAssert.True(~ActorVDebug.on, "выключена");
		before := ActorVDebug.Recorded();
		UnitAssert.True(before > 0, "записанное сохранилось");
		FOR i := 1 TO 10 DO UnitAssert.True(SendNum(r, i), "принято") END;
		Drain;
		UnitAssert.EqualInt(before, ActorVDebug.Recorded(), "выключенная ничего не пишет")
	END TestOffRecordsNothing;

	PROCEDURE TestNoAllocationsWhileTracing*;
		CONST n = 200;
		VAR rs: POINTER TO ARRAY OF ActorV.Ref; i, j: INTEGER; a0, a1: LONGINT; ok: BOOLEAN;
	BEGIN
		UnitAssert.True(ActorVDebug.Enable(4096), "трасса включена");
		NEW(rs, n);
		FOR i := 0 TO n - 1 DO New(rs[i]) END;
		FOR j := 1 TO 2 DO FOR i := 0 TO n - 1 DO ok := SendNum(rs[i], j) END; Drain END;
		a0 := Kernel.AllocCount();
		FOR j := 3 TO 102 DO
			FOR i := 0 TO n - 1 DO ok := SendNum(rs[i], j) END;
			Drain
		END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, a1 - a0, "трасса не выделяет память в куче");
		UnitAssert.True(ActorVDebug.Recorded() > 40000, "события писались")
	END TestNoAllocationsWhileTracing;

	PROCEDURE TestTraceOnWorkerThreads*;
		CONST n = 8;
		VAR rs: ARRAY n OF ActorV.Ref; i, j, k, on0, on1, bad, total: INTEGER; ok: BOOLEAN; e: ActorVDebug.Event; seen: SET;
	BEGIN
		IF ~ActorV.StartWorkers(2) THEN RETURN END;
		UnitAssert.True(ActorVDebug.Enable(65536), "трасса включена");
		FOR i := 0 TO n - 1 DO New(rs[i]) END;
		FOR j := 1 TO 200 DO FOR i := 0 TO n - 1 DO ok := SendNum(rs[i], j) END END;
		Drain;
		seen := {}; bad := 0; total := 0; on0 := 0; on1 := 0;
		k := 0;
		WHILE ActorVDebug.Get(k, e) DO
			INC(k);
			IF e.ev = ActorV.evRecv THEN
				INC(total);
				IF (e.thr >= 0) & (e.thr < 2) THEN INCL(seen, e.thr) ELSE INC(bad) END
			END
		END;
		UnitAssert.EqualInt(0, bad, "разбор — только на рабочих нитях");
		UnitAssert.True(total >= n * 200, "все разборы записаны");
		UnitAssert.True(seen # {}, "нить исполнителя записана");
		ActorV.StopWorkers
	END TestTraceOnWorkerThreads;

	(* --- мёртвая почта ------------------------------------------------------------------------ *)

	PROCEDURE TestDeadLettersAreListed*;
		VAR r: ActorV.Ref; ev: ARRAY 8 OF ActorVDebug.Event; n: INTEGER; ok: BOOLEAN;
	BEGIN
		UnitAssert.True(ActorVDebug.Enable(256), "трасса включена");
		New(r); Drain;
		UnitAssert.True(ActorV.Stop(r), "остановлен"); Drain;
		ok := SendNum(r, 1);
		UnitAssert.True(~ok, "мёртвому письмо отказано");
		ActorVDebug.DeadList(8, ev, n);
		UnitAssert.EqualInt(1, n, "одно мёртвое письмо");
		UnitAssert.EqualInt(ActorV.evDead, ev[0].ev, "событие — мёртвое письмо");
		UnitAssert.EqualInt(ActorV.deadActor, ev[0].x, "причина — адресат не жив");
		UnitAssert.EqualInt(r.i, ev[0].to.i, "адресат записан")
	END TestDeadLettersAreListed;

	(* --- трапы -------------------------------------------------------------------------------- *)

	PROCEDURE TestTrapIsRecordedWithStack*;
		VAR r: ActorV.Ref; t: ActorVDebug.Trap; i: INTEGER; foundCrash, foundRecv: BOOLEAN; name: ARRAY 64 OF CHAR;
	BEGIN
		UnitAssert.True(ActorVDebug.Enable(256), "трасса включена");
		New(r); Drain;
		SendOp(r, opBoom); Drain;
		UnitAssert.EqualInt(1, ActorVDebug.TrapCount(), "один трап");
		UnitAssert.True(ActorVDebug.GetTrap(0, t), "трап записан");
		UnitAssert.EqualInt(77, t.err, "номер трапа");
		UnitAssert.EqualInt(r.i, t.ref.i, "актор трапа");
		ActorV.TypeName(t.mtype, name);
		UnitAssert.EqualStr("Actor_devVDebug.Op", name, "тип письма, на котором упал");
		UnitAssert.True(t.n >= 3, "кадры стека сняты");
		foundCrash := FALSE; foundRecv := FALSE;
		FOR i := 0 TO t.n - 1 DO
			IF (t.frame[i].proc = "Crash2") & (t.frame[i].mod = "Actor_devVDebug") THEN foundCrash := TRUE END;
			IF Has(t.frame[i].proc, "Receive") THEN foundRecv := TRUE END
		END;
		UnitAssert.True(foundCrash, "в стеке Crash2");
		UnitAssert.True(foundRecv, "в стеке Receive актора");
		UnitAssert.True(t.frame[0].src >= 0, "у верхнего кадра есть позиция в исходнике")
	END TestTrapIsRecordedWithStack;

	PROCEDURE TestTrapOnWorkerThreadHasFullStack*;
	(* Трап в Receive на рабочей нити: стек снят из места трапа этой нити (ActorV.SetPlaceHook), а не из Kernel.pc/fp
	   главной: в нём Crash2, Receive актора и кадры исполнителя ActorV до WorkerLoop. *)
		VAR r: ActorV.Ref; t: ActorVDebug.Trap; i: INTEGER; foundCrash, foundRecv, foundActorV: BOOLEAN;
	BEGIN
		IF ~ActorV.StartWorkers(2) THEN RETURN END;
		UnitAssert.True(ActorVDebug.Enable(256), "трасса включена");
		New(r); Drain;
		SendOp(r, opBoom); Drain;
		UnitAssert.EqualInt(1, ActorVDebug.TrapCount(), "один трап");
		UnitAssert.True(ActorVDebug.GetTrap(0, t), "трап записан");
		UnitAssert.EqualInt(77, t.err, "номер трапа");
		UnitAssert.True((t.thr >= 0) & (t.thr < 2), "трап на рабочей нити");
		foundCrash := FALSE; foundRecv := FALSE; foundActorV := FALSE;
		FOR i := 0 TO t.n - 1 DO
			IF (t.frame[i].proc = "Crash2") & (t.frame[i].mod = "Actor_devVDebug") THEN foundCrash := TRUE END;
			IF Has(t.frame[i].proc, "Receive") THEN foundRecv := TRUE END;
			IF (t.frame[i].mod = "ActorV") & (t.frame[i].proc = "WorkerLoop") THEN foundActorV := TRUE END
		END;
		UnitAssert.True(t.n >= 5, "кадры стека нити сняты");
		UnitAssert.True(foundCrash, "в стеке Crash2");
		UnitAssert.True(foundRecv, "в стеке Receive актора");
		UnitAssert.True(foundActorV, "в стеке кадр исполнителя ActorV.WorkerLoop");
		ActorV.StopWorkers
	END TestTrapOnWorkerThreadHasFullStack;

	(* --- список акторов ------------------------------------------------------------------------ *)

	PROCEDURE TestScanListsLongestMailboxesFirst*;
		VAR a, b, c, d: ActorV.Ref; rows: ARRAY 3 OF ActorVDebug.Row; n, i: INTEGER; live: LONGINT; nm: ARRAY 96 OF CHAR;
			ok: BOOLEAN;
	BEGIN
		New(a); New(b); New(c); New(d);
		FOR i := 1 TO 5 DO ok := SendNum(a, i) END;	(* + Started *)
		FOR i := 1 TO 40 DO ok := SendNum(b, i) END;
		FOR i := 1 TO 20 DO ok := SendNum(c, i) END;
		FOR i := 1 TO 30 DO ok := SendNum(d, i) END;
		ActorVDebug.Scan(1, rows, n, live);
		UnitAssert.EqualInt(3, n, "три первых");
		UnitAssert.True(live >= 4, "живых не меньше четырёх");
		UnitAssert.EqualInt(b.i, rows[0].info.ref.i, "самый длинный ящик первым");
		UnitAssert.EqualInt(d.i, rows[1].info.ref.i, "второй");
		UnitAssert.EqualInt(c.i, rows[2].info.ref.i, "третий");
		UnitAssert.True(rows[0].info.mailbox > rows[1].info.mailbox, "по убыванию");
		UnitAssert.True(ActorV.iReady IN rows[0].info.flags, "ждёт исполнителя");
		UnitAssert.EqualInt(-1, rows[0].info.worker, "не на нити");
		ActorVDebug.Describe(rows[0].info.ref, nm);
		UnitAssert.True(Has(nm, "Actor_devVDebug.Echo#"), "имя вида и ячейка");
		Drain
	END TestScanListsLongestMailboxesFirst;

	PROCEDURE TestPeekInsideReceiveSeesRunning*;
		VAR r: ActorV.Ref; e: Echo;
	BEGIN
		New(r); Drain;
		SendOp(r, opPeek); Drain;
		Snap(r, e);
		UnitAssert.EqualInt(1, e.peeked, "актор заглянул в себя");
		UnitAssert.True(ActorV.iRunning IN BITS(e.pflags), "в Receive — Running");
		UnitAssert.EqualInt(-2, e.pworker, "на вызвавшем Run")
	END TestPeekInsideReceiveSeesRunning;

	PROCEDURE TestVirtualActorIsDescribedByKey*;
		VAR id: ActorVGrain.Id; r: ActorV.Ref; nm: ARRAY 96 OF CHAR; m: Num; rows: ARRAY 4 OF ActorVDebug.Row; n, i: INTEGER;
			live: LONGINT; found: BOOLEAN;
	BEGIN
		ActorVGrain.IdOf(gk, 424242, id);
		m.x := 1;
		UnitAssert.True(ActorVGrain.Tell(id, m), "письмо принято");
		UnitAssert.True(ActorVGrain.ActiveRef(id, r), "ключ поднят");
		ActorVDebug.Describe(r, nm);
		UnitAssert.EqualStr("dbgacc[424242]", nm, "вид и ключ");
		ActorVDebug.Scan(1, rows, n, live);
		found := FALSE;
		FOR i := 0 TO n - 1 DO
			IF rows[i].isGrain & (rows[i].id.key = 424242) THEN found := TRUE END
		END;
		UnitAssert.True(found, "в списке виртуальный актор с ключом");
		Drain
	END TestVirtualActorIsDescribedByKey;

	(* --- письма одного актора ----------------------------------------------------------------- *)

	PROCEDURE TestLettersAreOfOneActorTenant*;
		VAR a, b: ActorV.Ref; ev: ARRAY 64 OF ActorVDebug.Event; n, i, k: INTEGER; ok: BOOLEAN;
	BEGIN
		UnitAssert.True(ActorVDebug.Enable(1024), "трасса включена");
		New(a);
		FOR i := 1 TO 3 DO ok := SendNum(a, i) END;
		Drain;
		UnitAssert.True(ActorV.Stop(a), "остановлен"); Drain;
		New(b);
		UnitAssert.EqualInt(a.i, b.i, "ячейка занята заново");
		UnitAssert.True(a.gen # b.gen, "поколение другое");
		FOR i := 1 TO 2 DO ok := SendNum(b, i) END;
		Drain;
		ActorVDebug.Letters(a, 64, ev, n);
		UnitAssert.True(n > 0, "у прежнего жильца письма есть");
		FOR k := 0 TO n - 1 DO
			UnitAssert.True((ev[k].to.gen = a.gen) OR (ev[k].from.gen = a.gen), "письма нового жильца не примешаны")
		END
	END TestLettersAreOfOneActorTenant;

	(* --- граф ----------------------------------------------------------------------------------- *)

	PROCEDURE TestGraphShowsWhoWritesToWhom*;
		VAR a, b, c: ActorV.Ref; e: ARRAY 32 OF ActorVDebug.Edge; n, scanned, lost, i: INTEGER; ok: BOOLEAN;
			ab, ac, ext: INTEGER;
	BEGIN
		UnitAssert.True(ActorVDebug.Enable(4096), "трасса включена");
		New(a); New(b); New(c); Drain;
		FOR i := 1 TO 5 DO SendFwd(a, b) END;
		FOR i := 1 TO 2 DO SendFwd(a, c) END;
		Drain;
		ActorVDebug.Graph(4096, FALSE, e, n, scanned, lost);
		UnitAssert.EqualInt(0, lost, "ничего не потеряно");
		ab := 0; ac := 0; ext := 0;
		FOR i := 0 TO n - 1 DO
			IF ActorV.Same(e[i].from, a) & ActorV.Same(e[i].to, b) THEN ab := e[i].n END;
			IF ActorV.Same(e[i].from, a) & ActorV.Same(e[i].to, c) THEN ac := e[i].n END;
			IF (e[i].from.kind = 0) & ActorV.Same(e[i].to, a) THEN ext := e[i].n END
		END;
		UnitAssert.EqualInt(5, ab, "A -> B пять писем");
		UnitAssert.EqualInt(2, ac, "A -> C два письма");
		UnitAssert.EqualInt(7, ext, "извне в A семь команд");
		UnitAssert.True(e[0].n >= e[1].n, "от частых к редким");
		ActorVDebug.Graph(4096, TRUE, e, n, scanned, lost);
		ab := 0; ext := 0;

		UnitAssert.EqualInt(2, n, "по видам: два ребра");
		FOR i := 0 TO n - 1 DO
			IF e[i].from.kind = 0 THEN ext := ext + e[i].n ELSE ab := ab + e[i].n END
		END;
		UnitAssert.EqualInt(7, ab, "по видам: Echo -> Echo семь писем");
		UnitAssert.EqualInt(7, ext, "по видам: извне семь");

		Drain
	END TestGraphShowsWhoWritesToWhom;

	(* --- зависшие --------------------------------------------------------------------------------- *)

	PROCEDURE TestStuckActorInBackoffIsFound*;
		VAR r, calm: ActorV.Ref; rows: ARRAY 8 OF ActorVDebug.StuckRow; n, i, k: INTEGER; ok, early: BOOLEAN; found: BOOLEAN;
	BEGIN
		ActorV.SetRootBackoff(600, 600, 1, 0);
		New(r); New(calm); Drain;
		SendOp(r, opBoom); Drain;
		FOR i := 1 TO 5 DO ok := SendNum(r, i) END;
		FOR i := 1 TO 5 DO ok := SendNum(calm, i) END;
		Drain;
		UnitAssert.EqualInt(ActorV.Mailbox(calm), 0, "спокойный актор разобрал письма");
		UnitAssert.True(ActorVDebug.Sample() >= 1, "срез снят");
		early := ActorVDebug.Stuck(100000, rows, n);
		UnitAssert.True(~early, "слишком молодой срез не годится");
		WaitMs(60);
		FOR i := 1 TO 3 DO ok := SendNum(r, i) END;
		UnitAssert.True(ActorVDebug.Stuck(30, rows, n), "срез достаточно стар");
		found := FALSE;
		FOR k := 0 TO n - 1 DO
			IF ActorV.Same(rows[k].info.ref, r) THEN
				found := TRUE;
				UnitAssert.EqualInt(ActorVDebug.whyBackoff, rows[k].why, "причина — задержка перезапуска");
				UnitAssert.True(rows[k].info.mailbox > rows[k].was, "ящик растёт")
			END;
			UnitAssert.True(~ActorV.Same(rows[k].info.ref, calm), "спокойный не зависший")
		END;
		UnitAssert.True(found, "актор в задержке найден");
		WaitMs(700)
	END TestStuckActorInBackoffIsFound;

	PROCEDURE TestProgressingActorIsNotStuck*;
		VAR r: ActorV.Ref; rows: ARRAY 8 OF ActorVDebug.StuckRow; n, i, k, d: INTEGER; ok: BOOLEAN;
	BEGIN
		New(r); Drain;
		FOR i := 1 TO 100 DO ok := SendNum(r, i) END;
		UnitAssert.True(ActorVDebug.Sample() >= 1, "срез снят");
		Sleep(5);
		d := ActorV.Run(40);	(* актор берёт письма: голова ящика сдвигается *)
		UnitAssert.True(ActorV.Mailbox(r) > 0, "письма ещё остались");
		FOR i := 1 TO 80 DO ok := SendNum(r, i) END;	(* ящик снова не короче, чем в срезе: только голова говорит, что письма брались *)
		UnitAssert.True(ActorVDebug.Stuck(1, rows, n), "срез достаточно стар");
		FOR k := 0 TO n - 1 DO
			UnitAssert.True(~ActorV.Same(rows[k].info.ref, r), "актор, берущий письма, не зависший")
		END;
		Drain
	END TestProgressingActorIsNotStuck;

	PROCEDURE TestActorWaitingForExecutorIsStuckAsQueued*;
	(* Письма лежат, исполнитель между срезами не запускался: голова ящика та же — актор стоит в очереди. *)
		VAR r: ActorV.Ref; rows: ARRAY 8 OF ActorVDebug.StuckRow; n, i, k: INTEGER; ok, found: BOOLEAN;
	BEGIN
		New(r); Drain;
		FOR i := 1 TO 10 DO ok := SendNum(r, i) END;
		UnitAssert.True(ActorVDebug.Sample() >= 1, "срез снят");
		UnitAssert.True(ActorVDebug.Stuck(0, rows, n), "срез есть");
		found := FALSE;
		FOR k := 0 TO n - 1 DO
			IF ActorV.Same(rows[k].info.ref, r) THEN
				found := TRUE;
				UnitAssert.EqualInt(ActorVDebug.whyQueued, rows[k].why, "причина — не дошла очередь")
			END
		END;
		UnitAssert.True(found, "стоящий актор найден");
		Drain
	END TestActorWaitingForExecutorIsStuckAsQueued;


	(* --- отчёты (текст окон) ------------------------------------------------------------------ *)

	PROCEDURE TestReportsDescribeActorsLettersTrapsAndGraph*;
		VAR a, b: ActorV.Ref; t: TextModels.Model; f: TextMappers.Formatter; txt: ARRAY 16384 OF CHAR; i: INTEGER; ok: BOOLEAN;
	BEGIN
		UnitAssert.True(ActorVDebug.Enable(4096), "трасса включена");
		New(a); New(b); Drain;
		FOR i := 1 TO 3 DO SendFwd(a, b) END;
		SendOp(b, opBoom);
		Drain;
		FOR i := 1 TO 30 DO ok := SendNum(b, i) END;

		t := TextModels.dir.New(); f.ConnectTo(t);
		ActorVDebugView.WriteActors(f);
		TextOf(t, txt);
		UnitAssert.True(Has(txt, "Акторы ActorV: живых"), "заголовок списка акторов");
		UnitAssert.True(Has(txt, "Actor_devVDebug.Echo"), "вид в списке");
		UnitAssert.True(Has(txt, "последовательный"), "исполнитель назван");
		UnitAssert.True(Has(txt, "Actor_devVDebug.Echo#"), "актор с ящиком в списке");
		UnitAssert.True(Has(txt, "готов"), "состояние актора");

		t := TextModels.dir.New(); f.ConnectTo(t);
		ActorVDebugView.WriteLetters(f, a);
		TextOf(t, txt);
		UnitAssert.True(Has(txt, "послал "), "актор A писал другим");
		UnitAssert.True(Has(txt, "Actor_devVDebug.Fwd"), "тип письма назван");

		t := TextModels.dir.New(); f.ConnectTo(t);
		ActorVDebugView.WriteTraps(f);
		TextOf(t, txt);
		UnitAssert.True(Has(txt, "ТРАП 77"), "трап в отчёте");
		UnitAssert.True(Has(txt, "Actor_devVDebug.Crash2"), "кадр стека с модулем и процедурой");

		t := TextModels.dir.New(); f.ConnectTo(t);
		ActorVDebugView.WriteGraph(f);
		TextOf(t, txt);
		UnitAssert.True(Has(txt, "digraph actors {"), "DOT");
		UnitAssert.True(Has(txt, '"Actor_devVDebug.Echo" -> "Actor_devVDebug.Echo"'), "ребро между видами");
		Drain
	END TestReportsDescribeActorsLettersTrapsAndGraph;

	PROCEDURE TestStuckReportTakesSampleThenFindsStandingActor*;
		VAR r: ActorV.Ref; t: TextModels.Model; f: TextMappers.Formatter; txt: ARRAY 4096 OF CHAR; i: INTEGER; ok: BOOLEAN;
	BEGIN
		ActorV.SetRootBackoff(600, 600, 1, 0);
		New(r); Drain;
		SendOp(r, opBoom); Drain;
		FOR i := 1 TO 4 DO ok := SendNum(r, i) END;
		t := TextModels.dir.New(); f.ConnectTo(t);
		ActorVDebugView.WriteStuck(f, 0);
		TextOf(t, txt);
		UnitAssert.True(Has(txt, "Срез снят") OR Has(txt, "Зависшие"), "срез снят");
		Sleep(40);
		t := TextModels.dir.New(); f.ConnectTo(t);
		ActorVDebugView.WriteStuck(f, 10);
		TextOf(t, txt);
		UnitAssert.True(Has(txt, "ждёт перезапуска"), "причина названа словами");
		WaitMs(700)
	END TestStuckReportTakesSampleThenFindsStandingActor;

END Actor_devVDebug.

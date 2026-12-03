MODULE Actor_devThreadsProbe;
(** ОПЫТНЫЙ МОДУЛЬ, не тест и не библиотека (шаг 8 docs/vactors-plan.md):
	можно ли исполнять акторов без указателей на рабочих нитях ОС.

	Рабочая нить (pthread, LinThreads) владеет своими акторами: состояние —
	запись Counter без указателей в памяти mmap, письмо — запись Msg без
	указателей. Разбор — SYSTEM.THISRECORD и вызов метода, как в ActorV и
	ActorDense: описатель типа и код модуля только читаются. Письмо своему
	актору идёт в местное кольцо нити (без атомарных операций), чужому — в
	ящик нити-владельца: ограниченная очередь многих писателей и одного
	читателя (Вьюков) на CAS из libatomic (Actor_devAtomic). Писем в
	обороте M = MSGS * THREADS, ящик и кольцо вмещают M — очередь не
	переполняется, нити не ждут друг друга.

	Главная нить тем временем крутит обычных акторов ActorV (кольцо
	передачи письма), мусорит кучу и зовёт Kernel.Collect каждые GCMS мс.

	В конце: письма не потерялись (в очередях ровно M), сумма счётчиков
	акторов равна числу обработанных писем, ActorV доставил все свои.

	Трап в рабочей нити. LinKernel.HandleTrap первым делом смотрит нить: не главная —
	обработчик рабочей нити, поставленный LinKernel.SetWorkerTrap (здесь OnWorkerTrap:
	siglongjmp в точку восстановления нити, письмо теряется, нить шлёт замену); без
	обработчика — строка отчёта без кучи и выход с кодом 3. NEW и Kernel.Collect на
	рабочей нити — трап Kernel.foreignThread до кучи (ADR 0047).

	Параметры (--KEY=значение):
		THREADS	рабочих нитей (1);
		MS	длительность, мс (1000);
		REMOTE	процент писем на чужую нить (50);
		ACT	акторов на нить (1024);
		MSGS	писем в обороте на нить (256);
		GC	1 — главная нить мусорит и собирает (1);
		GCMS	период Kernel.Collect, мс (10);
		TRAP	каждое TRAP-е письмо нити — трап (ASSERT и обращение по
			адресу 8 по очереди), 0 — нет (0);
		GUARD	1 — обработчик рабочих нитей поставлен (1); 0 — нет: трап рабочей нити
			завершает процесс с кодом 3;
		NEWW	каждое NEWW-е письмо нити делает NEW в рабочей нити (0) —
			нарушение правила: ядро даёт трап, письмо теряется.

	Строки: "THREADS phase=… ключ=значение"; последняя — phase=done ok=1|0.
	Запуск: tools/threads-probe.sh *)

	IMPORT S := SYSTEM, Kernel, LinKernel, Console, Strings, Dialog, Libc := LinLibc, LinThreads,
		At := Actor_devAtomic, Sys := Actor_devThreadsLibc, ActorV;

	CONST
		maxW = 64;
		cap = 16384;	(* ёмкость кольца и ящика, степень двойки, >= M *)
		wStride = 512;	(* байт на управляющий блок нити; enq — со смещения 256 *)
		enqOff = 256;
		go = 0; trapAssert = 1; trapNil = 2; newObj = 3;
		vActors = 64; vLetters = 16;

	TYPE
		Msg = RECORD what, to, hops, from: INTEGER END;
		PMsg = POINTER [untagged] TO Msg;
		Cell = RECORD seq, pad0, pad1, pad2: INTEGER; m: Msg END;	(* 32 байта *)
		PCell = POINTER [untagged] TO Cell;

		State = ABSTRACT RECORD END;
		Counter = RECORD (State) n, hops: LONGINT END;

		WorkerRec = RECORD
			idx, base, deq, lh, lt, rnd: INTEGER;
			started, finished, armed, lastSig, lastErr: INTEGER;
			processed, remote, traps, news: LONGINT;
			tid, inbox, local, states: S.ADDRESS
		END;
		W = POINTER [untagged] TO WorkerRec;

		Junk = POINTER TO RECORD next: Junk; a: ARRAY 6 OF INTEGER END;
		Obj = POINTER TO RECORD x: INTEGER END;

		Hop = RECORD (ActorV.Msg) n: INTEGER END;
		Hopper = RECORD (ActorV.State) got: INTEGER; me: INTEGER END;

	VAR
		ctl, stopAdr: S.ADDRESS;	(* управляющие блоки нитей; флаг остановки *)
		nW, perW, remotePct, trapEvery, newEvery: INTEGER;
		counterTyp: S.ADDRESS;
		guard: BOOLEAN;
		jb: ARRAY maxW OF Libc.sigjmp_buf;
		threads: ARRAY maxW OF LinThreads.Thread;
		mainTraps: INTEGER;
		(* главная нить *)
		hoppers: ActorV.Kind;
		vrefs: ARRAY vActors OF ActorV.Ref;
		vHops: LONGINT;
		keep: Junk; nkeep: INTEGER;

	(* --- вывод -------------------------------------------------------------- *)

	PROCEDURE Wr (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr(s)
	END Wr;

	PROCEDURE P (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Wr(" "); Wr(key); Wr("="); Wr(s)
	END P;

	PROCEDURE Head (IN phase: ARRAY OF CHAR);
	BEGIN
		Wr("THREADS phase="); Wr(phase); P("threads", nW); P("word", SIZE(S.ADDRESS) * 8)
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

	PROCEDURE Now (): LONGINT;
		VAR ts: Libc.timespec_t; sec: LONGINT;
	BEGIN
		IF Libc.clock_gettime(Libc.CLOCK_MONOTONIC, ts) # 0 THEN RETURN Kernel.Time() * 1000000 END;
		sec := ts.tv_sec;	(* i386: time_t — INTEGER, произведение переполнилось бы *)
		RETURN sec * 1000000000 + ts.tv_nsec
	END Now;

	(* --- память и очереди (рабочие нити: без кучи, без Kernel) ----------- *)

	PROCEDURE WAt (i: INTEGER): W;
	BEGIN
		RETURN S.VAL(W, ctl + i * wStride)
	END WAt;

	PROCEDURE Map (bytes: INTEGER): S.ADDRESS;
		VAR a: S.ADDRESS;
	BEGIN
		a := Libc.mmap(0, bytes, Libc.PROT_READ + Libc.PROT_WRITE, Libc.MAP_PRIVATE + Libc.MAP_ANON, -1, 0);
		ASSERT(a # Libc.MAP_FAILED, 60);
		RETURN a
	END Map;

	PROCEDURE PushLocal (w: W; IN m: Msg);
		VAR p: PMsg;
	BEGIN
		ASSERT(w.lt - w.lh < cap, 61);
		p := S.VAL(PMsg, w.local + (w.lt MOD cap) * SIZE(Msg)); p^ := m; INC(w.lt)
	END PushLocal;

	PROCEDURE PopLocal (w: W; OUT m: Msg): BOOLEAN;
		VAR p: PMsg;
	BEGIN
		IF w.lh = w.lt THEN RETURN FALSE END;
		p := S.VAL(PMsg, w.local + (w.lh MOD cap) * SIZE(Msg)); m := p^; INC(w.lh);
		RETURN TRUE
	END PopLocal;

	PROCEDURE PushIn (dst: W; IN m: Msg): BOOLEAN;
	(* Многие писатели: место занимается CAS на enq, письмо публикуется
	   записью seq с release. *)
		VAR enq: S.ADDRESS; pos, seq, exp: INTEGER; c: PCell;
	BEGIN
		enq := S.VAL(S.ADDRESS, dst) + enqOff;
		LOOP
			pos := At.Load(enq, At.relaxed);
			c := S.VAL(PCell, dst.inbox + (pos MOD cap) * SIZE(Cell));
			seq := At.Load(S.ADR(c.seq), At.acquire);
			IF seq = pos THEN
				exp := pos;
				IF At.Cas(enq, S.ADR(exp), pos + 1, At.seqCst, At.relaxed) # 0 THEN EXIT END
			ELSIF seq - pos < 0 THEN RETURN FALSE	(* полон *)
			END
		END;
		c.m := m;
		At.Store(S.ADR(c.seq), pos + 1, At.release);
		RETURN TRUE
	END PushIn;

	PROCEDURE PopIn (w: W; OUT m: Msg): BOOLEAN;
	(* Один читатель — нить-владелец: deq её собственный. *)
		VAR c: PCell; seq: INTEGER;
	BEGIN
		c := S.VAL(PCell, w.inbox + (w.deq MOD cap) * SIZE(Cell));
		seq := At.Load(S.ADR(c.seq), At.acquire);
		IF seq # w.deq + 1 THEN RETURN FALSE END;
		m := c.m;
		At.Store(S.ADR(c.seq), w.deq + cap, At.release);
		INC(w.deq);
		RETURN TRUE
	END PopIn;

	(* --- акторы рабочих нитей ------------------------------------------------ *)

	PROCEDURE (VAR s: State) Receive (w: W; IN m: Msg), NEW, ABSTRACT;

	PROCEDURE (VAR c: Counter) Receive (w: W; IN m: Msg);
		VAR x: INTEGER; o: Obj;
	BEGIN
		CASE m.what OF
		| go: INC(c.n); INC(c.hops, m.hops)
		| trapAssert: ASSERT(m.what = go, 77)
		| trapNil: S.GET(8, x); INC(c.n, x)
		| newObj: NEW(o); o.x := m.hops; INC(w.news); INC(c.n)
		END
	END Receive;

	PROCEDURE Deliver (VAR s: State; w: W; IN m: Msg);
	BEGIN
		s.Receive(w, m)
	END Deliver;

	PROCEDURE CountOf (VAR s: State): LONGINT;
	BEGIN
		WITH s: Counter DO RETURN s.n ELSE RETURN -1 END
	END CountOf;

	PROCEDURE Rand (w: W; n: INTEGER): INTEGER;
	BEGIN
		w.rnd := w.rnd * 1103515245 + 12345;
		RETURN (w.rnd DIV 65536) MOD n
	END Rand;

	PROCEDURE Handle (w: W; VAR m: Msg);
		VAR dst: INTEGER;
	BEGIN
		Deliver(S.THISRECORD(w.states + (m.to - w.base) * SIZE(Counter), counterTyp), w, m);
		INC(w.processed);
		INC(m.hops); m.what := go; m.from := w.idx;
		IF (trapEvery > 0) & (w.processed MOD trapEvery = 0) THEN
			IF ODD(w.processed DIV trapEvery) THEN m.what := trapAssert ELSE m.what := trapNil END
		ELSIF (newEvery > 0) & (w.processed MOD newEvery = 0) THEN m.what := newObj
		END;
		IF (nW > 1) & (Rand(w, 100) < remotePct) THEN
			dst := (w.idx + 1 + Rand(w, nW - 1)) MOD nW
		ELSE dst := w.idx
		END;
		m.to := dst * perW + Rand(w, perW);
		IF dst = w.idx THEN PushLocal(w, m)
		ELSE
			WHILE ~PushIn(WAt(dst), m) DO END;
			INC(w.remote)
		END
	END Handle;

	PROCEDURE Loop (w: W);
		VAR m: Msg; k: INTEGER;
	BEGIN
		LOOP
			IF At.Load(stopAdr, At.acquire) # 0 THEN EXIT END;
			k := 0; WHILE (k < 64) & PopIn(w, m) DO PushLocal(w, m); INC(k) END;
			k := 0; WHILE (k < 256) & PopLocal(w, m) DO Handle(w, m); INC(k) END;
			IF k = 0 THEN k := Sys.sched_yield() END
		END
	END Loop;

	PROCEDURE Replace (w: W);
	(* Письмо, на котором случился трап, потеряно: замена своему актору. *)
		VAR m: Msg;
	BEGIN
		m.what := go; m.hops := 0; m.from := w.idx; m.to := w.base + Rand(w, perW);
		PushLocal(w, m)
	END Replace;

	PROCEDURE [ccall] Worker (arg: S.ADDRESS): S.ADDRESS;
		VAR w: W; res: INTEGER; set: LinThreads.SigSet;
	BEGIN
		res := LinThreads.sigemptyset(S.ADR(set));
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGINT);
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGTERM);
		res := LinThreads.pthread_sigmask(LinThreads.SIG_BLOCK, S.ADR(set), 0);
		w := S.VAL(W, arg);
		w.tid := Sys.pthread_self();
		At.Store(S.ADR(w.started), 1, At.release);
		IF guard THEN
			IF Libc.sigsetjmp(jb[w.idx], 0) # 0 THEN
				w := S.VAL(W, arg); INC(w.traps); Replace(w)
			END;
			w := S.VAL(W, arg); w.armed := 1
		END;
		Loop(w);
		w.armed := 0;
		At.Store(S.ADR(w.finished), 1, At.release);
		RETURN 0
	END Worker;

	(* --- трап рабочей нити: обработчик ядра LinKernel.SetWorkerTrap ---------- *)

	PROCEDURE OnWorkerTrap (sig, err: INTEGER; pc, val, sp, fp: S.ADDRESS);
	(* Зовёт LinKernel.HandleTrap, когда трап не на главной нити. *)
		VAR self: S.ADDRESS; i: INTEGER; w: W;
	BEGIN
		self := Sys.pthread_self();
		FOR i := 0 TO nW - 1 DO
			w := WAt(i);
			IF (w.tid = self) & (w.armed = 1) THEN
				w.lastSig := sig; w.lastErr := err; w.armed := 0;
				Libc.siglongjmp(jb[i], 1)
			END
		END
		(* чужая нить: вернуться — ядро напечатает отчёт и завершит процесс *)
	END OnWorkerTrap;

	PROCEDURE MainTrap (a, b, c: S.ADDRESS);
	BEGIN
		ASSERT(a = 0, 78)
	END MainTrap;

	(* --- главная нить: обычные акторы ActorV ------------------------------ *)

	PROCEDURE (VAR h: Hopper) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR next: Hop;
	BEGIN
		WITH m: Hop DO
			INC(h.got); INC(vHops);
			next := m; next.n := m.n + 1;	(* письмо только для чтения: копия *)
			IF ActorV.Tell(vrefs[(h.me + 1 + next.n MOD 7) MOD vActors], next) THEN END
		| m: ActorV.Started DO
		ELSE
		END
	END Receive;

	PROCEDURE (VAR h: Hopper) Init (IN self: ActorV.Ref; obj: ANYPTR);
	BEGIN
		h.me := self.i
	END Init;

	PROCEDURE SetupV;
		VAR sample: Hopper; none: ActorV.Ref; res, i: INTEGER; m: Hop;
	BEGIN
		ActorV.RegisterKind(sample, hoppers, res); ASSERT(res = ActorV.ok, 63);
		ActorV.Clear(none);
		FOR i := 0 TO vActors - 1 DO ASSERT(ActorV.Spawn(hoppers, none, vrefs[i]), 64) END;
		i := ActorV.Run(-1);
		FOR i := 0 TO vLetters - 1 DO m.n := i; ASSERT(ActorV.Tell(vrefs[i], m), 65) END
	END SetupV;

	PROCEDURE Garbage;
		VAR j: Junk; k: INTEGER;
	BEGIN
		FOR k := 1 TO 200 DO
			NEW(j);
			IF nkeep < 20000 THEN j.next := keep; keep := j; INC(nkeep) END
		END;
		IF nkeep >= 20000 THEN keep := NIL; nkeep := 0 END
	END Garbage;

	(* --- прогон ---------------------------------------------------------------- *)

	PROCEDURE Run*;
		VAR ms, msgs, gcOn, gcMs, i, j, res, inQ, nGc: INTEGER; w: W; m: Msg;
			t0, t1, tg, lastGc, gcMax, gcSum: LONGINT;
			processed, remote, traps, news, sumN, vDelivered0, vHops0: LONGINT;
			c: S.ADDRESS; pc: PCell; ok, all: BOOLEAN;
	BEGIN
		nW := MIN(maxW, MAX(1, GetInt("THREADS", 1)));
		ms := GetInt("MS", 1000); remotePct := GetInt("REMOTE", 50);
		perW := GetInt("ACT", 1024); msgs := GetInt("MSGS", 256);
		gcOn := GetInt("GC", 1); gcMs := GetInt("GCMS", 10);
		trapEvery := GetInt("TRAP", 0); guard := GetInt("GUARD", 1) # 0;
		newEvery := GetInt("NEWW", 0);
		ASSERT(msgs * nW <= cap, 20);
		counterTyp := S.TYP(Counter);
		mainTraps := Kernel.trapCount;

		ctl := Map(maxW * wStride + 4096);
		stopAdr := ctl + maxW * wStride;
		At.Store(stopAdr, 0, At.seqCst);
		FOR i := 0 TO nW - 1 DO
			w := WAt(i);
			w.idx := i; w.base := i * perW; w.rnd := 12345 + i * 7919;
			w.inbox := Map(cap * SIZE(Cell)); w.local := Map(cap * SIZE(Msg));
			w.states := Map(perW * SIZE(Counter));	(* mmap даёт нули: Counter без указателей *)
			FOR j := 0 TO cap - 1 DO
				pc := S.VAL(PCell, w.inbox + j * SIZE(Cell)); pc.seq := j
			END;
			FOR j := 0 TO msgs - 1 DO
				m.what := go; m.hops := 0; m.from := i; m.to := w.base + Rand(w, perW);
				PushLocal(w, m)
			END
		END;
		IF guard THEN LinKernel.SetWorkerTrap(OnWorkerTrap) END;
		SetupV;
		vDelivered0 := hoppers.delivered; vHops0 := vHops;

		t0 := Now();
		FOR i := 0 TO nW - 1 DO
			res := LinThreads.pthread_create(threads[i], 0, S.ADR(Worker), S.VAL(S.ADDRESS, WAt(i)));
			ASSERT(res = 0, 66)
		END;
		REPEAT
			all := TRUE;
			FOR i := 0 TO nW - 1 DO IF At.Load(S.ADR(WAt(i).started), At.acquire) = 0 THEN all := FALSE END END
		UNTIL all;
		t0 := Now(); lastGc := t0; nGc := 0; gcMax := 0; gcSum := 0;
		REPEAT
			res := ActorV.Run(256);
			IF gcOn # 0 THEN
				Garbage;
				IF Now() - lastGc >= LONG(gcMs) * 1000000 THEN
					tg := Now(); Kernel.Collect; lastGc := Now();
					tg := lastGc - tg; INC(gcSum, tg); IF tg > gcMax THEN gcMax := tg END; INC(nGc)
				END
			ELSE res := Sys.usleep(1000)
			END
		UNTIL Now() - t0 >= LONG(ms) * 1000000;
		At.Store(stopAdr, 1, At.seqCst);
		FOR i := 0 TO nW - 1 DO res := LinThreads.pthread_join(threads[i], 0) END;
		t1 := Now();

		IF guard & (trapEvery > 0) & (GetInt("MAINTRAP", 1) # 0) THEN	(* обработчик ядра на главной нити жив *)
			Kernel.Try(MainTrap, 1, 0, 0)
		END;
		mainTraps := Kernel.trapCount - mainTraps;
		LinKernel.SetWorkerTrap(NIL);

		processed := 0; remote := 0; traps := 0; news := 0; sumN := 0; inQ := 0;
		FOR i := 0 TO nW - 1 DO
			w := WAt(i);
			INC(processed, w.processed); INC(remote, w.remote); INC(traps, w.traps); INC(news, w.news);
			INC(inQ, w.lt - w.lh);
			INC(inQ, At.Load(S.VAL(S.ADDRESS, w) + enqOff, At.seqCst) - w.deq);
			FOR j := 0 TO perW - 1 DO
				c := w.states + j * SIZE(Counter);
				INC(sumN, CountOf(S.THISRECORD(c, counterTyp)))
			END
		END;
		ok := (inQ = msgs * nW) & (sumN = processed);
		Head("run"); P("ms", (t1 - t0) DIV 1000000); P("remotePct", remotePct); P("actorsPerThread", perW);
		P("letters", processed); P("lettersPerSec", processed * 1000000000 DIV MAX(1, t1 - t0));
		P("perThreadPerSec", processed * 1000000000 DIV MAX(1, t1 - t0) DIV nW);
		P("remote", remote); P("inFlight", inQ); P("wantInFlight", msgs * nW); P("sumState", sumN);
		P("traps", traps); P("mainTraps", mainTraps); P("newInWorker", news);
		P("gc", nGc); P("gcMaxUs", gcMax DIV 1000); P("gcAvgUs", gcSum DIV MAX(1, nGc) DIV 1000);
		P("mainActorV", hoppers.delivered - vDelivered0); P("mainHops", vHops - vHops0);
		Console.WriteLn;
		ok := ok & (hoppers.delivered - vDelivered0 = vHops - vHops0) & (ActorV.Ready() > 0);
		ok := ok & ((trapEvery = 0) & (newEvery = 0) OR ~guard OR (traps > 0));
		IF guard & (trapEvery > 0) & (GetInt("MAINTRAP", 1) # 0) THEN ok := ok & (mainTraps = 1)
		ELSE ok := ok & (mainTraps = 0)
		END;
		ok := ok & (news = 0);	(* NEW на рабочей нити не проходит: трап ядра *)
		Head("done"); IF ok THEN Wr(" ok=1") ELSE Wr(" ok=0") END; Console.WriteLn
	END Run;

	PROCEDURE Cost*;
	(** Цена вызовов, на которых стоит страховка и очереди: pthread_self,
		Load, Cas, FetchAdd — нс на вызов в одной нити. *)
		VAR t: LONGINT; i, n, x, exp: INTEGER; a: S.ADDRESS; s: S.ADDRESS; v: INTEGER;
	BEGIN
		n := 10000000; a := S.ADR(v); v := 0;
		t := Now(); FOR i := 1 TO n DO s := Sys.pthread_self() END; t := Now() - t;
		Wr("THREADS phase=cost"); P("word", SIZE(S.ADDRESS) * 8); P("selfPs", t * 1000 DIV n);
		t := Now(); FOR i := 1 TO n DO x := At.Load(a, At.acquire) END; t := Now() - t; P("loadPs", t * 1000 DIV n);
		t := Now(); FOR i := 1 TO n DO exp := v; x := At.Cas(a, S.ADR(exp), exp + 1, At.seqCst, At.relaxed) END;
		t := Now() - t; P("casPs", t * 1000 DIV n);
		t := Now(); FOR i := 1 TO n DO x := At.FetchAdd(a, 1, At.seqCst) END; t := Now() - t; P("xaddPs", t * 1000 DIV n);
		P("v", v); Console.WriteLn
	END Cost;

	PROCEDURE NewCost*;
	(** Цена горячего NEW на главной нити: малая запись и массив из 4 элементов,
		лучшая из 5 попыток по 10 млн, пс на NEW (сборка мусора входит). *)
		VAR t, best, bestA: LONGINT; i, k, n: INTEGER; o: Obj; a: POINTER TO ARRAY OF INTEGER;
	BEGIN
		n := 10000000; best := MAX(LONGINT); bestA := MAX(LONGINT);
		FOR k := 1 TO 5 DO
			t := Now(); FOR i := 1 TO n DO NEW(o) END; t := Now() - t;
			IF t < best THEN best := t END;
			t := Now(); FOR i := 1 TO n DO NEW(a, 4) END; t := Now() - t;
			IF t < bestA THEN bestA := t END
		END;
		Wr("THREADS phase=newcost"); P("word", SIZE(S.ADDRESS) * 8);
		P("newRecPs", best * 1000 DIV n); P("newArrPs", bestA * 1000 DIV n); Console.WriteLn
	END NewCost;

END Actor_devThreadsProbe.

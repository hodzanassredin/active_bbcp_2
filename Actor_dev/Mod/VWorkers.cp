MODULE Actor_devVWorkers;
(** ОПЫТНЫЙ МОДУЛЬ, не тест и не библиотека (пункт 6а.6 docs/vactors-plan.md,
	ADR 0052): надзор за работой акторов ActorV на рабочих нитях ОС.

	Актор (вид Owner, ребёнок актора-надзирателя Boss) живёт на главной нити
	и отдаёт работу (Job — запись без указателей) рабочей нити: кольцо
	«главная -> нить» и кольцо «нить -> главная», по одному писателю и
	одному читателю, номера — Actor_devAtomic (acquire/release). Нить
	делает работу без кучи и кладёт ответ в своё кольцо; главная нить
	(Poll) разбирает ответы: удача — письмо Done актору, трап — отказ
	актора ActorV.Failed, дальше решает стратегия его родителя
	(перезапуск с обнулением состояния, задержка SetBackoff, остановка).

	Трап рабочей нити ловит обработчик ядра LinKernel.SetWorkerTrap (ADR
	0047): siglongjmp в точку восстановления нити; работа, на которой
	случился трап, уходит ответом «отказ». Сам актор на рабочей нити не
	исполняется: исполнителя ActorV на нитях нет (ActorV однонитевый) —
	это открыто (ADR 0052).

	Параметры (--KEY=значение): THREADS (2), OWNERS (64), JOBS (100000),
	TRAP — каждая TRAP-я работа трапит (ASSERT и чтение по адресу 8 по
	очереди), 0 — нет (1000); BACKOFF — задержка перезапуска, мс (0).
	Строки "VWORK phase=… ключ=значение"; последняя — phase=done ok=1|0.
	Запуск: tools/vworkers-probe.sh *)

	IMPORT S := SYSTEM, Kernel, LinKernel, Console, Strings, Dialog, Libc := LinLibc, LinThreads,
		At := Actor_devAtomic, Sys := Actor_devThreadsLibc, ActorV;

	CONST
		maxW = 16;
		cap = 4096;	(* кольцо, степень двойки *)
		wStride = 1024;	(* управляющий блок нити; номера колец — по своей строке кеша *)
		offJT = 256; offJH = 384; offRT = 512; offRH = 640;
		jobOk = 0; jobTrap = 1; jobFailed = 2;

	TYPE
		Job = RECORD owner: ActorV.Ref; x, what, res, pad: INTEGER END;	(* 32 байта *)
		PJob = POINTER [untagged] TO Job;

		WorkerRec = RECORD
			idx, started, finished, armed, traps, jh, rt, pad: INTEGER;
			jobs, results, tid: S.ADDRESS;
			cur: Job
		END;
		W = POINTER [untagged] TO WorkerRec;

		Work = RECORD (ActorV.Msg) x, trap: INTEGER END;
		Done = RECORD (ActorV.Msg) res: INTEGER END;

		Own = RECORD (ActorV.State) sent, done, sum: INTEGER END;
		Boss = RECORD (ActorV.State) END;

	VAR
		ctl, stopAdr: S.ADDRESS;
		nW: INTEGER;
		jb: ARRAY maxW OF Libc.sigjmp_buf;
		threads: ARRAY maxW OF LinThreads.Thread;
		owners, bosses: ActorV.Kind;
		oks, fails, failedTrue, submitted: LONGINT;

	(* --- вывод и параметры ------------------------------------------------------- *)

	PROCEDURE Wr (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr(s)
	END Wr;

	PROCEDURE P (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Wr(" "); Wr(key); Wr("="); Wr(s)
	END P;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN RETURN def END;
		Strings.StringToInt(s, x, res);
		IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Map (bytes: INTEGER): S.ADDRESS;
		VAR a: S.ADDRESS;
	BEGIN
		a := Libc.mmap(0, bytes, Libc.PROT_READ + Libc.PROT_WRITE, Libc.MAP_PRIVATE + Libc.MAP_ANON, -1, 0);
		ASSERT(a # Libc.MAP_FAILED, 60);
		RETURN a
	END Map;

	PROCEDURE WAt (i: INTEGER): W;
	BEGIN
		RETURN S.VAL(W, ctl + i * wStride)
	END WAt;

	PROCEDURE Adr (w: W; off: INTEGER): S.ADDRESS;
	BEGIN
		RETURN S.VAL(S.ADDRESS, w) + off
	END Adr;

	(* --- рабочая нить: без кучи, без Kernel ------------------------------------------ *)

	PROCEDURE PutResult (w: W; IN j: Job);
		VAR p: PJob;
	BEGIN
		WHILE w.rt - At.Load(Adr(w, offRH), At.acquire) >= cap DO IF Sys.sched_yield() = 0 THEN END END;
		p := S.VAL(PJob, w.results + (w.rt MOD cap) * SIZE(Job)); p^ := j;
		INC(w.rt); At.Store(Adr(w, offRT), w.rt, At.release)
	END PutResult;

	PROCEDURE DoJob (w: W);
		VAR x: INTEGER;
	BEGIN
		IF w.cur.what = jobTrap THEN
			IF ODD(w.traps) THEN ASSERT(w.cur.what = jobOk, 77) ELSE S.GET(8, x); INC(w.cur.res, x) END
		END;
		w.cur.res := 2 * w.cur.x; w.cur.what := jobOk
	END DoJob;

	PROCEDURE Loop (w: W);
		VAR p: PJob;
	BEGIN
		LOOP
			IF At.Load(stopAdr, At.acquire) # 0 THEN EXIT END;
			IF w.jh = At.Load(Adr(w, offJT), At.acquire) THEN
				IF Sys.sched_yield() = 0 THEN END
			ELSE
				p := S.VAL(PJob, w.jobs + (w.jh MOD cap) * SIZE(Job)); w.cur := p^;
				DoJob(w);
				PutResult(w, w.cur);
				INC(w.jh); At.Store(Adr(w, offJH), w.jh, At.release)
			END
		END
	END Loop;

	PROCEDURE [ccall] Worker (arg: S.ADDRESS): S.ADDRESS;
		VAR w: W; res: INTEGER; set: LinThreads.SigSet;
	BEGIN
		res := LinThreads.sigemptyset(S.ADR(set));
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGINT);
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGTERM);
		res := LinThreads.pthread_sigmask(LinThreads.SIG_BLOCK, S.ADR(set), 0);
		w := S.VAL(W, arg);
		w.tid := Sys.pthread_self();
		IF Libc.sigsetjmp(jb[w.idx], 0) # 0 THEN	(* трап в работе: ответ «отказ» *)
			w := S.VAL(W, arg); INC(w.traps);
			w.cur.what := jobFailed; PutResult(w, w.cur);
			INC(w.jh); At.Store(Adr(w, offJH), w.jh, At.release)
		END;
		w := S.VAL(W, arg); w.armed := 1;
		At.Store(Adr(w, 0) + 4, 1, At.release);	(* started *)
		Loop(w);
		w.armed := 0;
		At.Store(Adr(w, 0) + 8, 1, At.release);	(* finished *)
		RETURN 0
	END Worker;

	PROCEDURE OnWorkerTrap (sig, err: INTEGER; pc, val, sp, fp: S.ADDRESS);
		VAR self: S.ADDRESS; i: INTEGER; w: W;
	BEGIN
		self := Sys.pthread_self();
		FOR i := 0 TO nW - 1 DO
			w := WAt(i);
			IF (w.tid = self) & (w.armed = 1) THEN w.armed := 0; Libc.siglongjmp(jb[i], 1) END
		END
	END OnWorkerTrap;

	(* --- главная нить: акторы и ответы ------------------------------------------------ *)

	PROCEDURE Submit (IN owner: ActorV.Ref; x, what: INTEGER);
		VAR w: W; t: INTEGER; p: PJob;
	BEGIN
		w := WAt(owner.i MOD nW);
		t := At.Load(Adr(w, offJT), At.relaxed);
		WHILE t - At.Load(Adr(w, offJH), At.acquire) >= cap DO IF Sys.sched_yield() = 0 THEN END END;
		p := S.VAL(PJob, w.jobs + (t MOD cap) * SIZE(Job));
		p.owner := owner; p.x := x; p.what := what; p.res := 0; p.pad := 0;
		At.Store(Adr(w, offJT), t + 1, At.release);
		INC(submitted)
	END Submit;

	PROCEDURE (VAR s: Own) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Work DO
			INC(s.sent);
			IF m.trap # 0 THEN Submit(self, m.x, jobTrap) ELSE Submit(self, m.x, jobOk) END
		| m: Done DO INC(s.done); INC(s.sum, m.res)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Boss) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
	END Receive;

	PROCEDURE Poll (): INTEGER;
	(* Ответы рабочих нитей: удача — письмо Done, отказ — ActorV.Failed. *)
		VAR i, h, n: INTEGER; w: W; p: PJob; d: Done;
	BEGIN
		n := 0;
		FOR i := 0 TO nW - 1 DO
			w := WAt(i);
			h := At.Load(Adr(w, offRH), At.relaxed);
			WHILE h # At.Load(Adr(w, offRT), At.acquire) DO
				p := S.VAL(PJob, w.results + (h MOD cap) * SIZE(Job));
				IF p.what = jobFailed THEN
					INC(fails);
					IF ActorV.Failed(p.owner) THEN INC(failedTrue) END
				ELSE
					INC(oks); d.res := p.res;
					IF ActorV.Tell(p.owner, d) THEN END
				END;
				INC(h); At.Store(Adr(w, offRH), h, At.release); INC(n)
			END
		END;
		RETURN n
	END Poll;

	PROCEDURE Run*;
		VAR nOwn, jobs, trapEvery, backoff, i, j, res, k: INTEGER; w: W; all, ok: BOOLEAN;
			boss, none: ActorV.Ref; refs: POINTER TO ARRAY OF ActorV.Ref; m: Work;
			sBoss: Boss; sOwn: Own; r0, f0, d0, a0, a1, t0: LONGINT; traps: INTEGER;
	BEGIN
		nW := MIN(maxW, MAX(1, GetInt("THREADS", 2)));
		nOwn := GetInt("OWNERS", 64); jobs := GetInt("JOBS", 100000);
		trapEvery := GetInt("TRAP", 1000); backoff := GetInt("BACKOFF", 0);
		oks := 0; fails := 0; failedTrue := 0; submitted := 0;
		IF owners = NIL THEN
			ActorV.RegisterKind(sOwn, owners, res); ASSERT(res = ActorV.ok, 61);
			ActorV.RegisterKind(sBoss, bosses, res); ASSERT(res = ActorV.ok, 62)
		END;
		ActorV.SetStrategy(bosses, ActorV.restart, MAX(INTEGER));
		IF backoff > 0 THEN ActorV.SetBackoff(bosses, backoff, 8 * backoff, 2, 1000) END;
		ActorV.Clear(none);
		ASSERT(ActorV.Spawn(bosses, none, boss), 63);
		NEW(refs, nOwn);
		FOR i := 0 TO nOwn - 1 DO ASSERT(ActorV.Spawn(owners, boss, refs[i]), 64) END;
		k := ActorV.Run(-1);

		ctl := Map(maxW * wStride + 4096); stopAdr := ctl + maxW * wStride;
		At.Store(stopAdr, 0, At.seqCst);
		FOR i := 0 TO nW - 1 DO
			w := WAt(i); w.idx := i;
			w.jobs := Map(cap * SIZE(Job)); w.results := Map(cap * SIZE(Job))
		END;
		LinKernel.SetWorkerTrap(OnWorkerTrap);
		FOR i := 0 TO nW - 1 DO
			res := LinThreads.pthread_create(threads[i], 0, S.ADR(Worker), S.VAL(S.ADDRESS, WAt(i)));
			ASSERT(res = 0, 66)
		END;
		REPEAT
			all := TRUE;
			FOR i := 0 TO nW - 1 DO IF At.Load(Adr(WAt(i), 0) + 4, At.acquire) = 0 THEN all := FALSE END END
		UNTIL all;

		r0 := owners.restarts; f0 := owners.failed; d0 := ActorV.delayed;
		t0 := Kernel.Time(); a0 := -1; j := 0;
		WHILE (oks + fails < jobs) & (Kernel.Time() - t0 < 60000) DO
			IF (a0 < 0) & (j >= jobs DIV 10) THEN a0 := Kernel.AllocCount() END;	(* после прогрева *)
			i := 0;
			WHILE (i < 256) & (j < jobs) DO
				m.x := j; m.trap := 0;
				IF (trapEvery > 0) & ((j + 1) MOD trapEvery = 0) THEN m.trap := 1 END;
				IF ActorV.Tell(refs[j MOD nOwn], m) THEN INC(j) ELSE i := 256 END;
				INC(i)
			END;
			k := ActorV.Run(-1);
			IF Poll() = 0 THEN IF Sys.sched_yield() = 0 THEN END END
		END;
		REPEAT k := ActorV.Run(-1) UNTIL (ActorV.Ready() = 0) & (ActorV.Timers() = 0);
		a1 := Kernel.AllocCount();
		At.Store(stopAdr, 1, At.seqCst);
		FOR i := 0 TO nW - 1 DO res := LinThreads.pthread_join(threads[i], 0) END;
		LinKernel.SetWorkerTrap(NIL);
		traps := 0; FOR i := 0 TO nW - 1 DO INC(traps, WAt(i).traps) END;

		ok := (oks + fails = jobs) & (submitted = jobs) & (fails = traps) & (failedTrue = fails)
			& (owners.failed - f0 = fails) & (a0 >= 0) & (a1 = a0);
		IF backoff = 0 THEN ok := ok & (owners.restarts - r0 = fails)
		ELSE	(* отказ во время задержки сдвигает её: перезапусков не больше отказов *)
			ok := ok & (owners.restarts - r0 > 0) & (owners.restarts - r0 <= fails) & (ActorV.delayed - d0 = fails)
		END;
		IF trapEvery > 0 THEN ok := ok & (fails = jobs DIV trapEvery) END;
		Wr("VWORK phase=run"); P("threads", nW); P("word", SIZE(S.ADDRESS) * 8); P("owners", nOwn); P("jobs", jobs);
		P("ok", oks); P("failed", fails); P("workerTraps", traps); P("restarts", owners.restarts - r0);
		P("delayed", ActorV.delayed - d0); P("ms", Kernel.Time() - t0); P("mainAllocs", a1 - a0); Console.WriteLn;
		Wr("VWORK phase=done"); IF ok THEN Wr(" ok=1") ELSE Wr(" ok=0") END; Console.WriteLn;
		IF ActorV.Stop(boss) THEN END; k := ActorV.Run(-1)
	END Run;

END Actor_devVWorkers.

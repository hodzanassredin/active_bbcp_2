MODULE System_devWorkerThread;
(** Главная нить ОС в ядре (docs/adr/0047-main-thread-check.md): NEW и сборка на рабочей
	нити (pthread) дают трап Kernel.foreignThread до кучи, а трап рабочей нити уходит
	обработчику LinKernel.SetWorkerTrap и не трогает главную нить (её Try, trapCount).

	Рабочая нить: тело — [ccall], точка восстановления — sigsetjmp, обработчик прыгает
	siglongjmp в неё. Всё состояние — глобалы модуля (после siglongjmp регистры не верны). *)

	IMPORT S := SYSTEM, Kernel, LinKernel, Libc := LinLibc, LinThreads, UnitAssert;

	CONST
		doNew = 0; doArr = 1; doCollect = 2; doTrap = 3;
		attemptsMax = 200;

	TYPE
		Obj = POINTER TO RECORD x: INTEGER END;

	VAR
		jb: Libc.sigjmp_buf;
		armed: BOOLEAN;
		mode, attempts, traps, made, lastErr, errOther: INTEGER;
		inMain: BOOLEAN;
		keep: Obj;

	PROCEDURE Handler (sig, err: INTEGER; pc, val, sp, fp: S.ADDRESS);
	BEGIN
		IF armed THEN
			IF (lastErr # 0) & (err # lastErr) & (mode # doTrap) THEN INC(errOther) END;
			lastErr := err;
			Libc.siglongjmp(jb, 1)
		END
	END Handler;

	PROCEDURE Act;
		VAR o: Obj; a: POINTER TO ARRAY OF INTEGER; x: INTEGER;
	BEGIN
		CASE mode OF
		| doNew: NEW(o); o.x := 1; INC(made)
		| doArr: NEW(a, 8); INC(made)
		| doCollect: Kernel.Collect; INC(made)
		| doTrap:
			IF ODD(attempts) THEN ASSERT(attempts < 0, 77) ELSE S.GET(8, x); INC(made, x) END
		END
	END Act;

	PROCEDURE [ccall] Worker (arg: S.ADDRESS): S.ADDRESS;
		VAR res: INTEGER; set: LinThreads.SigSet;
	BEGIN
		res := LinThreads.sigemptyset(S.ADR(set));
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGINT);
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGTERM);
		res := LinThreads.pthread_sigmask(LinThreads.SIG_BLOCK, S.ADR(set), 0);
		inMain := Kernel.InMainThread();
		IF Libc.sigsetjmp(jb, 0) # 0 THEN INC(traps) END;
		armed := TRUE;
		WHILE attempts < attemptsMax DO INC(attempts); Act END;
		armed := FALSE;
		RETURN 0
	END Worker;

	PROCEDURE RunWorker (m: INTEGER);
		VAR t: LinThreads.Thread; res: INTEGER;
	BEGIN
		mode := m; attempts := 0; traps := 0; made := 0; lastErr := 0; errOther := 0;
		inMain := TRUE; armed := FALSE;
		LinKernel.SetWorkerTrap(Handler);
		res := LinThreads.pthread_create(t, 0, S.ADR(Worker), 0);
		ASSERT(res = 0, 60);
		res := LinThreads.pthread_join(t, 0);
		LinKernel.SetWorkerTrap(NIL)
	END RunWorker;

	PROCEDURE HeapAlive;
	(* Куча цела: сборка, выделение и проверка содержимого. *)
		VAR i: INTEGER; o: Obj;
	BEGIN
		keep := NIL;
		FOR i := 1 TO 10000 DO NEW(o); o.x := i; IF i MOD 100 = 0 THEN keep := o END END;
		Kernel.Collect;
		UnitAssert.EqualInt(10000, keep.x, "heap object survived collection")
	END HeapAlive;

	PROCEDURE TestProcMainThread*;
	BEGIN
		UnitAssert.True(Kernel.threadCheck, "LinKernel enabled the thread check");
		UnitAssert.True(Kernel.InMainThread(), "test runs on the main thread");
		UnitAssert.True(Kernel.ThisThread() = Kernel.mainThread, "ThisThread = mainThread");
		UnitAssert.True(Kernel.mainThread # 0, "mainThread known")
	END TestProcMainThread;

	PROCEDURE CheckForeign (m: INTEGER; IN what: ARRAY OF CHAR);
		VAR n0: INTEGER;
	BEGIN
		n0 := Kernel.trapCount;
		RunWorker(m);
		UnitAssert.True(~inMain, "worker is not the main thread");
		UnitAssert.EqualInt(attemptsMax, traps, what);
		UnitAssert.EqualInt(0, made, "nothing allocated or collected on the worker");
		UnitAssert.EqualInt(Kernel.foreignThread, lastErr, "trap number is foreignThread");
		UnitAssert.EqualInt(0, errOther, "every trap had the same number");
		UnitAssert.EqualInt(n0, Kernel.trapCount, "main thread saw no trap");
		HeapAlive
	END CheckForeign;

	PROCEDURE TestProcNewInWorker*;
	BEGIN
		CheckForeign(doNew, "every NEW on the worker trapped")
	END TestProcNewInWorker;

	PROCEDURE TestProcArrInWorker*;
	BEGIN
		CheckForeign(doArr, "every NEW(array) on the worker trapped")
	END TestProcArrInWorker;

	PROCEDURE TestProcCollectInWorker*;
	BEGIN
		CheckForeign(doCollect, "every Collect on the worker trapped")
	END TestProcCollectInWorker;

	PROCEDURE MainCrash (a, b, c: S.ADDRESS);
	BEGIN
		HALT(42)
	END MainCrash;

	PROCEDURE TestProcWorkerTrapMainUntouched*;
		VAR n0: INTEGER;
	BEGIN
		n0 := Kernel.trapCount;
		RunWorker(doTrap);
		UnitAssert.EqualInt(attemptsMax, traps, "every worker trap went to the worker handler");
		UnitAssert.EqualInt(0, made, "no worker trap was skipped");
		UnitAssert.EqualInt(n0, Kernel.trapCount, "main thread saw no trap");
		Kernel.Try(S.VAL(Kernel.TryHandler, S.ADR(MainCrash)), 0, 0, 0);
		UnitAssert.EqualInt(n0 + 1, Kernel.trapCount, "main Try still catches its trap");
		UnitAssert.EqualInt(42, Kernel.err, "main trap number");
		HeapAlive
	END TestProcWorkerTrapMainUntouched;

END System_devWorkerThread.

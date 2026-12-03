MODULE Actor_devVOs;
(** Платформа под исполнителем акторов (ActorVOs, ADR 0082): одни и те же проверки на Linux и на Windows (wine).
	Память вне кучи, нити, мьютекс и условная переменная, откат после трапа нити (Guard/Unwind/SetTrap). Часы,
	файлы, процессы и TCP (модуль Os, ADR 0093) проверяет System_devOs. Нити ничего не выделяют в куче: они не
	зарегистрированы в ядре. *)

	IMPORT S := SYSTEM, VOs := ActorVOs, Os, UnitAssert;

	CONST
		maxT = 4;
		incs = 2000;

	VAR
		mu: VOs.Mutex; cv: VOs.Cond;
		counter, ready, go, quitting: INTEGER;
		slot, attempts, traps, madeTrap, normalEnds: INTEGER;
		hits: ARRAY 4 OF INTEGER;

	(* ---------- память ---------- *)

	PROCEDURE TestProcMapIsZeroedAndWritable*;
		VAR a: S.ADDRESS; x, i: INTEGER; clean: BOOLEAN;
	BEGIN
		a := VOs.hook.Map(1048576);
		UnitAssert.True(a # 0, "Map gives memory");
		clean := TRUE;
		FOR i := 0 TO 255 DO S.GET(a + i * 4096, x); IF x # 0 THEN clean := FALSE END END;
		UnitAssert.True(clean, "fresh pages are zero");
		S.PUT(a, 12345); S.PUT(a + 1048572, 777);
		S.GET(a, x); UnitAssert.EqualInt(12345, x, "first word");
		S.GET(a + 1048572, x); UnitAssert.EqualInt(777, x, "last word");
		VOs.hook.Unmap(a, 1048576)
	END TestProcMapIsZeroedAndWritable;

	(* ---------- нити, мьютекс, условная переменная ---------- *)

	PROCEDURE Counter (arg: S.ADDRESS);
		VAR i, v: INTEGER;
	BEGIN
		FOR i := 1 TO incs DO
			VOs.hook.Lock(mu); v := counter; counter := v + 1; VOs.hook.Unlock(mu)
		END
	END Counter;

	PROCEDURE TestProcMutexKeepsCounter*;
		VAR t: ARRAY maxT OF VOs.Thread; i: INTEGER;
	BEGIN
		UnitAssert.True(VOs.hook.MutexInit(mu), "mutex init");
		counter := 0;
		FOR i := 0 TO maxT - 1 DO UnitAssert.True(VOs.hook.Start(Counter, 0, t[i]), "thread started") END;
		FOR i := 0 TO maxT - 1 DO VOs.hook.Join(t[i]) END;
		UnitAssert.EqualInt(maxT * incs, counter, "no lost increments")
	END TestProcMutexKeepsCounter;

	PROCEDURE Waiter (arg: S.ADDRESS);
	BEGIN
		VOs.hook.Lock(mu);
		INC(ready); VOs.hook.Signal(cv);
		WHILE go = 0 DO VOs.hook.Wait(cv, mu) END;
		INC(counter);
		VOs.hook.Unlock(mu)
	END Waiter;

	PROCEDURE TestProcCondWakesWaiters*;
		VAR t: ARRAY maxT OF VOs.Thread; i, k: INTEGER;
	BEGIN
		UnitAssert.True(VOs.hook.MutexInit(mu), "mutex init");
		UnitAssert.True(VOs.hook.CondInit(cv), "cond init");
		counter := 0; ready := 0; go := 0;
		FOR i := 0 TO maxT - 1 DO UnitAssert.True(VOs.hook.Start(Waiter, 0, t[i]), "thread started") END;
		k := 0;
		VOs.hook.Lock(mu);
		WHILE (ready < maxT) & (k < 2000) DO INC(k); VOs.hook.Unlock(mu); Os.hook.SleepUs(1000); VOs.hook.Lock(mu) END;
		UnitAssert.EqualInt(maxT, ready, "all waiters are waiting");
		UnitAssert.EqualInt(0, counter, "nobody passed before the broadcast");
		go := 1; VOs.hook.Broadcast(cv);
		VOs.hook.Unlock(mu);
		FOR i := 0 TO maxT - 1 DO VOs.hook.Join(t[i]) END;
		UnitAssert.EqualInt(maxT, counter, "everybody woke up")
	END TestProcCondWakesWaiters;

	(* ---------- откат после трапа нити ---------- *)

	PROCEDURE Trap (pc, sp, fp: S.ADDRESS);
	BEGIN
		VOs.hook.Unwind(slot)
	END Trap;

	PROCEDURE Act (arg: S.ADDRESS);
		VAR x: INTEGER;
	BEGIN
		INC(attempts);
		IF ODD(attempts) THEN ASSERT(attempts < 0, 77) ELSE S.GET(8, x); INC(madeTrap, x) END;
		INC(madeTrap, 1000)	(* сюда не доходим: трап откатывает в Guard *)
	END Act;

	PROCEDURE Quiet (arg: S.ADDRESS);
	BEGIN
		INC(normalEnds)
	END Quiet;

	PROCEDURE Guarded (arg: S.ADDRESS);
		VAR r: BOOLEAN;
	BEGIN
		WHILE attempts < 6 DO
			r := VOs.hook.Guard(slot, Act, 0);
			IF r THEN INC(traps) END
		END;
		IF ~VOs.hook.Guard(slot, Quiet, 0) THEN INC(normalEnds, 10) END
	END Guarded;

	PROCEDURE TestProcGuardReturnsAfterTrap*;
		VAR t: VOs.Thread;
	BEGIN
		slot := 3; attempts := 0; traps := 0; madeTrap := 0; normalEnds := 0;
		VOs.hook.SetTrap(Trap);
		UnitAssert.True(VOs.hook.Start(Guarded, 0, t), "thread started");
		VOs.hook.Join(t);
		VOs.hook.SetTrap(NIL);
		UnitAssert.EqualInt(6, traps, "every trap came back to Guard (assert and access violation alternate)");
		UnitAssert.EqualInt(0, madeTrap, "the code after the trap did not run");
		UnitAssert.EqualInt(11, normalEnds, "a body without a trap returns FALSE from Guard")
	END TestProcGuardReturnsAfterTrap;

END Actor_devVOs.

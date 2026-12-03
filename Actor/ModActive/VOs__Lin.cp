MODULE ActorVOs__Lin;
(** Linux-делегат ActorVOs (ADR 0085): mmap, pthread, sigsetjmp. Часы, файлы, процессы и TCP — в LinOs (ADR 0093). *)

	IMPORT S := SYSTEM, Libc := LinLibc, Thr := LinThreads, LinKernel, ActorVOs;

	TYPE
		Impl = POINTER TO RECORD (ActorVOs.Hook) END;
		Start = POINTER TO RECORD body: ActorVOs.Body; arg: S.ADDRESS END;

	VAR
		jb: ARRAY ActorVOs.maxSlots OF Libc.sigjmp_buf;
		starts: ARRAY ActorVOs.maxSlots OF Start;	(* записи запуска нитей живы, пока нить их не прочла *)
		nextStart: INTEGER;
		trapP: ActorVOs.TrapProc;

	PROCEDURE (h: Impl) Map (bytes: S.ADDRESS): S.ADDRESS;
		VAR a: S.ADDRESS;
	BEGIN
		a := Libc.mmap(0, bytes, Libc.PROT_READ + Libc.PROT_WRITE, Libc.MAP_PRIVATE + Libc.MAP_ANON, -1, 0);
		IF a = Libc.MAP_FAILED THEN a := 0 END;
		RETURN a
	END Map;

	PROCEDURE (h: Impl) Unmap (a, bytes: S.ADDRESS);
		VAR res: INTEGER;
	BEGIN
		IF a # 0 THEN res := Libc.munmap(a, bytes); ASSERT(res = 0, 102) END
	END Unmap;

	PROCEDURE (h: Impl) Yield ();
		VAR r: INTEGER;
	BEGIN
		r := Thr.sched_yield()
	END Yield;

	PROCEDURE (h: Impl) MutexInit (VAR m: ActorVOs.Mutex): BOOLEAN;
	BEGIN
		RETURN Thr.pthread_mutex_init(S.ADR(m), 0) = 0
	END MutexInit;

	PROCEDURE (h: Impl) Lock (VAR m: ActorVOs.Mutex);
		VAR r: INTEGER;
	BEGIN
		r := Thr.pthread_mutex_lock(S.ADR(m))
	END Lock;

	PROCEDURE (h: Impl) Unlock (VAR m: ActorVOs.Mutex);
		VAR r: INTEGER;
	BEGIN
		r := Thr.pthread_mutex_unlock(S.ADR(m))
	END Unlock;

	PROCEDURE (h: Impl) CondInit (VAR c: ActorVOs.Cond): BOOLEAN;
	BEGIN
		RETURN Thr.pthread_cond_init(S.ADR(c), 0) = 0
	END CondInit;

	PROCEDURE (h: Impl) Wait (VAR c: ActorVOs.Cond; VAR m: ActorVOs.Mutex);
		VAR r: INTEGER;
	BEGIN
		r := Thr.pthread_cond_wait(S.ADR(c), S.ADR(m))
	END Wait;

	PROCEDURE (h: Impl) Signal (VAR c: ActorVOs.Cond);
		VAR r: INTEGER;
	BEGIN
		r := Thr.pthread_cond_signal(S.ADR(c))
	END Signal;

	PROCEDURE (h: Impl) Broadcast (VAR c: ActorVOs.Cond);
		VAR r: INTEGER;
	BEGIN
		r := Thr.pthread_cond_broadcast(S.ADR(c))
	END Broadcast;

	PROCEDURE [ccall] Entry (arg: S.ADDRESS): S.ADDRESS;
		VAR st: Start;
	BEGIN
		st := S.VAL(Start, arg);
		st.body(st.arg);
		RETURN 0
	END Entry;

	PROCEDURE (h: Impl) Start (body: ActorVOs.Body; arg: S.ADDRESS; OUT t: ActorVOs.Thread): BOOLEAN;
		VAR st: Start; i: INTEGER;
	BEGIN
		NEW(st); st.body := body; st.arg := arg;
		i := nextStart; nextStart := (nextStart + 1) MOD ActorVOs.maxSlots;
		starts[i] := st;
		RETURN Thr.pthread_create(t, 0, S.ADR(Entry), S.VAL(S.ADDRESS, st)) = 0
	END Start;

	PROCEDURE (h: Impl) Join (t: ActorVOs.Thread);
		VAR r: INTEGER;
	BEGIN
		r := Thr.pthread_join(t, 0)
	END Join;

	PROCEDURE (h: Impl) BlockSignals ();
		VAR set: Thr.SigSet; r: INTEGER;
	BEGIN
		r := Thr.sigemptyset(S.ADR(set));
		r := Thr.sigaddset(S.ADR(set), Thr.SIGINT);
		r := Thr.sigaddset(S.ADR(set), Thr.SIGTERM);
		r := Thr.pthread_sigmask(Thr.SIG_BLOCK, S.ADR(set), 0)
	END BlockSignals;

	PROCEDURE (h: Impl) Guard (slot: INTEGER; body: ActorVOs.Body; arg: S.ADDRESS): BOOLEAN;
	BEGIN
		IF Libc.sigsetjmp(jb[slot], 1) = 0 THEN body(arg); RETURN FALSE
		ELSE RETURN TRUE
		END
	END Guard;

	PROCEDURE (h: Impl) Unwind (slot: INTEGER);
	BEGIN
		Libc.siglongjmp(jb[slot], 1)
	END Unwind;

	PROCEDURE OnTrap (sig, err: INTEGER; pc, val, sp, fp: S.ADDRESS);
		VAR p: ActorVOs.TrapProc;
	BEGIN
		p := trapP;
		IF p # NIL THEN p(pc, sp, fp) END
	END OnTrap;

	PROCEDURE (h: Impl) SetTrap (p: ActorVOs.TrapProc);
	BEGIN
		trapP := p;
		IF p # NIL THEN LinKernel.SetWorkerTrap(OnTrap) ELSE LinKernel.SetWorkerTrap(NIL) END
	END SetTrap;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); ActorVOs.Set(h)
	END Init;

BEGIN
	Init
END ActorVOs__Lin.

MODULE DevProfiler__Lin;
(**
	project	= "BlackBox 2.0"
	organizations	= "Oberon microsystems, BBWFC, OberonCore, BBCP Team"
	contributors	= "Contributors, Ilya E. Ermakov, Ivan Denisov"
	version	= "System/Rsrc/About"
	copyright	= "System/Rsrc/About"
	license	= "The 2-Clause BSD License"
	changes	= ""
	issues	= ""

**)
	(* Sampling profiler for Linux (amd64 and i386, one source; ADR 0086). A SIGPROF timer (setitimer,
	   ITIMER_PROF: CPU time of the whole process) interrupts whichever OS thread is running; the handler
	   runs on that thread, takes pc and frame pointer from the ucontext and walks the frame chain
	   ([fp] = caller's fp, [fp + SIZE(ADDRESS)] = return address) while the return address lies in a
	   profiled module. Memory is read only from frames of BlackBox code, so no address is probed.
	   The handler allocates nothing; samples of all threads go to the tables of DevProfiler under the
	   spin guard busy (a sample that meets the guard taken is dropped and counted in Lost). *)

	IMPORT S := SYSTEM, Libc := LinLibc, Kernel, DevProfiler, Console, Strings, Utf;

	CONST
		maxThr = 64;
		maxDepth = DevProfiler.maxStackDepth;
		defPeriod = 1000;	(* us of CPU time between samples; the kernel rounds up to its tick *)
		defDepth = 24;

	TYPE
		ProfilerHook = POINTER TO RECORD (DevProfiler.ProfilerHook) END;

	VAR
		mutations*: SET;	(** порчи для тестов (Dev_devProfLin): 0 — кадры не обходятся, 1 — Stop не гасит таймер, 2 — все выборки одной нити *)
		hook: ProfilerHook;
		active, busy: INTEGER;
		installed, recording: BOOLEAN;
		period: INTEGER;
		lost: LONGINT;
		procs: ARRAY maxDepth OF INTEGER;	(* scratch of the handler: used under busy *)
		nthr: INTEGER; tid: ARRAY maxThr OF S.ADDRESS; tcount: ARRAY maxThr OF INTEGER;
		othrLost: INTEGER;	(* samples of threads beyond maxThr *)
		sa: Libc.sigaction_t; res: INTEGER;	(* CLOSE *)

	PROCEDURE [code] Xchg (adr: S.ADDRESS; val: INTEGER): INTEGER
		059H,	(* pop ecx: val *)
		087H, 008H,	(* xchg [eax], ecx *)
		089H, 0C8H;	(* mov eax, ecx *)

	PROCEDURE [ccall] Handler (sig: Libc.int; si: Libc.Ptrsiginfo_t; ctx: Libc.Ptrucontext_t);
		VAR pc, bp, sp, ret, nbp, t: S.ADDRESS; p, n, depth, i: INTEGER; more: BOOLEAN;
	BEGIN
		IF active = 0 THEN RETURN END;
		IF Xchg(S.ADR(busy), 1) # 0 THEN INC(lost); RETURN END;
		pc := ctx.uc_mcontext.gregs[Libc.REG_EIP];
		(* thread *)
		t := Libc.pthread_self();
		IF 2 IN mutations THEN t := 1 END;
		i := 0; WHILE (i < nthr) & (tid[i] # t) DO INC(i) END;
		IF i < nthr THEN INC(tcount[i])
		ELSIF nthr < maxThr THEN tid[nthr] := t; tcount[nthr] := 1; INC(nthr)
		ELSE INC(othrLost)
		END;
		(* stack *)
		depth := DevProfiler.StackDepth();
		IF (0 IN mutations) & (depth > 1) THEN depth := 1 END;
		p := DevProfiler.Find(pc);
		IF (depth = 0) OR (p < 0) THEN
			hook.Count(pc)
		ELSE
			procs[0] := p; n := 1;
			bp := ctx.uc_mcontext.gregs[Libc.REG_EBP]; sp := ctx.uc_mcontext.gregs[Libc.REG_ESP];
			more := TRUE;
			WHILE more & (n < depth) DO
				IF (bp < sp) OR (bp MOD 4 # 0) THEN more := FALSE
				ELSE
					S.GET(bp + SIZE(S.ADDRESS), ret); S.GET(bp, nbp);
					p := DevProfiler.Find(ret - 1);
					IF p < 0 THEN more := FALSE
					ELSE
						procs[n] := p; INC(n);
						IF nbp <= bp THEN more := FALSE ELSE bp := nbp END
					END
				END
			END;
			DevProfiler.CountStack(procs, n)
		END;
		busy := 0
	END Handler;

	PROCEDURE SetTimer (us: INTEGER): BOOLEAN;
		VAR it: Libc.itimerval_t;
	BEGIN
		it.it_interval.tv_sec := us DIV 1000000; it.it_interval.tv_usec := us MOD 1000000;
		it.it_value := it.it_interval;
		RETURN Libc.setitimer(Libc.ITIMER_PROF, it, NIL) = 0
	END SetTimer;

	PROCEDURE Install;
		VAR sa: Libc.sigaction_t; res: INTEGER;
	BEGIN
		IF ~installed THEN
			sa.sa_sigaction := Handler;
			res := Libc.sigemptyset(S.ADR(sa.sa_mask));
			sa.sa_flags := Libc.SA_SIGINFO + Libc.SA_RESTART;
			res := Libc.sigaction(Libc.SIGPROF, sa, NIL);
			ASSERT(res = 0, 100);
			installed := TRUE	(* stays: a SIGPROF in flight after Stop must find a handler, not the default action *)
		END
	END Install;

	PROCEDURE (p: ProfilerHook) StartRecording;
		VAR i: INTEGER;
	BEGIN
		ASSERT(~recording, 20);
		Install;
		nthr := 0; othrLost := 0; lost := 0; busy := 0;
		FOR i := 0 TO maxThr - 1 DO tid[i] := 0; tcount[i] := 0 END;
		active := 1; recording := TRUE;
		IF ~SetTimer(period) THEN active := 0; recording := FALSE END;
		ASSERT(recording, 101)
	END StartRecording;

	PROCEDURE (p: ProfilerHook) StopRecording;
	BEGIN
		IF recording THEN
			IF ~(1 IN mutations) THEN
				IF SetTimer(0) THEN END;
				active := 0
			END;
			WHILE busy # 0 DO END;	(* a handler on another thread is still writing *)
			recording := FALSE
		END
	END StopRecording;

	(* ---------- programming interface ---------- *)

	PROCEDURE SetPeriod* (us: INTEGER);
	(** CPU time between two samples, us (default 1000); takes effect at the next Start. The kernel
		rounds it up to its clock tick (1/HZ; 4000 us at HZ = 250), see Samples. *)
	BEGIN
		IF us < 100 THEN us := 100 END;
		IF ~recording THEN period := us END
	END SetPeriod;

	PROCEDURE Period* (): INTEGER;
	BEGIN
		RETURN period
	END Period;

	PROCEDURE Lost* (): LONGINT;
	(** Samples dropped because two handlers met (two threads got SIGPROF at once). *)
	BEGIN
		RETURN lost
	END Lost;

	PROCEDURE Threads* (): INTEGER;
	(** OS threads that got at least one sample since Start. *)
	BEGIN
		RETURN nthr
	END Threads;

	PROCEDURE ThreadSamples* (i: INTEGER): INTEGER;
	(** Samples taken on the i-th thread (0 <= i < Threads), in order of first sample. *)
	BEGIN
		IF (i >= 0) & (i < nthr) THEN RETURN tcount[i] ELSE RETURN 0 END
	END ThreadSamples;

	PROCEDURE WriteFolded* (IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Writes the recorded stacks as "Mod.Proc;Mod.Proc count" lines (root first), the input of flamegraph.pl
		and inferno; res = 0 - done, 1 - the file is not writable. Call after Stop. *)
		VAR f: Libc.PtrFILE; u: ARRAY 1024 OF SHORTCHAR; line: ARRAY 4096 OF CHAR; out: ARRAY 4200 OF SHORTCHAR;
			num: ARRAY 24 OF CHAR; i, count, r, n: INTEGER;
	BEGIN
		Utf.StringToUtf8(path, u, r);
		f := Libc.fopen(S.VAL(Libc.PtrSTR, S.ADR(u)), "w");
		IF f = 0 THEN res := 1; RETURN END;
		FOR i := 0 TO DevProfiler.stSlots - 1 DO
			DevProfiler.Stack(i, line, count);
			IF count > 0 THEN
				Strings.IntToString(count, num);
				line := line + " " + num;
				Utf.StringToUtf8(line, out, r);
				n := 0; WHILE out[n] # 0X DO INC(n) END;
				out[n] := 0AX; INC(n);
				IF Libc.fwrite(S.ADR(out), 1, n, f) < n THEN res := 1 END
			END
		END;
		r := Libc.fclose(f);
		res := 0
	END WriteFolded;

	(* ---------- console commands: Begin ... End around any command ---------- *)

	PROCEDURE EnvInt (IN name: ARRAY OF SHORTCHAR; def: INTEGER): INTEGER;
		VAR p: Libc.PtrSTR; n, i: INTEGER; s: ARRAY 32 OF SHORTCHAR;
	BEGIN
		s := name$;
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(s)));
		IF p = NIL THEN RETURN def END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN def END;
		RETURN n
	END EnvInt;

	PROCEDURE LoadEnv;
		(* BBPROF_LOAD: names of modules (separated by blanks) to load before Start: only the modules loaded at Start are profiled *)
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; i, j: INTEGER; name: ARRAY 64 OF CHAR; m: Kernel.Module;
	BEGIN
		s := "BBPROF_LOAD";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(s)));
		IF p # NIL THEN
			i := 0;
			WHILE p[i] # 0X DO
				WHILE p[i] = " " DO INC(i) END;
				j := 0;
				WHILE (p[i] # 0X) & (p[i] # " ") & (j < LEN(name) - 1) DO name[j] := p[i]; INC(j); INC(i) END;
				name[j] := 0X;
				IF j > 0 THEN m := Kernel.ThisMod(name) END
			END
		END
	END LoadEnv;

	PROCEDURE Begin*;
	(** Starts profiling of all loaded modules. Environment: BBPROF_US (period, us), BBPROF_DEPTH (stack depth),
		BBPROF_LOAD (modules to load first). *)
	BEGIN
		LoadEnv;
		DevProfiler.Reset;
		DevProfiler.SetStackDepth(EnvInt("BBPROF_DEPTH", defDepth));
		SetPeriod(EnvInt("BBPROF_US", defPeriod));
		DevProfiler.Start
	END Begin;

	PROCEDURE Num (x: LONGINT);
		VAR s: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(s)
	END Num;

	PROCEDURE End*;
	(** Stops, writes the folded stacks to the file named by BBPROF_OUT (default prof.folded) and prints
		the totals and the samples per OS thread. *)
		VAR inM, outM, res, i: INTEGER; name: ARRAY 256 OF CHAR; p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; k: INTEGER;
	BEGIN
		DevProfiler.Stop;
		DevProfiler.Samples(inM, outM);
		name := "prof.folded";
		s := "BBPROF_OUT"; p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(s)));
		IF p # NIL THEN
			k := 0; WHILE (p[k] # 0X) & (k < LEN(name) - 1) DO name[k] := p[k]; INC(k) END; name[k] := 0X
		END;
		WriteFolded(name, res);
		Console.WriteStr("PROF samples "); Num(inM + outM); Console.WriteStr(" in modules "); Num(inM);
		Console.WriteStr(" stacks "); Num(DevProfiler.StackCount()); Console.WriteStr(" stacks lost "); Num(DevProfiler.StacksLost());
		Console.WriteStr(" handler overlaps "); Num(lost); Console.WriteStr(" threads "); Num(nthr);
		Console.WriteStr(" file "); Console.WriteStr(name); Console.WriteStr(" res "); Num(res); Console.WriteLn;
		FOR i := 0 TO nthr - 1 DO
			Console.WriteStr("PROF thread "); Num(i); Console.WriteStr(" samples "); Num(tcount[i]); Console.WriteLn
		END
	END End;

BEGIN
	period := defPeriod;
	NEW(hook);
	DevProfiler.SetProfilerHook(hook)
CLOSE
	IF recording THEN hook.StopRecording END;
	IF installed THEN	(* the handler code goes away with the module: a late SIGPROF must be ignored *)
		sa.sa_sigaction := S.VAL(Libc.sa_sigaction_t, Libc.SIG_IGN);
		res := Libc.sigemptyset(S.ADR(sa.sa_mask));
		sa.sa_flags := {};
		res := Libc.sigaction(Libc.SIGPROF, sa, NIL);
		installed := FALSE
	END
END DevProfiler__Lin.

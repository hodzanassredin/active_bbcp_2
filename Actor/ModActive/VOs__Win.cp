MODULE ActorVOs__Win;
(** Windows-делегат ActorVOs (ADR 0085): VirtualAlloc, CreateThread, CRITICAL_SECTION и CONDITION_VARIABLE,
	откат после трапа нити — RtlCaptureContext в Guard и подмена контекста в векторном обработчике исключений
	(тот же приём, что WinKernel.WkRun/Catch; прыжка из самого обработчика нет). *)

	IMPORT S := SYSTEM, W := WinNative, N := WinNtdll, ActorVOs;

	CONST
		ctxBytes = 1264;	(* CONTEXT x64 — 1232 байта, выравнивание 16 — запас *)

	TYPE
		Impl = POINTER TO RECORD (ActorVOs.Hook) END;
		Start = POINTER TO RECORD body: ActorVOs.Body; arg: S.ADDRESS END;
		Ctx = RECORD [align8] b: ARRAY ctxBytes OF BYTE END;

	VAR
		ctx: ARRAY ActorVOs.maxSlots OF Ctx;
		tid: ARRAY ActorVOs.maxSlots OF INTEGER;	(* нить, чей Guard взведён; 0 — слот свободен *)
		armed, resumed, unwound: ARRAY ActorVOs.maxSlots OF INTEGER;
		trapCtx: ARRAY ActorVOs.maxSlots OF S.ADDRESS;	(* контекст исключения этой нити, пока работает SetTrap-процедура *)
		starts: ARRAY ActorVOs.maxSlots OF Start;
		nextStart: INTEGER;
		trapP: ActorVOs.TrapProc;
		veh: S.ADDRESS;
		freq: LONGINT;

	PROCEDURE [code] AlignStack 48H, 83H, 0E4H, 0F0H;	(* and rsp, -16: кадры CP бывают выровнены на 4 *)

	PROCEDURE [code] ThreadId (): INTEGER
		065H, 08BH, 004H, 025H, 048H, 0, 0, 0;	(* mov eax, gs:[48h] — ClientId.UniqueThread в TEB *)

	PROCEDURE (h: Impl) Map (bytes: S.ADDRESS): S.ADDRESS;
	BEGIN
		RETURN W.VirtualAlloc(0, bytes, W.MEM_COMMIT + W.MEM_RESERVE, W.PAGE_READWRITE)
	END Map;

	PROCEDURE (h: Impl) Unmap (a, bytes: S.ADDRESS);
		VAR r: INTEGER;
	BEGIN
		IF a # 0 THEN r := W.VirtualFree(a, 0, W.MEM_RELEASE); ASSERT(r # 0, 102) END
	END Unmap;

	PROCEDURE (h: Impl) Yield ();
		VAR r: INTEGER;
	BEGIN
		r := W.SwitchToThread()
	END Yield;

	PROCEDURE (h: Impl) SleepUs (us: INTEGER);
	BEGIN
		W.Sleep((us + 999) DIV 1000)
	END SleepUs;

	PROCEDURE (h: Impl) NowMs (): LONGINT;
		VAR ft: LONGINT;
	BEGIN
		W.GetSystemTimeAsFileTime(ft);
		RETURN (ft - 116444736000000000) DIV 10000	(* 100 нс от 1601 -> мс от 1970 *)
	END NowMs;

	PROCEDURE (h: Impl) MutexInit (VAR m: ActorVOs.Mutex): BOOLEAN;
	BEGIN
		W.InitializeCriticalSection(S.ADR(m));
		RETURN TRUE
	END MutexInit;

	PROCEDURE (h: Impl) Lock (VAR m: ActorVOs.Mutex);
	BEGIN
		W.EnterCriticalSection(S.ADR(m))
	END Lock;

	PROCEDURE (h: Impl) Unlock (VAR m: ActorVOs.Mutex);
	BEGIN
		W.LeaveCriticalSection(S.ADR(m))
	END Unlock;

	PROCEDURE (h: Impl) CondInit (VAR c: ActorVOs.Cond): BOOLEAN;
	BEGIN
		W.InitializeConditionVariable(S.ADR(c));
		RETURN TRUE
	END CondInit;

	PROCEDURE (h: Impl) Wait (VAR c: ActorVOs.Cond; VAR m: ActorVOs.Mutex);
		VAR r: INTEGER;
	BEGIN
		r := W.SleepConditionVariableCS(S.ADR(c), S.ADR(m), W.INFINITE)
	END Wait;

	PROCEDURE (h: Impl) Signal (VAR c: ActorVOs.Cond);
	BEGIN
		W.WakeConditionVariable(S.ADR(c))
	END Signal;

	PROCEDURE (h: Impl) Broadcast (VAR c: ActorVOs.Cond);
	BEGIN
		W.WakeAllConditionVariable(S.ADR(c))
	END Broadcast;

	PROCEDURE [ms64] Entry (arg: S.ADDRESS): INTEGER;
		VAR st: Start;
	BEGIN
		st := S.VAL(Start, arg);
		st.body(st.arg);
		RETURN 0
	END Entry;

	PROCEDURE (h: Impl) Start (body: ActorVOs.Body; arg: S.ADDRESS; OUT t: ActorVOs.Thread): BOOLEAN;
		VAR st: Start; i, id: INTEGER;
	BEGIN
		NEW(st); st.body := body; st.arg := arg;
		i := nextStart; nextStart := (nextStart + 1) MOD ActorVOs.maxSlots;
		starts[i] := st;
		t := W.CreateThread(0, 0, S.ADR(Entry), S.VAL(S.ADDRESS, st), 0, id);
		RETURN t # 0
	END Start;

	PROCEDURE (h: Impl) Join (t: ActorVOs.Thread);
		VAR r: INTEGER;
	BEGIN
		r := W.WaitForSingleObject(t, W.INFINITE); r := W.CloseHandle(t)
	END Join;

	PROCEDURE (h: Impl) BlockSignals ();
	BEGIN
	END BlockSignals;

	PROCEDURE (h: Impl) Guard (slot: INTEGER; body: ActorVOs.Body; arg: S.ADDRESS): BOOLEAN;
		VAR c: S.ADDRESS;
	BEGIN
		c := (S.ADR(ctx[slot]) + 15) DIV 16 * 16;
		resumed[slot] := 0; unwound[slot] := 0; tid[slot] := ThreadId();
		AlignStack; N.RtlCaptureContext(c);
		IF resumed[slot] = 0 THEN
			armed[slot] := 1;
			body(arg);
			armed[slot] := 0; tid[slot] := 0;
			RETURN FALSE
		ELSE
			armed[slot] := 0; tid[slot] := 0;
			RETURN TRUE
		END
	END Guard;

	PROCEDURE (h: Impl) Unwind (slot: INTEGER);
	(* Подменяет контекст исключения этой нити на снятый в Guard; сам откат — возврат обработчика -1. *)
		VAR c: S.ADDRESS;
	BEGIN
		c := (S.ADR(ctx[slot]) + 15) DIV 16 * 16;
		S.MOVE(c, trapCtx[slot], W.contextSize);
		resumed[slot] := 1; unwound[slot] := 1
	END Unwind;

	PROCEDURE [ms64] Veh (info: S.ADDRESS): INTEGER;
		VAR rec, c, pc, sp, fp: S.ADDRESS; code, me, i, slot: INTEGER; p: ActorVOs.TrapProc;
	BEGIN
		p := trapP;
		IF p = NIL THEN RETURN 0 END;
		S.GET(info, rec); S.GET(info + 8, c); S.GET(rec, code);
		IF ~((code = 0C0000005H) OR (code = 0C000001DH) OR (code = 0C0000094H) OR (code = 0C0000095H)
			OR (code = 0C000008EH) OR (code = 0C0000090H) OR (code = 0C0000091H) OR (code = 0C0000093H)) THEN RETURN 0 END;
		me := ThreadId(); slot := -1;
		FOR i := 0 TO ActorVOs.maxSlots - 1 DO IF (tid[i] = me) & (armed[i] = 1) THEN slot := i END END;
		IF slot < 0 THEN RETURN 0 END;	(* не наша нить: дальше по цепочке (WinKernel.Catch, система) *)
		trapCtx[slot] := c; unwound[slot] := 0;
		S.GET(c + W.contextPc, pc); S.GET(c + W.contextSp, sp); S.GET(c + W.contextFp, fp);
		p(pc, sp, fp);
		IF unwound[slot] = 1 THEN RETURN -1 END;	(* EXCEPTION_CONTINUE_EXECUTION: контекст подменён *)
		RETURN 0
	END Veh;

	PROCEDURE (h: Impl) SetTrap (p: ActorVOs.TrapProc);
	BEGIN
		trapP := p;
		IF (p # NIL) & (veh = 0) THEN veh := W.AddVectoredExceptionHandler(1, S.ADR(Veh)) END
	END SetTrap;

	PROCEDURE (h: Impl) NowNs (): LONGINT;
		VAR c: LONGINT; r: INTEGER;
	BEGIN
		IF freq = 0 THEN r := W.QueryPerformanceFrequency(freq) END;
		r := W.QueryPerformanceCounter(c);
		RETURN (c DIV freq) * 1000000000 + (c MOD freq) * 1000000000 DIV freq
	END NowNs;

	PROCEDURE (h: Impl) RssKb (): LONGINT;
	BEGIN
		RETURN 0	(* GetProcessMemoryInfo (psapi) не подключён *)
	END RssKb;

	PROCEDURE (h: Impl) EnvInt (IN name: ARRAY OF SHORTCHAR): LONGINT;
		VAR s: ARRAY 64 OF SHORTCHAR; v: ARRAY 32 OF SHORTCHAR; n: LONGINT; i, len: INTEGER;
	BEGIN
		s := name$;
		len := W.GetEnvironmentVariableA(S.ADR(s), S.ADR(v), LEN(v));
		IF (len <= 0) OR (len >= LEN(v)) THEN RETURN -1 END;
		n := 0; i := 0;
		WHILE (v[i] >= "0") & (v[i] <= "9") DO n := n * 10 + ORD(v[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN -1 END;
		RETURN n
	END EnvInt;

	PROCEDURE (h: Impl) FOpen (IN path: ARRAY OF CHAR; trunc: BOOLEAN): INTEGER;
		VAR fd: S.ADDRESS; disp: INTEGER;
	BEGIN
		IF trunc THEN disp := W.CREATE_ALWAYS ELSE disp := W.OPEN_ALWAYS END;
		fd := W.CreateFileW(S.ADR(path), W.GENERIC_READ + W.GENERIC_WRITE, W.FILE_SHARE_ALL, 0, disp, W.FILE_ATTRIBUTE_NORMAL, 0);
		IF fd = -1 THEN RETURN -1 END;	(* INVALID_HANDLE_VALUE *)
		RETURN S.VAL(INTEGER, fd)
	END FOpen;

	PROCEDURE (h: Impl) FClose (fd: INTEGER);
		VAR r: INTEGER;
	BEGIN
		IF fd >= 0 THEN r := W.CloseHandle(fd) END
	END FClose;

	PROCEDURE (h: Impl) FWriteAt (fd: INTEGER; off: LONGINT; a: S.ADDRESS; n: INTEGER): BOOLEAN;
		VAR put, w: INTEGER;
	BEGIN
		IF W.SetFilePointerEx(fd, off, 0, 0) = 0 THEN RETURN FALSE END;
		put := 0;
		WHILE put < n DO
			IF (W.WriteFile(fd, a + put, n - put, w, 0) = 0) OR (w <= 0) THEN RETURN FALSE END;
			INC(put, w)
		END;
		RETURN TRUE
	END FWriteAt;

	PROCEDURE (h: Impl) FReadAt (fd: INTEGER; off: LONGINT; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR got, w: INTEGER;
	BEGIN
		IF W.SetFilePointerEx(fd, off, 0, 0) = 0 THEN RETURN 0 END;
		got := 0; w := 1;
		WHILE (got < n) & (w > 0) DO
			IF W.ReadFile(fd, a + got, n - got, w, 0) = 0 THEN w := 0 END;
			IF w > 0 THEN INC(got, w) END
		END;
		RETURN got
	END FReadAt;

	PROCEDURE (h: Impl) FLength (fd: INTEGER): LONGINT;
		VAR n: LONGINT;
	BEGIN
		IF W.GetFileSizeEx(fd, n) = 0 THEN RETURN -1 END;
		RETURN n
	END FLength;

	PROCEDURE (h: Impl) FSync (fd: INTEGER): BOOLEAN;
	BEGIN
		RETURN W.FlushFileBuffers(fd) # 0
	END FSync;

	PROCEDURE (h: Impl) FSyncData (fd: INTEGER): BOOLEAN;
	BEGIN
		RETURN W.FlushFileBuffers(fd) # 0
	END FSyncData;

	PROCEDURE (h: Impl) FSyncDir (IN path: ARRAY OF CHAR);
	BEGIN	(* каталог на Windows не сбрасывается: FRename идёт со сквозной записью (MOVEFILE_WRITE_THROUGH) *)
	END FSyncDir;

	PROCEDURE (h: Impl) FRename (IN from, to: ARRAY OF CHAR): BOOLEAN;
	BEGIN
		RETURN W.MoveFileExW(S.ADR(from), S.ADR(to), W.MOVEFILE_REPLACE_EXISTING + W.MOVEFILE_WRITE_THROUGH) # 0
	END FRename;

	PROCEDURE (h: Impl) FRemove (IN path: ARRAY OF CHAR);
		VAR r: INTEGER;
	BEGIN
		r := W.DeleteFileW(S.ADR(path))
	END FRemove;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); ActorVOs.Set(h)
	END Init;

BEGIN
	Init
END ActorVOs__Win.

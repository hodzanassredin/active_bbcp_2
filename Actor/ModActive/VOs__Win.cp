MODULE ActorVOs__Win;
(** Windows-делегат ActorVOs (ADR 0085): VirtualAlloc, CreateThread, CRITICAL_SECTION и CONDITION_VARIABLE,
	откат после трапа нити — RtlCaptureContext в Guard и подмена контекста в векторном обработчике исключений
	(тот же приём, что WinKernel.WkRun/Catch; прыжка из самого обработчика нет). *)

	IMPORT S := SYSTEM, A := WinApi, W := WinNative, N := WinNtdll, K := WinSock, ActorVOs;

	CONST
		maxPoll = 256;
		ctxBytes = 1264;	(* CONTEXT x64 — 1232 байта, выравнивание 16 — запас *)

	TYPE
		Impl = POINTER TO RECORD (ActorVOs.Hook) END;
		Start = POINTER TO RECORD body: ActorVOs.Body; arg: S.ADDRESS END;
		Ctx = RECORD [align8] b: ARRAY ctxBytes OF BYTE END;

	VAR
		launchCl: ARRAY 8192 OF CHAR; launchArg: ARRAY 4096 OF CHAR; launchPayload: ARRAY 60001 OF SHORTCHAR;
		wsa: BOOLEAN;
		pfds: ARRAY maxPoll OF K.PollFd;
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

	(* --- процессы --- *)

	PROCEDURE Quote (IN a: ARRAY OF CHAR; VAR cl: ARRAY OF CHAR; VAR n: INTEGER);
		(* добавить к командной строке аргумент в кавычках (правила CommandLineToArgvW: «"» — «\"», обратные косые перед ним удваиваются) *)
		VAR i, bs: INTEGER;
	BEGIN
		IF n < LEN(cl) - 1 THEN cl[n] := " "; INC(n) END;
		IF n < LEN(cl) - 1 THEN cl[n] := '"'; INC(n) END;
		i := 0; bs := 0;
		WHILE (a[i] # 0X) & (n < LEN(cl) - 4) DO
			IF a[i] = "\" THEN INC(bs)
			ELSIF a[i] = '"' THEN
				WHILE bs > 0 DO cl[n] := "\"; INC(n); DEC(bs) END;
				cl[n] := "\"; INC(n)
			ELSE bs := 0 END;
			cl[n] := a[i]; INC(n); INC(i)
		END;
		WHILE (bs > 0) & (n < LEN(cl) - 3) DO cl[n] := "\"; INC(n); DEC(bs) END;
		cl[n] := '"'; INC(n); cl[n] := 0X
	END Quote;

	PROCEDURE (h: Impl) ProcLaunch (IN exe, args, cmd, log: ARRAY OF CHAR; OUT pid: INTEGER);
		VAR n, i, j, r, k, written, cnt: INTEGER; rd, wr, out, so, se, hp: S.ADDRESS; ok: BOOLEAN;
			si: ARRAY 104 OF BYTE; pi: ARRAY 24 OF BYTE;
	BEGIN
		ASSERT(exe # "", 20);
		ASSERT((LEN(exe$) < 512) & (LEN(args$) < 4096) & (LEN(cmd$) < 60000), 21);
		pid := -1; n := 0; launchCl[0] := 0X;
		Quote(exe, launchCl, n);
		i := 0; cnt := 0;
		WHILE (args[i] # 0X) & (cnt < 32) DO
			j := 0;
			WHILE (args[i] # 0X) & (args[i] # 0AX) DO launchArg[j] := args[i]; INC(j); INC(i) END;
			launchArg[j] := 0X;
			IF args[i] = 0AX THEN INC(i) END;
			Quote(launchArg, launchCl, n); INC(cnt)
		END;
		(* stdin процесса — канал с текстом команд (UTF-8); его закрываем после записи, процесс видит конец файла *)
		k := A.WideCharToMultiByte(65001, 0, S.ADR(cmd), LEN(cmd$), S.ADR(launchPayload), LEN(launchPayload) - 1, 0, 0);
		IF k < 0 THEN k := 0 END;
		launchPayload[k] := 0X;
		IF W.CreatePipe(rd, wr, 0, 65536) = 0 THEN RETURN END;
		out := -1;
		IF log # "" THEN
			out := W.CreateFileW(S.ADR(log), W.FILE_APPEND_DATA, W.FILE_SHARE_ALL, 0, W.OPEN_ALWAYS, W.FILE_ATTRIBUTE_NORMAL, 0);
			IF out = -1 THEN r := W.CloseHandle(rd); r := W.CloseHandle(wr); RETURN END;
			so := out; se := out
		ELSE
			so := W.GetStdHandle(-11); se := W.GetStdHandle(-12)
		END;
		r := W.SetHandleInformation(rd, W.HANDLE_FLAG_INHERIT, W.HANDLE_FLAG_INHERIT);
		r := W.SetHandleInformation(so, W.HANDLE_FLAG_INHERIT, W.HANDLE_FLAG_INHERIT);
		IF se # so THEN r := W.SetHandleInformation(se, W.HANDLE_FLAG_INHERIT, W.HANDLE_FLAG_INHERIT) END;
		FOR i := 0 TO 103 DO si[i] := 0 END;
		S.PUT(S.ADR(si[0]), 104);	(* cb: INTEGER *)
		S.PUT(S.ADR(si[60]), W.STARTF_USESTDHANDLES);
		S.PUT(S.ADR(si[80]), rd); S.PUT(S.ADR(si[88]), so); S.PUT(S.ADR(si[96]), se);
		FOR i := 0 TO 23 DO pi[i] := 0 END;
		IF W.CreateProcessW(S.ADR(exe), S.ADR(launchCl), 0, 0, 1, W.CREATE_NO_WINDOW, 0, 0, S.ADR(si[0]), S.ADR(pi[0])) # 0 THEN
			S.GET(S.ADR(pi[16]), pid);
			S.GET(S.ADR(pi[0]), hp); r := W.CloseHandle(hp);
			S.GET(S.ADR(pi[8]), hp); r := W.CloseHandle(hp)
		END;
		r := W.CloseHandle(rd);
		IF pid > 0 THEN
			j := 0; ok := TRUE;
			WHILE ok & (j < k) DO
				written := 0;
				ok := (W.WriteFile(wr, S.ADR(launchPayload[j]), k - j, written, 0) # 0) & (written > 0);
				IF ok THEN INC(j, written) END
			END
		END;
		r := W.CloseHandle(wr);
		IF out # -1 THEN r := W.CloseHandle(out) END
	END ProcLaunch;

	PROCEDURE (h: Impl) ProcAlive (pid: INTEGER): BOOLEAN;
		VAR p: S.ADDRESS; code, r: INTEGER; alive: BOOLEAN;
	BEGIN
		IF pid <= 0 THEN RETURN FALSE END;
		p := W.OpenProcess(W.PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
		IF p = 0 THEN RETURN FALSE END;
		code := 0; alive := (W.GetExitCodeProcess(p, code) # 0) & (code = W.STILL_ACTIVE);
		r := W.CloseHandle(p);
		RETURN alive
	END ProcAlive;

	PROCEDURE (h: Impl) ProcKill (pid: INTEGER);
		VAR p: S.ADDRESS; r: INTEGER;
	BEGIN
		IF pid <= 0 THEN RETURN END;
		p := W.OpenProcess(W.PROCESS_TERMINATE, 0, pid);
		IF p # 0 THEN r := W.TerminateProcess(p, 9); r := W.CloseHandle(p) END
	END ProcKill;

	PROCEDURE (h: Impl) SelfExe (OUT path: ARRAY OF CHAR);
		VAR n: INTEGER;
	BEGIN
		n := W.GetModuleFileNameW(0, S.ADR(path), LEN(path));
		IF (n <= 0) OR (n >= LEN(path)) THEN path := "" ELSE path[n] := 0X END
	END SelfExe;

	PROCEDURE (h: Impl) MakeDir (IN path: ARRAY OF CHAR);
		VAR r: INTEGER;
	BEGIN
		r := W.CreateDirectoryW(S.ADR(path), 0)
	END MakeDir;

	PROCEDURE (h: Impl) EnvStr (IN name: ARRAY OF SHORTCHAR; OUT val: ARRAY OF CHAR);
		VAR s: ARRAY 64 OF SHORTCHAR; b: ARRAY 1024 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		val := ""; s := name$;
		n := W.GetEnvironmentVariableA(S.ADR(s), S.ADR(b), LEN(b));
		IF (n > 0) & (n < LEN(b)) & (n < LEN(val)) THEN
			FOR i := 0 TO n - 1 DO val[i] := b[i] END;
			val[n] := 0X
		END
	END EnvStr;

	PROCEDURE (h: Impl) FOpen (IN path: ARRAY OF CHAR; trunc: BOOLEAN): INTEGER;
		VAR fd: S.ADDRESS; disp: INTEGER;
	BEGIN
		IF trunc THEN disp := W.CREATE_ALWAYS ELSE disp := W.OPEN_ALWAYS END;
		fd := W.CreateFileW(S.ADR(path), W.GENERIC_READ + W.GENERIC_WRITE, W.FILE_SHARE_ALL, 0, disp, W.FILE_ATTRIBUTE_NORMAL, 0);
		IF fd = -1 THEN RETURN -1 END;	(* INVALID_HANDLE_VALUE *)
		RETURN S.VAL(INTEGER, fd)
	END FOpen;

	PROCEDURE (h: Impl) FOpenRead (IN path: ARRAY OF CHAR): INTEGER;
		VAR fd: S.ADDRESS;
	BEGIN
		fd := W.CreateFileW(S.ADR(path), W.GENERIC_READ, W.FILE_SHARE_ALL, 0, W.OPEN_EXISTING, W.FILE_ATTRIBUTE_NORMAL, 0);
		IF fd = -1 THEN RETURN -1 END;
		RETURN S.VAL(INTEGER, fd)
	END FOpenRead;

	PROCEDURE (h: Impl) TempDir (OUT dir: ARRAY OF CHAR);
		VAR n: INTEGER;
	BEGIN
		n := W.GetTempPathW(LEN(dir), S.ADR(dir));
		IF (n <= 0) OR (n >= LEN(dir)) THEN dir := "C:\Windows\Temp"
		ELSE
			dir[n] := 0X;
			IF (n > 0) & ((dir[n - 1] = "\") OR (dir[n - 1] = "/")) THEN dir[n - 1] := 0X END
		END
	END TempDir;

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

	(* --- TCP (WinSock 2) --- *)

	PROCEDURE Startup (): BOOLEAN;
		VAR d: K.WSAData;
	BEGIN
		IF ~wsa THEN wsa := K.WSAStartup(K.version, d) = 0 END;
		RETURN wsa
	END Startup;

	PROCEDURE Addr (ip, port: INTEGER; VAR a: K.SockAddrIn);
	BEGIN
		a.family := K.afInet; a.port := SHORT((port MOD 256) * 256 + (port DIV 256) MOD 256);	(* порядок сети *)
		a.addr := ip; a.zero0 := 0; a.zero1 := 0
	END Addr;

	PROCEDURE NonBlocking (s: S.ADDRESS);
		VAR on, r: INTEGER;
	BEGIN
		on := 1; r := K.ioctlsocket(s, K.FIONBIO, on)
	END NonBlocking;

	PROCEDURE NoDelay (s: S.ADDRESS);
		VAR one, r: INTEGER;
	BEGIN
		one := 1; r := K.setsockopt(s, K.IPPROTO_TCP, K.TCP_NODELAY, S.ADR(one), 4)
	END NoDelay;

	PROCEDURE ToFd (s: S.ADDRESS): INTEGER;
	BEGIN
		IF s = K.invalidSocket THEN RETURN -1 END;
		RETURN S.VAL(INTEGER, s)	(* дескрипторы ядра Windows — 32-битные значения *)
	END ToFd;

	PROCEDURE (h: Impl) NetListen (ip, port, backlog: INTEGER): INTEGER;
		VAR a: K.SockAddrIn; one, r: INTEGER; s: S.ADDRESS;
	BEGIN
		IF ~Startup() THEN RETURN -2 END;
		s := K.socket(K.afInet, K.sockStream, K.IPPROTO_TCP);
		IF s = K.invalidSocket THEN RETURN -2 END;
		Addr(ip, port, a);
		one := 1; r := K.setsockopt(s, K.SOL_SOCKET, K.SO_REUSEADDR, S.ADR(one), 4);
		IF (K.bind(s, S.ADR(a), 16) # 0) OR (K.listen(s, backlog) # 0) THEN r := K.closesocket(s); RETURN -3 END;
		NonBlocking(s);
		RETURN ToFd(s)
	END NetListen;

	PROCEDURE (h: Impl) NetConnect (ip, port: INTEGER): INTEGER;
		VAR a: K.SockAddrIn; r: INTEGER; s: S.ADDRESS;
	BEGIN
		IF ~Startup() THEN RETURN -1 END;
		s := K.socket(K.afInet, K.sockStream, K.IPPROTO_TCP);
		IF s = K.invalidSocket THEN RETURN -1 END;
		Addr(ip, port, a);
		IF K.connect(s, S.ADR(a), 16) # 0 THEN r := K.closesocket(s); RETURN -1 END;
		NoDelay(s); NonBlocking(s);
		RETURN ToFd(s)
	END NetConnect;

	PROCEDURE (h: Impl) NetAccept (ls: INTEGER): INTEGER;
		VAR s: S.ADDRESS;
	BEGIN
		s := K.accept(ls, 0, 0);
		IF s = K.invalidSocket THEN RETURN -1 END;
		NoDelay(s); NonBlocking(s);
		RETURN ToFd(s)
	END NetAccept;

	PROCEDURE (h: Impl) NetSend (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR k: INTEGER;
	BEGIN
		k := K.send(fd, a, n, 0);
		IF k > 0 THEN RETURN k END;
		IF (k < 0) & (K.WSAGetLastError() # K.WSAEWOULDBLOCK) THEN RETURN -1 END;
		RETURN 0
	END NetSend;

	PROCEDURE (h: Impl) NetRecv (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR k: INTEGER;
	BEGIN
		k := K.recv(fd, a, n, 0);
		IF k > 0 THEN RETURN k END;
		IF k = 0 THEN RETURN 0 END;
		IF K.WSAGetLastError() = K.WSAEWOULDBLOCK THEN RETURN -1 END;
		RETURN -2
	END NetRecv;

	PROCEDURE (h: Impl) NetClose (fd: INTEGER);
		VAR r: INTEGER;
	BEGIN
		IF fd >= 0 THEN r := K.closesocket(fd) END
	END NetClose;

	PROCEDURE (h: Impl) NetPoll (VAR items: ARRAY OF ActorVOs.PollItem; n, ms: INTEGER): INTEGER;
		VAR i, r, c: INTEGER;
	BEGIN
		ASSERT((n >= 0) & (n <= LEN(items)) & (n <= maxPoll), 20);
		FOR i := 0 TO n - 1 DO
			pfds[i].fd := items[i].fd; pfds[i].revents := 0;
			pfds[i].events := 0;
			IF ODD(items[i].events) THEN pfds[i].events := SHORT(pfds[i].events + K.POLLIN) END;
			IF ODD(items[i].events DIV 4) THEN pfds[i].events := SHORT(pfds[i].events + K.POLLOUT) END
		END;
		r := K.WSAPoll(S.ADR(pfds[0]), n, ms);
		IF r <= 0 THEN RETURN 0 END;
		c := 0;
		FOR i := 0 TO n - 1 DO
			items[i].revents := pfds[i].revents;
			IF pfds[i].revents # 0 THEN INC(c) END
		END;
		RETURN c
	END NetPoll;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); ActorVOs.Set(h)
	END Init;

BEGIN
	Init
END ActorVOs__Win.

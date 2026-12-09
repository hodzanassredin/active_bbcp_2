MODULE WinOs;
(** Windows-делегат Os (ADR 0093): часы — GetSystemTimeAsFileTime и QueryPerformanceCounter; файлы — CreateFileW,
	ReadFile, WriteFile, SetFilePointerEx, GetFileAttributesExW, FlushFileBuffers (синхронно, без порта завершения);
	процессы — CreateProcessW; TCP и UDP — WinSock 2 (WSAPoll). Путь UTF-8 (Stat, Open, Create) переводится в UTF-16;
	дескриптор — значение HANDLE или SOCKET (32 значащих бита). *)

	IMPORT S := SYSTEM, A := WinApi, W := WinNative, K := WinSock, Os;

	CONST
		maxPoll = 256;
		utf8 = 65001;
		maxPath = 2048;
		attrDirectory = 10H;
		openExisting = 3;
		invalidHandle = -1;

	TYPE
		Impl = POINTER TO RECORD (Os.Hook) END;
		(* WIN32_FILE_ATTRIBUTE_DATA, 36 байт *)
		AttrData = RECORD [align8]
			attrs: INTEGER; cLo, cHi, aLo, aHi, wLo, wHi: INTEGER; sizeHi, sizeLo: INTEGER
		END;

	VAR
		launchCl: ARRAY 8192 OF CHAR; launchArg: ARRAY 4096 OF CHAR; launchPayload: ARRAY 60001 OF SHORTCHAR;
		wsa: BOOLEAN;
		pfds: ARRAY maxPoll OF K.PollFd;
		freq: LONGINT;
		k32, epochDiff: LONGINT;	(* 2^32 и секунды между 1601 и 1970 (литералы шире 32 бит компилятор не берёт) *)

	PROCEDURE Wide (IN path: ARRAY OF SHORTCHAR; VAR w: ARRAY OF CHAR): BOOLEAN;
		VAR n: INTEGER;
	BEGIN
		n := A.MultiByteToWideChar(utf8, 0, S.ADR(path), -1, S.ADR(w), LEN(w));
		RETURN n > 0
	END Wide;

	PROCEDURE Unsigned (x: INTEGER): LONGINT;
	BEGIN
		IF x < 0 THEN RETURN LONG(x) + k32 ELSE RETURN LONG(x) END
	END Unsigned;

	PROCEDURE (h: Impl) Time (): LONGINT;
		VAR ft: LONGINT;
	BEGIN
		W.GetSystemTimeAsFileTime(ft);
		RETURN ft DIV 10000000 - epochDiff
	END Time;

	PROCEDURE (h: Impl) NowMs (): LONGINT;
		VAR ft: LONGINT;
	BEGIN
		W.GetSystemTimeAsFileTime(ft);
		RETURN (ft - 116444736000000000) DIV 10000	(* 100 нс от 1601 -> мс от 1970 *)
	END NowMs;

	PROCEDURE (h: Impl) NowNs (): LONGINT;
		VAR c: LONGINT; r: INTEGER;
	BEGIN
		IF freq = 0 THEN r := W.QueryPerformanceFrequency(freq) END;
		r := W.QueryPerformanceCounter(c);
		RETURN (c DIV freq) * 1000000000 + (c MOD freq) * 1000000000 DIV freq
	END NowNs;

	PROCEDURE (h: Impl) SleepUs (us: INTEGER);
	BEGIN
		W.Sleep((us + 999) DIV 1000)
	END SleepUs;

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

	PROCEDURE (h: Impl) SelfExe (OUT path: ARRAY OF CHAR);
		VAR n: INTEGER;
	BEGIN
		n := W.GetModuleFileNameW(0, S.ADR(path), LEN(path));
		IF (n <= 0) OR (n >= LEN(path)) THEN path := "" ELSE path[n] := 0X END
	END SelfExe;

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

	PROCEDURE (h: Impl) MakeDir (IN path: ARRAY OF CHAR);
		VAR r: INTEGER;
	BEGIN
		r := W.CreateDirectoryW(S.ADR(path), 0)
	END MakeDir;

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

	PROCEDURE (h: Impl) Stat (IN path: ARRAY OF SHORTCHAR; OUT kind: INTEGER; OUT size, mtime: LONGINT);
		VAR w: ARRAY maxPath OF CHAR; d: AttrData; ft: LONGINT;
	BEGIN
		kind := Os.kindNone; size := 0; mtime := 0;
		IF ~Wide(path, w) THEN RETURN END;
		IF W.GetFileAttributesExW(S.ADR(w), 0, S.ADR(d)) = 0 THEN RETURN END;
		IF ODD(d.attrs DIV attrDirectory) THEN kind := Os.kindDir ELSE kind := Os.kindFile END;
		size := Unsigned(d.sizeHi) * k32 + Unsigned(d.sizeLo);
		ft := Unsigned(d.wHi) * k32 + Unsigned(d.wLo);
		mtime := ft DIV 10000000 - epochDiff
	END Stat;

	PROCEDURE (h: Impl) Open (IN path: ARRAY OF SHORTCHAR): INTEGER;
		VAR w: ARRAY maxPath OF CHAR; f: S.ADDRESS;
	BEGIN
		IF ~Wide(path, w) THEN RETURN -1 END;
		f := W.CreateFileW(S.ADR(w), W.GENERIC_READ, W.FILE_SHARE_ALL, 0, openExisting, W.FILE_ATTRIBUTE_NORMAL, 0);
		IF f = invalidHandle THEN RETURN -1 END;
		RETURN S.VAL(INTEGER, f)
	END Open;

	PROCEDURE (h: Impl) Create (IN path: ARRAY OF SHORTCHAR): INTEGER;
		VAR w: ARRAY maxPath OF CHAR; f: S.ADDRESS;
	BEGIN
		IF ~Wide(path, w) THEN RETURN -1 END;
		f := W.CreateFileW(S.ADR(w), W.GENERIC_WRITE, W.FILE_SHARE_ALL, 0, W.CREATE_ALWAYS, W.FILE_ATTRIBUTE_NORMAL, 0);
		IF f = invalidHandle THEN RETURN -1 END;
		RETURN S.VAL(INTEGER, f)
	END Create;

	PROCEDURE (h: Impl) Seek (fd: INTEGER; pos: LONGINT): BOOLEAN;
	BEGIN
		RETURN W.SetFilePointerEx(fd, pos, 0, 0) # 0
	END Seek;

	PROCEDURE (h: Impl) Read (fd: INTEGER; a: S.ADDRESS; max: INTEGER): INTEGER;
		VAR got: INTEGER;
	BEGIN
		got := 0;
		IF (W.ReadFile(fd, a, max, got, 0) = 0) OR (got < 0) THEN RETURN 0 END;
		RETURN got
	END Read;

	PROCEDURE (h: Impl) Write (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR put: INTEGER;
	BEGIN
		put := 0;
		IF (W.WriteFile(fd, a, n, put, 0) = 0) OR (put < 0) THEN RETURN 0 END;
		RETURN put
	END Write;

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

	PROCEDURE (h: Impl) NoDelay (fd: INTEGER);
	BEGIN
		NoDelay(fd)
	END NoDelay;

	PROCEDURE (h: Impl) ShutdownWr (fd: INTEGER);
		VAR r: INTEGER;
	BEGIN
		IF fd >= 0 THEN r := K.shutdown(fd, K.SD_SEND) END
	END ShutdownWr;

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

	PROCEDURE (h: Impl) NetPoll (VAR items: ARRAY OF Os.PollItem; n, ms: INTEGER): INTEGER;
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

	PROCEDURE (h: Impl) UdpOpen (ip, port: INTEGER; OUT bound: INTEGER): INTEGER;
		VAR a: K.SockAddrIn; one, r, al: INTEGER; s: S.ADDRESS;
	BEGIN
		bound := 0;
		IF ~Startup() THEN RETURN -2 END;
		s := K.socket(K.afInet, K.sockDgram, K.IPPROTO_UDP);
		IF s = K.invalidSocket THEN RETURN -2 END;
		Addr(ip, port, a);
		one := 1; r := K.setsockopt(s, K.SOL_SOCKET, K.SO_REUSEADDR, S.ADR(one), 4);
		one := 1; r := K.setsockopt(s, 0, 14, S.ADR(one), 4);	(* IPPROTO_IP, IP_DONTFRAGMENT: для подбора размера QUIC (ADR 0185) *)
		IF K.bind(s, S.ADR(a), 16) # 0 THEN r := K.closesocket(s); RETURN -3 END;
		NonBlocking(s);
		al := 16; r := K.getsockname(s, S.ADR(a), al);
		bound := (a.port MOD 256) * 256 + (a.port DIV 256) MOD 256;
		RETURN ToFd(s)
	END UdpOpen;

	PROCEDURE (h: Impl) UdpSend (fd: INTEGER; a: S.ADDRESS; n, ip, port: INTEGER): INTEGER;
		VAR to: K.SockAddrIn; k: INTEGER;
	BEGIN
		Addr(ip, port, to);
		k := K.sendto(fd, a, n, 0, S.ADR(to), 16);
		IF k = n THEN RETURN n END;
		IF (k < 0) & (K.WSAGetLastError() = K.WSAEWOULDBLOCK) THEN RETURN 0 END;
		RETURN -1
	END UdpSend;

	PROCEDURE (h: Impl) UdpRecv (fd: INTEGER; a: S.ADDRESS; n: INTEGER; OUT ip, port: INTEGER): INTEGER;
		(* WSAECONNRESET — отказ ICMP на прежнюю отправку (особенность WinSock для UDP): не ошибка сокета, берём следующую;
			WSAEMSGSIZE — датаграмма обрезана до n, как на Linux *)
		VAR from: K.SockAddrIn; al, k, e, tries: INTEGER;
	BEGIN
		ip := 0; port := 0; tries := 0;
		LOOP
			al := 16;
			k := K.recvfrom(fd, a, n, 0, S.ADR(from), al);
			IF k < 0 THEN e := K.WSAGetLastError() ELSE e := 0 END;
			IF (k >= 0) OR (e = K.WSAEMSGSIZE) THEN
				ip := from.addr; port := (from.port MOD 256) * 256 + (from.port DIV 256) MOD 256;
				IF k < 0 THEN k := n END;
				RETURN k
			END;
			IF e = K.WSAEWOULDBLOCK THEN RETURN -1 END;
			IF (e # K.WSAECONNRESET) OR (tries >= 16) THEN RETURN -2 END;
			INC(tries)
		END
	END UdpRecv;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		k32 := LONG(65536) * 65536; epochDiff := LONG(1164447360) * 10;
		NEW(h); Os.Set(h)
	END Init;

BEGIN
	Init
END WinOs.

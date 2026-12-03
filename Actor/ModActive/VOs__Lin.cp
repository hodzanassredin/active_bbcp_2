MODULE ActorVOs__Lin;
(** Linux-делегат ActorVOs (ADR 0085): mmap, pthread, sigsetjmp. Те же вызовы, что стояли в ActorV. *)

	IMPORT S := SYSTEM, Utf, Libc := LinLibc, Net := LinNet, Thr := LinThreads, LinKernel, LinNative, ActorVOs;

	CONST
		maxLaunchArgs = 32;
		dontWait = {6}; noSignal = {14};	(* MSG_DONTWAIT, MSG_NOSIGNAL *)
		maxPoll = 256;

	TYPE
		Impl = POINTER TO RECORD (ActorVOs.Hook) END;
		Argv = POINTER [untagged] TO ARRAY [untagged] OF Libc.PtrSTR;
		Start = POINTER TO RECORD body: ActorVOs.Body; arg: S.ADDRESS END;

	VAR
		(* ProcLaunch: строки должны жить до execv в потомке *)
		launchExe: ARRAY 512 OF SHORTCHAR;
		launchArgs: ARRAY 4096 OF SHORTCHAR;
		launchPayload: ARRAY 60001 OF SHORTCHAR;
		launchArgv: ARRAY [untagged] maxLaunchArgs + 1 OF Libc.PtrSTR;
		pfds: ARRAY maxPoll OF Net.pollfd;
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

	PROCEDURE (h: Impl) SleepUs (us: INTEGER);
		VAR r: INTEGER;
	BEGIN
		r := Thr.usleep(us)
	END SleepUs;

	PROCEDURE (h: Impl) NowMs (): LONGINT;
		VAR ts: Libc.timespec_t; res: INTEGER; sec: LONGINT;
	BEGIN
		res := Libc.clock_gettime(Libc.CLOCK_REALTIME, ts);
		sec := ts.tv_sec;
		RETURN sec * 1000 + ts.tv_nsec DIV 1000000
	END NowMs;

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

	PROCEDURE (h: Impl) NowNs (): LONGINT;
		VAR ts: Libc.timespec_t; sec: LONGINT;
	BEGIN
		IF Libc.clock_gettime(Libc.CLOCK_MONOTONIC, ts) # 0 THEN RETURN 0 END;
		sec := ts.tv_sec;	(* i386: time_t — INTEGER, tv_sec * 10^9 переполнял INTEGER *)
		RETURN sec * 1000000000 + ts.tv_nsec
	END NowNs;

	PROCEDURE (h: Impl) RssKb (): LONGINT;
	(* Второе поле /proc/self/statm, страницы по 4 КБ. *)
		VAR nm: ARRAY 24 OF SHORTCHAR; buf: ARRAY 128 OF BYTE; fd, len, i: INTEGER; x: LONGINT;
	BEGIN
		nm := "/proc/self/statm";
		fd := Libc.open(nm, Libc.O_RDONLY + Libc.O_CLOEXEC, {});
		IF fd < 0 THEN RETURN 0 END;
		len := SHORT(Libc.read(fd, S.ADR(buf), LEN(buf) - 1));
		IF Libc.close(fd) # 0 THEN END;
		i := 0;
		WHILE (i < len) & (buf[i] # ORD(" ")) DO INC(i) END;
		INC(i); x := 0;
		WHILE (i < len) & (buf[i] >= ORD("0")) & (buf[i] <= ORD("9")) DO
			x := x * 10 + (buf[i] - ORD("0")); INC(i)
		END;
		RETURN x * 4
	END RssKb;

	PROCEDURE (h: Impl) EnvInt (IN name: ARRAY OF SHORTCHAR): LONGINT;
		VAR p: Libc.PtrSTR; s: ARRAY 64 OF SHORTCHAR; n: LONGINT; i: INTEGER;
	BEGIN
		s := name$;
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(s)));
		IF p = NIL THEN RETURN -1 END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN -1 END;
		RETURN n
	END EnvInt;

	PROCEDURE (h: Impl) EnvStr (IN name: ARRAY OF SHORTCHAR; OUT val: ARRAY OF CHAR);
		VAR p: Libc.PtrSTR; s: ARRAY 64 OF SHORTCHAR; u: ARRAY 1024 OF SHORTCHAR; i, r: INTEGER;
	BEGIN
		val := ""; s := name$;
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(s)));
		IF p # NIL THEN
			i := 0;
			WHILE (p[i] # 0X) & (i < LEN(u) - 1) DO u[i] := p[i]; INC(i) END;
			u[i] := 0X;
			Utf.Utf8ToString(u, val, r);
			IF r # 0 THEN val := "" END
		END
	END EnvStr;

	PROCEDURE Utf8 (IN s: ARRAY OF CHAR; OUT u: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR r: INTEGER;
	BEGIN
		Utf.StringToUtf8(s, u, r); RETURN r = 0
	END Utf8;

	PROCEDURE (h: Impl) FOpen (IN path: ARRAY OF CHAR; trunc: BOOLEAN): INTEGER;
		VAR u: ARRAY 1024 OF SHORTCHAR; fl: SET;
	BEGIN
		IF ~Utf8(path, u) THEN RETURN -1 END;
		fl := Libc.O_RDWR + Libc.O_CREAT + Libc.O_CLOEXEC; IF trunc THEN fl := fl + Libc.O_TRUNC END;
		RETURN Libc.open(u, fl, {7, 8})
	END FOpen;

	PROCEDURE (h: Impl) FOpenRead (IN path: ARRAY OF CHAR): INTEGER;
		VAR u: ARRAY 1024 OF SHORTCHAR;
	BEGIN
		IF ~Utf8(path, u) THEN RETURN -1 END;
		RETURN Libc.open(u, Libc.O_RDONLY + Libc.O_CLOEXEC, {})
	END FOpenRead;

	PROCEDURE (h: Impl) TempDir (OUT dir: ARRAY OF CHAR);
		VAR p: Libc.PtrSTR; nm: ARRAY 8 OF SHORTCHAR; u: ARRAY 1024 OF SHORTCHAR; r, i: INTEGER;
	BEGIN
		nm := "TMPDIR";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(nm)));
		dir := "/tmp";
		IF (p # NIL) & (p[0] # 0X) THEN
			i := 0;
			WHILE (p[i] # 0X) & (i < LEN(u) - 1) DO u[i] := p[i]; INC(i) END;
			u[i] := 0X;
			Utf.Utf8ToString(u, dir, r);
			IF r # 0 THEN dir := "/tmp" END
		END
	END TempDir;

	PROCEDURE (h: Impl) FClose (fd: INTEGER);
		VAR r: INTEGER;
	BEGIN
		IF fd >= 0 THEN r := Libc.close(fd) END
	END FClose;

	PROCEDURE (h: Impl) FWriteAt (fd: INTEGER; off: LONGINT; a: S.ADDRESS; n: INTEGER): BOOLEAN;
		VAR put, w: INTEGER;
	BEGIN
		IF Libc.lseek64(fd, off, Libc.SEEK_SET) # off THEN RETURN FALSE END;
		put := 0; w := 1;
		WHILE (put < n) & (w > 0) DO
			w := S.VAL(INTEGER, Libc.write(fd, a + put, n - put)); IF w > 0 THEN INC(put, w) END
		END;
		RETURN put = n
	END FWriteAt;

	PROCEDURE (h: Impl) FReadAt (fd: INTEGER; off: LONGINT; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR got, w: INTEGER;
	BEGIN
		IF Libc.lseek64(fd, off, Libc.SEEK_SET) # off THEN RETURN 0 END;
		got := 0; w := 1;
		WHILE (got < n) & (w > 0) DO
			w := S.VAL(INTEGER, Libc.read(fd, a + got, n - got)); IF w > 0 THEN INC(got, w) END
		END;
		RETURN got
	END FReadAt;

	PROCEDURE (h: Impl) FLength (fd: INTEGER): LONGINT;
	BEGIN
		RETURN Libc.lseek64(fd, 0, Libc.SEEK_END)
	END FLength;

	PROCEDURE (h: Impl) FSync (fd: INTEGER): BOOLEAN;
	BEGIN
		RETURN Libc.fsync(fd) = 0
	END FSync;

	PROCEDURE (h: Impl) FSyncData (fd: INTEGER): BOOLEAN;
	BEGIN
		RETURN Libc.fdatasync(fd) = 0
	END FSyncData;

	PROCEDURE (h: Impl) FSyncDir (IN path: ARRAY OF CHAR);
		VAR d: ARRAY 1024 OF CHAR; u: ARRAY 1024 OF SHORTCHAR; i, slash, fd, r: INTEGER;
	BEGIN
		slash := -1; i := 0; WHILE path[i] # 0X DO IF path[i] = "/" THEN slash := i END; d[i] := path[i]; INC(i) END;
		d[i] := 0X;
		IF slash < 0 THEN d := "." ELSIF slash = 0 THEN d := "/" ELSE d[slash] := 0X END;
		IF Utf8(d, u) THEN
			fd := Libc.open(u, Libc.O_RDONLY + Libc.O_CLOEXEC, {});
			IF fd >= 0 THEN r := Libc.fsync(fd); r := Libc.close(fd) END
		END
	END FSyncDir;

	PROCEDURE (h: Impl) FRename (IN from, to: ARRAY OF CHAR): BOOLEAN;
		VAR a, b: ARRAY 1024 OF SHORTCHAR;
	BEGIN
		RETURN Utf8(from, a) & Utf8(to, b) & (Libc.rename(a, b) = 0)
	END FRename;

	PROCEDURE (h: Impl) FRemove (IN path: ARRAY OF CHAR);
		VAR u: ARRAY 1024 OF SHORTCHAR; r: INTEGER;
	BEGIN
		IF Utf8(path, u) THEN r := Libc.remove(u) END
	END FRemove;

	(* --- процессы --- *)

	PROCEDURE WriteAllFd (fd: INTEGER; VAR b: ARRAY OF SHORTCHAR; len: INTEGER): BOOLEAN;
		VAR off, n: INTEGER;
	BEGIN
		off := 0;
		WHILE off < len DO
			n := S.VAL(INTEGER, Libc.write(fd, S.ADR(b[off]), len - off));
			IF n <= 0 THEN RETURN FALSE END;
			INC(off, n)
		END;
		RETURN TRUE
	END WriteAllFd;

	PROCEDURE (h: Impl) ProcLaunch (IN exe, args, cmd, log: ARRAY OF CHAR; OUT pid: INTEGER);
		VAR cmdP: ARRAY 2 OF INTEGER; res, i, n, k, out: INTEGER; ok: BOOLEAN; path: ARRAY 512 OF SHORTCHAR;
	BEGIN
		ASSERT(exe # "", 20);
		pid := -1;
		Utf.StringToUtf8(exe, launchExe, res); ASSERT(res = 0, 21);
		Utf.StringToUtf8(args, launchArgs, res); ASSERT(res = 0, 21);
		Utf.StringToUtf8(cmd, launchPayload, res); ASSERT(res = 0, 21);
		launchArgv[0] := S.VAL(Libc.PtrSTR, S.ADR(launchExe[0]));
		n := 1; i := 0;
		WHILE (launchArgs[i] # 0X) & (n < maxLaunchArgs) DO
			launchArgv[n] := S.VAL(Libc.PtrSTR, S.ADR(launchArgs[i])); INC(n);
			WHILE (launchArgs[i] # 0X) & (launchArgs[i] # 0AX) DO INC(i) END;
			IF launchArgs[i] = 0AX THEN launchArgs[i] := 0X; INC(i) END
		END;
		launchArgv[n] := NIL;
		out := -1;
		IF log # "" THEN
			Utf.StringToUtf8(log, path, res); ASSERT(res = 0, 21);
			out := Libc.open(path, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_APPEND, {2, 5, 7, 8});
			IF out < 0 THEN RETURN END
		END;
		res := LinNative.pipe(S.VAL(LinNative.IntPtr, S.ADR(cmdP[0])));
		IF res # 0 THEN IF out >= 0 THEN res := Libc.close(out) END; RETURN END;
		k := 0; WHILE launchPayload[k] # 0X DO INC(k) END;
		ok := WriteAllFd(cmdP[1], launchPayload, k);
		pid := Libc.fork();
		IF pid = 0 THEN	(* ребёнок: только async-signal-safe вызовы до exec *)
			res := LinNative.dup2(cmdP[0], 0);
			res := Libc.close(cmdP[0]);
			IF out >= 0 THEN
				res := LinNative.dup2(out, 1); res := LinNative.dup2(out, 2);
				res := Libc.close(out)
			END;
			res := Libc.close(cmdP[1]);
			res := Libc.execv(S.VAL(Libc.PtrSTR, S.ADR(launchExe[0])), S.VAL(Argv, S.ADR(launchArgv[0])));
			LinNative._exit(127)
		END;
		res := Libc.close(cmdP[0]); res := Libc.close(cmdP[1]);
		IF out >= 0 THEN res := Libc.close(out) END
	END ProcLaunch;

	PROCEDURE (h: Impl) ProcAlive (pid: INTEGER): BOOLEAN;
	BEGIN
		RETURN (pid > 0) & (LinNative.kill(pid, 0) = 0)
	END ProcAlive;

	PROCEDURE (h: Impl) ProcKill (pid: INTEGER);
		VAR r: INTEGER;
	BEGIN
		IF pid > 0 THEN r := LinNative.kill(pid, 9) END
	END ProcKill;

	PROCEDURE (h: Impl) SelfExe (OUT path: ARRAY OF CHAR);
		VAR self: ARRAY 16 OF SHORTCHAR; buf: ARRAY 1024 OF SHORTCHAR; n, r: INTEGER;
	BEGIN
		self := "/proc/self/exe";
		n := SHORT(Libc.readlink(self, buf, LEN(buf) - 1));
		IF n < 0 THEN n := 0 END;
		buf[n] := 0X;
		Utf.Utf8ToString(buf, path, r);
		IF r # 0 THEN path := "" END
	END SelfExe;

	PROCEDURE (h: Impl) MakeDir (IN path: ARRAY OF CHAR);
		VAR u: ARRAY 1024 OF SHORTCHAR; r: INTEGER;
	BEGIN
		IF Utf8(path, u) THEN r := Libc.mkdir(u, {0, 2, 3, 5 .. 8}) END	(* 0755 *)
	END MakeDir;

	(* --- TCP --- *)

	PROCEDURE Addr (ip, port: INTEGER; VAR a: Net.sockaddr_in);
	BEGIN
		a.sin_family := Net.PF_INET; a.sin_port := Net.htons(SHORT(port));
		a.sin_addr.S_un.S_addr := ip
	END Addr;

	PROCEDURE NoDelay (fd: INTEGER);
		VAR one, res: INTEGER;
	BEGIN
		one := 1; res := Net.setsockopt(fd, Net.IPPROTO_TCP, {0}, S.ADR(one), 4)	(* TCP_NODELAY *)
	END NoDelay;

	PROCEDURE (h: Impl) NetListen (ip, port, backlog: INTEGER): INTEGER;
		VAR a: Net.sockaddr_in; one, r, ls: INTEGER;
	BEGIN
		ls := Net.socket(Net.PF_INET, Net.SOCK_STREAM, Net.IPPROTO_TCP);
		IF ls < 0 THEN RETURN -2 END;
		Addr(ip, port, a);
		one := 1; r := Net.setsockopt(ls, Net.SOL_SOCKET, Net.SO_REUSEADDR, S.ADR(one), 4);
		IF (Net.bind(ls, S.VAL(Net.sockaddr, a), SIZE(Net.sockaddr_in)) # 0) OR (Net.listen(ls, backlog) # 0) THEN
			r := Libc.close(ls); RETURN -3
		END;
		RETURN ls
	END NetListen;

	PROCEDURE (h: Impl) NetConnect (ip, port: INTEGER): INTEGER;
		VAR a: Net.sockaddr_in; fd, r: INTEGER;
	BEGIN
		fd := Net.socket(Net.PF_INET, Net.SOCK_STREAM, Net.IPPROTO_TCP);
		IF fd < 0 THEN RETURN -1 END;
		Addr(ip, port, a);
		IF Net.connect(fd, S.VAL(Net.sockaddr, a), SIZE(Net.sockaddr_in)) # 0 THEN r := Libc.close(fd); RETURN -1 END;
		NoDelay(fd);
		RETURN fd
	END NetConnect;

	PROCEDURE (h: Impl) NetAccept (ls: INTEGER): INTEGER;
		VAR a: Net.sockaddr_in; al: Net.socklen_t; fd: INTEGER;
	BEGIN
		al := SIZE(Net.sockaddr_in);
		fd := Net.accept(ls, S.VAL(Net.sockaddr, a), al);
		IF fd >= 0 THEN NoDelay(fd) END;
		RETURN fd
	END NetAccept;

	PROCEDURE Errno (): INTEGER;
		VAR e: INTEGER;
	BEGIN
		S.GET(Libc.__errno_location(), e); RETURN e
	END Errno;

	PROCEDURE (h: Impl) NetSend (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR k: S.ADDRESS;
	BEGIN
		k := Net.send(fd, a, n, dontWait + noSignal);
		IF k > 0 THEN RETURN S.VAL(INTEGER, k) END;
		IF (k < 0) & (Errno() # Libc.EAGAIN) THEN RETURN -1 END;
		RETURN 0
	END NetSend;

	PROCEDURE (h: Impl) NetRecv (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR k: S.ADDRESS;
	BEGIN
		k := Net.recv(fd, a, n, dontWait);
		IF k > 0 THEN RETURN S.VAL(INTEGER, k) END;
		IF k = 0 THEN RETURN 0 END;
		IF Errno() = Libc.EAGAIN THEN RETURN -1 END;
		RETURN -2
	END NetRecv;

	PROCEDURE (h: Impl) NetClose (fd: INTEGER);
		VAR r: INTEGER;
	BEGIN
		IF fd >= 0 THEN r := Libc.close(fd) END
	END NetClose;

	PROCEDURE (h: Impl) NetPoll (VAR items: ARRAY OF ActorVOs.PollItem; n, ms: INTEGER): INTEGER;
		VAR i, r, c: INTEGER;
	BEGIN
		ASSERT((n >= 0) & (n <= LEN(items)) & (n <= maxPoll), 20);
		FOR i := 0 TO n - 1 DO pfds[i].fd := items[i].fd; pfds[i].events := items[i].events; pfds[i].revents := 0 END;
		r := Net.poll(pfds, n, ms);
		IF r <= 0 THEN RETURN 0 END;
		c := 0;
		FOR i := 0 TO n - 1 DO items[i].revents := pfds[i].revents; IF pfds[i].revents # 0 THEN INC(c) END END;
		RETURN c
	END NetPoll;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); ActorVOs.Set(h)
	END Init;

BEGIN
	Init
END ActorVOs__Lin.

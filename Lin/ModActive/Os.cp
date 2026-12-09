MODULE LinOs;
(** Linux-делегат Os для i386 (ADR 0093): clock_gettime, time, __xstat64, open, pread через lseek64, fork и execv, poll, UDP (sendto/recvfrom, recvmsg/sendmsg с IP_PKTINFO).
	Вариант amd64 — Lin/Mod64Active/Os.cp: там time_t и off_t — LONGINT и есть stat; здесь time_t — INTEGER,
	а stat в LinLibc нет — размер файла и время берутся из stat64_t через __xstat64 (версия _STAT_VER_LINUX),
	как в LinFiles64. Остальные вызовы те же. *)

	IMPORT S := SYSTEM, Utf, Libc := LinLibc, Net := LinNet, Thr := LinThreads, LinNative, Os;

	CONST
		maxLaunchArgs = 32;
		dontWait = {6}; noSignal = {14};	(* MSG_DONTWAIT, MSG_NOSIGNAL *)
		maxPoll = 256;

	TYPE
		Impl = POINTER TO RECORD (Os.Hook) END;
		Argv = POINTER [untagged] TO ARRAY [untagged] OF Libc.PtrSTR;

	VAR
		(* ProcLaunch: строки должны жить до execv в потомке *)
		launchExe: ARRAY 512 OF SHORTCHAR;
		launchArgs: ARRAY 4096 OF SHORTCHAR;
		launchPayload: ARRAY 60001 OF SHORTCHAR;
		launchArgv: ARRAY [untagged] maxLaunchArgs + 1 OF Libc.PtrSTR;
		pfds: ARRAY maxPoll OF Net.pollfd;

	PROCEDURE (h: Impl) Time (): LONGINT;
		VAR t: Libc.time_t;
	BEGIN
		t := 0;
		RETURN Libc.time(t)
	END Time;

	PROCEDURE (h: Impl) NowMs (): LONGINT;
		VAR ts: Libc.timespec_t; res: INTEGER; sec: LONGINT;
	BEGIN
		res := Libc.clock_gettime(Libc.CLOCK_REALTIME, ts);
		sec := ts.tv_sec;
		RETURN sec * 1000 + ts.tv_nsec DIV 1000000
	END NowMs;

	PROCEDURE (h: Impl) NowNs (): LONGINT;
		VAR ts: Libc.timespec_t; sec: LONGINT;
	BEGIN
		IF Libc.clock_gettime(Libc.CLOCK_MONOTONIC, ts) # 0 THEN RETURN 0 END;
		sec := ts.tv_sec;	(* i386: time_t — INTEGER, tv_sec * 10^9 переполнял INTEGER *)
		RETURN sec * 1000000000 + ts.tv_nsec
	END NowNs;

	PROCEDURE (h: Impl) SleepUs (us: INTEGER);
		VAR r: INTEGER;
	BEGIN
		r := Thr.usleep(us)
	END SleepUs;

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

	PROCEDURE (h: Impl) MakeDir (IN path: ARRAY OF CHAR);
		VAR u: ARRAY 1024 OF SHORTCHAR; r: INTEGER;
	BEGIN
		IF Utf8(path, u) THEN r := Libc.mkdir(u, {0, 2, 3, 5 .. 8}) END	(* 0755 *)
	END MakeDir;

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

	PROCEDURE (h: Impl) Stat (IN path: ARRAY OF SHORTCHAR; OUT kind: INTEGER; OUT size, mtime: LONGINT);
		VAR st: Libc.stat64_t; mode: INTEGER;
	BEGIN
		kind := Os.kindNone; size := 0; mtime := 0;
		IF Libc.__xstat64(Libc._STAT_VER_LINUX, S.VAL(Libc.PtrSTR, S.ADR(path)), st) # 0 THEN RETURN END;
		mode := S.VAL(INTEGER, st.st_mode) MOD 65536;
		IF mode DIV 4096 MOD 16 = 4 THEN kind := Os.kindDir
		ELSIF mode DIV 4096 MOD 16 = 8 THEN kind := Os.kindFile END;
		size := st.st_size; mtime := st.st_mtim.tv_sec
	END Stat;

	PROCEDURE (h: Impl) Open (IN path: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		RETURN Libc.open(S.VAL(Libc.PtrSTR, S.ADR(path)), Libc.O_RDONLY, S.VAL(Libc.mode_t, 0))
	END Open;

	PROCEDURE (h: Impl) Create (IN path: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		RETURN Libc.open(S.VAL(Libc.PtrSTR, S.ADR(path)), Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, S.VAL(Libc.mode_t, 1A4H))	(* 0644 *)
	END Create;

	PROCEDURE (h: Impl) Seek (fd: INTEGER; pos: LONGINT): BOOLEAN;
	BEGIN
		RETURN Libc.lseek64(fd, pos, 0) >= 0
	END Seek;

	PROCEDURE (h: Impl) Read (fd: INTEGER; a: S.ADDRESS; max: INTEGER): INTEGER;
		VAR r: LONGINT;
	BEGIN
		r := Libc.read(fd, a, max);
		IF r > 0 THEN RETURN SHORT(r) ELSE RETURN 0 END
	END Read;

	PROCEDURE (h: Impl) Write (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR w: LONGINT;
	BEGIN
		w := Libc.write(fd, a, n);
		IF w > 0 THEN RETURN SHORT(w) ELSE RETURN 0 END
	END Write;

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

	PROCEDURE (h: Impl) NoDelay (fd: INTEGER);
	BEGIN
		NoDelay(fd)
	END NoDelay;

	PROCEDURE (h: Impl) ShutdownWr (fd: INTEGER);
		VAR r: INTEGER;
	BEGIN
		IF fd >= 0 THEN r := Net.shutdown(fd, Net.SHUT_WR) END
	END ShutdownWr;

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

	PROCEDURE (h: Impl) NetPoll (VAR items: ARRAY OF Os.PollItem; n, ms: INTEGER): INTEGER;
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

	PROCEDURE (h: Impl) UdpOpen (ip, port: INTEGER; OUT bound: INTEGER): INTEGER;
		VAR a: Net.sockaddr_in; al: Net.socklen_t; one, r, fd: INTEGER;
	BEGIN
		bound := 0;
		fd := Net.socket(Net.PF_INET, Net.SOCK_DGRAM, Net.IPPROTO_UDP);
		IF fd < 0 THEN RETURN -2 END;
		Addr(ip, port, a);
		one := 1; r := Net.setsockopt(fd, Net.SOL_SOCKET, Net.SO_REUSEADDR, S.ADR(one), 4);
		(* DF без фрагментации ядром (IP_MTU_DISCOVER = IP_PMTUDISC_PROBE): большая датаграмма теряется, а не режется —
		   подбор размера QUIC (ADR 0185) видит путь как есть *)
		one := 3; r := Net.setsockopt(fd, Net.IPPROTO_IP, {1, 3}, S.ADR(one), 4);
		IF Net.bind(fd, S.VAL(Net.sockaddr, a), SIZE(Net.sockaddr_in)) # 0 THEN r := Libc.close(fd); RETURN -3 END;
		r := Net.setsockopt(fd, Net.IPPROTO_IP, S.VAL(SET, Net.IP_PKTINFO), S.ADR(one), 4);	(* адрес назначения в UdpRecvTo *)
		al := SIZE(Net.sockaddr_in);
		r := Net.getsockname(fd, S.VAL(Net.sockaddr, a), al);
		bound := Net.htons(a.sin_port) MOD 65536;
		RETURN fd
	END UdpOpen;

	PROCEDURE (h: Impl) UdpSend (fd: INTEGER; a: S.ADDRESS; n, ip, port: INTEGER): INTEGER;
		VAR to: Net.sockaddr_in; k: S.ADDRESS;
	BEGIN
		Addr(ip, port, to);
		k := Net.sendto(fd, a, n, dontWait + noSignal, S.VAL(Net.sockaddr, to), SIZE(Net.sockaddr_in));
		IF k = n THEN RETURN n END;
		IF (k < 0) & (Errno() = Libc.EAGAIN) THEN RETURN 0 END;
		RETURN -1
	END UdpSend;

	PROCEDURE (h: Impl) UdpRecv (fd: INTEGER; a: S.ADDRESS; n: INTEGER; OUT ip, port: INTEGER): INTEGER;
		VAR from: Net.sockaddr_in; al: Net.socklen_t; k: S.ADDRESS;
	BEGIN
		ip := 0; port := 0;
		al := SIZE(Net.sockaddr_in);
		k := Net.recvfrom(fd, a, n, dontWait, S.VAL(Net.sockaddr, from), al);
		IF k >= 0 THEN
			ip := from.sin_addr.S_un.S_addr; port := Net.htons(from.sin_port) MOD 65536;
			RETURN S.VAL(INTEGER, k)
		END;
		IF Errno() = Libc.EAGAIN THEN RETURN -1 END;
		RETURN -2
	END UdpRecv;

	(* IP_PKTINFO (ADR 0188): заголовок cmsghdr — size_t длины и два int, данные выровнены до size_t *)
	PROCEDURE CmsgAlign (n: INTEGER): INTEGER;
	BEGIN
		RETURN (n + SIZE(S.ADDRESS) - 1) DIV SIZE(S.ADDRESS) * SIZE(S.ADDRESS)
	END CmsgAlign;

	PROCEDURE (h: Impl) UdpRecvTo (fd: INTEGER; a: S.ADDRESS; n: INTEGER; OUT ip, port, dst: INTEGER): INTEGER;
		VAR from: Net.sockaddr_in; io: Net.iovec; m: Net.msghdr; ctl: ARRAY 128 OF BYTE; k, len: S.ADDRESS;
			hdr, off, level, type: INTEGER; info: Net.in_pktinfo;
	BEGIN
		ip := 0; port := 0; dst := 0;
		hdr := CmsgAlign(SIZE(S.ADDRESS) + 8);
		io.iov_base := a; io.iov_len := n;
		m.msg_name := S.ADR(from); m.msg_namelen := SIZE(Net.sockaddr_in);
		m.msg_iov := S.ADR(io); m.msg_iovlen := 1;
		m.msg_control := S.ADR(ctl[0]); m.msg_controllen := LEN(ctl); m.msg_flags := 0;
		k := Net.recvmsg(fd, m, dontWait);
		IF k < 0 THEN
			IF Errno() = Libc.EAGAIN THEN RETURN -1 END;
			RETURN -2
		END;
		ip := from.sin_addr.S_un.S_addr; port := Net.htons(from.sin_port) MOD 65536;
		off := 0;
		WHILE off + hdr <= m.msg_controllen DO
			S.GET(S.ADR(ctl[off]), len);
			S.GET(S.ADR(ctl[off]) + SIZE(S.ADDRESS), level); S.GET(S.ADR(ctl[off]) + SIZE(S.ADDRESS) + 4, type);
			IF (len < hdr) OR (off + len > m.msg_controllen) THEN off := LEN(ctl)
			ELSE
				IF (level = Net.IPPROTO_IP) & (type = Net.IP_PKTINFO) & (len >= hdr + SIZE(Net.in_pktinfo)) THEN
					S.MOVE(S.ADR(ctl[off + hdr]), S.ADR(info), SIZE(Net.in_pktinfo));
					dst := info.ipi_addr
				END;
				off := off + CmsgAlign(S.VAL(INTEGER, len))
			END
		END;
		RETURN S.VAL(INTEGER, k)
	END UdpRecvTo;

	PROCEDURE (h: Impl) UdpSendFrom (fd: INTEGER; a: S.ADDRESS; n, ip, port, src: INTEGER): INTEGER;
		VAR to: Net.sockaddr_in; io: Net.iovec; m: Net.msghdr; ctl: ARRAY 64 OF BYTE; k, len: S.ADDRESS;
			hdr, i: INTEGER; info: Net.in_pktinfo;
	BEGIN
		IF src = 0 THEN RETURN h.UdpSend(fd, a, n, ip, port) END;
		hdr := CmsgAlign(SIZE(S.ADDRESS) + 8);
		FOR i := 0 TO LEN(ctl) - 1 DO ctl[i] := 0 END;
		len := hdr + SIZE(Net.in_pktinfo);
		S.PUT(S.ADR(ctl[0]), len);
		S.PUT(S.ADR(ctl[0]) + SIZE(S.ADDRESS), Net.IPPROTO_IP); S.PUT(S.ADR(ctl[0]) + SIZE(S.ADDRESS) + 4, Net.IP_PKTINFO);
		info.ipi_ifindex := 0; info.ipi_spec_dst := src; info.ipi_addr := 0;
		S.MOVE(S.ADR(info), S.ADR(ctl[hdr]), SIZE(Net.in_pktinfo));
		Addr(ip, port, to);
		io.iov_base := a; io.iov_len := n;
		m.msg_name := S.ADR(to); m.msg_namelen := SIZE(Net.sockaddr_in);
		m.msg_iov := S.ADR(io); m.msg_iovlen := 1;
		m.msg_control := S.ADR(ctl[0]); m.msg_controllen := CmsgAlign(S.VAL(INTEGER, len)); m.msg_flags := 0;
		k := Net.sendmsg(fd, m, dontWait + noSignal);
		IF k = n THEN RETURN n END;
		IF (k < 0) & (Errno() = Libc.EAGAIN) THEN RETURN 0 END;
		RETURN -1
	END UdpSendFrom;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); Os.Set(h)
	END Init;

BEGIN
	Init
END LinOs.

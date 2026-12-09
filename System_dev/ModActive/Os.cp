MODULE System_devOs;
(** Общая платформа Os (ADR 0093): одни и те же проверки на Linux и на Windows (wine). Часы и окружение, файлы с
	позицией и файлы подряд (пути UTF-8, как у WebStatic), процессы, TCP и UDP без ожидания. Проверки перенесены из
	Actor_devVOs вместе с процедурами, из WebOs — через Web_devServer; файлы подряд проверены здесь отдельно. *)

	IMPORT S := SYSTEM, Console, Dialog, Os, UnitAssert;

	CONST
		loopbackIp = 16777343;	(* 127.0.0.1: байты 7F 00 00 01 в порядке сети, первый — младший *)

	(* ---------- часы и окружение ---------- *)

	PROCEDURE TestProcClocksAndSleep*;
		VAR t0, t1, n0, n1: LONGINT;
	BEGIN
		t0 := Os.hook.NowMs(); n0 := Os.hook.NowNs();
		Os.hook.SleepUs(30000);
		t1 := Os.hook.NowMs(); n1 := Os.hook.NowNs();
		UnitAssert.True(t0 > 1600000000000, "wall clock is after 2020 in ms");
		UnitAssert.True(t1 - t0 >= 25, "SleepUs(30000) passed at least 25 ms of wall time");
		UnitAssert.True(n1 - n0 >= 25000000, "monotonic ns agrees");
		UnitAssert.True(t1 - t0 < 2000, "and not seconds")
	END TestProcClocksAndSleep;

	PROCEDURE TestProcEnvIntMissing*;
	BEGIN
		UnitAssert.EqualInt(-1, SHORT(Os.hook.EnvInt("ACTORVOS_NO_SUCH_VARIABLE")), "no variable gives -1")
	END TestProcEnvIntMissing;

	(* ---------- файлы ---------- *)

	PROCEDURE Fill (VAR b: ARRAY OF BYTE; n, seed: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO b[i] := SHORT(SHORT((i * 7 + seed) MOD 251)) END
	END Fill;

	PROCEDURE TestProcFilesRoundTrip*;
		VAR a, b: ARRAY 20000 OF BYTE; r: ARRAY 20000 OF BYTE; fd, fd2, i, got: INTEGER; same: BOOLEAN;
	BEGIN
		Os.hook.FRemove("vos-test-a.dat"); Os.hook.FRemove("vos-test-b.dat"); Os.hook.FRemove("vos-no-such.dat");
		Fill(a, 20000, 1); Fill(b, 100, 9);
		fd := Os.hook.FOpen("vos-test-a.dat", TRUE); UnitAssert.True(fd >= 0, "create a");
		UnitAssert.True(Os.hook.FWriteAt(fd, 0, S.ADR(a[0]), 20000), "write 20000 bytes");
		UnitAssert.True(Os.hook.FWriteAt(fd, 100, S.ADR(b[0]), 100), "overwrite in the middle");
		UnitAssert.EqualInt(20000, SHORT(Os.hook.FLength(fd)), "length");
		UnitAssert.True(Os.hook.FSync(fd), "fsync"); UnitAssert.True(Os.hook.FSyncData(fd), "fdatasync");
		got := Os.hook.FReadAt(fd, 50, S.ADR(r[0]), 300);
		UnitAssert.EqualInt(300, got, "read 300 from offset 50");
		same := TRUE;
		FOR i := 0 TO 299 DO
			IF (50 + i >= 100) & (50 + i < 200) THEN IF r[i] # b[50 + i - 100] THEN same := FALSE END
			ELSIF r[i] # a[50 + i] THEN same := FALSE END
		END;
		UnitAssert.True(same, "bytes read are what was written");
		UnitAssert.EqualInt(100, Os.hook.FReadAt(fd, 19900, S.ADR(r[0]), 500), "a read past the end is short");
		Os.hook.FClose(fd);
		(* rename поверх существующего: оба закрыты *)
		fd2 := Os.hook.FOpen("vos-test-b.dat", TRUE); UnitAssert.True(fd2 >= 0, "create b"); Os.hook.FClose(fd2);
		UnitAssert.True(Os.hook.FRename("vos-test-a.dat", "vos-test-b.dat"), "rename over an existing file");
		Os.hook.FSyncDir("vos-test-b.dat");
		fd := Os.hook.FOpen("vos-test-b.dat", FALSE); UnitAssert.True(fd >= 0, "open b without truncation");
		UnitAssert.EqualInt(20000, SHORT(Os.hook.FLength(fd)), "b has the data of a");
		Os.hook.FClose(fd);
		fd := Os.hook.FOpen("vos-test-a.dat", FALSE); UnitAssert.True(fd >= 0, "a is gone but FOpen creates it");
		UnitAssert.EqualInt(0, SHORT(Os.hook.FLength(fd)), "and it is empty");
		Os.hook.FClose(fd);
		Os.hook.FRemove("vos-test-a.dat"); Os.hook.FRemove("vos-test-b.dat"); Os.hook.FRemove("vos-no-such.dat")
	END TestProcFilesRoundTrip;

	(* ---------- TCP ---------- *)

	PROCEDURE Wait1 (VAR it: ARRAY OF Os.PollItem; fd, ev: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO 200 DO
			it[0].fd := fd; it[0].events := SHORT(ev); it[0].revents := 0;
			IF Os.hook.NetPoll(it, 1, 50) > 0 THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Wait1;

	(* ---------- процессы ---------- *)

	PROCEDURE ChildEcho*;
	(** Дочерний процесс теста: печатает параметры командной строки. *)
		VAR v: ARRAY 64 OF CHAR; res: INTEGER;
	BEGIN
		Dialog.GetPar("KEY", v, res); Console.WriteStr("KEY=["); Console.WriteStr(v); Console.WriteStr("]"); Console.WriteLn;
		Dialog.GetPar("Q", v, res); Console.WriteStr("Q=["); Console.WriteStr(v); Console.WriteStr("]"); Console.WriteLn;
		Console.WriteStr("DONE"); Console.WriteLn
	END ChildEcho;

	PROCEDURE ChildSleep*;
	(** Дочерний процесс теста: живёт, пока его не убьют (до минуты). *)
		VAR i: INTEGER;
	BEGIN
		Console.WriteStr("SLEEPING"); Console.WriteLn;
		FOR i := 1 TO 600 DO Os.hook.SleepUs(100000) END
	END ChildSleep;

	PROCEDURE LogHas (IN path: ARRAY OF CHAR; IN word: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR fd, n, i, j, m: INTEGER; b: ARRAY 4096 OF SHORTCHAR;
	BEGIN
		fd := Os.hook.FOpenRead(path);
		IF fd < 0 THEN RETURN FALSE END;
		n := Os.hook.FReadAt(fd, 0, S.ADR(b[0]), LEN(b) - 1); Os.hook.FClose(fd);
		IF n <= 0 THEN RETURN FALSE END;
		b[n] := 0X; m := LEN(word$);
		FOR i := 0 TO n - m DO
			j := 0; WHILE (j < m) & (b[i + j] = word[j]) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END LogHas;

	PROCEDURE WaitLog (IN path: ARRAY OF CHAR; IN word: ARRAY OF SHORTCHAR; seconds: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO seconds * 10 DO
			IF LogHas(path, word) THEN RETURN TRUE END;
			Os.hook.SleepUs(100000)
		END;
		RETURN LogHas(path, word)
	END WaitLog;

	PROCEDURE WaitDead (pid, seconds: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO seconds * 10 DO
			IF ~Os.hook.ProcAlive(pid) THEN RETURN TRUE END;
			Os.hook.SleepUs(100000)
		END;
		RETURN ~Os.hook.ProcAlive(pid)
	END WaitDead;

	PROCEDURE TestProcSelfExe*;
		VAR p: ARRAY 1024 OF CHAR;
	BEGIN
		Os.hook.SelfExe(p);
		UnitAssert.True(p # "", "self exe path");
		UnitAssert.True(Os.hook.FOpenRead(p) >= 0, "self exe is a file")
	END TestProcSelfExe;

	PROCEDURE TestProcLaunchEchoAndExit*;
		VAR exe, dir, log, args, cmd: ARRAY 1024 OF CHAR; pid: INTEGER;
	BEGIN
		Os.hook.SelfExe(exe); Os.hook.TempDir(dir); log := dir + "/vos-proc-echo.log"; Os.hook.FRemove(log);
		args := "--KEY=hello world" + 0AX + '--Q=a"b';
		cmd := "System_devOs.ChildEcho" + 0AX + "quit" + 0AX;
		Os.hook.ProcLaunch(exe, args, cmd, log, pid);
		UnitAssert.True(pid > 0, "child started");
		UnitAssert.True(WaitLog(log, "KEY=[hello world]", 60), "parameter with a space reaches the child");
		UnitAssert.True(WaitLog(log, 'Q=[a"b]', 5), "parameter with a quote reaches the child");
		UnitAssert.True(WaitLog(log, "DONE", 5), "command from stdin ran");
		UnitAssert.True(WaitDead(pid, 30), "child exited at end of input");
		Os.hook.FRemove(log)
	END TestProcLaunchEchoAndExit;

	PROCEDURE TestProcKill*;
		VAR exe, dir, log, cmd: ARRAY 1024 OF CHAR; pid: INTEGER;
	BEGIN
		Os.hook.SelfExe(exe); Os.hook.TempDir(dir); log := dir + "/vos-proc-sleep.log"; Os.hook.FRemove(log);
		cmd := "System_devOs.ChildSleep" + 0AX;
		Os.hook.ProcLaunch(exe, "", cmd, log, pid);
		UnitAssert.True(pid > 0, "child started");
		UnitAssert.True(WaitLog(log, "SLEEPING", 60), "child is running");
		UnitAssert.True(Os.hook.ProcAlive(pid), "child is alive");
		Os.hook.ProcKill(pid);
		UnitAssert.True(WaitDead(pid, 30), "child is dead after ProcKill");
		Os.hook.ProcKill(pid);	(* второй раз — не ошибка *)
		UnitAssert.True(~Os.hook.ProcAlive(0), "pid 0 is not alive");
		Os.hook.FRemove(log)
	END TestProcKill;


	PROCEDURE TestProcTcpLoopback*;
		VAR ls, c, s, port, n, i: INTEGER; it: ARRAY 2 OF Os.PollItem; a, b: ARRAY 64 OF BYTE; ok: BOOLEAN;
	BEGIN
		ls := -3; port := 38211;
		WHILE (ls < 0) & (port < 38300) DO ls := Os.hook.NetListen(loopbackIp, port, 8); IF ls < 0 THEN INC(port) END END;
		UnitAssert.True(ls >= 0, "listening socket");
		c := Os.hook.NetConnect(loopbackIp, port); UnitAssert.True(c >= 0, "connect");
		UnitAssert.True(Wait1(it, ls, Os.evIn), "the listener is readable when a peer comes");
		s := Os.hook.NetAccept(ls); UnitAssert.True(s >= 0, "accept");
		UnitAssert.EqualInt(-1, Os.hook.NetRecv(s, S.ADR(b[0]), 64), "nothing to read yet: -1");
		Fill(a, 64, 5);
		UnitAssert.EqualInt(64, Os.hook.NetSend(c, S.ADR(a[0]), 64), "send 64 bytes");
		UnitAssert.True(Wait1(it, s, Os.evIn), "the accepted socket becomes readable");
		n := Os.hook.NetRecv(s, S.ADR(b[0]), 64);
		UnitAssert.EqualInt(64, n, "recv 64 bytes");
		ok := TRUE; FOR i := 0 TO 63 DO IF a[i] # b[i] THEN ok := FALSE END END;
		UnitAssert.True(ok, "bytes arrive unchanged");
		UnitAssert.True(Wait1(it, c, Os.evOut), "a connected socket is writable");
		Os.hook.NetClose(c);
		UnitAssert.True(Wait1(it, s, Os.evIn), "the closed peer wakes the poll");
		UnitAssert.EqualInt(0, Os.hook.NetRecv(s, S.ADR(b[0]), 64), "orderly close reads 0");
		Os.hook.NetClose(s); Os.hook.NetClose(ls);
		(* порт занят повторно только после закрытия слушающего сокета; закрытый не ловит соединения *)
		UnitAssert.True(Os.hook.NetConnect(loopbackIp, port) < 0, "no listener after close: connect fails")
	END TestProcTcpLoopback;

	PROCEDURE TestProcListenOnBusyPortFails*;
		VAR l1, l2, port: INTEGER;
	BEGIN
		l1 := -3; port := 38301;
		WHILE (l1 < 0) & (port < 38400) DO l1 := Os.hook.NetListen(loopbackIp, port, 8); IF l1 < 0 THEN INC(port) END END;
		UnitAssert.True(l1 >= 0, "first listener");
		l2 := Os.hook.NetListen(loopbackIp, port, 8);
		UnitAssert.EqualInt(-3, l2, "second listener on the same port: bind refused (-3)");
		Os.hook.NetClose(l1)
	END TestProcListenOnBusyPortFails;

	(* ---------- файлы подряд (WebStatic) и время в секундах ---------- *)

	PROCEDURE TestProcSequentialFiles*;
		VAR dir: ARRAY 512 OF CHAR; d, p, q: ARRAY 1024 OF SHORTCHAR; a, r: ARRAY 5000 OF BYTE;
			fd, kind, i, got: INTEGER; size, mtime, now: LONGINT; same: BOOLEAN;
	BEGIN
		Os.hook.TempDir(dir); d := SHORT(dir$) + "/os-seq";
		Os.hook.MakeDir(LONG(d$));
		Os.hook.Stat(d, kind, size, mtime);
		UnitAssert.EqualInt(Os.kindDir, kind, "MakeDir gives a directory");
		p := d + "/f.bin"; q := d + "/no-such.bin";
		Fill(a, 5000, 3);
		fd := Os.hook.Create(p); UnitAssert.True(fd >= 0, "create");
		UnitAssert.EqualInt(5000, Os.hook.Write(fd, S.ADR(a[0]), 5000), "write 5000 bytes");
		Os.hook.FClose(fd);
		now := Os.hook.Time();
		UnitAssert.True(now > 1600000000, "wall clock is after 2020 in seconds");
		Os.hook.Stat(p, kind, size, mtime);
		UnitAssert.EqualInt(Os.kindFile, kind, "a file");
		UnitAssert.EqualInt(5000, SHORT(size), "its size");
		UnitAssert.True((mtime > now - 600) & (mtime <= now + 600), "mtime is now");
		Os.hook.Stat(q, kind, size, mtime);
		UnitAssert.EqualInt(Os.kindNone, kind, "no file: kindNone");
		UnitAssert.EqualInt(-1, Os.hook.Open(q), "no file: Open gives -1");
		fd := Os.hook.Open(p); UnitAssert.True(fd >= 0, "open");
		UnitAssert.True(Os.hook.Seek(fd, 4000), "seek");
		got := Os.hook.Read(fd, S.ADR(r[0]), 5000);
		UnitAssert.EqualInt(1000, got, "read after seek stops at the end");
		same := TRUE; FOR i := 0 TO 999 DO IF r[i] # a[4000 + i] THEN same := FALSE END END;
		UnitAssert.True(same, "bytes after seek are what was written");
		UnitAssert.EqualInt(0, Os.hook.Read(fd, S.ADR(r[0]), 10), "at the end: 0");
		Os.hook.FClose(fd);
		Os.hook.FRemove(LONG(p$))
	END TestProcSequentialFiles;

	PROCEDURE TestProcNoDelayOnSocket*;
		VAR ls, c, port: INTEGER;
	BEGIN
		ls := -3; port := 38401;
		WHILE (ls < 0) & (port < 38500) DO ls := Os.hook.NetListen(loopbackIp, port, 8); IF ls < 0 THEN INC(port) END END;
		UnitAssert.True(ls >= 0, "listening socket");
		c := Os.hook.NetConnect(loopbackIp, port); UnitAssert.True(c >= 0, "connect");
		Os.hook.NoDelay(c); Os.hook.NoDelay(-1);	(* ошибка игнорируется *)
		UnitAssert.EqualInt(1, Os.hook.NetSend(c, S.ADR(port), 1), "the socket still sends");
		Os.hook.NetClose(c); Os.hook.NetClose(ls)
	END TestProcNoDelayOnSocket;

	PROCEDURE TestProcUdpLoopback*;
		(* две датаграммы между двумя сокетами на 127.0.0.1 с портом 0: порт назначен, адрес и порт отправителя верны,
			границы датаграмм сохранены, длинная обрезается, пустой сокет даёт -1 *)
		VAR u, v, w, pu, pv, pw, ip, port, n, i: INTEGER; it: ARRAY 2 OF Os.PollItem; a, b: ARRAY 1500 OF BYTE; ok: BOOLEAN;
	BEGIN
		u := Os.hook.UdpOpen(loopbackIp, 0, pu); v := Os.hook.UdpOpen(loopbackIp, 0, pv);
		UnitAssert.True((u >= 0) & (v >= 0), "two UDP sockets");
		UnitAssert.True((pu > 0) & (pu < 65536) & (pv > 0) & (pv # pu), "port 0 gives distinct real ports");
		UnitAssert.EqualInt(-1, Os.hook.UdpRecv(v, S.ADR(b[0]), 1500, ip, port), "nothing yet: -1");
		Fill(a, 1200, 7);
		UnitAssert.EqualInt(1200, Os.hook.UdpSend(u, S.ADR(a[0]), 1200, loopbackIp, pv), "send 1200");
		UnitAssert.EqualInt(30, Os.hook.UdpSend(u, S.ADR(a[100]), 30, loopbackIp, pv), "send 30");
		UnitAssert.True(Wait1(it, v, Os.evIn), "the receiver becomes readable");
		n := Os.hook.UdpRecv(v, S.ADR(b[0]), 1500, ip, port);
		UnitAssert.EqualInt(1200, n, "first datagram whole");
		ok := TRUE; FOR i := 0 TO 1199 DO IF a[i] # b[i] THEN ok := FALSE END END;
		UnitAssert.True(ok, "bytes arrive unchanged");
		UnitAssert.EqualInt(loopbackIp, ip, "sender address");
		UnitAssert.EqualInt(pu, port, "sender port");
		UnitAssert.True(Wait1(it, v, Os.evIn), "second datagram is there");
		n := Os.hook.UdpRecv(v, S.ADR(b[0]), 1500, ip, port);
		UnitAssert.EqualInt(30, n, "datagram boundary kept");
		UnitAssert.True(b[0] = a[100], "second datagram content");
		(* ответ по адресу отправителя *)
		UnitAssert.EqualInt(5, Os.hook.UdpSend(v, S.ADR(a[0]), 5, ip, port), "reply to the sender");
		UnitAssert.True(Wait1(it, u, Os.evIn), "the sender gets the reply");
		UnitAssert.EqualInt(5, Os.hook.UdpRecv(u, S.ADR(b[0]), 1500, ip, port), "reply length");
		UnitAssert.EqualInt(pv, port, "reply comes from the receiver port");
		(* длинная датаграмма обрезается до размера буфера *)
		UnitAssert.EqualInt(1000, Os.hook.UdpSend(u, S.ADR(a[0]), 1000, loopbackIp, pv), "send 1000");
		UnitAssert.True(Wait1(it, v, Os.evIn), "long datagram arrives");
		UnitAssert.EqualInt(10, Os.hook.UdpRecv(v, S.ADR(b[0]), 10, ip, port), "truncated to 10");
		UnitAssert.EqualInt(-1, Os.hook.UdpRecv(v, S.ADR(b[0]), 1500, ip, port), "the rest is dropped");
		(* отправка на закрытый порт: на Windows следующий recvfrom даёт WSAECONNRESET — UdpRecv его пропускает *)
		w := Os.hook.UdpOpen(loopbackIp, 0, pw); UnitAssert.True(w >= 0, "third socket"); Os.hook.NetClose(w);
		UnitAssert.EqualInt(3, Os.hook.UdpSend(u, S.ADR(a[0]), 3, loopbackIp, pw), "send to a closed port");
		Os.hook.SleepUs(20000);
		UnitAssert.EqualInt(-1, Os.hook.UdpRecv(u, S.ADR(b[0]), 1500, ip, port), "port unreachable is not an error");
		UnitAssert.EqualInt(7, Os.hook.UdpSend(v, S.ADR(a[0]), 7, loopbackIp, pu), "a live peer sends");
		UnitAssert.True(Wait1(it, u, Os.evIn), "readable");
		UnitAssert.EqualInt(7, Os.hook.UdpRecv(u, S.ADR(b[0]), 1500, ip, port), "the next datagram is received");
		Os.hook.NetClose(u); Os.hook.NetClose(v)
	END TestProcUdpLoopback;

	PROCEDURE TestProcUdpPktInfo*;
		(* ADR 0188: сокет на 0.0.0.0 узнаёт, на какой адрес пришла датаграмма (127.0.0.2), и отвечает с него же; src = 0 —
			адрес выбирает ОС (127.0.0.1). На Windows IP_PKTINFO нет: dst = 0, ответ уходит обычным UdpSend. *)
		CONST second = 33554559;	(* 127.0.0.2 *)
		VAR u, c, pu, pc, ip, port, dst, n: INTEGER; it: ARRAY 2 OF Os.PollItem; a, b: ARRAY 64 OF BYTE; lin: BOOLEAN;
	BEGIN
		lin := Dialog.platform # Dialog.windows;
		u := Os.hook.UdpOpen(0, 0, pu); c := Os.hook.UdpOpen(loopbackIp, 0, pc);
		UnitAssert.True((u >= 0) & (c >= 0), "two UDP sockets, one on 0.0.0.0");
		Fill(a, 40, 3);
		UnitAssert.EqualInt(40, Os.hook.UdpSend(c, S.ADR(a[0]), 40, second, pu), "send to 127.0.0.2");
		UnitAssert.True(Wait1(it, u, Os.evIn), "the any-address socket becomes readable");
		n := Os.hook.UdpRecvTo(u, S.ADR(b[0]), 64, ip, port, dst);
		UnitAssert.EqualInt(40, n, "datagram length");
		UnitAssert.True(b[39] = a[39], "datagram content");
		UnitAssert.EqualInt(loopbackIp, ip, "sender address");
		UnitAssert.EqualInt(pc, port, "sender port");
		IF lin THEN UnitAssert.EqualInt(second, dst, "destination address 127.0.0.2")
		ELSE UnitAssert.EqualInt(0, dst, "no IP_PKTINFO on Windows")
		END;
		UnitAssert.EqualInt(5, Os.hook.UdpSendFrom(u, S.ADR(a[0]), 5, ip, port, dst), "reply from the destination address");
		UnitAssert.True(Wait1(it, c, Os.evIn), "the client gets the reply");
		UnitAssert.EqualInt(5, Os.hook.UdpRecv(c, S.ADR(b[0]), 64, ip, port), "reply length");
		UnitAssert.EqualInt(pu, port, "reply port");
		IF lin THEN UnitAssert.EqualInt(second, ip, "reply comes from 127.0.0.2") END;
		UnitAssert.EqualInt(6, Os.hook.UdpSendFrom(u, S.ADR(a[0]), 6, loopbackIp, pc, 0), "src = 0");
		UnitAssert.True(Wait1(it, c, Os.evIn), "readable again");
		UnitAssert.EqualInt(6, Os.hook.UdpRecv(c, S.ADR(b[0]), 64, ip, port), "second reply length");
		UnitAssert.EqualInt(loopbackIp, ip, "src = 0: the OS picks 127.0.0.1");
		UnitAssert.EqualInt(-1, Os.hook.UdpRecvTo(u, S.ADR(b[0]), 64, ip, port, dst), "nothing more: -1");
		Os.hook.NetClose(u); Os.hook.NetClose(c)
	END TestProcUdpPktInfo;

END System_devOs.

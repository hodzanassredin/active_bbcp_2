MODULE Actor_devVOs;
(** Платформа под исполнителем акторов (ActorVOs, ADR 0082): одни и те же проверки на Linux и на Windows (wine).
	Память вне кучи, нити, мьютекс и условная переменная, откат после трапа нити (Guard/Unwind/SetTrap), часы,
	файлы журнала, TCP без ожидания. Нити ничего не выделяют в куче: они не зарегистрированы в ядре. *)

	IMPORT S := SYSTEM, Console, Dialog, Os := ActorVOs, UnitAssert;

	CONST
		maxT = 4;
		incs = 2000;
		loopbackIp = 16777343;	(* 127.0.0.1: байты 7F 00 00 01 в порядке сети, первый — младший *)

	VAR
		mu: Os.Mutex; cv: Os.Cond;
		counter, ready, go, quitting: INTEGER;
		slot, attempts, traps, madeTrap, normalEnds: INTEGER;
		hits: ARRAY 4 OF INTEGER;

	(* ---------- память ---------- *)

	PROCEDURE TestProcMapIsZeroedAndWritable*;
		VAR a: S.ADDRESS; x, i: INTEGER; clean: BOOLEAN;
	BEGIN
		a := Os.hook.Map(1048576);
		UnitAssert.True(a # 0, "Map gives memory");
		clean := TRUE;
		FOR i := 0 TO 255 DO S.GET(a + i * 4096, x); IF x # 0 THEN clean := FALSE END END;
		UnitAssert.True(clean, "fresh pages are zero");
		S.PUT(a, 12345); S.PUT(a + 1048572, 777);
		S.GET(a, x); UnitAssert.EqualInt(12345, x, "first word");
		S.GET(a + 1048572, x); UnitAssert.EqualInt(777, x, "last word");
		Os.hook.Unmap(a, 1048576)
	END TestProcMapIsZeroedAndWritable;

	(* ---------- нити, мьютекс, условная переменная ---------- *)

	PROCEDURE Counter (arg: S.ADDRESS);
		VAR i, v: INTEGER;
	BEGIN
		FOR i := 1 TO incs DO
			Os.hook.Lock(mu); v := counter; counter := v + 1; Os.hook.Unlock(mu)
		END
	END Counter;

	PROCEDURE TestProcMutexKeepsCounter*;
		VAR t: ARRAY maxT OF Os.Thread; i: INTEGER;
	BEGIN
		UnitAssert.True(Os.hook.MutexInit(mu), "mutex init");
		counter := 0;
		FOR i := 0 TO maxT - 1 DO UnitAssert.True(Os.hook.Start(Counter, 0, t[i]), "thread started") END;
		FOR i := 0 TO maxT - 1 DO Os.hook.Join(t[i]) END;
		UnitAssert.EqualInt(maxT * incs, counter, "no lost increments")
	END TestProcMutexKeepsCounter;

	PROCEDURE Waiter (arg: S.ADDRESS);
	BEGIN
		Os.hook.Lock(mu);
		INC(ready); Os.hook.Signal(cv);
		WHILE go = 0 DO Os.hook.Wait(cv, mu) END;
		INC(counter);
		Os.hook.Unlock(mu)
	END Waiter;

	PROCEDURE TestProcCondWakesWaiters*;
		VAR t: ARRAY maxT OF Os.Thread; i, k: INTEGER;
	BEGIN
		UnitAssert.True(Os.hook.MutexInit(mu), "mutex init");
		UnitAssert.True(Os.hook.CondInit(cv), "cond init");
		counter := 0; ready := 0; go := 0;
		FOR i := 0 TO maxT - 1 DO UnitAssert.True(Os.hook.Start(Waiter, 0, t[i]), "thread started") END;
		k := 0;
		Os.hook.Lock(mu);
		WHILE (ready < maxT) & (k < 2000) DO INC(k); Os.hook.Unlock(mu); Os.hook.SleepUs(1000); Os.hook.Lock(mu) END;
		UnitAssert.EqualInt(maxT, ready, "all waiters are waiting");
		UnitAssert.EqualInt(0, counter, "nobody passed before the broadcast");
		go := 1; Os.hook.Broadcast(cv);
		Os.hook.Unlock(mu);
		FOR i := 0 TO maxT - 1 DO Os.hook.Join(t[i]) END;
		UnitAssert.EqualInt(maxT, counter, "everybody woke up")
	END TestProcCondWakesWaiters;

	(* ---------- откат после трапа нити ---------- *)

	PROCEDURE Trap (pc, sp, fp: S.ADDRESS);
	BEGIN
		Os.hook.Unwind(slot)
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
			r := Os.hook.Guard(slot, Act, 0);
			IF r THEN INC(traps) END
		END;
		IF ~Os.hook.Guard(slot, Quiet, 0) THEN INC(normalEnds, 10) END
	END Guarded;

	PROCEDURE TestProcGuardReturnsAfterTrap*;
		VAR t: Os.Thread;
	BEGIN
		slot := 3; attempts := 0; traps := 0; madeTrap := 0; normalEnds := 0;
		Os.hook.SetTrap(Trap);
		UnitAssert.True(Os.hook.Start(Guarded, 0, t), "thread started");
		Os.hook.Join(t);
		Os.hook.SetTrap(NIL);
		UnitAssert.EqualInt(6, traps, "every trap came back to Guard (assert and access violation alternate)");
		UnitAssert.EqualInt(0, madeTrap, "the code after the trap did not run");
		UnitAssert.EqualInt(11, normalEnds, "a body without a trap returns FALSE from Guard")
	END TestProcGuardReturnsAfterTrap;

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
		cmd := "Actor_devVOs.ChildEcho" + 0AX + "quit" + 0AX;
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
		cmd := "Actor_devVOs.ChildSleep" + 0AX;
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

END Actor_devVOs.

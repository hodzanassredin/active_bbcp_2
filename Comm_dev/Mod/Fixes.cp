MODULE Comm_devFixes;
(** CommTCP (Linux): две ошибки исходного кода, исправленные в ядре std (FIXES.md, А6 и А7).

	А6. Запись в соединение, закрытое другой стороной, закрывает поток. Исходный CommTCP
	на ошибке send возвращает written = 0 и сокет не закрывает, а IsConnected видит
	непрочитанные байты и отвечает TRUE: цикл «пока соединено — пиши» не кончается.
	А7. Сокет с номером от 1024 не роняет Accept и IsConnected: исходный код ставил бит
	в fd_set на 1024 дескриптора (select) и получал трап индекса в FD_SET. Тест открывает
	1100 дескрипторов /dev/null; нужен предел открытых файлов больше 1200 (ulimit -n). *)

	IMPORT Kernel, CommStreams, LinLibc, UnitAssert;

	CONST
		adrWrite = "127.0.0.1:47821";
		adrMany = "127.0.0.1:47822";
		maxWrites = 200;
		nofFds = 1100;

	PROCEDURE Pause (ms: INTEGER);
		VAR t: LONGINT;
	BEGIN
		t := Kernel.Time() + ms;
		WHILE Kernel.Time() < t DO END
	END Pause;

	PROCEDURE TestProcWriteToClosedPeer*;
		VAR l: CommStreams.Listener; c, s: CommStreams.Stream; res, n, written, i: INTEGER;
			buf: ARRAY 64 OF BYTE;
	BEGIN
		CommStreams.NewListener("CommTCP", adrWrite, l, res);
		IF l = NIL THEN UnitAssert.Fail("cannot listen"); RETURN END;
		CommStreams.NewStream("CommTCP", "", adrWrite, c, res);
		IF c = NIL THEN UnitAssert.Fail("cannot connect"); l.Close; RETURN END;
		i := 0;
		REPEAT Pause(10); l.Accept(s); INC(i) UNTIL (s # NIL) OR (i = 300);
		IF s = NIL THEN UnitAssert.Fail("no connection accepted"); c.Close; l.Close; RETURN END;
		FOR i := 0 TO LEN(buf) - 1 DO buf[i] := 1 END;
		s.WriteBytes(buf, 0, LEN(buf), written);	(* клиент их не прочитает *)
		Pause(50); s.Close; Pause(50);
		n := 0;
		WHILE c.IsConnected() & (n < maxWrites) DO
			c.WriteBytes(buf, 0, LEN(buf), written); INC(n); Pause(5)
		END;
		UnitAssert.True(~c.IsConnected(), "stream is not closed after writes to a closed peer");
		UnitAssert.True(n < maxWrites, "stream closed only at the write limit");
		c.Close; l.Close
	END TestProcWriteToClosedPeer;

	PROCEDURE TestProcSocketAbove1023*;
		VAR l: CommStreams.Listener; s: CommStreams.Stream; res, i, last: INTEGER;
			fds: ARRAY nofFds OF INTEGER;
	BEGIN
		FOR i := 0 TO nofFds - 1 DO fds[i] := LinLibc.open("/dev/null", LinLibc.O_RDONLY, {}) END;
		last := fds[nofFds - 1];
		IF last >= 1024 THEN
			CommStreams.NewListener("CommTCP", adrMany, l, res);
			IF l = NIL THEN UnitAssert.Fail("cannot listen")
			ELSE
				l.Accept(s);	(* соединений нет: s = NIL, но poll уже вызван; на старом коде — трап *)
				UnitAssert.True(s = NIL, "unexpected connection");
				UnitAssert.True(l.Handle() >= 1024, "listener socket is not above 1023");
				l.Close
			END
		ELSE
			UnitAssert.Fail("cannot open enough descriptors, raise ulimit -n above 1200")
		END;
		FOR i := 0 TO nofFds - 1 DO
			IF fds[i] >= 0 THEN res := LinLibc.close(fds[i]) END
		END
	END TestProcSocketAbove1023;

END Comm_devFixes.

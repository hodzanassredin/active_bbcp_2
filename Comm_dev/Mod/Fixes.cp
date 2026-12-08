MODULE Comm_devFixes;
(** CommTCP: ошибка исходного кода, исправленная в ядре std (FIXES.md, А6); тест не зависит от платформы
	(Linux и Windows под wine). А7 — отдельный модуль Comm_devFixesLin: он про fd_set Linux.

	А6. Запись в соединение, закрытое другой стороной, закрывает поток. Исходный CommTCP
	на ошибке send возвращает written = 0 и сокет не закрывает, а IsConnected видит
	непрочитанные байты и отвечает TRUE: цикл «пока соединено — пиши» не кончается.
*)

	IMPORT Kernel, CommStreams, UnitAssert;

	CONST
		adrWrite = "127.0.0.1:0";	(* порт выбирает ОС: постоянный номер делили параллельные прогоны рабочих копий, ADR 0152 *)
		maxWrites = 200;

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
		CommStreams.NewStream("CommTCP", "", l.LocalAdr()^, c, res);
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

END Comm_devFixes.

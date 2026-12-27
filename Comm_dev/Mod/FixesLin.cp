MODULE Comm_devFixesLin;
(** CommTCP (Linux): ошибка исходного кода, исправленная в ядре std (FIXES.md, А7).

	А7. Сокет с номером от 1024 не роняет Accept и IsConnected: исходный код ставил бит
	в fd_set на 1024 дескриптора (select) и получал трап индекса в FD_SET. Тест открывает
	1100 дескрипторов /dev/null; нужен предел открытых файлов больше 1200 (ulimit -n). *)

	IMPORT CommStreams, LinLibc, UnitAssert;

	CONST
		adrMany = "127.0.0.1:0";	(* порт выбирает ОС: постоянный номер делили параллельные прогоны, ADR 0152 *)
		nofFds = 1100;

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

END Comm_devFixesLin.

MODULE Async_devPoller;
(** Тесты Poller (epoll-бэкенд LinConsole): одноразовая регистрация,
	много дескрипторов (больше прежнего предела 4096 poll-таблицы),
	два ожидающих на одном дескрипторе, Remove, повторная регистрация из
	Ready, обрыв, дескриптор, который epoll не берёт (обычный файл),
	повторное использование номера. Дескрипторы — пары соединений
	localhost. *)

	IMPORT S := SYSTEM, Kernel, CommStreams, CommTCP, Poller, Libc := LinLibc,
		UnitAssert, Console, Strings;

	CONST
		pairs = 5000;

	TYPE
		W = POINTER TO RECORD (Poller.Waiter)
			id, count: INTEGER;
			ev: SET;
			again: BOOLEAN;
			fd: INTEGER
		END;

	VAR
		lst: CommStreams.Listener;
		cli, srv: ARRAY pairs OF CommStreams.Stream;
		npairs: INTEGER;
		ws: ARRAY pairs OF W;
		fired: INTEGER;	(* сколько Ready за последний Pump *)
		lastId: INTEGER;
		buf: ARRAY 16 OF BYTE;

	PROCEDURE (w: W) Ready (events: SET);
	BEGIN
		INC(w.count); w.ev := events; INC(fired); lastId := w.id;
		IF w.again THEN Poller.Add(w.fd, Poller.In, w) END
	END Ready;

	PROCEDURE Connect (n: INTEGER): BOOLEAN;
		VAR i, res: INTEGER; adr: CommStreams.Adr; t0: LONGINT;
	BEGIN
		CommTCP.NewListener("127.0.0.1:0", lst, res);
		IF (res # CommStreams.done) OR (lst = NIL) THEN RETURN FALSE END;
		adr := lst.LocalAdr();
		FOR i := 0 TO n - 1 DO
			CommTCP.NewStream("", adr^, cli[i], res);
			IF (res # CommStreams.done) OR (cli[i] = NIL) THEN RETURN FALSE END;
			srv[i] := NIL; t0 := Kernel.Time();
			WHILE (srv[i] = NIL) & (Kernel.Time() - t0 < 3000) DO lst.Accept(srv[i]) END;
			IF srv[i] = NIL THEN RETURN FALSE END
		END;
		npairs := n;
		RETURN TRUE
	END Connect;

	PROCEDURE CloseAll;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO npairs - 1 DO
			IF cli[i] # NIL THEN cli[i].Close; cli[i] := NIL END;
			IF srv[i] # NIL THEN srv[i].Close; srv[i] := NIL END;
			ws[i] := NIL
		END;
		npairs := 0;
		IF lst # NIL THEN lst.Close; lst := NIL END
	END CloseAll;

	PROCEDURE Send (i: INTEGER);
		VAR n: INTEGER;
	BEGIN
		buf[0] := 65;
		cli[i].WriteBytes(buf, 0, 1, n)
	END Send;

	PROCEDURE Drain (i: INTEGER);
		VAR n: INTEGER;
	BEGIN
		srv[i].ReadBytes(buf, 0, LEN(buf), n)
	END Drain;

	PROCEDURE Pump (ms: LONGINT);
	BEGIN
		fired := 0;
		IF Poller.Wait(ms) THEN END
	END Pump;

	PROCEDURE NewW (i: INTEGER): W;
		VAR w: W;
	BEGIN
		NEW(w); w.id := i; w.fd := srv[i].Handle();
		RETURN w
	END NewW;

	PROCEDURE TestManyWaiters*;
		VAR i: INTEGER; t0: LONGINT; s: ARRAY 24 OF CHAR;
	BEGIN
		UnitAssert.True(Connect(pairs), "5000 пар соединений");
		FOR i := 0 TO pairs - 1 DO
			ws[i] := NewW(i); Poller.Add(ws[i].fd, Poller.In, ws[i])
		END;
		Pump(0);
		UnitAssert.EqualInt(0, fired, "молчащие дескрипторы не будят");
		Send(1234);
		Pump(500);
		UnitAssert.EqualInt(1, fired, "готов один");
		UnitAssert.EqualInt(1234, lastId, "готов именно 1234");
		UnitAssert.True(1 IN ws[1234].ev, "событие In");
		(* регистрация одноразовая: данные не прочитаны, но повторно не будит *)
		Pump(50);
		UnitAssert.EqualInt(0, fired, "одноразово");
		Send(7); Send(4999);
		Pump(500);
		IF fired < 2 THEN Pump(500); INC(fired, 0) END;
		UnitAssert.EqualInt(1, ws[7].count, "7");
		UnitAssert.EqualInt(1, ws[4999].count, "4999");
		UnitAssert.EqualInt(1, ws[1234].count, "1234 по-прежнему один раз");
		(* цена Wait при 5000 зарегистрированных: epoll — O(готовых) *)
		t0 := Kernel.Time();
		FOR i := 1 TO 2000 DO Pump(0) END;
		Strings.IntToString(Kernel.Time() - t0, s);
		Console.WriteStr("Async_devPoller: 2000 Wait(0) при 5000 ожидающих, мс = ");
		Console.WriteStr(s); Console.WriteLn;
		FOR i := 0 TO pairs - 1 DO Poller.Remove(ws[i]) END;
		CloseAll
	END TestManyWaiters;

	PROCEDURE TestRemove*;
		VAR w: W;
	BEGIN
		UnitAssert.True(Connect(2), "пары");
		w := NewW(0); Poller.Add(w.fd, Poller.In, w);
		Poller.Remove(w);
		Send(0);
		Pump(100);
		UnitAssert.EqualInt(0, w.count, "снятая регистрация не будит");
		(* после Remove можно зарегистрироваться снова *)
		Poller.Add(w.fd, Poller.In, w);
		Pump(300);
		UnitAssert.EqualInt(1, w.count, "повторная регистрация после Remove");
		CloseAll
	END TestRemove;

	PROCEDURE TestTwoOnOneFd*;
		VAR a, b: W;
	BEGIN
		UnitAssert.True(Connect(1), "пара");
		a := NewW(0); b := NewW(0);
		Poller.Add(a.fd, Poller.In, a);
		Poller.Add(b.fd, Poller.Out, b);
		Pump(200);
		UnitAssert.EqualInt(1, b.count, "на запись готов сразу");
		UnitAssert.EqualInt(0, a.count, "на чтение ещё нет");
		Send(0);
		Pump(300);
		UnitAssert.EqualInt(1, a.count, "остаток цепочки включён снова: чтение готово");
		UnitAssert.EqualInt(1, b.count, "запись не повторилась");
		CloseAll
	END TestTwoOnOneFd;

	PROCEDURE TestReAddInReady*;
		VAR w: W;
	BEGIN
		UnitAssert.True(Connect(1), "пара");
		w := NewW(0); w.again := TRUE;
		Poller.Add(w.fd, Poller.In, w);
		Send(0); Pump(300);
		UnitAssert.EqualInt(1, w.count, "первый раз");
		Drain(0);
		Send(0); Pump(300);
		UnitAssert.EqualInt(2, w.count, "второй раз: регистрация из Ready сработала");
		w.again := FALSE;
		Drain(0); Send(0); Pump(300);
		UnitAssert.EqualInt(3, w.count, "третий раз");
		Poller.Remove(w);
		CloseAll
	END TestReAddInReady;

	PROCEDURE TestHangup*;
		VAR w: W;
	BEGIN
		UnitAssert.True(Connect(1), "пара");
		w := NewW(0);
		Poller.Add(w.fd, Poller.In, w);
		cli[0].Close; cli[0] := NIL;
		Pump(500);
		UnitAssert.EqualInt(1, w.count, "обрыв будит");
		UnitAssert.True(w.ev * {1, 4} # {}, "In или Hup");
		CloseAll
	END TestHangup;

	PROCEDURE TestRegularFile*;
		VAR w: W; fd: INTEGER; path: ARRAY 16 OF SHORTCHAR; res: INTEGER;
	BEGIN
		path := "/dev/null";
		fd := Libc.open(S.VAL(Libc.PtrSTR, S.ADR(path)), Libc.O_RDONLY, S.VAL(Libc.mode_t, 0));
		UnitAssert.True(fd >= 0, "открыт файл");
		NEW(w); w.fd := fd;
		Poller.Add(fd, Poller.In, w);
		(* epoll файл не берёт: готов сразу, как у poll *)
		UnitAssert.EqualInt(1, w.count, "Ready вызван при регистрации");
		res := Libc.close(fd)
	END TestRegularFile;

	PROCEDURE TestFdReuse*;
		VAR w: W; fd0, i: INTEGER;
	BEGIN
		UnitAssert.True(Connect(1), "пара");
		FOR i := 1 TO 3 DO
			w := NewW(0); fd0 := w.fd;
			Poller.Add(w.fd, Poller.In, w);
			Poller.Remove(w);
			cli[0].Close; srv[0].Close;
			(* новая пара займёт те же номера *)
			cli[0] := NIL; srv[0] := NIL;
			CommTCP.NewStream("", lst.LocalAdr()^, cli[0], fd0);
			srv[0] := NIL;
			WHILE srv[0] = NIL DO lst.Accept(srv[0]) END;
			w := NewW(0);
			Poller.Add(w.fd, Poller.In, w);
			Send(0); Pump(300);
			UnitAssert.EqualInt(1, w.count, "после закрытия и повторного открытия дескриптор ждётся");
			Poller.Remove(w)
		END;
		CloseAll
	END TestFdReuse;

END Async_devPoller.

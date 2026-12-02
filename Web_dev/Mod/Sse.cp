MODULE Web_devSse;
(** Тесты WebSse: поток событий, рассылка, догон по Last-Event-ID, сердцебиение,
	снятие подписчика. Клиент — сырой поток, ведомый тем же главным циклом. *)

	IMPORT S := SYSTEM, Kernel, Console, CommStreams, CommTCP, Poller, Services, WebServer, WebSse, UnitAssert;

	CONST
		rxCap = 65536;
		crlf = 0DX + 0AX;

	VAR
		srv: WebServer.Server;
		hub: WebSse.Hub;
		cli: ARRAY 4 OF CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen: INTEGER;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			Services.actionHook.Step;
			IF Poller.Wait(1) THEN END;
			srv.Expire
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup*;
	BEGIN
		srv := WebServer.NewServer();
		hub := WebSse.NewHub();
		srv.Handle("/events", {1}, TRUE, WebSse.NewHandler(hub));
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0
	END Setup;

	PROCEDURE Teardown*;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO LEN(cli) - 1 DO IF cli[i] # NIL THEN cli[i].Close; cli[i] := NIL END END;
		srv.CloseAll; Pump(20); srv := NIL; hub := NIL
	END Teardown;

	PROCEDURE Connect (i: INTEGER): BOOLEAN;
		VAR res, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, cli[i], res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli[i] # NIL)
	END Connect;

	PROCEDURE Send (i: INTEGER; IN s: ARRAY OF SHORTCHAR);
		VAR b: ARRAY 1024 OF BYTE; n, w: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		cli[i].WriteBytes(b, 0, n, w)
	END Send;

	PROCEDURE Recv (i: INTEGER);
		VAR n: INTEGER;
	BEGIN
		cli[i].ReadBytes(rx, rxLen, rxCap - rxLen, n);
		IF n > 0 THEN INC(rxLen, n) END
	END Recv;

	PROCEDURE Count (IN pat: ARRAY OF SHORTCHAR): INTEGER;
		VAR i, j, m, c: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		c := 0;
		FOR i := 0 TO rxLen - m DO
			j := 0;
			WHILE (j < m) & (rx[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN INC(c) END
		END;
		RETURN c
	END Count;

	PROCEDURE WaitFor (i: INTEGER; IN pat: ARRAY OF SHORTCHAR; times, ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT; k: INTEGER; c: CHAR; s: ARRAY 2 OF CHAR;
	BEGIN
		t0 := Kernel.Time();
		WHILE (Count(pat) < times) & (Kernel.Time() - t0 < ms) DO Pump(2); Recv(i) END;
		IF Count(pat) < times THEN
			Console.WriteStr("--- waiting for: "); Console.WriteStr(pat$); Console.WriteLn; s[1] := 0X;
			FOR k := 0 TO rxLen - 1 DO
				c := CHR(rx[k] MOD 256);
				IF c = 0AX THEN Console.WriteStr("\n") ELSIF c = 0DX THEN Console.WriteStr("\r") ELSE s[0] := c; Console.WriteStr(s) END
			END;
			Console.WriteLn
		END;
		RETURN Count(pat) >= times
	END WaitFor;

	PROCEDURE Open (i: INTEGER; IN extra: ARRAY OF SHORTCHAR);
	BEGIN
		UnitAssert.True(Connect(i), "клиент");
		Send(i, "GET /events HTTP/1.1" + crlf + "Host: t" + crlf + extra + crlf);
		UnitAssert.True(WaitFor(i, "retry: 3000", 1, 2000), "заголовок и retry")
	END Open;

	PROCEDURE TestPublish*;
	BEGIN
		Open(0, "");
		UnitAssert.True(Count("text/event-stream") = 1, "тип");
		UnitAssert.True(Count("Cache-Control: no-cache") = 1, "no-cache");
		UnitAssert.EqualInt(1, hub.n, "подписчик");
		hub.Publish("", "hello");
		UnitAssert.True(WaitFor(0, "id: 1", 1, 2000), "событие 1");
		hub.Publish("tick", "a" + 0AX + "b");
		UnitAssert.True(WaitFor(0, "event: tick", 1, 2000) & WaitFor(0, "data: b", 1, 2000), "многострочное")
	END TestPublish;

	PROCEDURE TestTwoAndDrop*;
	BEGIN
		Open(0, ""); rxLen := 0; Open(1, "");
		UnitAssert.EqualInt(2, hub.n, "два подписчика");
		cli[0].Close; cli[0] := NIL;
		Pump(100);
		UnitAssert.EqualInt(1, hub.n, "снят закрытый");
		rxLen := 0;
		hub.Publish("", "x");
		UnitAssert.True(WaitFor(1, "data: x", 1, 2000), "оставшийся получает")
	END TestTwoAndDrop;

	PROCEDURE TestLastEventId*;
	BEGIN
		hub.Publish("", "one"); hub.Publish("", "two"); hub.Publish("", "three");
		Open(0, "Last-Event-ID: 1" + crlf);
		UnitAssert.True(WaitFor(0, "data: three", 1, 2000), "догон до конца");
		UnitAssert.EqualInt(1, Count("data: two"), "два догнано");
		UnitAssert.EqualInt(0, Count("data: one"), "один не повторён")
	END TestLastEventId;

	PROCEDURE TestHeartbeat*;
	BEGIN
		Open(0, "");
		hub.Heartbeat(20);
		UnitAssert.True(WaitFor(0, ": hb", 2, 2000), "два сердцебиения");
		hub.Heartbeat(0)
	END TestHeartbeat;

END Web_devSse.

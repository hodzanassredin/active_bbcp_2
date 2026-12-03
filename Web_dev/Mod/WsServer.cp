MODULE Web_devWsServer;
(** Тесты WebWsServer на localhost: клиент — сырой поток, кадры собирает сам тест. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, WebServer, WebWs, WebWsServer, UnitAssert;

	CONST
		rxCap = 65536;
		crlf = 0DX + 0AX;

	TYPE
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		cli: CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen: INTEGER;
		opened, closedN, lastCode: INTEGER;

	PROCEDURE (l: Echo) Open (ws: WebWsServer.Ws);
	BEGIN INC(opened)
	END Open;

	PROCEDURE (l: Echo) Message (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
	BEGIN ws.SendBytes(data, beg, len, binary)
	END Message;

	PROCEDURE (l: Echo) Closed (ws: WebWsServer.Ws);
	BEGIN INC(closedN); lastCode := ws.closeCode
	END Closed;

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
		VAR l: Echo;
	BEGIN
		srv := WebServer.NewServer(); NEW(l);
		ep := WebWsServer.NewEndpoint(l);
		srv.Handle("/ws", {1}, TRUE, ep);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0; opened := 0; closedN := 0; lastCode := 0; cli := NIL
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL; ep := NIL
	END Teardown;

	PROCEDURE Connect (): BOOLEAN;
		VAR res, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, cli, res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli # NIL)
	END Connect;

	PROCEDURE SendStr (IN s: ARRAY OF SHORTCHAR);
		VAR b: ARRAY 1024 OF BYTE; n, w: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		cli.WriteBytes(b, 0, n, w)
	END SendStr;

	PROCEDURE SendBytes (IN b: ARRAY OF BYTE; n: INTEGER);
		VAR w, k: INTEGER;
	BEGIN
		k := 0;
		WHILE k < n DO cli.WriteBytes(b, k, n - k, w); INC(k, w); IF w = 0 THEN Pump(1) END END
	END SendBytes;

	PROCEDURE Recv;
		VAR n: INTEGER;
	BEGIN
		cli.ReadBytes(rx, rxLen, rxCap - rxLen, n);
		IF n > 0 THEN INC(rxLen, n) END
	END Recv;

	PROCEDURE WaitLen (n: INTEGER; ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (rxLen < n) & (Kernel.Time() - t0 < ms) DO Pump(2); Recv END;
		RETURN rxLen >= n
	END WaitLen;

	PROCEDURE Handshake;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		SendStr("GET /ws HTTP/1.1" + crlf + "Host: t" + crlf + "Upgrade: websocket" + crlf + "Connection: Upgrade" + crlf
			+ "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + crlf + "Sec-WebSocket-Version: 13" + crlf + crlf);
		UnitAssert.True(WaitLen(129, 2000), "ответ 101");
		UnitAssert.True(rx[9] = 49, "101");
		rxLen := 0	(* дальше — кадры; ответ 101 учтён *)
	END Handshake;

	(* маскированный кадр клиента; маска 1,2,3,4 *)
	PROCEDURE Frame (VAR b: ARRAY OF BYTE; fin: BOOLEAN; op: INTEGER; IN pl: ARRAY OF BYTE; n: INTEGER): INTEGER;
		VAR pos, i, h: INTEGER;
	BEGIN
		pos := 0;
		h := WebWs.PutHeader(b, pos, fin, op, n, TRUE, 01020304H);
		FOR i := 0 TO n - 1 DO b[pos + i] := pl[i] END;
		WebWs.Unmask(b, pos - 4, pos, n);
		RETURN pos + n
	END Frame;

	PROCEDURE Text (IN s: ARRAY OF SHORTCHAR; VAR p: ARRAY OF BYTE): INTEGER;
		VAR n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO p[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		RETURN n
	END Text;

	PROCEDURE SendFrame (fin: BOOLEAN; op: INTEGER; IN s: ARRAY OF SHORTCHAR);
		VAR p, f: ARRAY 512 OF BYTE; n, m: INTEGER;
	BEGIN
		n := Text(s, p); m := Frame(f, fin, op, p, n); SendBytes(f, m)
	END SendFrame;

	PROCEDURE Is (at: INTEGER; v: INTEGER): BOOLEAN;
	BEGIN RETURN rx[at] MOD 256 = v
	END Is;

	PROCEDURE TestHandshake*;
	BEGIN
		Handshake;
		UnitAssert.EqualInt(1, opened, "Open");
		UnitAssert.EqualInt(1, ep.n, "в списке")
	END TestHandshake;

	PROCEDURE TestBadHandshake*;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		SendStr("GET /ws HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitLen(12, 2000), "ответ");
		UnitAssert.True(rx[9] = 52, "4xx")
	END TestBadHandshake;

	PROCEDURE TestEcho*;
	BEGIN
		Handshake;
		SendFrame(TRUE, WebWs.opText, "Hello");
		UnitAssert.True(WaitLen(7, 2000), "эхо");
		UnitAssert.True(Is(0, 81H) & Is(1, 5) & Is(2, 48H) & Is(6, 6FH), "text Hello без маски")
	END TestEcho;

	PROCEDURE TestByteByByte*;
		VAR p, f: ARRAY 64 OF BYTE; n, m, i: INTEGER; one: ARRAY 1 OF BYTE;
	BEGIN
		Handshake;
		n := Text("abcdef", p); m := Frame(f, TRUE, WebWs.opText, p, n);
		FOR i := 0 TO m - 1 DO one[0] := f[i]; SendBytes(one, 1); Pump(1) END;
		UnitAssert.True(WaitLen(8, 2000), "эхо по байту");
		UnitAssert.True(Is(1, 6) & Is(2, 61H) & Is(7, 66H), "abcdef")
	END TestByteByByte;

	PROCEDURE TestFragments*;
	BEGIN
		Handshake;
		SendFrame(FALSE, WebWs.opText, "Hel");
		SendFrame(TRUE, WebWs.opCont, "lo");
		UnitAssert.True(WaitLen(7, 2000), "собранное сообщение");
		UnitAssert.True(Is(0, 81H) & Is(1, 5) & Is(2, 48H) & Is(6, 6FH), "Hello целиком")
	END TestFragments;

	PROCEDURE TestPing*;
	BEGIN
		Handshake;
		SendFrame(TRUE, WebWs.opPing, "pp");
		UnitAssert.True(WaitLen(4, 2000), "pong");
		UnitAssert.True(Is(0, 8AH) & Is(1, 2) & Is(2, 70H), "pong с той же нагрузкой")
	END TestPing;

	PROCEDURE TestClose*;
		VAR p: ARRAY 2 OF BYTE; f: ARRAY 16 OF BYTE; m: INTEGER;
	BEGIN
		Handshake;
		p[0] := 3; p[1] := S.VAL(BYTE, 0E8H);	(* 1000 *)
		m := Frame(f, TRUE, WebWs.opClose, p, 2); SendBytes(f, m);
		UnitAssert.True(WaitLen(4, 2000), "ответный Close");
		UnitAssert.True(Is(0, 88H) & Is(2, 3) & Is(3, 0E8H), "Close 1000");
		Pump(100);
		UnitAssert.EqualInt(1, closedN, "Closed вызван");
		UnitAssert.EqualInt(1000, lastCode, "код клиента")
	END TestClose;

	PROCEDURE TestUnmasked*;
		VAR f: ARRAY 8 OF BYTE;
	BEGIN
		Handshake;
		f[0] := S.VAL(BYTE, 81H); f[1] := 1; f[2] := 61H;	(* без маски *)
		SendBytes(f, 3);
		UnitAssert.True(WaitLen(4, 2000), "Close");
		UnitAssert.True(Is(0, 88H) & Is(2, 3) & Is(3, 0EAH), "1002")
	END TestUnmasked;

	PROCEDURE TestBadUtf8*;
		VAR p: ARRAY 4 OF BYTE; f: ARRAY 16 OF BYTE; m: INTEGER;
	BEGIN
		Handshake;
		p[0] := S.VAL(BYTE, 0FFH);
		m := Frame(f, TRUE, WebWs.opText, p, 1); SendBytes(f, m);
		UnitAssert.True(WaitLen(4, 2000), "Close");
		UnitAssert.True(Is(0, 88H) & Is(2, 3) & Is(3, 0EFH), "1007")
	END TestBadUtf8;

	PROCEDURE TestTooBig*;
	BEGIN
		ep.maxMsg := 8;
		Handshake;
		SendFrame(TRUE, WebWs.opBin, "0123456789");
		UnitAssert.True(WaitLen(4, 2000), "Close");
		UnitAssert.True(Is(0, 88H) & Is(2, 3) & Is(3, 0F1H), "1009")
	END TestTooBig;

	PROCEDURE TestPongTimeout*;
	BEGIN
		ep.pingMs := 100; ep.pongMs := 100;
		Handshake;
		UnitAssert.True(WaitLen(2, 3000), "ping от сервера");
		UnitAssert.True(Is(0, 89H), "ping");
		UnitAssert.True(WaitLen(6, 3000), "Close по тайм-ауту");
		UnitAssert.True(Is(2, 88H) & Is(4, 3) & Is(5, 0E9H), "1001")
	END TestPongTimeout;

END Web_devWsServer.

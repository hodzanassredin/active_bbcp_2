MODULE Web_devWsClient;
(** Тесты WebWsClient против WebWsServer (эхо) на localhost; клиент — задача. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, WebServer, WebWsServer, WebWsClient, UnitAssert;

	CONST
		opEcho = 1; opBin = 2; opBigMsg = 3; opServerClose = 4; opBadUrl = 5; opMany = 6;

	TYPE
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;
		Job = POINTER TO RECORD (Tasks.Task) op: INTEGER END;

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		done: BOOLEAN;
		url: ARRAY 64 OF SHORTCHAR;
		r1, r2, r3, got: INTEGER;
		firstByte, lastByte: INTEGER;
		isBin: BOOLEAN;
		serverClosed: INTEGER;
		big: ARRAY 70000 OF BYTE;

	PROCEDURE (l: Echo) Open (ws: WebWsServer.Ws);
	BEGIN END Open;

	PROCEDURE (l: Echo) Message (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
	BEGIN
		IF (len = 5) & (data[beg] = 99) THEN ws.Close(1000)	(* "c...." — сервер закрывает *)
		ELSE ws.SendBytes(data, beg, len, binary) END
	END Message;

	PROCEDURE (l: Echo) Closed (ws: WebWsServer.Ws);
	BEGIN INC(serverClosed)
	END Closed;

	PROCEDURE Pump (ms: LONGINT);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END; srv.Expire UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE (t: Job) Run;
		VAR c: WebWsClient.Conn; res, i: INTEGER;
	BEGIN
		r1 := -1; r2 := -1; r3 := -1;
		CASE t.op OF
			opBadUrl: r1 := WebWsClient.Open("http://x/", 1000, c)
		| opEcho:
			r1 := WebWsClient.Open(url, 3000, c);
			IF r1 = WebWsClient.ok THEN
				r2 := c.SendText("hello");
				r3 := c.Recv(3000);
				got := c.msgLen; firstByte := c.msg[0] MOD 256; isBin := c.binary;
				c.Close(1000)
			END
		| opBin:
			r1 := WebWsClient.Open(url, 3000, c);
			IF r1 = WebWsClient.ok THEN
				big[0] := 7; big[1] := 8; big[2] := S.VAL(BYTE, 255);
				r2 := c.SendBytes(big, 0, 3, TRUE);
				r3 := c.Recv(3000);
				got := c.msgLen; firstByte := c.msg[2] MOD 256; isBin := c.binary;
				c.Close(1000)
			END
		| opBigMsg:
			r1 := WebWsClient.Open(url, 3000, c);
			IF r1 = WebWsClient.ok THEN
				FOR i := 0 TO 69999 DO big[i] := S.VAL(BYTE, i MOD 251) END;
				r2 := c.SendBytes(big, 0, 70000, TRUE);
				r3 := c.Recv(5000);
				got := c.msgLen; firstByte := c.msg[1] MOD 256; lastByte := c.msg[69999] MOD 256;
				c.Close(1000)
			END
		| opServerClose:
			r1 := WebWsClient.Open(url, 3000, c);
			IF r1 = WebWsClient.ok THEN
				r2 := c.SendText("close");
				r3 := c.Recv(3000);
				got := c.closeCode
			END
		| opMany:
			r1 := WebWsClient.Open(url, 3000, c);
			IF r1 = WebWsClient.ok THEN
				got := 0;
				FOR i := 1 TO 200 DO
					res := c.SendText("ping-pong");
					IF (res = WebWsClient.ok) & (c.Recv(3000) = WebWsClient.ok) & (c.msgLen = 9) THEN INC(got) END
				END;
				c.Close(1000)
			END
		END;
		done := TRUE
	END Run;

	PROCEDURE Setup*;
		VAR l: Echo; p: INTEGER; t: ARRAY 8 OF SHORTCHAR;
	BEGIN
		srv := WebServer.NewServer(); NEW(l);
		ep := WebWsServer.NewEndpoint(l);
		srv.Handle("/ws", {1}, TRUE, ep);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		p := srv.Port();
		t[0] := SHORT(CHR(48 + p DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + p DIV 1000 MOD 10));
		t[2] := SHORT(CHR(48 + p DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + p DIV 10 MOD 10)); t[4] := SHORT(CHR(48 + p MOD 10));
		t[5] := 0X;
		url := "ws://127.0.0.1:"; url := url + t; url := url + "/ws";
		serverClosed := 0; got := 0; done := FALSE
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		srv.CloseAll; Pump(20); srv := NIL; ep := NIL
	END Teardown;

	PROCEDURE RunOp (op: INTEGER; ms: LONGINT): BOOLEAN;
		VAR j: Job; t0: LONGINT;
	BEGIN
		NEW(j); j.op := op; done := FALSE; Tasks.Start(j);
		t0 := Kernel.Time();
		WHILE ~done & (Kernel.Time() - t0 < ms) DO Pump(2) END;
		RETURN done
	END RunOp;

	PROCEDURE TestEcho*;
	BEGIN
		UnitAssert.True(RunOp(opEcho, 4000), "завершён");
		UnitAssert.EqualInt(0, r1, "рукопожатие"); UnitAssert.EqualInt(0, r2, "отправка"); UnitAssert.EqualInt(0, r3, "приём");
		UnitAssert.EqualInt(5, got, "длина"); UnitAssert.EqualInt(104, firstByte, "h");
		UnitAssert.True(~isBin, "текст")
	END TestEcho;

	PROCEDURE TestBinary*;
	BEGIN
		UnitAssert.True(RunOp(opBin, 4000), "завершён");
		UnitAssert.EqualInt(0, r3, "приём");
		UnitAssert.EqualInt(3, got, "длина"); UnitAssert.EqualInt(255, firstByte, "байт 255");
		UnitAssert.True(isBin, "двоичное")
	END TestBinary;

	PROCEDURE TestBigMessage*;
	BEGIN
		UnitAssert.True(RunOp(opBigMsg, 8000), "завершён");
		UnitAssert.EqualInt(0, r3, "приём");
		UnitAssert.EqualInt(70000, got, "длина");
		UnitAssert.EqualInt(1, firstByte, "i=1"); UnitAssert.EqualInt(69999 MOD 251, lastByte, "последний")
	END TestBigMessage;

	PROCEDURE TestServerClose*;
	BEGIN
		UnitAssert.True(RunOp(opServerClose, 4000), "завершён");
		UnitAssert.EqualInt(WebWsClient.errClosed, r3, "соединение закрыто сервером");
		UnitAssert.EqualInt(1000, got, "код 1000")
	END TestServerClose;

	PROCEDURE TestBadUrl*;
	BEGIN
		UnitAssert.True(RunOp(opBadUrl, 2000), "завершён");
		UnitAssert.EqualInt(WebWsClient.errUrl, r1, "схема не ws")
	END TestBadUrl;

	PROCEDURE TestManyEchoes*;
	BEGIN
		UnitAssert.True(RunOp(opMany, 10000), "завершён");
		UnitAssert.EqualInt(200, got, "200 эхо подряд")
	END TestManyEchoes;

END Web_devWsClient.

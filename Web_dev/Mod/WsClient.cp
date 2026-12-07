MODULE Web_devWsClient;
(** Тесты WebWsClient против WebWsServer (эхо) на localhost; клиент — задача. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, WebServer, WebWsServer, WebWsClient, UnitAssert;

	CONST
		opEcho = 1; opBin = 2; opBigMsg = 3; opServerClose = 4; opBadUrl = 5; opMany = 6;
		opDef = 7; opDefMany = 8; opDefOff = 9; opDefNoCtx = 10; opDefWin = 11;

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
		compOk, dataOk: BOOLEAN;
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

	PROCEDURE Deflated (op: INTEGER);
		(* permessage-deflate: клиент предлагает сжатие, сообщения идут туда и обратно, данные сверяются *)
		VAR c: WebWsClient.Conn; o: WebWsClient.Options; i, j, n, res, cnt: INTEGER;
	BEGIN
		WebWsClient.InitOptions(o);
		o.deflate := op # opDefOff; o.minLen := 0;
		IF op = opDefNoCtx THEN o.clientNoCtx := TRUE; o.serverNoCtx := TRUE END;
		IF op = opDefWin THEN o.clientBits := 9; o.serverBits := 9 END;
		r1 := WebWsClient.OpenOpt(url, 3000, NIL, o, c);
		IF r1 # WebWsClient.ok THEN RETURN END;
		compOk := c.Compressed(); dataOk := TRUE; got := 0;
		cnt := 40; IF op = opDef THEN cnt := 1 END;
		FOR i := 1 TO cnt DO
			n := 300 + i * 150; IF op = opDef THEN n := 70000 END;
			FOR j := 0 TO n - 1 DO big[j] := S.VAL(BYTE, 97 + (j DIV 3 + i) MOD 17) END;
			res := c.SendBytes(big, 0, n, i MOD 2 = 0);
			IF res = WebWsClient.ok THEN res := c.Recv(5000) END;
			IF (res # WebWsClient.ok) OR (c.msgLen # n) OR (c.binary # (i MOD 2 = 0)) THEN dataOk := FALSE
			ELSE
				FOR j := 0 TO n - 1 DO IF c.msg[j] # big[j] THEN dataOk := FALSE END END;
				INC(got)
			END
		END;
		c.Close(1000)
	END Deflated;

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
		| opDef, opDefMany, opDefOff, opDefNoCtx, opDefWin:
			Deflated(t.op)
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

	PROCEDURE DefRun (op: INTEGER; srvDeflate, takeover: BOOLEAN; expectComp: BOOLEAN; expectN: INTEGER);
	BEGIN
		IF srvDeflate THEN ep.SetDeflate(6, 0, takeover) END;
		UnitAssert.True(RunOp(op, 20000), "завершён");
		UnitAssert.EqualInt(0, r1, "рукопожатие");
		UnitAssert.True(compOk = expectComp, "сжатие согласовано как ожидалось");
		UnitAssert.EqualInt(expectN, got, "сообщений принято");
		UnitAssert.True(dataOk, "данные совпали")
	END DefRun;

	PROCEDURE TestDeflateBig*;
		(* 70000 байт туда и обратно *)
	BEGIN
		DefRun(opDef, TRUE, TRUE, TRUE, 1);
		UnitAssert.EqualInt(1, ep.compressed, "сервер принял сжатым")
	END TestDeflateBig;

	PROCEDURE TestDeflateMany*;
		(* 40 сообщений разной длины с общим окном, текст и двоичные *)
	BEGIN
		DefRun(opDefMany, TRUE, TRUE, TRUE, 40);
		UnitAssert.EqualInt(40, ep.compressed, "сервер принял 40 сжатыми")
	END TestDeflateMany;

	PROCEDURE TestDeflateServerOff*;
		(* сервер сжатия не включал: клиент предлагал, ответа нет — обычный обмен *)
	BEGIN
		DefRun(opDefMany, FALSE, TRUE, FALSE, 40);
		UnitAssert.EqualInt(0, ep.compressed, "сжатых нет")
	END TestDeflateServerOff;

	PROCEDURE TestDeflateClientOff*;
		(* клиент не предлагал: сжатия нет и у сервера со включённым сжатием *)
	BEGIN
		DefRun(opDefOff, TRUE, TRUE, FALSE, 40);
		UnitAssert.EqualInt(0, ep.compressed, "сжатых нет")
	END TestDeflateClientOff;

	PROCEDURE TestDeflateNoContext*;
		(* без переноса окна в обе стороны *)
	BEGIN
		DefRun(opDefNoCtx, TRUE, FALSE, TRUE, 40);
		UnitAssert.EqualInt(40, ep.compressed, "сервер принял 40 сжатыми")
	END TestDeflateNoContext;

	PROCEDURE TestDeflateWindow*;
		(* окно 2^9 в обе стороны *)
	BEGIN
		ep.SetDeflateWindow(9);
		DefRun(opDefWin, TRUE, TRUE, TRUE, 40)
	END TestDeflateWindow;

	PROCEDURE TestManyEchoes*;
	BEGIN
		UnitAssert.True(RunOp(opMany, 10000), "завершён");
		UnitAssert.EqualInt(200, got, "200 эхо подряд")
	END TestManyEchoes;

END Web_devWsClient.

MODULE Web_devClient;
(** Тесты WebClient против WebServer на localhost. Сервер и клиентские задачи
	крутит один насос: Services.actionHook.Step (задачи) и Poller.Wait. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, WebServer, WebClient, UnitAssert;

	CONST
		opGet = 1; opRedir = 2; opLoop = 3; opChunk = 4; opSlow = 5; opRefused = 6; opPost = 7;
		opBig = 8; opTwice = 9; opClose = 10; opChunked = 11;

	TYPE
		Hello = POINTER TO RECORD (WebServer.Handler) END;
		Job = POINTER TO RECORD (Tasks.Task) op: INTEGER END;

	VAR
		srv: WebServer.Server;
		cl: WebClient.Client;
		res: WebClient.Response;
		res2: WebClient.Response;
		done: BOOLEAN;
		base: ARRAY 64 OF SHORTCHAR;
		chunkData: ARRAY 8 OF BYTE;

	PROCEDURE (h: Hello) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work;
	BEGIN
		w := c.w;
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello, World!")
		ELSIF c.PathIs("/redir") THEN c.AddHeader("Location", "/hello"); c.ReplyStr(302, "text/plain", "moved")
		ELSIF c.PathIs("/loop") THEN c.AddHeader("Location", "/loop"); c.ReplyStr(302, "text/plain", "again")
		ELSIF c.PathIs("/chunk") THEN
			c.BeginStream(200, "text/plain", NIL);
			c.StreamWrite(chunkData, 0, 5); c.StreamWrite(chunkData, 0, 3); c.StreamEnd
		ELSIF c.PathIs("/slow") THEN c.Defer
		ELSIF c.PathIs("/close") THEN c.AddHeader("Connection", "close"); c.ReplyStr(200, "text/plain", "bye")
		ELSE c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
	END Serve;

	PROCEDURE Pump (ms: LONGINT);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE (t: Job) Run;
		VAR none: ARRAY 1 OF BYTE; b: ARRAY 5 OF BYTE; i: INTEGER; u: ARRAY 128 OF SHORTCHAR;
	BEGIN
		CASE t.op OF
			opGet: u := base + "/hello"; res := cl.Get(u)
		| opRedir: u := base + "/redir"; res := cl.Get(u)
		| opLoop: u := base + "/loop"; res := cl.Get(u)
		| opSlow: u := base + "/slow"; res := cl.Get(u)
		| opClose: u := base + "/close"; res := cl.Get(u)
		| opRefused: res := cl.Get("http://127.0.0.1:1/x")
		| opPost:
			FOR i := 0 TO 4 DO b[i] := S.VAL(BYTE, 97 + i) END;
			u := base + "/echo"; res := cl.Post(u, "text/plain", b, 5)
		| opChunked: u := base + "/chunk"; res := cl.Get(u)
		| opBig: u := base + "/hello"; res := cl.Get(u)
		| opTwice: u := base + "/hello"; res := cl.Get(u); res2 := cl.Get(u)
		END;
		done := TRUE
	END Run;

	PROCEDURE Setup*;
		VAR h: Hello; p: INTEGER; t: ARRAY 8 OF SHORTCHAR;
	BEGIN
		srv := WebServer.NewServer(); NEW(h);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		p := srv.Port();
		t[0] := SHORT(CHR(48 + p DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + p DIV 1000 MOD 10));
		t[2] := SHORT(CHR(48 + p DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + p DIV 10 MOD 10));
		t[4] := SHORT(CHR(48 + p MOD 10)); t[5] := 0X;
		base := "http://127.0.0.1:"; base := base + t;
		FOR p := 0 TO 7 DO chunkData[p] := S.VAL(BYTE, 97 + p) END;
		cl := WebClient.New(); res := NIL; res2 := NIL; done := FALSE
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		cl.CloseIdle; srv.CloseAll; Pump(20); srv := NIL; cl := NIL
	END Teardown;

	PROCEDURE RunOp (op: INTEGER; ms: LONGINT): BOOLEAN;
		VAR j: Job; t0: LONGINT;
	BEGIN
		NEW(j); j.op := op; done := FALSE; Tasks.Start(j);
		t0 := Kernel.Time();
		WHILE ~done & (Kernel.Time() - t0 < ms) DO Pump(2) END;
		RETURN done
	END RunOp;

	PROCEDURE TestGet*;
	BEGIN
		UnitAssert.True(RunOp(opGet, 3000), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.EqualInt(200, res.status, "200");
		UnitAssert.EqualInt(13, res.bodyLen, "длина");
		UnitAssert.EqualInt(ORD("H"), res.body[0] MOD 256, "тело")
	END TestGet;

	PROCEDURE TestKeepAlive*;
	BEGIN
		UnitAssert.True(RunOp(opTwice, 3000), "завершён");
		UnitAssert.EqualInt(200, res2.status, "второй 200");
		UnitAssert.EqualInt(1, cl.connects, "одно соединение");
		UnitAssert.EqualInt(1, cl.reuses, "одно повторное использование");
		UnitAssert.True(res2.reused, "ответ по пойманному")
	END TestKeepAlive;

	PROCEDURE TestRedirect*;
	BEGIN
		UnitAssert.True(RunOp(opRedir, 3000), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.EqualInt(200, res.status, "после перехода 200");
		UnitAssert.EqualInt(1, res.redirects, "один переход")
	END TestRedirect;

	PROCEDURE TestRedirectLimit*;
	BEGIN
		cl.maxRedirects := 3;
		UnitAssert.True(RunOp(opLoop, 3000), "завершён");
		UnitAssert.EqualInt(WebClient.errRedirects, res.err, "предел переходов");
		UnitAssert.EqualInt(3, res.redirects, "три перехода")
	END TestRedirectLimit;

	PROCEDURE TestReadTimeout*;
	BEGIN
		cl.totalMs := 300;
		UnitAssert.True(RunOp(opSlow, 3000), "завершён");
		UnitAssert.EqualInt(WebClient.errTimeout, res.err, "тайм-аут")
	END TestReadTimeout;

	PROCEDURE TestRefused*;
	BEGIN
		UnitAssert.True(RunOp(opRefused, 3000), "завершён");
		UnitAssert.EqualInt(WebClient.errConnect, res.err, "отказ соединения")
	END TestRefused;

	PROCEDURE TestPost*;
	BEGIN
		UnitAssert.True(RunOp(opPost, 3000), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.EqualInt(5, res.bodyLen, "эхо 5 байт");
		UnitAssert.EqualInt(ORD("c"), res.body[2] MOD 256, "содержимое")
	END TestPost;

	PROCEDURE TestChunked*;
	BEGIN
		UnitAssert.True(RunOp(opChunked, 3000), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.EqualInt(8, res.bodyLen, "два куска: 5 и 3");
		UnitAssert.EqualInt(ORD("a"), res.body[0] MOD 256, "первый");
		UnitAssert.EqualInt(ORD("c"), res.body[7] MOD 256, "последний")
	END TestChunked;

	PROCEDURE TestTooBig*;
	BEGIN
		cl.maxBody := 4;
		UnitAssert.True(RunOp(opBig, 3000), "завершён");
		UnitAssert.EqualInt(WebClient.errTooBig, res.err, "слишком большое тело")
	END TestTooBig;

	PROCEDURE TestConnectionClose*;
	BEGIN
		UnitAssert.True(RunOp(opClose, 3000), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.EqualInt(0, cl.nIdle, "в пул не вернулось")
	END TestConnectionClose;

END Web_devClient.

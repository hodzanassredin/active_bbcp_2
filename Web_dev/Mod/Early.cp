MODULE Web_devEarly;
(** Политика ранних данных TLS 1.3 (0-RTT) в WebServer (ADR 0128, RFC 8470): запрос, пришедший ранними данными, переиграть
	можно, поэтому небезопасный метод получает 425 Too Early и до обработчика не доходит, GET и HEAD обслуживаются и видят
	Conn.EarlyData; Server.AllowEarlyUnsafe снимает запрет. «Ранние данные» изображает StreamWrap, чей Early задаётся тестом;
	TLS нет — проверяется только решение сервера. Порча mutEarlyAny (политика не действует) должна ловиться. *)

	IMPORT S := SYSTEM, Kernel, Services, Poller, CommStreams, CommTCP, WebServer, UnitAssert;

	CONST
		crlf = 0DX + 0AX;
		rxCap = 8192;

	TYPE
		H = POINTER TO RECORD (WebServer.Handler) END;
		W = POINTER TO RECORD (WebServer.StreamWrap) END;

	VAR
		srv: WebServer.Server;
		cli: CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen, hits: INTEGER;
		early: BOOLEAN;

	PROCEDURE (w: W) Wrap (s: CommStreams.Stream): CommStreams.Stream;
	BEGIN RETURN s
	END Wrap;

	PROCEDURE (w: W) Early (s: CommStreams.Stream): BOOLEAN;
	BEGIN RETURN early
	END Early;

	PROCEDURE (h: H) Serve (c: WebServer.Conn);
	BEGIN
		INC(hits);
		IF c.EarlyData() THEN c.ReplyStr(200, "text/plain", "early") ELSE c.ReplyStr(200, "text/plain", "normal") END
	END Serve;

	PROCEDURE Pump (ms: LONGINT);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END; srv.Expire UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup;
		VAR h: H; w: W;
	BEGIN
		srv := WebServer.NewServer(); NEW(h); NEW(w);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.SetWrap(w);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		hits := 0; early := FALSE; WebServer.mutations := {}
	END Setup;

	PROCEDURE Teardown;
	BEGIN
		WebServer.mutations := {};
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL
	END Teardown;

	PROCEDURE Find (IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, j, m: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		FOR i := 0 TO rxLen - m DO
			j := 0;
			WHILE (j < m) & (rx[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Find;

	PROCEDURE Request (IN method: ARRAY OF SHORTCHAR; body: BOOLEAN): INTEGER;
		(* один запрос на новом соединении; код ответа или 0 *)
		VAR r, p, n, w, k: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR; req: ARRAY 256 OF SHORTCHAR; b: ARRAY 256 OF BYTE;
			t0: LONGINT;
	BEGIN
		p := srv.Port();
		adr := "127.0.0.1:";
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := adr + t;
		CommTCP.NewStream("", adr, cli, r);
		Pump(5);
		IF (r # CommStreams.done) OR (cli = NIL) THEN RETURN 0 END;
		req := method$ + " /x HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close" + crlf;
		IF body THEN req := req + "Content-Length: 3" + crlf + crlf + "abc" ELSE req := req + crlf END;
		n := 0; WHILE req[n] # 0X DO b[n] := S.VAL(BYTE, ORD(req[n])); INC(n) END;
		k := 0;
		WHILE k < n DO cli.WriteBytes(b, k, n - k, w); INC(k, w); IF w = 0 THEN Pump(1) END END;
		rxLen := 0; t0 := Kernel.Time();
		REPEAT
			Pump(1); cli.ReadBytes(rx, rxLen, rxCap - rxLen, n); IF n > 0 THEN INC(rxLen, n) END
		UNTIL (Kernel.Time() - t0 > 2000) OR (Find("early") OR Find("normal") OR Find("Too Early")) & (rxLen > 20)
			OR (method = "HEAD") & Find(crlf + crlf);
		cli.Close; cli := NIL;
		IF Find("HTTP/1.1 200") THEN RETURN 200 END;
		IF Find("HTTP/1.1 425") THEN RETURN 425 END;
		RETURN 1
	END Request;

	PROCEDURE TestNormalRequests*;
		(* без ранних данных всё обслуживается *)
	BEGIN
		Setup;
		UnitAssert.EqualInt(200, Request("GET", FALSE), "GET");
		UnitAssert.EqualInt(200, Request("POST", TRUE), "POST");
		UnitAssert.EqualInt(2, hits, "оба дошли до обработчика");
		Teardown
	END TestNormalRequests;

	PROCEDURE TestEarlyGetServed*;
		(* GET из ранних данных обслуживается, обработчик видит признак *)
	BEGIN
		Setup; early := TRUE;
		UnitAssert.EqualInt(200, Request("GET", FALSE), "GET из ранних данных");
		UnitAssert.True(Find("early"), "обработчик видит EarlyData");
		UnitAssert.EqualInt(200, Request("HEAD", FALSE), "HEAD из ранних данных");
		Teardown
	END TestEarlyGetServed;

	PROCEDURE TestEarlyPostRefused*;
		(* небезопасный метод из ранних данных: 425, обработчик не вызван (RFC 8470) *)
	BEGIN
		Setup; early := TRUE;
		UnitAssert.EqualInt(425, Request("POST", TRUE), "POST из ранних данных");
		UnitAssert.EqualInt(425, Request("DELETE", FALSE), "DELETE из ранних данных");
		UnitAssert.EqualInt(0, hits, "обработчик не вызывался");
		Teardown
	END TestEarlyPostRefused;

	PROCEDURE TestAllowEarlyUnsafe*;
		(* разрешение снимает запрет *)
	BEGIN
		Setup; early := TRUE; srv.AllowEarlyUnsafe(TRUE);
		UnitAssert.EqualInt(200, Request("POST", TRUE), "POST разрешён");
		UnitAssert.EqualInt(1, hits, "обработчик вызван");
		Teardown
	END TestAllowEarlyUnsafe;

	PROCEDURE TestMutEarlyAny*;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		Setup; early := TRUE;
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutEarlyAny};
		UnitAssert.EqualInt(425, Request("POST", TRUE), "POST из ранних данных");
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		Teardown;
		UnitAssert.True(red, "порча «политика ранних данных не действует» ловится")
	END TestMutEarlyAny;

END Web_devEarly.

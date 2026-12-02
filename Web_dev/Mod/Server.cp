MODULE Web_devServer;
(** Тесты WebServer на localhost: клиент — «сырые» неблокирующие потоки, ведомые
	тем же главным циклом (Poller.Wait), задач нет. *)

	IMPORT S := SYSTEM, Kernel, Console, CommStreams, CommTCP, Poller, WebHttp, WebServer, UnitAssert;

	CONST
		rxCap = 262144;
		crlf = 0DX + 0AX;

	TYPE
		Hello = POINTER TO RECORD (WebServer.Handler) END;
		Echo = POINTER TO RECORD (WebServer.Handler) END;
		Later = POINTER TO RECORD (WebServer.Handler) END;
		Stream = POINTER TO RECORD (WebServer.Handler) END;
		Sess = POINTER TO RECORD (WebServer.Session) END;

	VAR
		srv: WebServer.Server;
		cli: ARRAY 8 OF CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen: INTEGER;
		deferred: WebServer.Conn;
		streamConn: WebServer.Conn;
		sessClosed: INTEGER;
		logLines: INTEGER;

	PROCEDURE (h: Hello) Serve (c: WebServer.Conn);
	BEGIN
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello, World!")
		ELSE c.ReplyStr(200, "text/plain", "prefix") END
	END Serve;

	PROCEDURE (h: Echo) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work;
	BEGIN
		w := c.w;
		IF w.bodyLen = 0 THEN c.ReplyStr(200, "text/plain", "empty")
		ELSE c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
	END Serve;

	PROCEDURE (h: Later) Serve (c: WebServer.Conn);
	BEGIN
		deferred := c; c.Defer
	END Serve;

	PROCEDURE (s: Sess) Closed (c: WebServer.Conn);
	BEGIN INC(sessClosed)
	END Closed;

	PROCEDURE (h: Stream) Serve (c: WebServer.Conn);
		VAR ses: Sess;
	BEGIN
		NEW(ses);
		streamConn := c;
		c.BeginStream(200, "text/event-stream", ses)
	END Serve;

	PROCEDURE Log (IN line: ARRAY OF CHAR);
	BEGIN INC(logLines)
	END Log;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			IF Poller.Wait(1) THEN END;
			srv.Expire
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup*;
		VAR h: Hello; e: Echo; l: Later; st: Stream;
	BEGIN
		srv := WebServer.NewServer();
		NEW(h); NEW(e); NEW(l); NEW(st);
		srv.Handle("/hello", WebServer.allMethods, TRUE, h);
		srv.Handle("/p/", WebServer.allMethods, FALSE, h);
		srv.Handle("/p/long/", WebServer.allMethods, FALSE, e);
		srv.Handle("/echo", {WebHttp.mPost, WebHttp.mPut}, TRUE, e);
		srv.Handle("/later", WebServer.allMethods, TRUE, l);
		srv.Handle("/stream", WebServer.allMethods, TRUE, st);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0; deferred := NIL; sessClosed := 0; logLines := 0
	END Setup;

	PROCEDURE Teardown*;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO LEN(cli) - 1 DO IF cli[i] # NIL THEN cli[i].Close; cli[i] := NIL END END;
		srv.CloseAll;
		Pump(20);
		srv := NIL
	END Teardown;

	PROCEDURE Connect (i: INTEGER): BOOLEAN;
		VAR res: INTEGER; adr: ARRAY 32 OF CHAR; p: INTEGER; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		adr := "127.0.0.1:";
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := adr + t;
		CommTCP.NewStream("", adr, cli[i], res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli[i] # NIL)
	END Connect;

	PROCEDURE Send (i: INTEGER; IN s: ARRAY OF SHORTCHAR);
		VAR b: ARRAY 4096 OF BYTE; n, w, k: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		k := 0;
		WHILE k < n DO
			cli[i].WriteBytes(b, k, n - k, w); INC(k, w);
			IF w = 0 THEN IF ~cli[i].IsConnected() THEN RETURN END; Pump(1) END
		END
	END Send;

	PROCEDURE SendRep (i: INTEGER; IN ch: ARRAY OF SHORTCHAR; n: INTEGER);
		VAR s: ARRAY 2 OF SHORTCHAR; k: INTEGER;
	BEGIN
		s[0] := ch[0]; s[1] := 0X;
		FOR k := 1 TO n DO Send(i, s) END
	END SendRep;

	PROCEDURE Recv (i: INTEGER);
		VAR n: INTEGER;
	BEGIN
		cli[i].ReadBytes(rx, rxLen, rxCap - rxLen, n);
		IF n > 0 THEN INC(rxLen, n) END
	END Recv;

	PROCEDURE Count (IN pat: ARRAY OF SHORTCHAR): INTEGER;
		(* сколько раз pat встречается в принятом *)
		VAR i, j, n, c: INTEGER; m: INTEGER;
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

	PROCEDURE Dump;
		VAR i: INTEGER; c: CHAR; s: ARRAY 2 OF CHAR;
	BEGIN
		Console.WriteStr("--- rx:"); Console.WriteLn;
		s[1] := 0X;
		FOR i := 0 TO rxLen - 1 DO
			c := CHR(rx[i] MOD 256);
			IF c = 0AX THEN Console.WriteStr("\n") ELSIF c = 0DX THEN Console.WriteStr("\r") ELSE s[0] := c; Console.WriteStr(s) END
		END;
		Console.WriteLn
	END Dump;

	PROCEDURE WaitFor (i: INTEGER; IN pat: ARRAY OF SHORTCHAR; times, ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (Count(pat) < times) & (Kernel.Time() - t0 < ms) DO Pump(2); Recv(i) END;
		IF Count(pat) < times THEN Dump END;
		RETURN Count(pat) >= times
	END WaitFor;

	PROCEDURE Closed (i: INTEGER; ms: INTEGER): BOOLEAN;
		(* дождаться, что сервер закрыл соединение: чтение 0 и IsConnected = FALSE *)
		VAR t0: LONGINT; n: INTEGER; b: ARRAY 64 OF BYTE;
	BEGIN
		t0 := Kernel.Time();
		WHILE Kernel.Time() - t0 < ms DO
			Pump(2);
			cli[i].ReadBytes(b, 0, 64, n);
			IF n > 0 THEN
				IF rxLen + n <= rxCap THEN
					WHILE n > 0 DO DEC(n); rx[rxLen] := b[n]; INC(rxLen) END
				END
			ELSIF ~cli[i].IsConnected() THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Closed;

	PROCEDURE TestKeepAlive*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "Hello, World!", 1, 2000), "первый ответ");
		UnitAssert.EqualInt(1, Count("HTTP/1.1 200 OK"), "200");
		UnitAssert.EqualInt(1, Count("Content-Length: 13"), "длина");
		UnitAssert.EqualInt(1, Count("Date: "), "Date");
		UnitAssert.EqualInt(1, Count("Server: abb"), "Server");
		UnitAssert.EqualInt(0, Count("Connection: close"), "соединение не закрыто");
		(* тот же сокет, второй запрос *)
		Send(0, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "Hello, World!", 2, 2000), "второй ответ на том же соединении");
		UnitAssert.EqualInt(1, srv.conns, "одно соединение")
	END TestKeepAlive;

	PROCEDURE TestPipeline*;
		VAR i: INTEGER;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		FOR i := 1 TO 20 DO Send(0, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf) END;
		UnitAssert.True(WaitFor(0, "Hello, World!", 20, 3000), "20 ответов по порядку");
		UnitAssert.EqualInt(20, srv.requests, "20 запросов")
	END TestPipeline;

	PROCEDURE TestByteByByte*;
		(* запрос по одному байту *)
		VAR i: INTEGER; one: ARRAY 2 OF SHORTCHAR; req: ARRAY 64 OF SHORTCHAR;
	BEGIN
		req := "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf;
		UnitAssert.True(Connect(0), "клиент");
		FOR i := 0 TO LEN(req$) - 1 DO
			one[0] := req[i]; one[1] := 0X;
			Send(0, one); Pump(1)
		END;
		UnitAssert.True(WaitFor(0, "Hello, World!", 1, 2000), "ответ на запрос по байту")
	END TestByteByByte;

	PROCEDURE TestRoutes*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "GET /nothing HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 404", 1, 2000), "404");
		Send(0, "DELETE /echo HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 405", 1, 2000), "405 — путь есть, метода нет");
		Send(0, "GET /p/x HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "prefix", 1, 2000), "префикс");
		Send(0, "POST /p/long/x HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Length: 3" + crlf + crlf + "abc");
		UnitAssert.True(WaitFor(0, "abc", 1, 2000), "самый длинный префикс — эхо");
		Send(0, "HEAD /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 200", 3, 2000), "HEAD");
		Pump(20); Recv(0);
		UnitAssert.EqualInt(0, Count("Hello, World!"), "у HEAD тела нет");
		UnitAssert.EqualInt(1, Count("Content-Length: 13"), "а длина есть")
	END TestRoutes;

	PROCEDURE TestBodies*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "POST /echo HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Length: 5" + crlf + crlf + "hello");
		UnitAssert.True(WaitFor(0, "hello", 1, 2000), "тело по длине");
		Send(0, "POST /echo HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf
			+ "3" + crlf + "abc" + crlf + "4;x=y" + crlf + "defg" + crlf + "0" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "abcdefg", 1, 2000), "тело chunked");
		Send(0, "POST /echo HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Length: 3" + crlf
			+ "Expect: 100-continue" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 100 Continue", 1, 2000), "100-continue до тела");
		Send(0, "xyz");
		UnitAssert.True(WaitFor(0, "xyz", 1, 2000), "ответ после тела")
	END TestBodies;

	PROCEDURE TestLimits*;
	BEGIN
		srv.SetLimits(100, 64, 256, 100);
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "GET /aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa HTTP/1.1"
			+ crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 414", 1, 2000), "414");
		UnitAssert.True(Closed(0, 2000), "после ошибки закрыто");
		rxLen := 0;
		UnitAssert.True(Connect(1), "клиент 2");
		Send(1, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + "X: "
			+ "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
			+ "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
			+ crlf + crlf);
		UnitAssert.True(WaitFor(1, "HTTP/1.1 431", 1, 2000), "431");
		rxLen := 0;
		UnitAssert.True(Connect(2), "клиент 3");
		Send(2, "POST /echo HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Length: 1000" + crlf + crlf);
		UnitAssert.True(WaitFor(2, "HTTP/1.1 413", 1, 2000), "413 по Content-Length");
		rxLen := 0;
		UnitAssert.True(Connect(3), "клиент 4");
		Send(3, "POST /echo HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf
			+ "64" + crlf);
		UnitAssert.True(WaitFor(3, "100", 0, 100), "ждём");
		SendRep(3, "a", 100); Send(3, crlf + "64" + crlf); SendRep(3, "b", 100); Send(3, crlf);
		UnitAssert.True(WaitFor(3, "HTTP/1.1 413", 1, 2000), "413 по chunked");
		rxLen := 0;
		UnitAssert.True(Connect(4), "клиент 5");
		Send(4, "GET /hello HTTP/1.1" + crlf + crlf);
		UnitAssert.True(WaitFor(4, "HTTP/1.1 400", 1, 2000), "400 без Host")
	END TestLimits;

	PROCEDURE TestTimeouts*;
	BEGIN
		srv.SetTimeouts(150, 150);
		UnitAssert.True(Connect(0), "клиент простоя");
		UnitAssert.True(Closed(0, 1500), "простой keep-alive закрыт");
		UnitAssert.EqualInt(0, Count("HTTP/1.1"), "молча, без ответа");
		UnitAssert.True(Connect(1), "клиент с неполным заголовком");
		Send(1, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf);
		UnitAssert.True(WaitFor(1, "HTTP/1.1 408", 1, 1500), "408");
		UnitAssert.True(Closed(1, 1000), "и закрыто");
		Pump(20);
		UnitAssert.EqualInt(0, srv.conns, "соединений не осталось")
	END TestTimeouts;

	PROCEDURE TestMaxConns*;
	BEGIN
		srv.SetLimits(2, 8192, 16384, 1000);
		UnitAssert.True(Connect(0), "1");
		UnitAssert.True(Connect(1), "2");
		UnitAssert.True(Connect(2), "3 подключается на уровне TCP");
		UnitAssert.True(Closed(2, 1000), "третье закрыто сервером");
		UnitAssert.EqualInt(2, srv.conns, "двое держатся");
		UnitAssert.EqualInt(1, srv.rejected, "один отказ");
		Send(0, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "Hello, World!", 1, 2000), "принятые работают")
	END TestMaxConns;

	PROCEDURE TestDefer*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "GET /later HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		Pump(50); Recv(0);
		UnitAssert.EqualInt(0, rxLen, "ответа нет, пока не отложен Reply");
		UnitAssert.True(deferred # NIL, "обработчик отложил");
		deferred.ReplyStr(200, "text/plain", "late");
		UnitAssert.True(WaitFor(0, "late", 1, 2000), "поздний ответ");
		(* соединение живо для следующего запроса *)
		Send(0, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "Hello, World!", 1, 2000), "дальше работает")
	END TestDefer;

	PROCEDURE TestStream*;
		VAR a: ARRAY 8 OF BYTE; i: INTEGER;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "GET /stream HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "text/event-stream", 1, 2000), "заголовок потока");
		UnitAssert.EqualInt(1, Count("Transfer-Encoding: chunked"), "chunked");
		UnitAssert.EqualInt(0, Count("Content-Length"), "длины нет");
		FOR i := 0 TO 4 DO a[i] := S.VAL(BYTE, 97 + i) END;
		streamConn.StreamWrite(a, 0, 5);
		UnitAssert.True(WaitFor(0, "5" + crlf + "abcde" + crlf, 1, 2000), "кусок");
		streamConn.StreamWrite(a, 0, 2);
		UnitAssert.True(WaitFor(0, "2" + crlf + "ab" + crlf, 1, 2000), "второй кусок");
		streamConn.StreamEnd;
		UnitAssert.True(WaitFor(0, "0" + crlf + crlf, 1, 2000), "нулевой кусок");
		(* после конца потока соединение принимает запросы *)
		Send(0, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "Hello, World!", 1, 2000), "keep-alive после потока")
	END TestStream;

	PROCEDURE TestStreamClientClose*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "GET /stream HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "text/event-stream", 1, 2000), "поток");
		cli[0].Close; cli[0] := NIL;
		Pump(100);
		UnitAssert.EqualInt(1, sessClosed, "сессия узнала о закрытии");
		UnitAssert.EqualInt(0, srv.conns, "соединение снято")
	END TestStreamClientClose;

	PROCEDURE TestGracefulStop*;
		VAR i: INTEGER;
	BEGIN
		UnitAssert.True(Connect(0), "занятое");
		UnitAssert.True(Connect(1), "простаивающее");
		Send(0, "GET /later HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		Pump(50);
		srv.Stop;
		Pump(50);
		UnitAssert.EqualInt(1, srv.conns, "простаивающее закрыто, занятое живо");
		UnitAssert.True(~srv.Stopped(), "ещё не остановлен");
		deferred.ReplyStr(200, "text/plain", "last");
		UnitAssert.True(WaitFor(0, "last", 1, 2000), "занятое доделано");
		UnitAssert.EqualInt(1, Count("Connection: close"), "ответ с Connection: close");
		UnitAssert.True(Closed(0, 1000), "и закрыто");
		Pump(20);
		UnitAssert.True(srv.Stopped(), "остановлен");
		i := srv.accepted;
		IF Connect(2) THEN Send(2, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf); Pump(50) END;
		UnitAssert.EqualInt(i, srv.accepted, "новые не принимаются")
	END TestGracefulStop;

	PROCEDURE TestLog*;
	BEGIN
		srv.SetLog(Log);
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "Hello, World!", 1, 2000), "ответ");
		UnitAssert.EqualInt(1, logLines, "строка журнала")
	END TestLog;

	PROCEDURE TestClose10*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "GET /hello HTTP/1.0" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "Hello, World!", 1, 2000), "ответ 1.0");
		UnitAssert.True(Closed(0, 1000), "1.0 без keep-alive закрывает")
	END TestClose10;

END Web_devServer.

MODULE Web_devServer;
(** Тесты WebServer на localhost: клиент — «сырые» неблокирующие потоки, ведомые
	тем же главным циклом (Poller.Wait), задач нет. *)

	IMPORT S := SYSTEM, Kernel, Console, CommStreams, CommTCP, Poller, WebHttp, WebServer, WebStatic,
		Os, UnitAssert;

	CONST
		rxCap = 2 * 1024 * 1024;
		crlf = 0DX + 0AX;

	TYPE
		Hello = POINTER TO RECORD (WebServer.Handler) END;
		Echo = POINTER TO RECORD (WebServer.Handler) END;
		Later = POINTER TO RECORD (WebServer.Handler) END;
		Trl = POINTER TO RECORD (WebServer.Handler) END;
		Trs = POINTER TO RECORD (WebServer.Handler)	(* потоковое тело: заключительные поля в Chunk (ADR 0133, п. 18) *)
			chunks, empties: INTEGER;
			tail: ARRAY 16 OF SHORTCHAR	(* X-Sum, прочитанное в Chunk; «-» — не видно *)
		END;
		Stream = POINTER TO RECORD (WebServer.Handler) END;
		Sess = POINTER TO RECORD (WebServer.Session) END;
		Short = POINTER TO RECORD (WebServer.Handler) END;
		ShortSrc = POINTER TO RECORD (WebServer.Source) left: INTEGER END;	(* отдаёт left байт и кончается *)

	VAR
		root: ARRAY 300 OF SHORTCHAR;
		srv: WebServer.Server;
		cli: ARRAY 8 OF CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen: INTEGER;
		deferred: WebServer.Conn;
		streamConn: WebServer.Conn;
		sessClosed: INTEGER;
		logLines: INTEGER;
		trs: Trs;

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

	PROCEDURE (h: Trs) BodyLimit (c: WebServer.Conn): INTEGER;
	BEGIN
		h.chunks := 0; h.empties := 0; h.tail := "-";
		RETURN 1000000
	END BodyLimit;

	PROCEDURE (h: Trs) Chunk (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, end: INTEGER);
		VAR t: ARRAY 16 OF SHORTCHAR;
	BEGIN
		IF beg = end THEN INC(h.empties) ELSE INC(h.chunks) END;
		IF c.RequestTrailer("x-sum", t) THEN h.tail := t$ END
	END Chunk;

	PROCEDURE (h: Trs) Serve (c: WebServer.Conn);
		(* ответ: «e=<пустых вызовов Chunk> t=<X-Sum, увиденное в Chunk>» *)
		VAR v: ARRAY 64 OF SHORTCHAR;
	BEGIN
		v := "e=0 t=";
		v[2] := SHORT(CHR(48 + h.empties MOD 10));
		v := v + h.tail;
		IF h.chunks = 0 THEN v := v + " nodata" END;
		c.ReplyStr(200, "text/plain", v)
	END Serve;

	PROCEDURE (h: Trl) Serve (c: WebServer.Conn);
		(* ответ: длина тела, заключительное поле X-Sum («-» — нет), есть ли Authorization и Content-Length среди полей *)
		VAR v, t: ARRAY 64 OF SHORTCHAR; n: INTEGER;
	BEGIN
		IF ~c.RequestTrailer("x-sum", t) THEN t := "-" END;
		n := c.w.bodyLen;
		v := "len=00 sum=";
		v[4] := SHORT(CHR(48 + n DIV 10 MOD 10)); v[5] := SHORT(CHR(48 + n MOD 10));
		v := v + t;
		IF c.RequestTrailer("authorization", t) THEN v := v + " auth=1" ELSE v := v + " auth=0" END;
		IF c.RequestTrailer("content-length", t) THEN v := v + " cl=1" ELSE v := v + " cl=0" END;
		c.ReplyStr(200, "text/plain", v)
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

	PROCEDURE (s: ShortSrc) Fill (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
	BEGIN
		n := s.left; IF n > max THEN n := max END;
		DEC(s.left, n);
		WHILE max > 0 DO DEC(max); x[beg + max] := ORD("x") END;
		eof := s.left = 0
	END Fill;

	PROCEDURE (h: Short) Serve (c: WebServer.Conn);
		(* обещает 100 байт, источник даёт 40: файл укоротили во время отдачи *)
		VAR src: ShortSrc;
	BEGIN
		NEW(src); src.left := 40;
		c.ReplySource(200, "application/octet-stream", 100, src)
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

	PROCEDURE WriteFile (IN path: ARRAY OF SHORTCHAR; n: INTEGER; first: INTEGER);
		(* файл из n байт: цифры 0..9 по кругу, начиная с first *)
		VAR fd, i, res: INTEGER; b: ARRAY 65536 OF BYTE; left, k: INTEGER;
	BEGIN
		fd := Os.hook.Create(path);
		left := n; i := 0;
		WHILE left > 0 DO
			k := LEN(b); IF k > left THEN k := left END;
			FOR res := 0 TO k - 1 DO b[res] := S.VAL(BYTE, 48 + (i + res + first) MOD 10) END;
			res := Os.hook.Write(fd, S.ADR(b[0]), k);
			INC(i, k); DEC(left, k)
		END;
		Os.hook.FClose(fd)
	END WriteFile;

	PROCEDURE MakeFiles;
		(* каталог свой у каждого процесса: суффикс — порт слушателя (занят только этим процессом). Общий «webstatic» под
		   одним префиксом wine (одновременные прогоны модуля) переписывался чужим MakeFiles посреди отдачи: укороченный
		   big.bin, чужие ETag и длины — флейк TestStatic/TestStaticBig (ADR 0157) *)
		VAR d: ARRAY 256 OF CHAR; sub: ARRAY 300 OF SHORTCHAR; p, i: INTEGER; t: ARRAY 8 OF SHORTCHAR;
	BEGIN
		Os.hook.TempDir(d);
		p := srv.Port();
		FOR i := 4 TO 0 BY -1 DO t[i] := SHORT(CHR(48 + p MOD 10)); p := p DIV 10 END; t[5] := 0X;
		root := SHORT(d$) + "/webstatic-" + t;
		Os.hook.MakeDir(d); Os.hook.MakeDir(LONG(root$));
		sub := root + "/sub"; Os.hook.MakeDir(LONG(sub$));
		sub := root + "/a.txt"; WriteFile(sub, 10, 0);
		sub := root + "/big.bin"; WriteFile(sub, 1048576, 0);
		sub := root + "/sub/index.html"; WriteFile(sub, 5, 0)
	END MakeFiles;

	PROCEDURE RemoveFiles;
		VAR f: ARRAY 300 OF SHORTCHAR;
	BEGIN
		f := root + "/a.txt"; Os.hook.FRemove(LONG(f$));
		f := root + "/big.bin"; Os.hook.FRemove(LONG(f$));
		f := root + "/sub/index.html"; Os.hook.FRemove(LONG(f$))
	END RemoveFiles;

	PROCEDURE Setup*;
		VAR h: Hello; e: Echo; l: Later; st: Stream; tr: Trl; ts: Trs; sh: Short;
	BEGIN
		srv := WebServer.NewServer();
		NEW(h); NEW(e); NEW(l); NEW(st); NEW(tr); NEW(sh);
		srv.Handle("/rt", {WebHttp.mPost}, TRUE, tr);
		NEW(ts); trs := ts; srv.Handle("/rts", {WebHttp.mPost}, TRUE, ts);
		srv.Handle("/hello", WebServer.allMethods, TRUE, h);
		srv.Handle("/p/", WebServer.allMethods, FALSE, h);
		srv.Handle("/p/long/", WebServer.allMethods, FALSE, e);
		srv.Handle("/echo", {WebHttp.mPost, WebHttp.mPut}, TRUE, e);
		srv.Handle("/later", WebServer.allMethods, TRUE, l);
		srv.Handle("/stream", WebServer.allMethods, TRUE, st);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		MakeFiles;
		srv.Handle("/s/", {WebHttp.mGet, WebHttp.mHead, WebHttp.mPost}, FALSE, WebStatic.New(root, "/s"));
		srv.Handle("/short", WebServer.allMethods, TRUE, sh);
		rxLen := 0; deferred := NIL; sessClosed := 0; logLines := 0
	END Setup;

	PROCEDURE Teardown*;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO LEN(cli) - 1 DO IF cli[i] # NIL THEN cli[i].Close; cli[i] := NIL END END;
		srv.CloseAll;
		Pump(20);
		RemoveFiles;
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

	PROCEDURE Dump (IN pat: ARRAY OF SHORTCHAR);
		VAR i: INTEGER; c: CHAR; s: ARRAY 2 OF CHAR;
	BEGIN
		Console.WriteStr("--- waiting for: "); Console.WriteStr(pat$); Console.WriteLn;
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
		IF Count(pat) < times THEN Dump(pat) END;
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

	PROCEDURE TestRequestTrailers*;
		(* chunked-тело и заключительные поля запроса HTTP/1.1 (ADR 0133): обработчик видит допустимые, запрещённые отброшены, их
		   значения не переходят в следующий запрос соединения; то же при любом разрезе потока *)
		VAR req: ARRAY 400 OF SHORTCHAR; i, n: INTEGER; one: ARRAY 2 OF SHORTCHAR;
	BEGIN
		req := "POST /rt HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf
			+ "3" + crlf + "abc" + crlf + "0" + crlf + "X-Sum: 7" + crlf + "Authorization: Bearer z" + crlf
			+ "Content-Length: 99" + crlf + crlf;
		UnitAssert.True(Connect(0), "клиент");
		Send(0, req);
		UnitAssert.True(WaitFor(0, "len=03 sum=7 auth=0 cl=0", 1, 2000), "поля видны, запрещённые отброшены");
		(* следующий запрос без полей: прежние не видны *)
		Send(0, "POST /rt HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf
			+ "0" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "len=00 sum=- auth=0 cl=0", 1, 2000), "поля прошлого запроса не видны");
		(* побайтно *)
		rxLen := 0;
		n := LEN(req$); one[1] := 0X;
		FOR i := 0 TO n - 1 DO one[0] := req[i]; Send(0, one); Pump(1) END;
		UnitAssert.True(WaitFor(0, "len=03 sum=7 auth=0 cl=0", 1, 2000), "поля при разрезе по байту");
		(* тело без заключительных полей, без chunked *)
		rxLen := 0;
		Send(0, "POST /rt HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Length: 2" + crlf + crlf + "hi");
		UnitAssert.True(WaitFor(0, "len=02 sum=- auth=0 cl=0", 1, 2000), "у тела с длиной полей нет")
	END TestRequestTrailers;

	PROCEDURE TestRequestTrailersBad*;
		(* неверное поле — 400 и закрытие; слишком большой хвост — 431; расширение куска без предела — 400 *)
		VAR i: INTEGER;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "POST /rt HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf
			+ "0" + crlf + "no colon" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 400", 1, 2000), "поле без двоеточия");
		UnitAssert.True(Closed(0, 2000), "закрыто");
		rxLen := 0;
		UnitAssert.True(Connect(1), "клиент 2");
		Send(1, "POST /rt HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf + "0" + crlf);
		FOR i := 1 TO 15 DO
			Send(1, "X-Big: bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb" + crlf)
		END;
		UnitAssert.True(WaitFor(1, "HTTP/1.1 431", 1, 2000), "принятые поля больше предела");
		rxLen := 0;
		UnitAssert.True(Connect(2), "клиент 3");
		Send(2, "POST /rt HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf + "1;");
		FOR i := 1 TO 40 DO SendRep(2, "e", 30) END;
		UnitAssert.True(WaitFor(2, "HTTP/1.1 400", 1, 2000), "расширение куска без конца")
	END TestRequestTrailersBad;

	PROCEDURE TrailersInChunkScenario;
		(* потоковое chunked-тело HTTP/1.1: заключительные поля доходят до Handler.Chunk — последний вызов с пустым срезом,
		   поля читаются через RequestTrailer (тот же путь, что у HTTP/2); без полей пустого вызова нет; слишком большой хвост —
		   431, до Chunk поля не доходят *)
		VAR i: INTEGER;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "POST /rts HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf
			+ "3" + crlf + "abc" + crlf + "0" + crlf + "X-Sum: 7" + crlf + "Content-Length: 9" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "e=1 t=7", 1, 2000), "поле дошло до Chunk одним пустым вызовом");
		rxLen := 0;
		Send(0, "POST /rts HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf
			+ "3" + crlf + "abc" + crlf + "0" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "e=0 t=-", 1, 2000), "без полей — прежние вызовы Chunk, пустого нет");
		rxLen := 0;
		Send(0, "POST /rts HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf
			+ "3" + crlf + "abc" + crlf);
		Pump(20);
		Send(0, "0" + crlf + "X-Sum: 5" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "e=1 t=5", 1, 2000), "поля отдельным приёмом после данных");
		rxLen := 0;
		UnitAssert.True(Connect(1), "клиент 2");
		Send(1, "POST /rts HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf
			+ "3" + crlf + "abc" + crlf + "0" + crlf + "X-Sum: 1" + crlf);
		FOR i := 1 TO 15 DO
			Send(1, "X-Big: bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb" + crlf)
		END;
		UnitAssert.True(WaitFor(1, "HTTP/1.1 431", 1, 2000), "слишком большие поля — 431");
		UnitAssert.True(Closed(1, 2000), "закрыто");
		UnitAssert.True(trs.tail = "-", "поля отвергнутого хвоста до Chunk не дошли")
	END TrailersInChunkScenario;

	PROCEDURE TestTrailersInChunk*;
	BEGIN TrailersInChunkScenario
	END TestTrailersInChunk;

	PROCEDURE TestMutNoTrailerChunk*;
		(* порча WebServer.mutNoTrailerChunk: нет пустого последнего вызова Chunk — сценарий краснеет *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutNoTrailerChunk};
		rxLen := 0; TrailersInChunkScenario;
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча ловится")
	END TestMutNoTrailerChunk;

	PROCEDURE TestErrorLinger*;
		(* ответ-ошибка при недочитанном запросе: сервер закрывает запись (FIN) и дочитывает вход, а не close с RST — клиент,
		   который ещё шлёт тело, не получает сброса (на Windows и под wine сброс стирает уже принятый ответ, ADR 0152) *)
		VAR b: ARRAY 512 OF BYTE; i, w, ok: INTEGER; s: ARRAY 1300 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		s := "POST /rt HTTP/1.1" + crlf + "Host: t" + crlf + "Transfer-Encoding: chunked" + crlf + crlf + "1;";
		i := 0; WHILE s[i] # 0X DO INC(i) END;
		WHILE i < 1200 DO s[i] := "e"; INC(i) END; s[i] := 0X;
		Send(0, s);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 400", 1, 2000), "400");
		FOR i := 0 TO LEN(b) - 1 DO b[i] := ORD("e") END;
		ok := 0;
		FOR i := 1 TO 5 DO
			Pump(30);
			IF cli[0].Handle() # -1 THEN cli[0].WriteBytes(b, 0, LEN(b), w); IF w = LEN(b) THEN INC(ok) END END
		END;
		UnitAssert.EqualInt(5, ok, "запись после ответа-ошибки не сброшена сервером")
	END TestErrorLinger;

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

	PROCEDURE Value (IN name: ARRAY OF SHORTCHAR; OUT v: ARRAY OF SHORTCHAR): BOOLEAN;
		(* значение заголовка из принятого *)
		VAR i, j, n, m: INTEGER;
	BEGIN
		m := 0; WHILE name[m] # 0X DO INC(m) END;
		FOR i := 0 TO rxLen - m - 2 DO
			j := 0;
			WHILE (j < m) & (rx[i + j] MOD 256 = ORD(name[j])) DO INC(j) END;
			IF (j = m) & (rx[i + m] = 58) THEN
				n := 0; j := i + m + 2;
				WHILE (j < rxLen) & (rx[j] # 13) & (n < LEN(v) - 1) DO v[n] := SHORT(CHR(rx[j] MOD 256)); INC(n); INC(j) END;
				v[n] := 0X; RETURN TRUE
			END
		END;
		v := "";
		RETURN FALSE
	END Value;

	PROCEDURE Get (i: INTEGER; IN path, extra: ARRAY OF SHORTCHAR);
	BEGIN
		rxLen := 0;
		Send(i, "GET " + path + " HTTP/1.1" + crlf + "Host: t" + crlf + extra + crlf)
	END Get;

	PROCEDURE TestStatic*;
		VAR etag, lm: ARRAY 64 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Get(0, "/s/a.txt", "");
		UnitAssert.True(WaitFor(0, "0123456789", 1, 2000), "файл целиком");
		UnitAssert.EqualInt(1, Count("Content-Length: 10"), "длина");
		UnitAssert.EqualInt(1, Count("Accept-Ranges: bytes"), "Accept-Ranges");
		UnitAssert.EqualInt(1, Count("Content-Type: text/plain"), "тип по расширению");
		UnitAssert.True(Value("ETag", etag) & Value("Last-Modified", lm), "валидаторы есть");
		(* условные запросы *)
		Get(0, "/s/a.txt", "If-None-Match: " + etag + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 304", 1, 2000), "304 по ETag");
		UnitAssert.EqualInt(0, Count("0123456789"), "у 304 тела нет");
		Get(0, "/s/a.txt", "If-Modified-Since: " + lm + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 304", 1, 2000), "304 по дате");
		Get(0, "/s/a.txt", "If-None-Match: W/" + '"0-0"' + crlf);
		UnitAssert.True(WaitFor(0, "0123456789", 1, 2000), "другой ETag — файл");
		(* Range *)
		Get(0, "/s/a.txt", "Range: bytes=2-5" + crlf);
		UnitAssert.True(WaitFor(0, "2345", 1, 2000), "206 диапазон");
		UnitAssert.EqualInt(1, Count("HTTP/1.1 206"), "206");
		UnitAssert.EqualInt(1, Count("Content-Range: bytes 2-5/10"), "Content-Range");
		UnitAssert.EqualInt(1, Count("Content-Length: 4"), "длина диапазона");
		Get(0, "/s/a.txt", "Range: bytes=-3" + crlf);
		UnitAssert.True(WaitFor(0, "789", 1, 2000), "суффикс");
		UnitAssert.EqualInt(1, Count("Content-Range: bytes 7-9/10"), "суффикс: границы");
		Get(0, "/s/a.txt", "Range: bytes=7-" + crlf);
		UnitAssert.True(WaitFor(0, "789", 1, 2000), "открытый конец");
		Get(0, "/s/a.txt", "Range: bytes=20-" + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 416", 1, 2000), "416");
		UnitAssert.EqualInt(1, Count("Content-Range: bytes */10"), "416: размер");
		Get(0, "/s/a.txt", "Range: bytes=0-1,3-4" + crlf);
		UnitAssert.True(WaitFor(0, "0123456789", 1, 2000), "несколько диапазонов — целиком");
		(* HEAD *)
		rxLen := 0;
		Send(0, "HEAD /s/a.txt HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "Content-Length: 10", 1, 2000), "HEAD");
		Pump(20); Recv(0);
		UnitAssert.EqualInt(0, Count("0123456789"), "HEAD без тела")
	END TestStatic;

	PROCEDURE TestStaticPaths*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Get(0, "/s/nope.txt", "");
		UnitAssert.True(WaitFor(0, "HTTP/1.1 404", 1, 2000), "нет файла");
		Get(0, "/s/../etc/passwd", "");
		UnitAssert.True(WaitFor(0, "HTTP/1.1 403", 1, 2000), "выход из корня");
		Get(0, "/s/%2e%2e/etc/passwd", "");
		UnitAssert.True(WaitFor(0, "HTTP/1.1 403", 1, 2000), "выход из корня, закодированный");
		Get(0, "/s/sub/", "");
		UnitAssert.True(WaitFor(0, "01234", 1, 2000), "индекс каталога");
		UnitAssert.EqualInt(1, Count("text/html"), "индекс — html");
		Get(0, "/s/%zz", "");
		UnitAssert.True(WaitFor(0, "HTTP/1.1 400", 1, 2000), "кривой %");
		rxLen := 0;
		Send(0, "POST /s/a.txt HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Length: 0" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 405", 1, 2000), "POST не принимается")
	END TestStaticPaths;

	PROCEDURE TestStaticBig*;
		(* 1 МиБ потоком: сокет принимает кусками, сервер доливает из файла *)
		VAR t0: LONGINT;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Get(0, "/s/big.bin", "");
		t0 := Kernel.Time();
		WHILE (rxLen < 1048576 + 100) & (Kernel.Time() - t0 < 5000) & (Count("Content-Length: 1048576") = 0) OR (rxLen < 1048576) & (Kernel.Time() - t0 < 5000) DO
			Pump(1); Recv(0)
		END;
		UnitAssert.EqualInt(1, Count("Content-Length: 1048576"), "длина");
		UnitAssert.True(rxLen > 1048576, "весь файл принят");
		UnitAssert.EqualInt(48 + (rxLen - 1 - (rxLen - 1048576)) MOD 10, rx[rxLen - 1] MOD 256, "последний байт");
		(* соединение живо *)
		Get(0, "/s/a.txt", "");
		UnitAssert.True(WaitFor(0, "0123456789", 1, 2000), "после большого файла keep-alive работает")
	END TestStaticBig;

	PROCEDURE TestShortSource*;
		(* источник кончился раньше Content-Length: сервер отдаёт, что есть, и закрывает соединение, а не держит его
		   живым — клиент иначе ждёт недостающее до своего срока (так стоял TestStaticBig под wine, ADR 0157) *)
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Get(0, "/short", "");
		UnitAssert.True(WaitFor(0, "Content-Length: 100", 1, 2000), "заголовок");
		UnitAssert.True(Closed(0, 1000), "неполное тело — соединение закрыто");
		UnitAssert.EqualInt(40, Count("x"), "отдано, что было")
	END TestShortSource;

	PROCEDURE TestClose10*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		Send(0, "GET /hello HTTP/1.0" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "Hello, World!", 1, 2000), "ответ 1.0");
		UnitAssert.True(Closed(0, 1000), "1.0 без keep-alive закрывает")
	END TestClose10;

END Web_devServer.

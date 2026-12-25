MODULE Web_devH2Cli;
(** Тесты клиента HTTP/2 (WebH2Client) против WebServer на localhost: h2c по приглашению и по Upgrade, запросы на одном
	соединении, тело в обе стороны с окнами, заключительные поля, 1xx, туннель WebSocket (RFC 8441). Сервер и клиентские
	задачи крутит один насос: Services.actionHook.Step (задачи) и Poller.Wait. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, WebServer, WebH2, WebWs, WebWsServer, WebH2Client, UnitAssert;

	CONST
		bigLen = 1000000;
		opGet = 1; opPost = 2; opBig = 3; opUpgrade = 4; opTrail = 5; opWs = 6; opNoUpgrade = 7; opTooBig = 8;
		opRefused = 9; opDyn = 10; opTable = 11; opShrink = 12; opWsRange = 13;

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;
		Gen = POINTER TO RECORD (WebServer.Source) pos: INTEGER END;
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;
		Job = POINTER TO RECORD (Tasks.Task) op: INTEGER END;
		Guarded = RECORD a: ARRAY 8 OF BYTE; g: ARRAY 600 OF BYTE END;	(* g — память за концом a: Read не должен её трогать *)

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		done: BOOLEAN;
		base: ARRAY 64 OF SHORTCHAR;
		c: WebH2Client.Conn;
		r1, r2, r3: WebH2Client.Response;
		err: INTEGER;
		wsOk: BOOLEAN;
		wsGot: ARRAY 64 OF BYTE;
		wsGotLen: INTEGER;
		wsEnd: INTEGER;
		wsStatus: INTEGER;
		wsClosed: INTEGER;
		dbuf: ARRAY 100000 OF BYTE;
		hb1, hb2, hb3, encN: INTEGER;
		hbSum*, okN, encN0, encN1: INTEGER;		(* сумма блоков заголовков за серию запросов, ответов 200, записей таблицы клиента *)
		gb: Guarded; rt: WebH2Client.Stream; rRes, rN: INTEGER; rDone, rTrapped: BOOLEAN;	(* opWsRange *)
		nReq*: INTEGER;							(* запросов в серии opTable *)		(* длины блоков заголовков трёх запросов и записей в таблице кодировщика клиента *)

	PROCEDURE (l: Echo) Message (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
	BEGIN ws.SendBytes(data, beg, len, binary)
	END Message;

	PROCEDURE (l: Echo) Closed (ws: WebWsServer.Ws);
	BEGIN INC(wsClosed)
	END Closed;

	PROCEDURE (g: Gen) Fill (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
		VAR i: INTEGER;
	BEGIN
		n := max; IF n > bigLen - g.pos THEN n := bigLen - g.pos END;
		FOR i := 0 TO n - 1 DO x[beg + i] := S.VAL(BYTE, (g.pos + i) MOD 251) END;
		INC(g.pos, n); eof := g.pos >= bigLen
	END Fill;

	PROCEDURE (h: Hd) Serve (cn: WebServer.Conn);
		VAR w: WebServer.Work; b: ARRAY 8 OF BYTE; g: Gen;
	BEGIN
		w := cn.w;
		IF cn.PathIs("/hello") THEN cn.ReplyStr(200, "text/plain", "Hello h2")
		ELSIF cn.PathIs("/echo") THEN
			IF w.bodyLen = 0 THEN cn.ReplyStr(200, "text/plain", "empty")
			ELSE cn.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
		ELSIF cn.PathIs("/big") THEN
			NEW(g); g.pos := 0; cn.ReplySource(200, "application/octet-stream", bigLen, g)
		ELSIF cn.PathIs("/trail") THEN
			cn.BeginStream(200, "text/plain", NIL);
			b[0] := 97; b[1] := 98; b[2] := 99; cn.StreamWrite(b, 0, 3);
			cn.AddTrailer("X-Sum", "3");
			cn.StreamEnd
		ELSIF cn.PathIs("/early") THEN
			cn.AddHeader("Link", "</s.css>; rel=preload");
			cn.Interim(103);
			cn.ReplyStr(200, "text/plain", "final")
		ELSE cn.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE Pump (ms: LONGINT);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END; srv.Expire UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Masked (VAR b: ARRAY OF BYTE; op: INTEGER; IN pl: ARRAY OF BYTE; n: INTEGER): INTEGER;
		VAR pos, i, h: INTEGER;
	BEGIN
		pos := 0;
		h := WebWs.PutHeader(b, pos, TRUE, op, n, TRUE, 01020304H);
		FOR i := 0 TO n - 1 DO b[pos + i] := pl[i] END;
		WebWs.Unmask(b, pos - 4, pos, n);
		RETURN pos + n
	END Masked;

	PROCEDURE DoWs;
		(* туннель на /ws: text «ping-h2», эхо, Close 1000, закрытие *)
		VAR t: WebH2Client.Stream; res, n, m, i: INTEGER; p, f: ARRAY 32 OF BYTE; s: ARRAY 12 OF SHORTCHAR;
	BEGIN
		wsOk := FALSE; wsGotLen := 0; wsEnd := -1;
		res := c.OpenTunnel("/ws", "websocket", "", t);
		IF res # WebH2Client.ok THEN err := res; RETURN END;
		wsStatus := t.Status();
		s := "ping-h2";
		FOR i := 0 TO 6 DO p[i] := S.VAL(BYTE, ORD(s[i])) END;
		m := Masked(f, WebWs.opText, p, 7);
		res := t.Write(f, 0, m, 3000);
		IF res # WebH2Client.ok THEN err := res; RETURN END;
		res := t.Read(wsGot, 0, 9, n, 3000);
		IF res # WebH2Client.ok THEN err := res; RETURN END;
		wsGotLen := n;
		WHILE (wsGotLen < 9) & (res = WebH2Client.ok) DO
			res := t.Read(wsGot, wsGotLen, 9 - wsGotLen, n, 3000); IF res = WebH2Client.ok THEN INC(wsGotLen, n) END
		END;
		p[0] := 3; p[1] := -24;
		m := Masked(f, WebWs.opClose, p, 2);
		res := t.Write(f, 0, m, 3000);
		(* ответный Close, потом конец потока *)
		res := t.Read(wsGot, 16, 4, n, 3000);
		IF res = WebH2Client.ok THEN wsEnd := n ELSE wsEnd := -res END;
		i := 0;
		WHILE (res = WebH2Client.ok) & (i < 20) DO res := t.Read(wsGot, 32, 8, n, 300); INC(i) END;
		IF res = WebH2Client.errClosed THEN wsOk := TRUE END;
		t.Close
	END DoWs;

	PROCEDURE ReadPastBody (a, b, c: S.ADDRESS);
	BEGIN
		rDone := FALSE; rRes := rt.Read(gb.a, 0, 500, rN, 3000); rDone := TRUE	(* эхо 9 байт при LEN(gb.a) = 8 *)
	END ReadPastBody;

	PROCEDURE DoWsRange;
		(* туннель на /ws, text «ping-h2» (эхо — 9 байт), чтение в массив 8 байт с max = 500 *)
		VAR res, m, i: INTEGER; p, f: ARRAY 32 OF BYTE; s: ARRAY 12 OF SHORTCHAR;
	BEGIN
		res := c.OpenTunnel("/ws", "websocket", "", rt);
		IF res # WebH2Client.ok THEN err := res; RETURN END;
		s := "ping-h2";
		FOR i := 0 TO 6 DO p[i] := S.VAL(BYTE, ORD(s[i])) END;
		m := Masked(f, WebWs.opText, p, 7);
		res := rt.Write(f, 0, m, 3000);
		IF res # WebH2Client.ok THEN err := res; RETURN END;
		Kernel.Try(S.VAL(Kernel.TryHandler, S.ADR(ReadPastBody)), 0, 0, 0);
		rTrapped := ~rDone;
		rt.Close
	END DoWsRange;

	PROCEDURE (t: Job) Run;
		VAR none: ARRAY 1 OF BYTE; i: INTEGER; u: ARRAY 128 OF SHORTCHAR;
	BEGIN
		err := -1;
		CASE t.op OF
			opGet:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN r1 := c.Get("/hello"); r2 := c.Get("/nothing"); r3 := c.Get("/hello") END
		| opPost:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN
					FOR i := 0 TO 99999 DO dbuf[i] := S.VAL(BYTE, (i * 7) MOD 253) END;
					r1 := c.Post("/echo", "application/octet-stream", dbuf, 100000);
					r2 := c.Post("/echo", "text/plain", none, 0)
				END
		| opBig:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN r1 := c.Get("/big") END
		| opTooBig:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN c.maxBody := 100000; r1 := c.Get("/big"); r2 := c.Get("/hello") END
		| opUpgrade:
				u := base + "/hello";
				err := WebH2Client.OpenUpgrade(u, 3000, c, r1);
				IF err = WebH2Client.ok THEN r2 := c.Get("/hello") END
		| opNoUpgrade:
				u := base + "/hello";
				err := WebH2Client.OpenUpgrade(u, 3000, c, r1)
		| opTrail:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN r1 := c.Get("/trail"); r2 := c.Get("/early") END
		| opWs:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN DoWs END
		| opWsRange:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN DoWsRange END
		| opRefused:
				err := WebH2Client.Open("http://127.0.0.1:1", 3000, NIL, c)
		| opTable:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN
					FOR i := 1 TO nReq DO
						r1 := c.Get("/hello"); INC(hbSum, c.headBlock);
						IF (r1.err = WebH2Client.ok) & (r1.status = 200) THEN INC(okN) END
					END;
					encN := c.EncodedFields()
				END
		| opShrink:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN
					FOR i := 1 TO 15 DO
						IF i = 6 THEN encN := c.EncodedFields(); WebH2.SetHeaderTable(0) END;
						IF i = 11 THEN encN0 := c.EncodedFields(); WebH2.SetHeaderTable(4096) END;
						r1 := c.Get("/hello");
						IF (r1.err = WebH2Client.ok) & (r1.status = 200) THEN INC(okN) END
					END;
					encN1 := c.EncodedFields()
				END
		| opDyn:
				err := WebH2Client.Open(base, 3000, NIL, c);
				IF err = WebH2Client.ok THEN
					r1 := c.Get("/hello"); hb1 := c.headBlock;
					r2 := c.Get("/hello"); hb2 := c.headBlock;
					r3 := c.Get("/echo?x=1"); hb3 := c.headBlock;
					encN := c.EncodedFields()
				END
		END;
		IF (c # NIL) & (t.op # opNoUpgrade) THEN c.Close END;
		done := TRUE
	END Run;

	PROCEDURE NewSrv (upgrade: BOOLEAN);
		VAR h: Hd; l: Echo; p: INTEGER; t: ARRAY 8 OF SHORTCHAR;
	BEGIN
		srv := WebServer.NewServer(); NEW(h); NEW(l);
		ep := WebWsServer.NewEndpoint(l);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.Handle("/ws", {1}, TRUE, ep);
		srv.SetLimits(1000, 8192, 16384, 300000);
		WebH2.Install(srv);
		WebH2.EnableH2c(srv, upgrade, TRUE);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		p := srv.Port();
		t[0] := SHORT(CHR(48 + p DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + p DIV 1000 MOD 10));
		t[2] := SHORT(CHR(48 + p DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + p DIV 10 MOD 10));
		t[4] := SHORT(CHR(48 + p MOD 10)); t[5] := 0X;
		base := "http://127.0.0.1:"; base := base + t
	END NewSrv;

	PROCEDURE Setup*;
	BEGIN
		NewSrv(TRUE);
		c := NIL; r1 := NIL; r2 := NIL; r3 := NIL; done := FALSE; err := -1; wsClosed := 0
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		srv.CloseAll; Pump(20); srv := NIL; ep := NIL; c := NIL
	END Teardown;

	PROCEDURE RunOp (op: INTEGER; ms: LONGINT): BOOLEAN;
		VAR j: Job; t0: LONGINT;
	BEGIN
		NEW(j); j.op := op; done := FALSE; Tasks.Start(j);
		t0 := Kernel.Time();
		WHILE ~done & (Kernel.Time() - t0 < ms) DO Pump(2) END;
		RETURN done
	END RunOp;

	PROCEDURE Str (r: WebH2Client.Response; IN want: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF r.bodyLen # LEN(want$) THEN RETURN FALSE END;
		FOR i := 0 TO r.bodyLen - 1 DO IF r.body[i] MOD 256 # ORD(want[i]) THEN RETURN FALSE END END;
		RETURN TRUE
	END Str;

	PROCEDURE TestGetsOneConnection*;
	BEGIN
		IF ~RunOp(opGet, 5000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.ok, err, "соединение");
		UnitAssert.EqualInt(WebH2Client.ok, r1.err, "без ошибки");
		UnitAssert.EqualInt(200, r1.status, "200");
		UnitAssert.True(Str(r1, "Hello h2"), "тело");
		UnitAssert.EqualInt(404, r2.status, "404 на том же соединении");
		UnitAssert.EqualInt(200, r3.status, "третий запрос");
		UnitAssert.EqualInt(1, srv.accepted, "одно соединение");
		UnitAssert.EqualInt(3, c.requests, "три запроса")
	END TestGetsOneConnection;

	PROCEDURE TestPost*;
		VAR i: INTEGER;
	BEGIN
		IF ~RunOp(opPost, 8000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.ok, r1.err, "без ошибки");
		UnitAssert.EqualInt(100000, r1.bodyLen, "эхо 100 КБ (окна потока и соединения)");
		FOR i := 0 TO 99999 DO
			IF r1.body[i] # S.VAL(BYTE, (i * 7) MOD 253) THEN UnitAssert.Fail("эхо отличается"); RETURN END
		END;
		UnitAssert.True(Str(r2, "empty"), "пустое тело")
	END TestPost;

	PROCEDURE TestBigDownload*;
		VAR i: INTEGER;
	BEGIN
		IF ~RunOp(opBig, 15000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.ok, r1.err, "без ошибки");
		UnitAssert.EqualInt(bigLen, r1.bodyLen, "длина");
		FOR i := 0 TO bigLen - 1 DO
			IF r1.body[i] # S.VAL(BYTE, i MOD 251) THEN UnitAssert.Fail("содержимое"); RETURN END
		END;
		UnitAssert.Checked
	END TestBigDownload;

	PROCEDURE TestTooBig*;
	BEGIN
		IF ~RunOp(opTooBig, 15000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.errTooBig, r1.err, "предел тела");
		UnitAssert.EqualInt(WebH2Client.ok, r2.err, "соединение живо после отмены потока");
		UnitAssert.EqualInt(200, r2.status, "следующий запрос")
	END TestTooBig;

	PROCEDURE TestUpgrade*;
	BEGIN
		IF ~RunOp(opUpgrade, 5000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.ok, err, "Upgrade принят");
		UnitAssert.EqualInt(200, r1.status, "ответ на запрос Upgrade");
		UnitAssert.True(Str(r1, "Hello h2"), "тело");
		UnitAssert.EqualInt(200, r2.status, "следующий запрос на том же соединении");
		UnitAssert.EqualInt(1, srv.accepted, "одно соединение")
	END TestUpgrade;

	PROCEDURE TestUpgradeRefused*;
		(* сервер без Upgrade отвечает как на обычный запрос: клиент сообщает, что h2c нет *)
	BEGIN
		srv.CloseAll; Pump(20);
		NewSrv(FALSE);
		IF ~RunOp(opNoUpgrade, 5000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.errUnsupported, err, "h2c не принят")
	END TestUpgradeRefused;

	PROCEDURE TestTrailersAndInterim*;
	BEGIN
		IF ~RunOp(opTrail, 5000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(200, r1.status, "200");
		UnitAssert.True(Str(r1, "abc"), "тело");
		UnitAssert.EqualInt(10, r1.trailLen, "заключительные поля «x-sum: 3»+CRLF");
		UnitAssert.EqualInt(1, r2.interim, "промежуточный ответ 103");
		UnitAssert.EqualInt(200, r2.status, "окончательный 200");
		UnitAssert.True(Str(r2, "final"), "тело")
	END TestTrailersAndInterim;

	PROCEDURE TestWebSocketTunnel*;
	BEGIN
		IF ~RunOp(opWs, 8000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.ok, err, "туннель открыт");
		UnitAssert.EqualInt(200, wsStatus, "200 на расширенный CONNECT");
		UnitAssert.EqualInt(9, wsGotLen, "эхо: заголовок 2 байта и 7 байт текста");
		UnitAssert.True((wsGot[0] MOD 256 = 129) & (wsGot[1] = 7) & (wsGot[2] = 112) & (wsGot[8] = 50), "кадр text «ping-h2»");
		UnitAssert.EqualInt(4, wsEnd, "ответный Close: заголовок и код 1000");
		UnitAssert.True((wsGot[16] MOD 256 = 136) & (wsGot[17] = 2) & (wsGot[18] = 3) & (wsGot[19] MOD 256 = 232), "кадр Close 1000");
		UnitAssert.True(wsOk, "после Close сервер закончил поток");
		Pump(50);
		UnitAssert.EqualInt(1, wsClosed, "слушатель закрыт")
	END TestWebSocketTunnel;

	PROCEDURE TestTunnelReadRange*;
		(* Stream.Read(x, beg, max): 0 <= beg, 0 <= max <= LEN(x) - beg, иначе трап 20, а не запись за концом массива *)
		VAR i, k: INTEGER;
	BEGIN
		FOR i := 0 TO LEN(gb.g) - 1 DO gb.g[i] := 0 END;
		rTrapped := FALSE; rDone := FALSE; rN := -1;
		IF ~RunOp(opWsRange, 8000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.ok, err, "туннель открыт");
		UnitAssert.True(rTrapped, "max > LEN(x) - beg — трап, а не запись за концом массива");
		k := 0; FOR i := 0 TO LEN(gb.g) - 1 DO IF gb.g[i] # 0 THEN INC(k) END END;
		UnitAssert.EqualInt(0, k, "байт за концом массива изменено")
	END TestTunnelReadRange;

	PROCEDURE TestDynamicTable*;
		(* динамическая таблица кодировщика клиента (ADR 0133): повторный запрос идёт индексами, а не литералами; сервер
		   (его декодер) читает оба вида — ответы на все запросы верны *)
	BEGIN
		hb1 := 0; hb2 := 0; hb3 := 0; encN := 0;
		IF ~RunOp(opDyn, 5000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.ok, r1.err, "первый запрос");
		UnitAssert.EqualInt(200, r1.status, "первый — 200");
		UnitAssert.EqualInt(200, r2.status, "второй — 200: сервер разобрал ссылки на таблицу");
		UnitAssert.EqualInt(200, r3.status, "третий — 200 (путь новый, остальное из таблицы)");
		UnitAssert.True(hb1 > 20, "первый блок — литералы");
		UnitAssert.True(hb2 < hb1 DIV 2, "тот же запрос во второй раз вдвое короче");
		UnitAssert.True(hb3 < hb1, "новый путь, остальные поля из таблицы — короче первого");
		UnitAssert.True(encN >= 3, "в таблице authority, user-agent и пути")
	END TestDynamicTable;

	PROCEDURE TableRun (size, n: INTEGER);
	BEGIN
		WebH2.SetHeaderTable(size); nReq := n; hbSum := 0; okN := 0; encN := -1;
		IF ~RunOp(opTable, 10000) THEN UnitAssert.Fail("не завершён") END;
		WebH2.SetHeaderTable(4096)
	END TableRun;

	PROCEDURE SmallScenario;
		(* сервер объявляет малый SETTINGS_HEADER_TABLE_SIZE и строго ждёт обновления размера: клиент соблюдает предел *)
	BEGIN
		TableRun(0, 20);
		UnitAssert.EqualInt(WebH2Client.ok, err, "0: соединение");
		UnitAssert.EqualInt(20, okN, "0: все запросы приняты сервером");
		UnitAssert.EqualInt(0, encN, "0: таблица клиента пуста");
		TableRun(64, 20);
		UnitAssert.EqualInt(20, okN, "64: все запросы приняты");
		TableRun(256, 20);
		UnitAssert.EqualInt(20, okN, "256: все запросы приняты");
		UnitAssert.True(encN > 0, "256: таблица в деле")
	END SmallScenario;

	PROCEDURE TestSmallTable*;
	BEGIN SmallScenario
	END TestSmallTable;

	PROCEDURE ShrinkScenario;
		(* предел уменьшается на ходу (новый SETTINGS открытому соединению), потом растёт: RFC 7541, 6.3 *)
	BEGIN
		okN := 0; encN := -1; encN0 := -1; encN1 := -1;
		IF ~RunOp(opShrink, 10000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		WebH2.SetHeaderTable(4096);
		UnitAssert.EqualInt(WebH2Client.ok, err, "соединение");
		UnitAssert.EqualInt(15, okN, "все 15 запросов приняты: до, после уменьшения до 0 и после роста");
		UnitAssert.True(encN > 0, "до уменьшения таблица в деле");
		UnitAssert.EqualInt(0, encN0, "после уменьшения до 0 таблица клиента пуста");
		UnitAssert.True(encN1 > 0, "после роста таблица снова в деле")
	END ShrinkScenario;

	PROCEDURE TestShrinkMidConnection*;
	BEGIN ShrinkScenario
	END TestShrinkMidConnection;

	PROCEDURE TestHeaderBytes*;
		(* 100 одинаковых запросов: при таблице 4096 блоки заголовков втрое короче, чем без таблицы *)
		VAR without, with: INTEGER;
	BEGIN
		TableRun(0, 100); without := hbSum;
		UnitAssert.EqualInt(100, okN, "без таблицы: 100 ответов");
		TableRun(4096, 100); with := hbSum;
		UnitAssert.EqualInt(100, okN, "с таблицей: 100 ответов");
		UnitAssert.True(with * 3 < without, "с таблицей втрое короче")
	END TestHeaderBytes;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebH2Client.mutations := {m};
		sc;
		WebH2Client.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	PROCEDURE TestMutNoPeerLimit*;
		(* порча: клиент не слушает SETTINGS_HEADER_TABLE_SIZE — строгий сервер рвёт соединение *)
	BEGIN
		UnitAssert.True(Red(WebH2Client.mutNoPeerLimit, SmallScenario), "малый предел — ловится");
		IF c # NIL THEN c.Close; c := NIL END;
		srv.CloseAll; Pump(20); NewSrv(TRUE);
		UnitAssert.True(Red(WebH2Client.mutNoPeerLimit, ShrinkScenario), "уменьшение на ходу — ловится")
	END TestMutNoPeerLimit;

	PROCEDURE TestRefused*;
	BEGIN
		IF ~RunOp(opRefused, 5000) THEN UnitAssert.Fail("не завершён"); RETURN END;
		UnitAssert.EqualInt(WebH2Client.errConnect, err, "отказ соединения")
	END TestRefused;

END Web_devH2Cli.

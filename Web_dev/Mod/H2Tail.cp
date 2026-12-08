MODULE Web_devH2Tail;
(** Хвосты HTTP/2 (ADR 0114, 0118) по сырому TCP: h2c по приглашению клиента и по Upgrade, WebSocket поверх HTTP/2 (RFC 8441,
	расширенный CONNECT), промежуточные ответы 1xx, заключительные поля ответа и запроса, приоритеты (RFC 9218), динамическая
	таблица HPACK в кодировщике, обратное давление туннеля, двухфазный GOAWAY при Stop. Клиент кадров — Web_devH2Client. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, WebHttp, WebServer, WebH2, WebWs, WebWsDeflate, WebWsServer,
		WebDeflate, H := Web_devH2Client, UnitAssert;

	CONST
		bigLen = 1000000;
		crlf = 0DX + 0AX;
		connectWs = ":method=CONNECT|:protocol=websocket|:scheme=https|:path=/ws|:authority=h2.test|origin=https://h2.test";

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;
		Gen = POINTER TO RECORD (WebServer.Source) pos: INTEGER END;
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;
		Timer = POINTER TO RECORD (Services.Action) END;	(* «таймер»: отвечает отложенным потокам вне разбора кадров *)

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		cli: CommStreams.Stream;
		deferred: ARRAY 4 OF WebServer.Conn;
		ndeferred: INTEGER;
		raw: ARRAY 8192 OF BYTE;
		rawLen: INTEGER;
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

	PROCEDURE (g: Gen) Fill (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
		VAR i: INTEGER;
	BEGIN
		n := max; IF n > bigLen - g.pos THEN n := bigLen - g.pos END;
		FOR i := 0 TO n - 1 DO x[beg + i] := S.VAL(BYTE, (g.pos + i) MOD 251) END;
		INC(g.pos, n); eof := g.pos >= bigLen
	END Fill;

	PROCEDURE ReplyBig (c: WebServer.Conn);
		VAR g: Gen;
	BEGIN
		NEW(g); g.pos := 0; c.ReplySource(200, "application/octet-stream", bigLen, g)
	END ReplyBig;

	PROCEDURE (t: Timer) Do;
		(* ответы всем отложенным потокам по порядку, из главного цикла (как таймер, DoLater или Post) *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO ndeferred - 1 DO ReplyBig(deferred[i]) END
	END Do;

	PROCEDURE (h: Hd) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work; b: ARRAY 8 OF BYTE; g: Gen; v, v0: ARRAY 64 OF SHORTCHAR; n: INTEGER;
	BEGIN
		w := c.w;
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello h2")
		ELSIF c.PathIs("/echo") THEN
			IF w.bodyLen = 0 THEN c.ReplyStr(200, "text/plain", "empty")
			ELSE c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
		ELSIF c.PathIs("/big") THEN
			NEW(g); g.pos := 0; c.ReplySource(200, "application/octet-stream", bigLen, g)
		ELSIF c.PathIs("/kick") THEN
			(* ответ первому отложенному потоку из обработчика другого потока, при разборе кадров *)
			IF ndeferred > 0 THEN ReplyBig(deferred[0]) END;
			c.ReplyStr(200, "text/plain", "kicked")
		ELSIF c.PathIs("/later") THEN
			IF ndeferred < LEN(deferred) THEN deferred[ndeferred] := c; INC(ndeferred) END;
			c.Defer
		ELSIF c.PathIs("/trail") THEN
			c.BeginStream(200, "text/plain", NIL);
			b[0] := 97; b[1] := 98; b[2] := 99; c.StreamWrite(b, 0, 3);
			c.AddTrailer("X-Sum", "3"); c.AddTrailer("X-Done", "yes");
			c.StreamEnd
		ELSIF c.PathIs("/rt") THEN
			(* заключительные поля запроса: значение X-Checksum и длина тела (цифрой) *)
			IF c.RequestTrailer("X-Checksum", v) THEN
				n := LEN(v$); v[n] := ":"; v[n + 1] := SHORT(CHR(48 + w.bodyLen MOD 10)); v[n + 2] := 0X;
				c.ReplyStr(200, "text/plain", v)
			ELSE c.ReplyStr(200, "text/plain", "none") END
		ELSIF c.PathIs("/rt2") THEN
			(* какие из запрещённых и обычных заключительных полей видны обработчику *)
			v := "cl=0 host=0 auth=0 sum=0";
			IF c.RequestTrailer("content-length", v0) THEN v[3] := "1" END;
			IF c.RequestTrailer("host", v0) THEN v[10] := "1" END;
			IF c.RequestTrailer("authorization", v0) THEN v[17] := "1" END;
			IF c.RequestTrailer("x-checksum", v0) THEN v[23] := "1" END;
			c.ReplyStr(200, "text/plain", v)
		ELSIF c.PathIs("/early") THEN
			c.AddHeader("Link", "</style.css>; rel=preload");
			c.Interim(103);
			c.ReplyStr(200, "text/plain", "final")
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE Must (cond: BOOLEAN; IN m: ARRAY OF CHAR): BOOLEAN;
		(* проверка с досрочным выходом из теста: в отчёте остаётся причина, а не последняя из цепочки провалов *)
	BEGIN
		UnitAssert.True(cond, m);
		RETURN cond
	END Must;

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

	PROCEDURE NewSrv (upgrade, prior: BOOLEAN);
		VAR h: Hd; l: Echo;
	BEGIN
		srv := WebServer.NewServer(); NEW(h); NEW(l);
		ep := WebWsServer.NewEndpoint(l);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.Handle("/ws", {1}, TRUE, ep);
		srv.SetLimits(1000, 8192, 16384, 300000);
		WebH2.Install(srv);
		WebH2.EnableH2c(srv, upgrade, prior);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель")
	END NewSrv;

	PROCEDURE Setup*;
	BEGIN
		NewSrv(TRUE, TRUE);
		H.idle := Pump; ndeferred := 0; cli := NIL; rawLen := 0; opened := 0; closedN := 0; lastCode := 0
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL; ep := NIL
	END Teardown;

	PROCEDURE Reconfig (upgrade, prior: BOOLEAN);
		(* другой набор h2c на новом порту *)
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20);
		NewSrv(upgrade, prior)
	END Reconfig;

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

	PROCEDURE RecvRaw (ms: INTEGER);
		(* читать ответ HTTP/1.1 до закрытия или срока *)
		VAR t0: LONGINT; n: INTEGER;
	BEGIN
		t0 := Kernel.Time(); rawLen := 0;
		WHILE (Kernel.Time() - t0 < ms) & (rawLen < LEN(raw) - 1) DO
			Pump(2);
			cli.ReadBytes(raw, rawLen, LEN(raw) - rawLen, n);
			IF n > 0 THEN INC(rawLen, n) END;
			IF (n = 0) & ~cli.IsConnected() THEN RETURN END
		END
	END RecvRaw;

	PROCEDURE HasRaw (IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		(* ответ содержит s *)
		VAR i, j, m: INTEGER;
	BEGIN
		m := 0; WHILE s[m] # 0X DO INC(m) END;
		FOR i := 0 TO rawLen - m DO
			j := 0; WHILE (j < m) & (raw[i + j] MOD 256 = ORD(s[j])) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END HasRaw;

	PROCEDURE Start (): BOOLEAN;
		(* приглашение клиента h2c, SETTINGS сервера и подтверждение наших получены *)
	BEGIN
		IF ~Connect() THEN RETURN FALSE END;
		H.Open(cli, TRUE);
		RETURN H.UntilCond(1, 3000) & H.UntilCond(2, 3000)
	END Start;

	PROCEDURE Hdr (sid: INTEGER; IN name: ARRAY OF CHAR): BOOLEAN;
		VAR i, j, m, n: INTEGER; idx: INTEGER;
	BEGIN
		idx := (sid - 1) DIV 2; m := LEN(name$); n := LEN(H.hdrs[idx]$);
		FOR i := 0 TO n - m DO
			j := 0; WHILE (j < m) & (H.hdrs[idx][i + j] = name[j]) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Hdr;

	(* --- h2c по приглашению клиента ---------------------------------------------------------------------- *)

	PROCEDURE TestPriorKnowledge*;
		VAR b: ARRAY 100 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "приглашение h2c без TLS, SETTINGS, подтверждение");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(200, H.status[0], "200");
		H.Body(1, b); UnitAssert.EqualStr("Hello h2", b, "тело");
		H.Request(3, "GET", "/nothing", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "второй поток");
		UnitAssert.EqualInt(404, H.status[1], "404")
	END TestPriorKnowledge;

	PROCEDURE TestPriorSplit*;
		(* приглашение приходит кусками: сервер ждёт остальное, а не отвечает ошибкой HTTP/1.1 *)
		VAR pre: ARRAY 32 OF BYTE; t: ARRAY 25 OF SHORTCHAR; i, w: INTEGER; b: ARRAY 40 OF CHAR;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		H.Open(cli, FALSE);
		t := "PRI * HTTP/2.0" + 0DX + 0AX + 0DX + 0AX + "SM" + 0DX + 0AX + 0DX + 0AX;
		FOR i := 0 TO 23 DO pre[i] := S.VAL(BYTE, ORD(t[i])) END;
		cli.WriteBytes(pre, 0, 7, w);
		Pump(60);
		UnitAssert.True(cli.IsConnected(), "ждёт остаток приглашения");
		cli.WriteBytes(pre, 7, 5, w); Pump(30);
		cli.WriteBytes(pre, 12, 12, w);
		H.Settings(4, 65535);
		UnitAssert.True(H.UntilCond(1, 3000), "SETTINGS сервера");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		H.Body(1, b); UnitAssert.EqualStr("Hello h2", b, "тело")
	END TestPriorSplit;

	PROCEDURE TestPriorOff*;
		(* приглашение при выключенном prior — не h2: ответ HTTP/1.1 с ошибкой, кадров нет *)
		VAR pre: ARRAY 32 OF BYTE; t: ARRAY 25 OF SHORTCHAR; i, w: INTEGER;
	BEGIN
		Reconfig(TRUE, FALSE);
		UnitAssert.True(Connect(), "клиент");
		t := "PRI * HTTP/2.0" + 0DX + 0AX + 0DX + 0AX + "SM" + 0DX + 0AX + 0DX + 0AX;
		FOR i := 0 TO 23 DO pre[i] := S.VAL(BYTE, ORD(t[i])) END;
		cli.WriteBytes(pre, 0, 24, w);
		RecvRaw(500);
		UnitAssert.True(HasRaw("HTTP/1.1 "), "ответ HTTP/1.1")
	END TestPriorOff;

	PROCEDURE TestHttp1Untouched*;
		(* обычный HTTP/1.1 на том же порту работает при включённом h2c *)
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		SendStr("GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close" + crlf + crlf);
		RecvRaw(1000);
		UnitAssert.True(HasRaw("HTTP/1.1 200 OK"), "200");
		UnitAssert.True(HasRaw("Hello h2"), "тело")
	END TestHttp1Untouched;

	(* --- h2c по Upgrade --------------------------------------------------------------------------------- *)

	PROCEDURE Upgrade (IN request: ARRAY OF SHORTCHAR): BOOLEAN;
		(* запрос Upgrade отправлен; ждём 101, шлём приглашение клиента, ждём SETTINGS сервера и подтверждение наших *)
	BEGIN
		IF ~Connect() THEN RETURN FALSE END;
		SendStr(request);
		IF ~H.OpenUpgrade(cli) THEN UnitAssert.Fail("нет ответа 101"); RETURN FALSE END;
		IF ~H.UntilCond(1, 3000) THEN UnitAssert.Fail("нет SETTINGS сервера"); RETURN FALSE END;
		IF ~H.UntilCond(2, 3000) THEN UnitAssert.Fail("нет подтверждения SETTINGS"); RETURN FALSE END;
		RETURN TRUE
	END Upgrade;

	PROCEDURE TestUpgrade*;
		VAR b: ARRAY 100 OF CHAR;
	BEGIN
		IF ~Upgrade("GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: Upgrade, HTTP2-Settings" + crlf
			+ "Upgrade: h2c" + crlf + "HTTP2-Settings: AAQAAP__" + crlf + crlf) THEN RETURN END;
		UnitAssert.True(H.head101 = "HTTP/1.1 101 Switching Protocols" + crlf + "Connection: Upgrade" + crlf + "Upgrade: h2c", "ответ 101");
		UnitAssert.True(H.Until(1, 3000), "ответ на запрос Upgrade — поток 1");
		UnitAssert.EqualInt(200, H.status[0], "200");
		H.Body(1, b); UnitAssert.EqualStr("Hello h2", b, "тело");
		UnitAssert.True(~Hdr(1, "upgrade") & ~Hdr(1, "connection"), "полей соединения нет");
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "второй поток после перехода");
		UnitAssert.EqualInt(200, H.status[1], "200");
		Pump(20);
		UnitAssert.EqualInt(1, srv.conns, "виртуальные соединения закрыты")
	END TestUpgrade;

	PROCEDURE TestUpgradePost*;
		VAR b: ARRAY 100 OF CHAR;
	BEGIN
		IF ~Upgrade("POST /echo HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Length: 5" + crlf
			+ "Connection: Upgrade, HTTP2-Settings" + crlf + "Upgrade: h2c" + crlf + "HTTP2-Settings: AAQAAP__" + crlf + crlf
			+ "abcde") THEN RETURN END;
		UnitAssert.True(H.Until(1, 3000), "ответ");
		H.Body(1, b); UnitAssert.EqualStr("abcde", b, "тело запроса дошло потоку 1")
	END TestUpgradePost;

	PROCEDURE TestUpgradeSettings*;
		(* INITIAL_WINDOW_SIZE из HTTP2-Settings (1000) действует на поток 1 *)
	BEGIN
		IF ~Upgrade("GET /big HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: Upgrade, HTTP2-Settings" + crlf
			+ "Upgrade: h2c" + crlf + "HTTP2-Settings: AAQAAAPo" + crlf + crlf) THEN RETURN END;
		H.auto := FALSE;
		H.Wait(300);
		UnitAssert.EqualInt(1000, H.bodyLen[0], "ровно окно из HTTP2-Settings");
		UnitAssert.True(~H.ended[0], "ответ не закончен");
		H.WindowUpdate(1, 2000000000); H.WindowUpdate(0, 2000000000);
		UnitAssert.True(H.Until(1, 15000), "после обновления идёт целиком");
		UnitAssert.EqualInt(bigLen, H.bodyLen[0], "вся длина")
	END TestUpgradeSettings;

	PROCEDURE UpgradeIgnored (IN request: ARRAY OF SHORTCHAR; IN m: ARRAY OF CHAR);
		(* сервер не переходит на h2c: обычный ответ HTTP/1.1 *)
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		UnitAssert.True(Connect(), "клиент");
		SendStr(request);
		RecvRaw(800);
		UnitAssert.True(HasRaw("HTTP/1.1 200 OK"), m);
		UnitAssert.True(~HasRaw("101"), m)
	END UpgradeIgnored;

	PROCEDURE TestUpgradeIgnored*;
	BEGIN
		(* без HTTP2-Settings; с настройками неверной длины; два HTTP2-Settings; без токена в Connection; не h2c *)
		UpgradeIgnored("GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close, Upgrade" + crlf + "Upgrade: h2c" + crlf + crlf,
			"без HTTP2-Settings");
		UpgradeIgnored("GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close, Upgrade, HTTP2-Settings" + crlf
			+ "Upgrade: h2c" + crlf + "HTTP2-Settings: AAQAA" + crlf + crlf, "настройки не кратны 6");
		UpgradeIgnored("GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close, Upgrade, HTTP2-Settings" + crlf
			+ "Upgrade: h2c" + crlf + "HTTP2-Settings: AAQAAP__" + crlf + "HTTP2-Settings: AAQAAP__" + crlf + crlf, "два HTTP2-Settings");
		UpgradeIgnored("GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close, HTTP2-Settings" + crlf
			+ "Upgrade: h2c" + crlf + "HTTP2-Settings: AAQAAP__" + crlf + crlf, "Connection без upgrade");
		UpgradeIgnored("GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close, Upgrade, HTTP2-Settings" + crlf
			+ "Upgrade: websocket" + crlf + "HTTP2-Settings: AAQAAP__" + crlf + crlf, "Upgrade не h2c")
	END TestUpgradeIgnored;

	PROCEDURE TestUpgradeOff*;
		(* upgrade выключен: запрос идёт обработчиком по HTTP/1.1 *)
	BEGIN
		Reconfig(FALSE, TRUE);
		UpgradeIgnored("GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close, Upgrade, HTTP2-Settings" + crlf
			+ "Upgrade: h2c" + crlf + "HTTP2-Settings: AAQAAP__" + crlf + crlf, "upgrade выключен")
	END TestUpgradeOff;

	(* --- WebSocket поверх HTTP/2 (RFC 8441) ------------------------------------------------------------- *)

	PROCEDURE UntilStatus (idx, ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (H.status[idx] = 0) & (H.rst[idx] < 0) & (Kernel.Time() - t0 < ms) DO H.Wait(2) END;
		RETURN H.status[idx] # 0
	END UntilStatus;

	PROCEDURE Masked (VAR b: ARRAY OF BYTE; fin: BOOLEAN; op: INTEGER; IN pl: ARRAY OF BYTE; n: INTEGER): INTEGER;
		(* кадр WebSocket клиента, маска 1,2,3,4 *)
		VAR pos, i, h: INTEGER;
	BEGIN
		pos := 0;
		h := WebWs.PutHeader(b, pos, fin, op, n, TRUE, 01020304H);
		FOR i := 0 TO n - 1 DO b[pos + i] := pl[i] END;
		WebWs.Unmask(b, pos - 4, pos, n);
		RETURN pos + n
	END Masked;

	PROCEDURE SendWs (op: INTEGER; IN s: ARRAY OF SHORTCHAR);
		VAR p, f: ARRAY 256 OF BYTE; n, m: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO p[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		m := Masked(f, TRUE, op, p, n);
		H.Frame(0, 0, 1, f, m)
	END SendWs;

	PROCEDURE OpenWs (): BOOLEAN;
		(* h2c, расширенный CONNECT на /ws, ответ 200 без конца потока *)
	BEGIN
		IF ~Start() THEN RETURN FALSE END;
		IF H.connectProto # 1 THEN RETURN FALSE END;
		H.Custom(1, connectWs + "|sec-websocket-version=13", FALSE);
		RETURN UntilStatus(0, 3000)
	END OpenWs;

	PROCEDURE SendWsClose;
		VAR p, f: ARRAY 8 OF BYTE; m: INTEGER;
	BEGIN
		p[0] := 3; p[1] := -24;
		m := Masked(f, TRUE, WebWs.opClose, p, 2);
		H.Frame(0, 0, 1, f, m)
	END SendWsClose;

	PROCEDURE TestWsOverH2*;
	BEGIN
		UnitAssert.True(Start(), "старт");
		UnitAssert.EqualInt(1, H.connectProto, "SETTINGS_ENABLE_CONNECT_PROTOCOL = 1");
		H.Custom(1, connectWs + "|sec-websocket-version=13", FALSE);
		UnitAssert.True(UntilStatus(0, 3000), "ответ на CONNECT");
		UnitAssert.EqualInt(200, H.status[0], "200 вместо 101");
		UnitAssert.True(~H.headersEndStream[0] & ~H.ended[0], "поток открыт");
		UnitAssert.True(~Hdr(1, "sec-websocket-accept") & ~Hdr(1, "upgrade") & ~Hdr(1, "connection"), "полей рукопожатия HTTP/1.1 нет");
		(* эхо текста *)
		SendWs(WebWs.opText, "hello");
		UnitAssert.True(H.UntilData(1, 7, 3000), "эхо");
		UnitAssert.True((H.bodies[0] MOD 256 = 129) & (H.bodies[1] = 5) & (H.bodies[2] = 104) & (H.bodies[6] = 111), "кадр text «hello»");
		UnitAssert.EqualInt(1, opened, "слушатель открыт");
		(* ping — pong *)
		SendWs(WebWs.opPing, "p");
		UnitAssert.True(H.UntilData(1, 10, 3000), "pong");
		UnitAssert.True((H.bodies[7] MOD 256 = 138) & (H.bodies[8] = 1) & (H.bodies[9] = 112), "pong с тем же телом");
		(* закрытие: Close с кодом 1000, сервер отвечает и заканчивает поток *)
		SendWsClose;
		UnitAssert.True(H.Until(1, 3000), "сервер закончил поток");
		UnitAssert.True((H.bodies[10] MOD 256 = 136) & (H.bodies[11] = 2) & (H.bodies[12] = 3) & (H.bodies[13] MOD 256 = 232), "кадр Close 1000");
		Pump(50);
		UnitAssert.EqualInt(1, closedN, "слушатель закрыт");
		UnitAssert.EqualInt(1000, lastCode, "код закрытия");
		UnitAssert.EqualInt(1, srv.conns, "виртуальное соединение закрыто")
	END TestWsOverH2;

	PROCEDURE TestWsDeflateOverH2*;
		(* permessage-deflate по расширенному CONNECT (RFC 8441, RFC 7692): согласование идёт заголовками потока, сжатое
		   сообщение с RSV1 в DATA, сжатое эхо, сжатая нагрузка вдвое короче и распаковывается *)
		VAR c: WebWsDeflate.Codec; o, p: WebWsDeflate.Params; m: ARRAY 700 OF BYTE; f: POINTER TO ARRAY OF BYTE;
			k, i, hl, op, ma: INTEGER; fin, comp: BOOLEAN; pl: LONGINT; t0: LONGINT; r: INTEGER;
	BEGIN
		ep.SetDeflate(6, 64, TRUE);
		UnitAssert.True(Start(), "старт");
		H.Custom(1, connectWs + "|sec-websocket-version=13|sec-websocket-extensions=permessage-deflate; client_max_window_bits", FALSE);
		UnitAssert.True(UntilStatus(0, 3000), "ответ на CONNECT");
		UnitAssert.EqualInt(200, H.status[0], "200");
		UnitAssert.True(Hdr(1, "sec-websocket-extensions: permessage-deflate"), "расширение принято в ответе потока");
		o.on := TRUE; o.sNoCtx := FALSE; o.cNoCtx := FALSE; o.sBits := 0; o.cBits := 0;
		p := o; p.sBits := 15; p.cBits := 15;
		c := WebWsDeflate.NewCodec(p, FALSE, 6, NIL);
		FOR i := 0 TO 699 DO m[i] := S.VAL(BYTE, 97 + (i * i DIV 5) MOD 11) END;
		c.Pack(m, 0, 700);
		NEW(f, c.outLen + 16);
		k := Masked(f^, TRUE, WebWs.opText + WebWs.rsv1, c.enc.out^, c.outLen);
		H.Frame(0, 0, 1, f^, k);
		t0 := Kernel.Time(); r := WebWs.need;
		LOOP
			H.Wait(2);
			r := WebWs.ParseHeaderX(H.bodies^, 0, H.bodyLen[0], 100000, FALSE, TRUE, fin, op, hl, pl, ma, comp);
			IF (r # WebWs.need) & ((r # WebWs.ok) OR (H.bodyLen[0] >= hl + SHORT(pl))) THEN EXIT END;
			IF Kernel.Time() - t0 > 3000 THEN EXIT END
		END;
		UnitAssert.EqualInt(WebWs.ok, r, "кадр ответа");
		UnitAssert.True(comp & (op = WebWs.opText) & fin, "сжатое эхо с RSV1");
		UnitAssert.True(pl < 200, "нагрузка сжата");
		UnitAssert.EqualInt(WebDeflate.ok, c.Unpack(H.bodies^, hl, SHORT(pl), 100000), "распаковка");
		UnitAssert.EqualInt(700, c.dec.outEnd - c.dec.outBeg, "длина");
		k := 0;
		FOR i := 0 TO 699 DO IF c.dec.out[c.dec.outBeg + i] # m[i] THEN INC(k) END END;
		UnitAssert.EqualInt(0, k, "данные совпали");
		SendWsClose
	END TestWsDeflateOverH2;

	PROCEDURE TestWsSplitFrame*;
		(* кадр WebSocket приходит двумя DATA: заголовок и нагрузка отдельно *)
		VAR p, f, g: ARRAY 32 OF BYTE; n, m: INTEGER; s: ARRAY 8 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(OpenWs(), "туннель");
		s := "split";
		FOR n := 0 TO 4 DO p[n] := S.VAL(BYTE, ORD(s[n])) END;
		m := Masked(f, TRUE, WebWs.opText, p, 5);
		FOR n := 3 TO m - 1 DO g[n - 3] := f[n] END;
		H.Frame(0, 0, 1, f, 3);
		H.Wait(30);
		H.Frame(0, 0, 1, g, m - 3);
		UnitAssert.True(H.UntilData(1, 7, 3000), "эхо склеенного кадра");
		UnitAssert.True((H.bodies[2] = 115) & (H.bodies[6] = 116), "содержимое")
	END TestWsSplitFrame;

	PROCEDURE TestWsBig*;
		(* сообщение 100 КБ в обе стороны: окна потока и соединения *)
		VAR d: ARRAY 100000 OF BYTE; f: ARRAY 16 OF BYTE; i, pos, h: INTEGER; ok: BOOLEAN;
	BEGIN
		UnitAssert.True(OpenWs(), "туннель");
		FOR i := 0 TO 99999 DO d[i] := S.VAL(BYTE, (i * 13) MOD 251) END;
		(* заголовок кадра отдельно, нагрузка замаскирована *)
		pos := 0;
		h := WebWs.PutHeader(f, pos, TRUE, WebWs.opBin, 100000, TRUE, 01020304H);
		FOR i := 0 TO 99999 DO d[i] := S.VAL(BYTE, S.VAL(INTEGER, S.VAL(SET, d[i] MOD 256) / S.VAL(SET, i MOD 4 + 1)) MOD 256) END;	(* маска 1,2,3,4 *)
		H.Frame(0, 0, 1, f, pos);
		ok := H.SendBody(1, d, 100000, FALSE);
		UnitAssert.True(ok, "тело отправлено с учётом окон");
		UnitAssert.True(H.UntilData(1, 100010, 8000), "эхо целиком");
		FOR i := 0 TO 99999 DO
			IF H.bodies[10 + i] # S.VAL(BYTE, (i * 13) MOD 251) THEN UnitAssert.Fail("эхо отличается"); RETURN END	(* заголовок кадра — 10 байт *)
		END;
		UnitAssert.Checked
	END TestWsBig;

	PROCEDURE TestWsClientEnds*;
		(* клиент закончил поток (END_STREAM) без Close: туннель закрывается, слушатель получает закрытие *)
		VAR e: ARRAY 1 OF BYTE;
	BEGIN
		UnitAssert.True(OpenWs(), "туннель");
		H.Frame(0, 1, 1, e, 0);
		UnitAssert.True(H.Until(1, 3000), "сервер закончил поток в ответ");
		Pump(50);
		UnitAssert.EqualInt(1, closedN, "слушатель закрыт");
		UnitAssert.EqualInt(1006, lastCode, "оборвалось без Close")
	END TestWsClientEnds;

	PROCEDURE TestWsRstCancel*;
		(* RST_STREAM клиента закрывает туннель *)
	BEGIN
		UnitAssert.True(OpenWs(), "туннель");
		H.Rst(1, WebH2.eCancel);
		Pump(80);
		UnitAssert.EqualInt(1, closedN, "слушатель закрыт");
		UnitAssert.EqualInt(1, srv.conns, "виртуальное соединение закрыто")
	END TestWsRstCancel;

	PROCEDURE TestWsRejects*;
		VAR b: ARRAY 40 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		(* обычный CONNECT (без :protocol) не поддержан *)
		H.Custom(1, ":method=CONNECT|:scheme=https|:path=/ws|:authority=h2.test", FALSE);
		UnitAssert.True(H.UntilRst(1, 2000), "сброс");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[0], "CONNECT без :protocol");
		(* :protocol при другом методе *)
		H.Custom(3, ":method=GET|:protocol=websocket|:scheme=https|:path=/ws|:authority=h2.test", TRUE);
		UnitAssert.True(H.UntilRst(3, 2000), "сброс");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[1], ":protocol у GET");
		(* неизвестный протокол — 501 *)
		H.Custom(5, ":method=CONNECT|:protocol=foo|:scheme=https|:path=/ws|:authority=h2.test", FALSE);
		UnitAssert.True(UntilStatus(2, 2000), "ответ");
		UnitAssert.EqualInt(501, H.status[2], "501 на чужой протокол");
		(* туннель с END_STREAM на HEADERS *)
		H.Custom(7, connectWs + "|sec-websocket-version=13", TRUE);
		UnitAssert.True(H.UntilRst(7, 2000), "сброс");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[3], "CONNECT с END_STREAM");
		(* без версии WebSocket — отказ обработчика (426), поток закрыт сбросом NO_ERROR *)
		H.Custom(9, connectWs, FALSE);
		UnitAssert.True(UntilStatus(4, 2000), "ответ");
		UnitAssert.EqualInt(426, H.status[4], "426 без sec-websocket-version");
		UnitAssert.True(H.UntilRst(9, 2000), "сброс после ответа");
		UnitAssert.EqualInt(WebH2.eNone, H.rst[4], "NO_ERROR: ответ дан раньше конца запроса");
		(* маршрут не WebSocket: обычный ответ обработчика *)
		H.Custom(11, ":method=CONNECT|:protocol=websocket|:scheme=https|:path=/hello|:authority=h2.test|sec-websocket-version=13", FALSE);
		UnitAssert.True(UntilStatus(5, 2000), "ответ");
		UnitAssert.EqualInt(200, H.status[5], "обработчик ответил как на GET");
		H.Body(11, b); UnitAssert.EqualStr("Hello h2", b, "тело");
		(* соединение живо *)
		H.Request(13, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(13, 3000), "соединение живо");
		UnitAssert.EqualInt(200, H.status[6], "200")
	END TestWsRejects;

	(* --- заключительные поля и 1xx ------------------------------------------------------------------------ *)

	PROCEDURE TestTrailersH2*;
		VAR b: ARRAY 20 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/trail", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(200, H.status[0], "200");
		H.Body(1, b); UnitAssert.EqualStr("abc", b, "тело");
		UnitAssert.True(H.trailers[0] = "x-sum: 3|x-done: yes", "заключительные поля");
		UnitAssert.True(H.headersEndStream[0], "конец потока на заключительных HEADERS");
		UnitAssert.True(~Hdr(1, "x-sum"), "в заголовках ответа их нет")
	END TestTrailersH2;

	PROCEDURE TestTrailersHttp1*;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		SendStr("GET /trail HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close" + crlf + crlf);
		RecvRaw(1000);
		UnitAssert.True(HasRaw("3" + crlf + "abc" + crlf + "0" + crlf + "X-Sum: 3" + crlf + "X-Done: yes" + crlf + crlf),
			"chunked с полями после нулевого куска")
	END TestTrailersHttp1;

	PROCEDURE TestInterimH2*;
		VAR b: ARRAY 20 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/early", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(1, H.interim[0], "один промежуточный ответ");
		UnitAssert.EqualInt(103, H.interimStatus[0], "103");
		UnitAssert.EqualInt(200, H.status[0], "окончательный 200");
		H.Body(1, b); UnitAssert.EqualStr("final", b, "тело");
		UnitAssert.True(~Hdr(1, "link"), "поля 1xx не попали в окончательный ответ");
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "поток после 1xx живёт");
		UnitAssert.EqualInt(0, H.interim[1], "у обычного ответа 1xx нет")
	END TestInterimH2;

	PROCEDURE TestInterimHttp1*;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		SendStr("GET /early HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close" + crlf + crlf);
		RecvRaw(1000);
		UnitAssert.True(HasRaw("HTTP/1.1 103 Early Hints" + crlf + "Link: </style.css>; rel=preload" + crlf + crlf + "HTTP/1.1 200 OK"),
			"103 с полем, потом 200");
		UnitAssert.True(HasRaw("final"), "тело")
	END TestInterimHttp1;

	PROCEDURE TestInterimHttp10*;
		(* HTTP/1.0 промежуточных ответов не получает *)
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		SendStr("GET /early HTTP/1.0" + crlf + crlf);
		RecvRaw(1000);
		UnitAssert.True(~HasRaw("103"), "без 103");
		UnitAssert.True(HasRaw("HTTP/1.1 200 OK"), "200")
	END TestInterimHttp10;

	(* --- GOAWAY при остановке: две фазы (ADR 0118) -------------------------------------------------------- *)

	PROCEDURE TestGoAwayIdle*;
		(* первый GOAWAY — предупреждение (последний номер 2^31-1) и PING; после PING-ACK — второй с настоящим номером *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		srv.Stop;
		UnitAssert.True(H.UntilGoaways(2, 3000), "два GOAWAY");
		UnitAssert.EqualInt(7FFFFFFFH, H.goLast[0], "первый: предупреждение");
		UnitAssert.EqualInt(1, H.goLast[1], "второй: последний обслуженный поток");
		UnitAssert.EqualInt(WebH2.eNone, H.goaway, "NO_ERROR");
		UnitAssert.EqualInt(1, H.serverPings, "PING между ними");
		UnitAssert.True(H.Closed(3000), "соединение закрыто после второго GOAWAY")
	END TestGoAwayIdle;

	PROCEDURE TestGoAwayLateStream*;
		(* пока PING-ACK не пришёл, новый поток принимается и входит в итоговый номер *)
		VAR b: ARRAY 20 OF CHAR;
	BEGIN
		H.autoPing := FALSE;
		IF ~Must(Start(), "старт") THEN RETURN END;
		H.autoPing := FALSE;
		srv.Stop;
		IF ~Must(H.UntilGoaways(1, 3000), "первый GOAWAY") THEN RETURN END;
		UnitAssert.EqualInt(7FFFFFFFH, H.goLast[0], "предупреждение");
		IF ~Must(H.UntilCond(0, 100), "") THEN RETURN END;
		H.Wait(100);
		UnitAssert.EqualInt(1, H.nGoaway, "второго GOAWAY нет, пока нет PING-ACK");
		UnitAssert.EqualInt(1, H.serverPings, "PING послан");
		H.Request(1, "GET", "/hello", "", TRUE);
		H.Wait(200);
		UnitAssert.True(H.ended[0], "поток, открытый после предупреждения, обслужен");
		UnitAssert.EqualInt(200, H.status[0], "200");
		H.Body(1, b); UnitAssert.EqualStr("Hello h2", b, "тело");
		H.PingAckLast;
		IF ~Must(H.UntilGoaways(2, 3000), "второй GOAWAY") THEN RETURN END;
		UnitAssert.EqualInt(1, H.goLast[1], "в итоговом номере поток 1");
		UnitAssert.True(H.Closed(3000), "закрыто")
	END TestGoAwayLateStream;

	PROCEDURE TestGoAwayNoAck*;
		(* собеседник не отвечает на PING: соединение закрывается по сроку ожидания, а не висит *)
	BEGIN
		H.autoPing := FALSE;
		srv.SetTimeouts(30000, 400);
		IF ~Must(Start(), "старт") THEN RETURN END;
		H.autoPing := FALSE;
		srv.Stop;
		IF ~Must(H.UntilGoaways(1, 3000), "первый GOAWAY") THEN RETURN END;
		UnitAssert.True(H.Closed(3000), "закрыто по сроку")
	END TestGoAwayNoAck;

	PROCEDURE TestGoAwayBusy*;
		(* поток в работе доделывается, новые после итогового GOAWAY отвергаются, потом соединение закрывается *)
		VAR b: ARRAY 20 OF CHAR;
	BEGIN
		IF ~Must(Start(), "старт") THEN RETURN END;
		H.Request(1, "GET", "/later", "", TRUE);
		H.Wait(100);
		IF ~Must(ndeferred = 1, "запрос отложен") THEN RETURN END;
		srv.Stop;
		IF ~Must(H.UntilGoaways(2, 3000), "два GOAWAY") THEN RETURN END;
		IF ~Must(H.goaway = WebH2.eNone, "GOAWAY: NO_ERROR") THEN RETURN END;
		IF ~Must(H.goLast[1] = 1, "поток 1 будет обслужен") THEN RETURN END;
		H.Request(3, "GET", "/hello", "", TRUE);
		H.Wait(200);	(* UntilRst после GOAWAY не ждёт *)
		IF ~Must(H.rst[1] >= 0, "новый поток отвергнут") THEN RETURN END;
		UnitAssert.EqualInt(WebH2.eRefused, H.rst[1], "REFUSED_STREAM");
		deferred[0].ReplyStr(200, "text/plain", "late");
		IF ~Must(H.UntilData(1, 4, 3000), "начатый поток доделан") THEN RETURN END;	(* Until после GOAWAY не ждёт *)
		H.Wait(50);
		UnitAssert.True(H.ended[0], "поток закончен");
		H.Body(1, b); UnitAssert.EqualStr("late", b, "тело");
		UnitAssert.True(H.Closed(3000), "после него соединение закрыто")
	END TestGoAwayBusy;

	(* --- приоритеты (RFC 9218) ------------------------------------------------------------------------------ *)

	PROCEDURE Bytes (IN s: ARRAY OF CHAR; VAR b: ARRAY OF BYTE): INTEGER;
		VAR n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		RETURN n
	END Bytes;

	PROCEDURE Pri (IN v: ARRAY OF CHAR; urg: INTEGER; incr, ok: BOOLEAN);
		VAR b: ARRAY 64 OF BYTE; n, u: INTEGER; i, res: BOOLEAN;
	BEGIN
		n := Bytes(v, b);
		res := WebH2.ParsePriority(b, 0, n, u, i);
		UnitAssert.True(res = ok, v);
		UnitAssert.EqualInt(urg, u, v);
		UnitAssert.True(i = incr, v)
	END Pri;

	PROCEDURE TestPriorityParse*;
	BEGIN
		Pri("", 3, FALSE, TRUE);
		Pri("u=5", 5, FALSE, TRUE);
		Pri("u=0, i", 0, TRUE, TRUE);
		Pri("i", 3, TRUE, TRUE);
		Pri("i=?0, u=2", 2, FALSE, TRUE);
		Pri("i=?1", 3, TRUE, TRUE);
		Pri("  u=4  ", 4, FALSE, TRUE);
		Pri("u=1;foo=bar", 1, FALSE, TRUE);
		Pri("u=1, u=6", 6, FALSE, TRUE);
		Pri("u=9", 3, FALSE, TRUE);			(* вне 0..7: член игнорируется *)
		Pri("foo=bar, u=7", 7, FALSE, TRUE);	(* чужие ключи пропускаются *)
		Pri("u=x", 3, FALSE, FALSE);
		Pri("i=2", 3, FALSE, FALSE);
		Pri("u=1,", 3, FALSE, FALSE);
		Pri("U=1", 3, FALSE, FALSE)
	END TestPriorityParse;

	PROCEDURE Stall;
		(* соединение готово, потоки при открытии не получают окна: ответы ждут *)
	BEGIN
		H.auto := FALSE;
		H.SetWindow(0);
		H.Wait(60)
	END Stall;

	PROCEDURE Release (): BOOLEAN;
		(* окно потоков 1000: ждавшие потоки продолжают в порядке приоритета; true — пришло три кадра DATA *)
		VAR t0: LONGINT;
	BEGIN
		H.SetWindow(1000);
		t0 := Kernel.Time();
		WHILE (H.nOrder < 3) & (Kernel.Time() - t0 < 3000) DO H.Wait(5) END;
		RETURN H.nOrder >= 3
	END Release;

	PROCEDURE Order (a, b, c: INTEGER; IN m: ARRAY OF CHAR);
	BEGIN
		UnitAssert.EqualInt(a, H.dataOrder[0], m);
		UnitAssert.EqualInt(b, H.dataOrder[1], m);
		UnitAssert.EqualInt(c, H.dataOrder[2], m)
	END Order;

	PROCEDURE TestPriorityAdvertised*;
	BEGIN
		UnitAssert.True(Start(), "старт");
		UnitAssert.EqualInt(1, H.noPrio, "SETTINGS_NO_RFC7540_PRIORITIES = 1");
		H.Settings(9, 2);
		UnitAssert.True(H.UntilCond(0, 2000), "GOAWAY");
		UnitAssert.EqualInt(WebH2.eProto, H.goaway, "значение 2 — PROTOCOL_ERROR")
	END TestPriorityAdvertised;

	PROCEDURE TestPriorityHeader*;
		(* срочность из поля priority: ждавшие потоки идут по возрастанию u, не по порядку открытия *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		H.Request(1, "GET", "/big", "priority=u=5", TRUE);
		H.Request(3, "GET", "/big", "priority=u=1", TRUE);
		H.Request(5, "GET", "/big", "priority=u=3", TRUE);
		H.Wait(100);
		IF ~Must(Release(), "данные пошли") THEN RETURN END;
		Order(3, 5, 1, "порядок u=1, u=3, u=5")
	END TestPriorityHeader;

	PROCEDURE TestPriorityDefault*;
		(* без поля срочность 3; в одной срочности — по номеру потока *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		H.Request(1, "GET", "/big", "priority=u=7", TRUE);
		H.Request(3, "GET", "/big", "", TRUE);
		H.Request(5, "GET", "/big", "priority=u=3", TRUE);
		H.Wait(100);
		IF ~Must(Release(), "данные пошли") THEN RETURN END;
		Order(3, 5, 1, "3 и 5 (u=3 по умолчанию), потом 1 (u=7)")
	END TestPriorityDefault;

	PROCEDURE TestPriorityUpdate*;
		(* PRIORITY_UPDATE меняет срочность открытого потока, в том числе заданную полем *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		H.Request(1, "GET", "/big", "priority=u=7", TRUE);
		H.Request(3, "GET", "/big", "", TRUE);
		H.Request(5, "GET", "/big", "", TRUE);
		H.Wait(100);
		H.PriorityUpdate(1, "u=4");
		H.PriorityUpdate(5, "u=0");
		H.PriorityUpdate(99, "u=0");		(* неизвестный поток: игнорируется *)
		H.Wait(60);
		IF ~Must(Release(), "данные пошли") THEN RETURN END;
		Order(5, 3, 1, "5 (u=0), 3 (u=3), 1 (u=4 вместо u=7)")
	END TestPriorityUpdate;

	PROCEDURE TestPriorityIncremental*;
		(* в одной срочности сначала неинкрементальные по номеру, потом инкрементальные *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		H.Request(1, "GET", "/big", "priority=u=3, i", TRUE);
		H.Request(3, "GET", "/big", "priority=u=3", TRUE);
		H.Request(5, "GET", "/big", "priority=u=3, i=?0", TRUE);
		H.Wait(100);
		IF ~Must(Release(), "данные пошли") THEN RETURN END;
		Order(3, 5, 1, "3 и 5 целиком, инкрементальный 1 после")
	END TestPriorityIncremental;

	PROCEDURE Order4 (a, b, c, d: INTEGER; IN m: ARRAY OF CHAR);
	BEGIN
		UnitAssert.EqualInt(a, H.dataOrder[0], m);
		UnitAssert.EqualInt(b, H.dataOrder[1], m);
		UnitAssert.EqualInt(c, H.dataOrder[2], m);
		UnitAssert.EqualInt(d, H.dataOrder[3], m)
	END Order4;

	PROCEDURE ReleaseN (n: INTEGER): BOOLEAN;
		(* окно потоков 65535: ждавшие потоки делят окно соединения (65535); true — пришло n кадров DATA *)
		VAR t0: LONGINT;
	BEGIN
		H.SetWindow(65535);
		t0 := Kernel.Time();
		WHILE (H.nOrder < n) & (Kernel.Time() - t0 < 3000) DO H.Wait(5) END;
		RETURN H.nOrder >= n
	END ReleaseN;

	PROCEDURE UntilOrder (n: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (H.nOrder < n) & (Kernel.Time() - t0 < 3000) DO H.Wait(5) END;
		RETURN H.nOrder >= n
	END UntilOrder;

	PROCEDURE TestIncrementalRoundRobin*;
		(* два ждущих инкрементальных потока одной срочности делят окно соединения кусками по кругу (RFC 9218, 4.2):
		   1, 3, 1, 3, а не весь вывод первого, потом второго *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		H.Request(1, "GET", "/big", "priority=u=3, i", TRUE);
		H.Request(3, "GET", "/big", "priority=u=3, i", TRUE);
		H.Wait(100);
		IF ~Must(ReleaseN(4), "данные пошли") THEN RETURN END;
		Order4(1, 3, 1, 3, "кадры чередуются по потокам")
	END TestIncrementalRoundRobin;

	PROCEDURE TestIncrementalAfterNon*;
		(* неинкрементальный поток той же срочности идёт до упора, инкрементальные — по кругу после него *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		H.Request(1, "GET", "/big", "priority=u=3, i", TRUE);
		H.Request(3, "GET", "/big", "priority=u=3", TRUE);
		H.Request(5, "GET", "/big", "priority=u=3, i", TRUE);
		H.Wait(100);
		IF ~Must(ReleaseN(4), "данные пошли") THEN RETURN END;
		Order4(3, 3, 3, 3, "окно целиком — неинкрементальному 3")
	END TestIncrementalAfterNon;

	PROCEDURE TestIncrementalUrgency*;
		(* срочность строже круга: чередуются только потоки одной срочности, более срочный идёт раньше *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		H.Request(1, "GET", "/big", "priority=u=4, i", TRUE);
		H.Request(3, "GET", "/big", "priority=u=2, i", TRUE);
		H.Request(5, "GET", "/big", "priority=u=2, i", TRUE);
		H.Wait(100);
		IF ~Must(ReleaseN(4), "данные пошли") THEN RETURN END;
		Order4(3, 5, 3, 5, "u=2 по кругу, u=4 ждёт")
	END TestIncrementalUrgency;

	PROCEDURE TestIncrementalDone*;
		(* круг доходит до конца: короткий инкрементальный поток не задерживает длинный, а длинный получает остаток окна *)
		VAR t0: LONGINT;
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		H.Request(1, "GET", "/big", "priority=u=3, i", TRUE);
		H.Request(3, "GET", "/hello", "priority=u=3, i", TRUE);
		H.Wait(100);
		IF ~Must(ReleaseN(2), "данные пошли") THEN RETURN END;
		t0 := Kernel.Time();
		WHILE ~H.ended[1] & (Kernel.Time() - t0 < 3000) DO H.Wait(5) END;
		UnitAssert.True(H.ended[1], "короткий ответ закончен");
		UnitAssert.True(H.bodyLen[0] > 16384, "длинный продолжает, окно не потеряно")
	END TestIncrementalDone;

	PROCEDURE TestIncrementalImmediate*;
		(* ответы, которые пишутся сразу (окна есть, потоки открыты одной пачкой), тоже чередуются кусками: 1, 3, 1, 3, а не
		   первый забирает окно соединения целиком (ADR 0144) *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.auto := FALSE;
		H.Request(1, "GET", "/big", "priority=u=3, i", TRUE);
		H.Request(3, "GET", "/big", "priority=u=3, i", TRUE);
		IF ~Must(UntilOrder(4), "данные пошли") THEN RETURN END;
		Order4(1, 3, 1, 3, "кадры чередуются с первого")
	END TestIncrementalImmediate;

	PROCEDURE TestNonIncrementalImmediate*;
		(* неинкрементальный ответ, который пишется сразу, по-прежнему берёт окно целиком *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.auto := FALSE;
		H.Request(1, "GET", "/big", "priority=u=3", TRUE);
		H.Request(3, "GET", "/big", "priority=u=3", TRUE);
		IF ~Must(UntilOrder(4), "данные пошли") THEN RETURN END;
		Order4(1, 1, 1, 1, "окно — первому")
	END TestNonIncrementalImmediate;

	PROCEDURE TestIncrementalImmediateAlone*;
		(* один инкрементальный поток, уступив после куска, продолжает в круге: ответ целиком *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/big", "priority=u=3, i", TRUE);
		UnitAssert.True(H.Until(1, 8000), "ответ закончен");
		UnitAssert.EqualInt(bigLen, H.bodyLen[0], "вся длина")
	END TestIncrementalImmediateAlone;

	PROCEDURE Fire;
		(* отложенные ответы — из действия главного цикла, вне разбора кадров *)
		VAR t: Timer;
	BEGIN
		NEW(t); Services.DoLater(t, Services.now)
	END Fire;

	PROCEDURE TestTimerIncremental*;
		(* инкрементальный ответ из таймера пишется с куском и уступает: срочный поток, ответивший следом, получает окно
		   не позже одного куска, а не после всего окна соединения (RFC 9218, 4.2; ADR 0144, «Не сделано») *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.auto := FALSE;
		H.Request(1, "GET", "/later", "priority=u=7, i", TRUE);
		H.Request(3, "GET", "/later", "priority=u=0", TRUE);
		H.Wait(60);
		IF ~Must(ndeferred = 2, "оба отложены") THEN RETURN END;
		Fire;
		IF ~Must(UntilOrder(4), "данные пошли") THEN RETURN END;
		Order4(1, 3, 3, 3, "u=7 — один кусок, дальше окно срочному")
	END TestTimerIncremental;

	PROCEDURE TestTimerYields*;
		(* неинкрементальный ответ из таймера уступает ждущему более срочному: ждущий u=0 (уступил после куска) идёт раньше,
		   а не u=3, пишущий сразу *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.auto := FALSE;
		H.Request(1, "GET", "/later", "priority=u=7, i", TRUE);
		H.Request(3, "GET", "/later", "priority=u=0, i", TRUE);
		H.Request(5, "GET", "/later", "priority=u=3", TRUE);
		H.Wait(60);
		IF ~Must(ndeferred = 3, "все отложены") THEN RETURN END;
		Fire;
		IF ~Must(UntilOrder(4), "данные пошли") THEN RETURN END;
		Order4(1, 3, 3, 3, "u=3 не берёт окно, пока ждёт u=0")
	END TestTimerYields;

	PROCEDURE TestImmediateYields*;
		(* неинкрементальный менее срочный ответ, записанный при разборе кадров (из обработчика другого потока), уступает
		   ждущему более срочному инкрементальному: окно — срочному *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.auto := FALSE;
		H.Request(1, "GET", "/later", "priority=u=7", TRUE);
		H.Wait(60);
		IF ~Must(ndeferred = 1, "отложен") THEN RETURN END;
		H.Request(3, "GET", "/big", "priority=u=0, i", TRUE);
		H.Request(5, "GET", "/kick", "", TRUE);
		IF ~Must(UntilOrder(4), "данные пошли") THEN RETURN END;
		Order4(3, 3, 3, 3, "u=7 ждёт, пока пишет u=0")
	END TestImmediateYields;

	(* --- PRIORITY_UPDATE для потока, которого ещё нет (RFC 9218, 7.1) ----------------------------------------------- *)

	PROCEDURE TestPriorityUpdateEarly*;
		(* обновление до открытия потока запоминается и вступает в силу при открытии, в том числе поверх поля priority *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		H.PriorityUpdate(5, "u=0");
		H.PriorityUpdate(3, "u=1");
		H.PriorityUpdate(2, "u=0");		(* серверный номер: игнорируется *)
		H.Wait(60);
		H.Request(1, "GET", "/big", "", TRUE);
		H.Request(3, "GET", "/big", "priority=u=7", TRUE);
		H.Request(5, "GET", "/big", "", TRUE);
		H.Wait(100);
		IF ~Must(Release(), "данные пошли") THEN RETURN END;
		Order(5, 3, 1, "5 (u=0), 3 (u=1 вместо u=7 из поля), 1 (u=3 по умолчанию)")
	END TestPriorityUpdateEarly;

	PROCEDURE TestPriorityUpdateEarlyOpen*;
		(* поток уже закрыт (его номер меньше открытых): обновление ничего не запоминает и не мешает *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		H.PriorityUpdate(1, "u=0");		(* закончен *)
		Stall;
		H.Request(3, "GET", "/big", "", TRUE);
		H.Request(5, "GET", "/big", "priority=u=1", TRUE);
		H.Wait(100);
		IF ~Must(Release(), "данные пошли") THEN RETURN END;
		UnitAssert.EqualInt(1, H.dataOrder[0], "первый кадр — ответ на поток 1");
		UnitAssert.EqualInt(5, H.dataOrder[1], "срочность 1 раньше срочности 3");
		UnitAssert.EqualInt(3, H.dataOrder[2], "потом поток 3")
	END TestPriorityUpdateEarlyOpen;

	PROCEDURE TestPriorityUpdateEarlyLimit*;
		(* запоминается не больше 32 записей: самые давние вытесняются, память не растёт с кадрами клиента *)
		VAR i: INTEGER;
	BEGIN
		UnitAssert.True(Start(), "старт");
		Stall;
		FOR i := 0 TO 39 DO H.PriorityUpdate(1 + 2 * i, "u=0") END;
		H.Wait(100);
		H.Request(1, "GET", "/big", "", TRUE);
		H.Request(3, "GET", "/big", "", TRUE);
		H.Request(79, "GET", "/big", "", TRUE);
		H.Wait(100);
		IF ~Must(Release(), "данные пошли") THEN RETURN END;
		Order(79, 1, 3, "79 (запись не вытеснена, u=0); 1 и 3 вытеснены — u=3 по умолчанию")
	END TestPriorityUpdateEarlyLimit;

	PROCEDURE TestPriorityUpdateErrors*;
		VAR p: ARRAY 16 OF BYTE; i: INTEGER;
	BEGIN
		UnitAssert.True(Start(), "старт");
		(* поток с известным номером живёт после игнорируемого обновления *)
		H.PriorityUpdate(3, "u=x");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ после кадра с неверным значением");
		(* кадр не на потоке 0 *)
		FOR i := 0 TO 15 DO p[i] := 0 END; p[3] := 1; p[4] := 117; p[5] := 61; p[6] := 49;
		H.Frame(16, 0, 1, p, 7);
		UnitAssert.True(H.UntilCond(0, 2000), "GOAWAY");
		UnitAssert.EqualInt(WebH2.eProto, H.goaway, "PRIORITY_UPDATE не на потоке 0")
	END TestPriorityUpdateErrors;

	PROCEDURE TestPriorityUpdateZero*;
		VAR p: ARRAY 16 OF BYTE; i: INTEGER;
	BEGIN
		UnitAssert.True(Start(), "старт");
		FOR i := 0 TO 15 DO p[i] := 0 END; p[4] := 117; p[5] := 61; p[6] := 49;
		H.Frame(16, 0, 0, p, 7);
		UnitAssert.True(H.UntilCond(0, 2000), "GOAWAY");
		UnitAssert.EqualInt(WebH2.eProto, H.goaway, "поток 0 в нагрузке")
	END TestPriorityUpdateZero;

	PROCEDURE TestPriorityUpdateShort*;
		VAR p: ARRAY 16 OF BYTE;
	BEGIN
		UnitAssert.True(Start(), "старт");
		p[0] := 0; p[1] := 0; p[2] := 0;
		H.Frame(16, 0, 0, p, 3);
		UnitAssert.True(H.UntilCond(0, 2000), "GOAWAY");
		UnitAssert.EqualInt(WebH2.eFrameSize, H.goaway, "короче 4 байт")
	END TestPriorityUpdateShort;

	(* --- динамическая таблица HPACK в кодировщике ответов ------------------------------------------------------- *)

	PROCEDURE TestDynTable*;
		(* повторный ответ сжимается индексами: блок короче, таблица у клиента не пуста *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ 1");
		UnitAssert.True(H.DynCount() > 0, "кодировщик вставил поля в динамическую таблицу");
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "ответ 2");
		UnitAssert.EqualInt(200, H.status[1], "200");
		UnitAssert.True(H.blockLen[1] < H.blockLen[0], "второй блок короче первого")
	END TestDynTable;

	PROCEDURE TestDynTableLimit*;
		(* SETTINGS_HEADER_TABLE_SIZE = 0: таблица сброшена обновлением размера, вставок нет, ответы по-прежнему верны *)
		VAR b: ARRAY 20 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ 1");
		UnitAssert.True(H.DynCount() > 0, "таблица заполнена");
		H.Settings(1, 0);
		H.Wait(60);
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "ответ 2 после смены размера");
		UnitAssert.EqualInt(200, H.status[1], "200");
		H.Body(3, b); UnitAssert.EqualStr("Hello h2", b, "тело");
		UnitAssert.EqualInt(0, H.DynCount(), "обновление размера 0 опустошило таблицу, вставок нет");
		H.Request(5, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(5, 3000), "ответ 3");
		UnitAssert.True(H.blockLen[2] >= H.blockLen[0], "без таблицы блок не короче первого");
		UnitAssert.EqualInt(H.blockLen[2] + 1, H.blockLen[1], "первый после смены начинается с обновления размера (один байт)");
		UnitAssert.EqualInt(0, H.DynCount(), "таблица пуста");
		H.Settings(1, 4096);
		H.Wait(60);
		H.Request(7, "GET", "/hello", "", TRUE);
		H.Request(9, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(9, 3000), "ответ 5");
		UnitAssert.True(H.DynCount() > 0, "после роста лимита таблица снова работает");
		UnitAssert.True(H.blockLen[4] < H.blockLen[3], "и сжимает")
	END TestDynTableLimit;

	(* --- заключительные поля запроса ---------------------------------------------------------------------------- *)

	PROCEDURE Post (sid: INTEGER; IN path: ARRAY OF SHORTCHAR);
		(* HEADERS POST и DATA «abc», запрос не закончен *)
		VAR d: ARRAY 4 OF BYTE;
	BEGIN
		H.Request(sid, "POST", path, "te=trailers", FALSE);
		d[0] := 97; d[1] := 98; d[2] := 99;
		H.Frame(0, 0, sid, d, 3)
	END Post;

	PROCEDURE TestRequestTrailers*;
		VAR b: ARRAY 40 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		Post(1, "/rt");
		H.Custom(1, "x-checksum=abc123|x-other=1", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(200, H.status[0], "200");
		H.Body(1, b); UnitAssert.EqualStr("abc123:3", b, "обработчик видит заключительное поле и тело");
		(* без заключительных полей *)
		H.Request(3, "POST", "/rt", "", FALSE);
		H.Custom(3, "x-none=1", TRUE);
		UnitAssert.True(H.Until(3, 3000), "ответ без поля");
		H.Body(3, b); UnitAssert.EqualStr("none", b, "чужое поле не подменяет")
	END TestRequestTrailers;

	PROCEDURE TestRequestTrailersFiltered*;
		(* поля, которым нельзя быть заключительными (длина, адрес, учётные данные), обработчику не видны; обычное — видно *)
		VAR b: ARRAY 40 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		Post(1, "/rt2");
		H.Custom(1, "content-length=99|host=evil.test|authorization=Bearer z|x-checksum=ok", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(200, H.status[0], "200 (длина из DATA, а не из поля)");
		H.Body(1, b); UnitAssert.EqualStr("cl=0 host=0 auth=0 sum=1", b, "видно только x-checksum")
	END TestRequestTrailersFiltered;

	PROCEDURE TestRequestTrailersBad*;
		(* псевдозаголовок, имя с заглавной, поле соединения — ошибка потока; поток без END_STREAM на заключительных HEADERS — тоже *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		Post(1, "/rt");
		H.Custom(1, ":status=200", TRUE);
		UnitAssert.True(H.UntilRst(1, 2000), "сброс");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[0], "псевдозаголовок в заключительных полях");
		Post(3, "/rt");
		H.Custom(3, "X-Checksum=1", TRUE);
		UnitAssert.True(H.UntilRst(3, 2000), "сброс");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[1], "имя с заглавной");
		Post(5, "/rt");
		H.Custom(5, "connection=close", TRUE);
		UnitAssert.True(H.UntilRst(5, 2000), "сброс");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[2], "поле соединения");
		Post(7, "/rt");
		H.Custom(7, "x-checksum=1", FALSE);
		UnitAssert.True(H.UntilRst(7, 2000), "сброс");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[3], "заключительные HEADERS без END_STREAM");
		(* соединение живо *)
		H.Request(9, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(9, 3000), "живо");
		UnitAssert.EqualInt(200, H.status[4], "200")
	END TestRequestTrailersBad;

	PROCEDURE TestRequestTrailersBig*;
		(* заключительные поля сверх предела списка заголовков — 431, поток закрыт *)
		VAR spec: ARRAY 20000 OF SHORTCHAR; i, k, n: INTEGER;
	BEGIN
		UnitAssert.True(Start(), "старт");
		Post(1, "/rt");
		n := 0;
		FOR i := 0 TO 69 DO
			IF i > 0 THEN spec[n] := "|"; INC(n) END;
			spec[n] := "x"; spec[n + 1] := SHORT(CHR(97 + i MOD 26)); spec[n + 2] := SHORT(CHR(97 + i DIV 26)); spec[n + 3] := "=";
			INC(n, 4);
			FOR k := 1 TO 250 DO spec[n] := "a"; INC(n) END
		END;
		spec[n] := 0X;
		H.Custom(1, spec, TRUE);
		IF ~Must(UntilStatus(0, 3000), "ответ") THEN RETURN END;
		UnitAssert.EqualInt(431, H.status[0], "431")
	END TestRequestTrailersBig;

	(* --- обратное давление туннеля WebSocket по h2 ---------------------------------------------------------------- *)

	PROCEDURE SendWsBig (n: INTEGER);
		(* сообщение text длиной n (до 16000), маска 1,2,3,4: один кадр HTTP/2 *)
		VAR f: ARRAY 16400 OF BYTE; p: ARRAY 16384 OF BYTE; i, m: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO p[i] := S.VAL(BYTE, 97 + i MOD 20) END;
		m := Masked(f, TRUE, WebWs.opText, p, n);
		H.Frame(0, 0, 1, f, m)
	END SendWsBig;

	PROCEDURE TestTunnelBackpressure*;
		(* клиент не принимает эхо (окно 0): сервер не читает вход туннеля и не возвращает окно потока, пока не прочитал *)
		VAR i: INTEGER; t0: LONGINT;
	BEGIN
		IF ~Must(OpenWs(), "туннель") THEN RETURN END;
		H.auto := FALSE;
		H.SetWindow(0);
		H.Wait(60);
		FOR i := 1 TO 5 DO SendWsBig(4000); H.Wait(10) END;
		H.Wait(150);
		UnitAssert.EqualInt(0, H.winUpd[0], "окно потока не возвращено: вход туннеля не прочитан");
		UnitAssert.True(H.bodyLen[0] = 0, "эхо не ушло: окно клиента 0");
		H.SetWindow(65535);
		t0 := Kernel.Time();
		WHILE (H.winUpd[0] = 0) & (Kernel.Time() - t0 < 3000) DO H.Wait(5) END;
		UnitAssert.True(H.winUpd[0] > 0, "после чтения окно возвращено");
		UnitAssert.True(H.UntilData(1, 5 * 4004, 3000), "всё эхо пришло")
	END TestTunnelBackpressure;

END Web_devH2Tail.

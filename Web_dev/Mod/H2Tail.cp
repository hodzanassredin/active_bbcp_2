MODULE Web_devH2Tail;
(** Хвосты HTTP/2 (ADR 0114) по сырому TCP: h2c по приглашению клиента и по Upgrade, WebSocket поверх HTTP/2 (RFC 8441, расширенный
	CONNECT), промежуточные ответы 1xx, заключительные поля ответа, мягкий GOAWAY при Stop. Клиент кадров — Web_devH2Client. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, WebHttp, WebServer, WebH2, WebWs, WebWsServer,
		H := Web_devH2Client, UnitAssert;

	CONST
		bigLen = 1000000;
		crlf = 0DX + 0AX;
		connectWs = ":method=CONNECT|:protocol=websocket|:scheme=https|:path=/ws|:authority=h2.test|origin=https://h2.test";

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;
		Gen = POINTER TO RECORD (WebServer.Source) pos: INTEGER END;
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;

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

	PROCEDURE (h: Hd) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work; b: ARRAY 8 OF BYTE; g: Gen;
	BEGIN
		w := c.w;
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello h2")
		ELSIF c.PathIs("/echo") THEN
			IF w.bodyLen = 0 THEN c.ReplyStr(200, "text/plain", "empty")
			ELSE c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
		ELSIF c.PathIs("/big") THEN
			NEW(g); g.pos := 0; c.ReplySource(200, "application/octet-stream", bigLen, g)
		ELSIF c.PathIs("/later") THEN
			IF ndeferred < LEN(deferred) THEN deferred[ndeferred] := c; INC(ndeferred) END;
			c.Defer
		ELSIF c.PathIs("/trail") THEN
			c.BeginStream(200, "text/plain", NIL);
			b[0] := 97; b[1] := 98; b[2] := 99; c.StreamWrite(b, 0, 3);
			c.AddTrailer("X-Sum", "3"); c.AddTrailer("X-Done", "yes");
			c.StreamEnd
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

	(* --- GOAWAY при остановке --------------------------------------------------------------------------- *)

	PROCEDURE TestGoAwayIdle*;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		srv.Stop;
		UnitAssert.True(H.UntilCond(0, 3000), "GOAWAY");
		UnitAssert.EqualInt(WebH2.eNone, H.goaway, "NO_ERROR");
		UnitAssert.EqualInt(1, H.goawayLast, "последний обслуженный поток");
		UnitAssert.True(H.Closed(3000), "соединение закрыто после GOAWAY")
	END TestGoAwayIdle;

	PROCEDURE TestGoAwayBusy*;
		(* поток в работе доделывается, новые отвергаются, потом соединение закрывается *)
		VAR b: ARRAY 20 OF CHAR;
	BEGIN
		IF ~Must(Start(), "старт") THEN RETURN END;
		H.Request(1, "GET", "/later", "", TRUE);
		H.Wait(100);
		IF ~Must(ndeferred = 1, "запрос отложен") THEN RETURN END;
		srv.Stop;
		IF ~Must(H.UntilCond(0, 3000), "GOAWAY") THEN RETURN END;
		IF ~Must(H.goaway = WebH2.eNone, "GOAWAY: NO_ERROR") THEN RETURN END;
		IF ~Must(H.goawayLast = 1, "поток 1 будет обслужен") THEN RETURN END;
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

END Web_devH2Tail.

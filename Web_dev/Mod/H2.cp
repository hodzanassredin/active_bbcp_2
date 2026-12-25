MODULE Web_devH2;
(** Тесты WebH2: кадры HTTP/2 по сырому TCP на localhost (переход на h2 по признаку тестовой обёртки вместо ALPN):
	запросы GET/HEAD/POST, мультиплексирование, управление потоком в обе стороны, потоковые ответы, проверка
	заголовков (RFC 9113, 8.2), ошибки потока и соединения, пределы, возврат к HTTP/1.1. Клиент — Web_devH2Client. *)

	IMPORT S := SYSTEM, Kernel, CommStreams, CommTCP, Poller, WebHttp, WebServer, WebH2, H := Web_devH2Client, UnitAssert;

	CONST bigLen = 1000000;

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;
		Gen = POINTER TO RECORD (WebServer.Source) pos: INTEGER END;
		Wrap = POINTER TO RECORD (WebServer.StreamWrap) END;
		Guarded = RECORD a: ARRAY 8 OF BYTE; g: ARRAY 600 OF BYTE END;	(* g — память за концом a: ReadBytes не должен её трогать *)

	VAR
		srv: WebServer.Server;
		cli: CommStreams.Stream;
		deferred: ARRAY 4 OF WebServer.Conn;
		ndeferred: INTEGER;
		useH2: BOOLEAN;
		rx1: ARRAY 4096 OF BYTE;
		rx1Len: INTEGER;
		tcpS, probeS: CommStreams.Stream;	(* поток TCP соединения (Wrap); поток запроса HTTP/2 (Early) *)
		probing, probeDone, probeTrapped: BOOLEAN; probeN, probes: INTEGER;
		gb: Guarded;

	PROCEDURE (w: Wrap) Wrap (s: CommStreams.Stream): CommStreams.Stream;
	BEGIN tcpS := s; RETURN s
	END Wrap;

	PROCEDURE ProbeBody (a, b, c: S.ADDRESS);
	BEGIN
		probeDone := FALSE; probeS.ReadBytes(gb.a, 0, 500, probeN); probeDone := TRUE	(* LEN(gb.a) = 8 *)
	END ProbeBody;

	PROCEDURE (w: Wrap) Early (s: CommStreams.Stream): BOOLEAN;
		(* сервер только что прочитал s; поток запроса HTTP/2 (не TCP) — прочитать из него в короткий массив с большим len:
		   до трапа (после правки) или до первых байт, легших за конец массива (до правки) *)
	BEGIN
		IF probing & (s # tcpS) THEN
			probeS := s; INC(probes);
			Kernel.Try(S.VAL(Kernel.TryHandler, S.ADR(ProbeBody)), 0, 0, 0);
			IF ~probeDone THEN probing := FALSE; probeTrapped := TRUE
			ELSIF probeN > 0 THEN probing := FALSE
			END
		END;
		RETURN FALSE
	END Early;

	PROCEDURE (w: Wrap) IsH2 (s: CommStreams.Stream): BOOLEAN;
	BEGIN RETURN useH2
	END IsH2;

	PROCEDURE (g: Gen) Fill (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
		VAR i: INTEGER;
	BEGIN
		n := max; IF n > bigLen - g.pos THEN n := bigLen - g.pos END;
		FOR i := 0 TO n - 1 DO x[beg + i] := S.VAL(BYTE, (g.pos + i) MOD 251) END;
		INC(g.pos, n); eof := g.pos >= bigLen
	END Fill;

	PROCEDURE Put (VAR b: ARRAY OF BYTE; VAR n: INTEGER; IN s: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO b[n] := S.VAL(BYTE, ORD(s[i])); INC(n); INC(i) END
	END Put;

	PROCEDURE (h: Hd) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work; b: ARRAY 600 OF BYTE; n, beg, len, i: INTEGER; g: Gen; st: ARRAY 12 OF SHORTCHAR;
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
		ELSIF c.PathIs("/stream") THEN
			c.BeginStream(200, "text/plain", NIL);
			b[0] := 111; b[1] := 110; b[2] := 101; c.StreamWrite(b, 0, 3);
			b[0] := 116; b[1] := 119; b[2] := 111; c.StreamWrite(b, 0, 3);
			c.StreamEnd
		ELSIF c.PathIs("/hdrs") THEN
			n := 0;
			st[0] := SHORT(CHR(48 + c.Method())); st[1] := 0X; Put(b, n, st); Put(b, n, " ");
			FOR i := 0 TO w.req.uriLen - 1 DO b[n] := w.in[w.req.uriBeg + i]; INC(n) END;
			Put(b, n, " host=");
			IF c.HeaderValue("host", beg, len) THEN FOR i := 0 TO len - 1 DO b[n] := w.in[beg + i]; INC(n) END END;
			Put(b, n, " cookie=");
			IF c.HeaderValue("cookie", beg, len) THEN FOR i := 0 TO len - 1 DO b[n] := w.in[beg + i]; INC(n) END END;
			Put(b, n, " xa=");
			IF c.HeaderValue("x-a", beg, len) THEN FOR i := 0 TO len - 1 DO b[n] := w.in[beg + i]; INC(n) END END;
			Put(b, n, " expect=");
			IF c.HeaderValue("expect", beg, len) THEN Put(b, n, "yes") ELSE Put(b, n, "no") END;
			c.AddHeader("X-Reply", "Mixed-Case");
			c.Reply(200, "text/plain", b, n)
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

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
		VAR h: Hd; w: Wrap;
	BEGIN
		srv := WebServer.NewServer(); NEW(h); NEW(w);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.SetLimits(1000, 8192, 16384, 300000);
		srv.SetWrap(w);
		WebH2.Install(srv);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		H.idle := Pump; useH2 := TRUE; ndeferred := 0; cli := NIL;
		tcpS := NIL; probeS := NIL; probing := FALSE; probeTrapped := FALSE; probes := 0
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL
	END Teardown;

	PROCEDURE Connect (): BOOLEAN;
		VAR res: INTEGER; adr: ARRAY 32 OF CHAR; p: INTEGER; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		adr := "127.0.0.1:";
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := adr + t;
		CommTCP.NewStream("", adr, cli, res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli # NIL)
	END Connect;

	PROCEDURE Start (): BOOLEAN;
		(* соединение, приглашение h2, SETTINGS сервера и подтверждение наших получены *)
	BEGIN
		IF ~Connect() THEN RETURN FALSE END;
		H.Open(cli, TRUE);
		RETURN H.UntilCond(1, 3000) & H.UntilCond(2, 3000)
	END Start;

	PROCEDURE Hdr (sid: INTEGER; IN name: ARRAY OF CHAR): BOOLEAN;
		(* заголовки ответа потока sid содержат строку name *)
		VAR i, j, m, n: INTEGER; idx: INTEGER;
	BEGIN
		idx := (sid - 1) DIV 2; m := LEN(name$); n := LEN(H.hdrs[idx]$);
		FOR i := 0 TO n - m DO
			j := 0; WHILE (j < m) & (H.hdrs[idx][i + j] = name[j]) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Hdr;

	PROCEDURE TestGet*;
		VAR b: ARRAY 100 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "приглашение, SETTINGS, подтверждение");
		UnitAssert.EqualInt(WebH2.maxStreams, H.srvStreams, "SETTINGS_MAX_CONCURRENT_STREAMS");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ получен");
		UnitAssert.EqualInt(200, H.status[0], "200");
		H.Body(1, b); UnitAssert.EqualStr("Hello h2", b, "тело");
		UnitAssert.True(Hdr(1, "content-type: text/plain"), "имена заголовков строчные");
		UnitAssert.True(Hdr(1, "content-length: 8"), "длина");
		UnitAssert.True(Hdr(1, "date: "), "дата");
		UnitAssert.True(~Hdr(1, "connection"), "заголовка соединения нет");
		UnitAssert.True(~Hdr(1, "transfer-encoding"), "chunked не передаётся");
		UnitAssert.EqualInt(-1, H.rst[0], "поток не сброшен");
		(* тот же сокет, второй запрос, чужой номер *)
		H.Request(3, "GET", "/nothing", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "второй ответ");
		UnitAssert.EqualInt(404, H.status[1], "404");
		Pump(20);
		UnitAssert.EqualInt(1, srv.conns, "виртуальные соединения закрыты")
	END TestGet;

	PROCEDURE TestHead*;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "HEAD", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ получен");
		UnitAssert.EqualInt(200, H.status[0], "200");
		UnitAssert.True(Hdr(1, "content-length: 8"), "длина сохранена");
		UnitAssert.EqualInt(0, H.dataFrames[0], "тела нет");
		UnitAssert.True(H.headersEndStream[0], "END_STREAM на HEADERS")
	END TestHead;

	PROCEDURE TestPost*;
		VAR d: ARRAY 100000 OF BYTE; i: INTEGER; ok: BOOLEAN;
	BEGIN
		UnitAssert.True(Start(), "старт");
		FOR i := 0 TO 99999 DO d[i] := S.VAL(BYTE, (i * 7) MOD 253) END;
		H.Request(1, "POST", "/echo", "content-type=application/octet-stream|content-length=100000", FALSE);
		ok := H.SendBody(1, d, 100000, TRUE);
		UnitAssert.True(ok, "тело отправлено с учётом окон");
		UnitAssert.True(H.Until(1, 5000), "ответ получен");
		UnitAssert.EqualInt(200, H.status[0], "200");
		UnitAssert.EqualInt(100000, H.bodyLen[0], "длина эха");
		FOR i := 0 TO 99999 DO
			IF H.bodies[i] # d[i] THEN UnitAssert.Fail("эхо отличается"); RETURN END
		END;
		UnitAssert.Checked
	END TestPost;

	PROCEDURE TestPipeReadRange*;
		(* Pipe.ReadBytes(x, beg, len): 0 <= beg, 0 <= len <= LEN(x) - beg, иначе трап 20, а не запись за концом массива *)
		VAR d: ARRAY 100000 OF BYTE; i, k: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR i := 0 TO LEN(gb.g) - 1 DO gb.g[i] := 0 END;
		UnitAssert.True(Start(), "старт");
		FOR i := 0 TO 99999 DO d[i] := 55H END;
		probing := TRUE;
		H.Request(1, "POST", "/echo", "content-type=application/octet-stream|content-length=100000", FALSE);
		ok := H.SendBody(1, d, 100000, TRUE);
		Pump(200);
		UnitAssert.True(probes > 0, "поток запроса прочитан");
		UnitAssert.True(probeTrapped, "len > LEN(x) - beg — трап, а не запись за концом массива");
		k := 0; FOR i := 0 TO LEN(gb.g) - 1 DO IF gb.g[i] # 0 THEN INC(k) END END;
		UnitAssert.EqualInt(0, k, "байт за концом массива изменено")
	END TestPipeReadRange;

	PROCEDURE TestEmptyPost*;
		VAR b: ARRAY 20 OF CHAR; d: ARRAY 1 OF BYTE;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "POST", "/echo", "", FALSE);
		UnitAssert.True(H.SendBody(1, d, 0, TRUE), "пустое тело");
		UnitAssert.True(H.Until(1, 3000), "ответ");
		H.Body(1, b); UnitAssert.EqualStr("empty", b, "пустое тело — пустое эхо")
	END TestEmptyPost;

	PROCEDURE TestBigDownload*;
		(* 1 МБ из источника: окна по умолчанию, клиент отвечает WINDOW_UPDATE *)
		VAR i: INTEGER;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/big", "", TRUE);
		UnitAssert.True(H.Until(1, 15000), "ответ получен");
		UnitAssert.EqualInt(bigLen, H.bodyLen[0], "длина");
		FOR i := 0 TO bigLen - 1 DO
			IF H.bodies[i] # S.VAL(BYTE, i MOD 251) THEN UnitAssert.Fail("содержимое"); RETURN END
		END;
		UnitAssert.Checked
	END TestBigDownload;

	PROCEDURE TestFlowControl*;
		(* окно потока клиента 1000 байт: сервер не шлёт больше, пока не придёт WINDOW_UPDATE *)
		VAR n: INTEGER;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.auto := FALSE;
		H.SetWindow(1000);
		UnitAssert.True(H.UntilCond(2, 1000), "подтверждение SETTINGS");
		Pump(20);
		H.Request(1, "GET", "/big", "", TRUE);
		H.Wait(300);
		UnitAssert.EqualInt(1000, H.bodyLen[0], "ровно окно потока");
		UnitAssert.True(~H.ended[0], "ответ не закончен");
		H.WindowUpdate(1, 500);
		H.Wait(200);
		UnitAssert.EqualInt(1500, H.bodyLen[0], "добавили 500");
		H.WindowUpdate(1, 2000000000);
		H.WindowUpdate(0, 2000000000);
		UnitAssert.True(H.Until(1, 15000), "после большого обновления ответ идёт целиком");
		n := H.bodyLen[0];
		UnitAssert.EqualInt(bigLen, n, "вся длина")
	END TestFlowControl;

	PROCEDURE TestMultiplex*;
		(* первый поток ждёт, второй и третий отвечают раньше; потом отвечает первый *)
		VAR b: ARRAY 40 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/later", "", TRUE);
		H.Request(3, "GET", "/hello", "", TRUE);
		H.Request(5, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000) & H.Until(5, 3000), "быстрые ответы идут мимо ждущего");
		UnitAssert.True(~H.ended[0], "первый ещё ждёт");
		UnitAssert.EqualInt(1, ndeferred, "обработчик отложил запрос");
		deferred[0].ReplyStr(200, "text/plain", "late");
		UnitAssert.True(H.Until(1, 3000), "отложенный ответ");
		H.Body(1, b); UnitAssert.EqualStr("late", b, "тело отложенного");
		Pump(20);
		UnitAssert.EqualInt(1, srv.conns, "виртуальные соединения закрыты")
	END TestMultiplex;

	PROCEDURE TestChunkedBecomesData*;
		VAR b: ARRAY 40 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/stream", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "поток закончен");
		H.Body(1, b); UnitAssert.EqualStr("onetwo", b, "куски склеены");
		UnitAssert.True(~Hdr(1, "transfer-encoding"), "chunked снят");
		UnitAssert.EqualInt(200, H.status[0], "200")
	END TestChunkedBecomesData;

	PROCEDURE TestHeaders*;
		VAR b: ARRAY 200 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		(* крошки cookie склеиваются; Expect пропущен; :authority — в Host *)
		H.Request(1, "GET", "/hdrs?q=1", "cookie=a=b|cookie=c=d|x-a=v|expect=100-continue", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		H.Body(1, b);
		UnitAssert.EqualStr("1 /hdrs?q=1 host=h2.test cookie=a=b; c=d xa=v expect=no", b, "запрос HTTP/1.1 из заголовков h2");
		UnitAssert.True(Hdr(1, "x-reply: Mixed-Case"), "имя заголовка ответа строчное")
	END TestHeaders;

	PROCEDURE Fresh (): BOOLEAN;
		(* новое соединение h2 *)
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		Pump(20);
		RETURN Start()
	END Fresh;

	PROCEDURE Reset (IN spec: ARRAY OF SHORTCHAR; sid: INTEGER; code: INTEGER; IN m: ARRAY OF CHAR);
		(* запрос со спецификацией spec сбрасывается RST_STREAM с кодом code, соединение живёт *)
	BEGIN
		H.Custom(sid, spec, TRUE);
		IF ~H.UntilRst(sid, 2000) THEN UnitAssert.Fail(m)
		ELSE UnitAssert.EqualInt(code, H.rst[(sid - 1) DIV 2], m) END
	END Reset;

	PROCEDURE TestBadHeaders*;
		CONST base = ":method=GET|:scheme=https|:path=/hello|:authority=h2.test";
	BEGIN
		UnitAssert.True(Start(), "старт");
		Reset(base + "|X-Upper=1", 1, WebH2.eProto, "имя с прописной");
		Reset(base + "|connection=close", 3, WebH2.eProto, "Connection запрещён");
		Reset(base + "|transfer-encoding=chunked", 5, WebH2.eProto, "Transfer-Encoding запрещён");
		Reset(base + "|te=gzip", 7, WebH2.eProto, "TE не trailers");
		Reset(base + "|upgrade=h2c", 9, WebH2.eProto, "Upgrade запрещён");
		Reset(base + "|content-length=5", 11, WebH2.eProto, "Content-Length не равен телу");
		Reset(base + "|bad name=1", 13, WebH2.eProto, "пробел в имени");
		Reset(base + "|x-a=a" + 0DX + 0AX + "x-b: c", 15, WebH2.eProto, "CRLF в значении (подмена запроса)");
		Reset(":method=GET|:scheme=https|:authority=h2.test", 17, WebH2.eProto, "нет :path");
		Reset(":method=GET|:path=/hello|:authority=h2.test", 19, WebH2.eProto, "нет :scheme");
		Reset(":scheme=https|:path=/hello|:authority=h2.test", 21, WebH2.eProto, "нет :method");
		Reset(":method=CONNECT|:scheme=https|:path=/hello|:authority=h2.test", 23, WebH2.eProto, "CONNECT не поддержан");
		Reset(":method=GET|:method=POST|:scheme=https|:path=/hello", 25, WebH2.eProto, "два :method");
		Reset("x-a=1|:method=GET|:scheme=https|:path=/hello", 27, WebH2.eProto, "псевдозаголовок после обычного");
		Reset(":method=GET|:scheme=https|:path=/a b", 29, WebH2.eProto, "пробел в пути");
		Reset(":method=GET|:scheme=https|:path=hello", 31, WebH2.eProto, "путь без «/»");
		Reset(":method=GET|:scheme=https|:path=/hello|:status=200", 33, WebH2.eProto, "чужой псевдозаголовок");
		Reset(":method=G" + 0DX + 0AX + "ET|:scheme=https|:path=/hello", 35, WebH2.eProto, "метод не токен");
		(* после ошибок соединение работает *)
		H.Request(37, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(37, 3000), "соединение живо");
		UnitAssert.EqualInt(200, H.status[18], "200")
	END TestBadHeaders;

	PROCEDURE TestNoHost*;
		VAR b: ARRAY 100 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Custom(1, ":method=GET|:scheme=https|:path=/hdrs", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		H.Body(1, b);
		UnitAssert.EqualInt(200, H.status[0], "200 и без :authority");
		UnitAssert.EqualStr("1 /hdrs host=- cookie= xa= expect=no", b, "Host заменён")
	END TestNoHost;

	PROCEDURE TestContinuation*;
		(* блок заголовков в HEADERS и CONTINUATION; затем с отступом и приоритетом *)
		VAR b: ARRAY 100 OF CHAR; blk: ARRAY 2000 OF BYTE; n, i: INTEGER; f: ARRAY 2100 OF BYTE;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Split(1, ":method=GET|:scheme=https|:path=/hello|:authority=h2.test|x-a=1", 6, TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(200, H.status[0], "200");
		(* PADDED + PRIORITY *)
		H.Encode(":method=GET|:scheme=https|:path=/hello|:authority=h2.test", blk, n);
		f[0] := 3; (* длина отступа *)
		f[1] := 0; f[2] := 0; f[3] := 0; f[4] := 0; f[5] := 10; (* зависимость и вес *)
		FOR i := 0 TO n - 1 DO f[6 + i] := blk[i] END;
		f[6 + n] := 0; f[7 + n] := 0; f[8 + n] := 0;
		H.Frame(1, 1 + 4 + 8 + 32, 3, f, 9 + n);
		UnitAssert.True(H.Until(3, 3000), "ответ на запрос с отступом");
		H.Body(3, b); UnitAssert.EqualStr("Hello h2", b, "тело")
	END TestContinuation;

	PROCEDURE TestPaddedData*;
		VAR d: ARRAY 20 OF BYTE; b: ARRAY 20 OF CHAR; i: INTEGER;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "POST", "/echo", "", FALSE);
		d[0] := 2; d[1] := 97; d[2] := 98; d[3] := 99; d[4] := 0; d[5] := 0;
		H.Frame(0, 8 + 1, 1, d, 6);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		H.Body(1, b); UnitAssert.EqualStr("abc", b, "отступ снят")
	END TestPaddedData;

	PROCEDURE TestPing*;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Ping(5);
		UnitAssert.True(H.UntilCond(3, 2000), "PING-ACK")
	END TestPing;

	PROCEDURE ConnErr (IN raw: ARRAY OF BYTE; n: INTEGER; code: INTEGER; IN m: ARRAY OF CHAR);
		(* кадр raw (целиком, с заголовком) сразу после старта: GOAWAY с кодом и закрытие *)
	BEGIN
		IF ~Fresh() THEN UnitAssert.Fail("старт"); RETURN END;
		H.Raw(raw, n);
		IF ~H.UntilCond(0, 2000) THEN UnitAssert.Fail(m)
		ELSE UnitAssert.EqualInt(code, H.goaway, m) END;
		UnitAssert.True(H.Closed(2000), m)
	END ConnErr;

	PROCEDURE Fr (VAR b: ARRAY OF BYTE; len, typ, flags, sid: INTEGER);
		VAR i: INTEGER;
	BEGIN
		b[0] := S.VAL(BYTE, ASH(len, -16) MOD 256); b[1] := S.VAL(BYTE, ASH(len, -8) MOD 256); b[2] := S.VAL(BYTE, len MOD 256);
		b[3] := S.VAL(BYTE, typ); b[4] := S.VAL(BYTE, flags);
		b[5] := S.VAL(BYTE, ASH(sid, -24) MOD 256); b[6] := S.VAL(BYTE, ASH(sid, -16) MOD 256);
		b[7] := S.VAL(BYTE, ASH(sid, -8) MOD 256); b[8] := S.VAL(BYTE, sid MOD 256);
		FOR i := 9 TO LEN(b) - 1 DO b[i] := 0 END
	END Fr;

	PROCEDURE TestConnErrors*;
		VAR b: ARRAY 40 OF BYTE; big: ARRAY 9 OF BYTE; pre: ARRAY 30 OF BYTE; i: INTEGER;
	BEGIN
		Fr(b, 4, 0, 0, 0); ConnErr(b, 13, WebH2.eProto, "DATA на потоке 0");
		Fr(b, 5, 4, 0, 1); ConnErr(b, 14, WebH2.eProto, "SETTINGS на потоке");
		Fr(b, 5, 4, 0, 0); ConnErr(b, 14, WebH2.eFrameSize, "SETTINGS не кратен 6");
		Fr(b, 1, 4, 1, 0); ConnErr(b, 10, WebH2.eFrameSize, "SETTINGS ACK с нагрузкой");
		Fr(b, 4, 8, 0, 0); ConnErr(b, 13, WebH2.eProto, "WINDOW_UPDATE 0 на соединении");
		Fr(b, 4, 8, 0, 0); b[9] := 127; b[10] := -1; b[11] := -1; b[12] := -1;
		ConnErr(b, 13, WebH2.eFlow, "WINDOW_UPDATE переполняет окно соединения");
		Fr(b, 3, 8, 0, 0); ConnErr(b, 12, WebH2.eFrameSize, "WINDOW_UPDATE неверной длины");
		Fr(b, 8, 6, 0, 1); ConnErr(b, 17, WebH2.eProto, "PING на потоке");
		Fr(b, 7, 6, 0, 0); ConnErr(b, 16, WebH2.eFrameSize, "PING неверной длины");
		Fr(b, 4, 5, 4, 1); ConnErr(b, 13, WebH2.eProto, "PUSH_PROMISE от клиента");
		Fr(b, 0, 9, 4, 1); ConnErr(b, 9, WebH2.eProto, "CONTINUATION без HEADERS");
		Fr(b, 4, 3, 0, 5); ConnErr(b, 13, WebH2.eProto, "RST_STREAM на несуществующем потоке");
		Fr(b, 4, 4, 0, 0); b[9] := 0; b[10] := 4; b[11] := -128; b[12] := 0; b[13] := 0; b[14] := 0;
		Fr(b, 6, 4, 0, 0); b[9] := 0; b[10] := 4; b[11] := -128; b[12] := 0; b[13] := 0; b[14] := 0;
		ConnErr(b, 15, WebH2.eFlow, "INITIAL_WINDOW_SIZE выше 2^31-1");
		Fr(b, 6, 4, 0, 0); b[9] := 0; b[10] := 5; b[11] := 0; b[12] := 0; b[13] := 0; b[14] := 100;
		ConnErr(b, 15, WebH2.eProto, "MAX_FRAME_SIZE меньше 16384");
		Fr(b, 6, 4, 0, 0); b[9] := 0; b[10] := 2; b[11] := 0; b[12] := 0; b[13] := 0; b[14] := 2;
		ConnErr(b, 15, WebH2.eProto, "ENABLE_PUSH не 0 и не 1");
		(* кадр больше 16384 *)
		Fr(big, 16385, 0, 0, 1); ConnErr(big, 9, WebH2.eFrameSize, "кадр больше 16384");
		(* HEADERS с чётным номером *)
		Fr(b, 1, 1, 5, 2); b[9] := -126; ConnErr(b, 10, WebH2.eProto, "чётный номер потока клиента")
	END TestConnErrors;

	PROCEDURE TestBadPreface*;
		VAR junk: ARRAY 30 OF BYTE; i: INTEGER;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		FOR i := 0 TO 29 DO junk[i] := S.VAL(BYTE, 65 + i MOD 20) END;
		H.Open(cli, FALSE);
		H.Raw(junk, 30);
		UnitAssert.True(H.UntilCond(0, 2000), "GOAWAY");
		UnitAssert.EqualInt(WebH2.eProto, H.goaway, "PROTOCOL_ERROR");
		UnitAssert.True(H.Closed(2000), "закрыто")
	END TestBadPreface;

	PROCEDURE TestStreamIdOrder*;
		(* номер потока убывает — ошибка соединения *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(5, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(5, 3000), "5 обслужен");
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.UntilCond(0, 2000), "GOAWAY");
		UnitAssert.EqualInt(WebH2.eStreamClosed, H.goaway, "STREAM_CLOSED");
		UnitAssert.EqualInt(5, H.goawayLast, "последний обслуженный")
	END TestStreamIdOrder;

	PROCEDURE TestTrailersAfterRst*;
		(* мы сбросили поток (WINDOW_UPDATE 0 — ошибка потока), клиент успел прислать trailers: RFC 9113, 5.1 — игнорировать,
		   соединение живо (не GOAWAY STREAM_CLOSED), следующий поток обслужен *)
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "POST", "/echo", "content-length=4", FALSE);
		H.WindowUpdate(1, 0);
		UnitAssert.True(H.UntilRst(1, 2000), "RST 1");
		H.Custom(1, "x-t=1", TRUE);
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "ответ на поток 3");
		UnitAssert.EqualInt(200, H.status[1], "200 на потоке 3");
		UnitAssert.EqualInt(-1, H.goaway, "без GOAWAY")
	END TestTrailersAfterRst;

	PROCEDURE TestRstCancel*;
		(* клиент отменил ожидающий запрос: соединение сервера закрыто, поздний ответ безвреден *)
		VAR b: ARRAY 20 OF CHAR;
	BEGIN
		UnitAssert.True(Start(), "старт");
		H.Request(1, "GET", "/later", "", TRUE);
		H.Wait(100);
		UnitAssert.EqualInt(1, ndeferred, "запрос отложен");
		UnitAssert.EqualInt(2, srv.conns, "родитель и виртуальное");
		H.Rst(1, WebH2.eCancel);
		Pump(50);
		UnitAssert.EqualInt(1, srv.conns, "виртуальное закрыто");
		deferred[0].ReplyStr(200, "text/plain", "late");
		Pump(30);
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "соединение работает");
		H.Body(3, b); UnitAssert.EqualStr("Hello h2", b, "тело")
	END TestRstCancel;

	PROCEDURE TestMaxStreams*;
		VAR i: INTEGER;
	BEGIN
		UnitAssert.True(Start(), "старт");
		srv.SetLimits(1000, 8192, 16384, 300000);
		FOR i := 0 TO WebH2.maxStreams DO H.Request(2 * i + 1, "GET", "/later", "", TRUE) END;
		Pump(100); H.Wait(100);
		UnitAssert.True(H.UntilRst(2 * WebH2.maxStreams + 1, 2000), "сверх предела — REFUSED_STREAM");
		UnitAssert.EqualInt(WebH2.eRefused, H.rst[WebH2.maxStreams], "код 7");
		UnitAssert.EqualInt(-1, H.rst[0], "первый поток не тронут")
	END TestMaxStreams;

	PROCEDURE TestLimits*;
		(* заголовки больше предела — 431; тело больше предела — 413 и RST_STREAM(NO_ERROR) *)
		VAR spec: ARRAY 20000 OF SHORTCHAR; nm: ARRAY 8 OF SHORTCHAR; i: INTEGER; d: ARRAY 16384 OF BYTE; k: INTEGER; ok: BOOLEAN;
	BEGIN
		UnitAssert.True(Start(), "старт");
		(* 70 полей по 250 байт *)
		spec := ":method=GET|:scheme=https|:path=/hello";
		FOR i := 0 TO 69 DO
			nm := "|x-0="; nm[3] := SHORT(CHR(97 + i MOD 26)); spec := spec + nm;
			FOR k := 1 TO 250 DO spec := spec + "v" END
		END;
		H.Custom(1, spec, TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(431, H.status[0], "431");
		(* тело 400000 > 300000 *)
		H.Request(3, "POST", "/echo", "", FALSE);
		FOR k := 0 TO 16383 DO d[k] := 65 END;
		ok := TRUE;
		FOR i := 1 TO 20 DO IF ok & (H.rst[1] < 0) THEN ok := H.SendBody(3, d, 16384, FALSE) END END;
		UnitAssert.True(H.Until(3, 3000), "ответ 413");
		UnitAssert.EqualInt(413, H.status[1], "413");
		UnitAssert.True(H.UntilRst(3, 2000), "сброс потока после ответа");
		UnitAssert.EqualInt(WebH2.eNone, H.rst[1], "NO_ERROR")
	END TestLimits;

	PROCEDURE TestFallbackHttp1*;
		(* без h2 по ALPN то же соединение — обычный HTTP/1.1 *)
		VAR b: ARRAY 400 OF BYTE; s: ARRAY 100 OF SHORTCHAR; n, i, w, t: INTEGER; t0: LONGINT;
	BEGIN
		useH2 := FALSE;
		UnitAssert.True(Connect(), "клиент");
		s := "GET /hello HTTP/1.1" + 0DX + 0AX + "Host: t" + 0DX + 0AX + 0DX + 0AX;
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		cli.WriteBytes(b, 0, n, w);
		t0 := Kernel.Time(); rx1Len := 0;
		WHILE (rx1Len < 20) & (Kernel.Time() - t0 < 2000) DO
			Pump(2); cli.ReadBytes(rx1, rx1Len, 4000 - rx1Len, t); IF t > 0 THEN INC(rx1Len, t) END
		END;
		UnitAssert.True(rx1Len > 12, "ответ получен");
		UnitAssert.True((rx1[0] = 72) & (rx1[5] = 49) & (rx1[9] = 50) & (rx1[10] = 48) & (rx1[11] = 48), "HTTP/1.1 200")
	END TestFallbackHttp1;

	PROCEDURE Head1 (VAR h: ARRAY OF CHAR);
		(* новое соединение HTTP/1.1: GET /hello, заголовок ответа (до пустой строки) в h *)
		VAR b: ARRAY 400 OF BYTE; s: ARRAY 100 OF SHORTCHAR; n, i, w, t: INTEGER; t0: LONGINT;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL; Pump(5) END;
		useH2 := FALSE; h := "";
		UnitAssert.True(Connect(), "клиент");
		s := "GET /hello HTTP/1.1" + 0DX + 0AX + "Host: t" + 0DX + 0AX + 0DX + 0AX;
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		cli.WriteBytes(b, 0, n, w);
		t0 := Kernel.Time(); rx1Len := 0; i := -1;
		WHILE (i < 0) & (Kernel.Time() - t0 < 2000) DO
			Pump(2); cli.ReadBytes(rx1, rx1Len, 4000 - rx1Len, t); IF t > 0 THEN INC(rx1Len, t) END;
			i := 0; WHILE (i + 3 < rx1Len) & ~((rx1[i] = 13) & (rx1[i + 1] = 10) & (rx1[i + 2] = 13) & (rx1[i + 3] = 10)) DO INC(i) END;
			IF i + 3 >= rx1Len THEN i := -1 END
		END;
		UnitAssert.True(i > 0, "заголовок ответа HTTP/1.1");
		IF i > LEN(h) - 1 THEN i := LEN(h) - 1 END;
		FOR n := 0 TO i - 1 DO h[n] := CHR(rx1[n] MOD 256) END;
		IF i >= 0 THEN h[i] := 0X END
	END Head1;

	PROCEDURE Has (IN h, sub: ARRAY OF CHAR): BOOLEAN;
		VAR i, j, m, n: INTEGER;
	BEGIN
		m := LEN(sub$); n := LEN(h$);
		FOR i := 0 TO n - m DO
			j := 0; WHILE (j < m) & (h[i + j] = sub[j]) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Has;

	PROCEDURE TestAltSvcHttp1*;
		(* Alt-Svc на h3 (RFC 7838) в ответе HTTP/1.1 — только пока слушатель h3 поднят и настройка не выключена (ADR 0171) *)
		VAR h: ARRAY 1024 OF CHAR;
	BEGIN
		Head1(h); UnitAssert.True(~Has(h, "Alt-Svc"), "h3 не поднят — Alt-Svc нет");
		srv.AdvertiseH3(4433);
		Head1(h); UnitAssert.True(Has(h, 0DX + 0AX + 'Alt-Svc: h3=":4433"; ma=86400'), "Alt-Svc с портом и ma по умолчанию");
		srv.SetAltSvc(TRUE, 3600);
		Head1(h); UnitAssert.True(Has(h, 0AX + 'Alt-Svc: h3=":4433"; ma=3600'), "ma из настройки");
		srv.SetAltSvc(FALSE, 3600);
		Head1(h); UnitAssert.True(~Has(h, "Alt-Svc"), "настройка выключена — Alt-Svc нет");
		srv.SetAltSvc(TRUE, 86400);
		Head1(h); UnitAssert.True(Has(h, "Alt-Svc: "), "снова включена");
		srv.AdvertiseH3(0);
		Head1(h); UnitAssert.True(~Has(h, "Alt-Svc"), "h3 остановлен — Alt-Svc нет")
	END TestAltSvcHttp1;

	PROCEDURE TestAltSvcH2*;
		(* в HTTP/2 — поле alt-svc в каждом ответе и один кадр ALTSVC на соединение (на потоке первого ответа, origin пуст) *)
		VAR b: ARRAY 100 OF CHAR;
	BEGIN
		srv.AdvertiseH3(4433);
		UnitAssert.True(Start(), "h2");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ 1");
		H.Body(1, b); UnitAssert.EqualStr("Hello h2", b, "тело");
		UnitAssert.True(Hdr(1, 'alt-svc: h3=":4433"; ma=86400'), "поле alt-svc");
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "ответ 2");
		UnitAssert.True(Hdr(3, 'alt-svc: h3=":4433"; ma=86400'), "поле alt-svc во втором ответе");
		Pump(20); H.Poll;
		UnitAssert.EqualInt(1, H.altsvcN, "кадр ALTSVC один на соединение");
		UnitAssert.EqualInt(1, H.altsvcSid, "на потоке первого ответа");
		UnitAssert.EqualStr('|h3=":4433"; ma=86400', H.altsvc, "origin пуст, значение");
		srv.AdvertiseH3(0)
	END TestAltSvcH2;

	PROCEDURE TestAltSvcH2Off*;
		(* h3 не поднят: ни поля, ни кадра *)
	BEGIN
		UnitAssert.True(Start(), "h2");
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		Pump(20); H.Poll;
		UnitAssert.True(~Hdr(1, "alt-svc"), "поля нет");
		UnitAssert.EqualInt(0, H.altsvcN, "кадра нет")
	END TestAltSvcH2Off;

	PROCEDURE TestMutAltSvc*;
		(* порчи: без Alt-Svc в HTTP/1.1, Alt-Svc остаётся после остановки h3 — проверки краснеют *)
		VAR st: UnitAssert.State; red1, red2: BOOLEAN; h: ARRAY 1024 OF CHAR;
	BEGIN
		srv.AdvertiseH3(4433);
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutNoAltSvc};
		Head1(h); UnitAssert.True(Has(h, "Alt-Svc: "), "Alt-Svc");
		WebServer.mutations := {};
		red1 := UnitAssert.Failures() > 0;
		UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutAltKeep};
		srv.AdvertiseH3(0);
		Head1(h); UnitAssert.True(~Has(h, "Alt-Svc"), "после остановки h3");
		WebServer.mutations := {};
		red2 := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		srv.AdvertiseH3(0);
		UnitAssert.True(red1, "порча «без Alt-Svc» ловится");
		UnitAssert.True(red2, "порча «Alt-Svc после остановки h3» ловится")
	END TestMutAltSvc;

	PROCEDURE TestMutAltFrame*;
		(* порча: кадр ALTSVC не шлётся — проверка кадра краснеет *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		srv.AdvertiseH3(4433);
		UnitAssert.True(Start(), "h2");
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutNoAltFrame};
		H.Request(1, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		Pump(20); H.Poll;
		UnitAssert.EqualInt(1, H.altsvcN, "кадр ALTSVC");
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		srv.AdvertiseH3(0);
		UnitAssert.True(red, "порча «без кадра ALTSVC» ловится")
	END TestMutAltFrame;

END Web_devH2.

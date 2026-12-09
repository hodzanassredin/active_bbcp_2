MODULE Web_devH2Compress;
(** Сжатие ответов по HTTP/2 (ADR 0128): WebServer.SetCompression работает и на потоках h2 (запрос переписывается в
	HTTP/1.1 с тем же Accept-Encoding, ответ несёт Content-Encoding и Vary), клиент WebH2Client просит gzip и deflate и
	распаковывает ответ, свой accept-encoding и compress := FALSE отключают распаковку, «бомба» упирается в maxBody.
	Сервер и клиентские задачи крутит один насос: Services.actionHook.Step и Poller.Wait. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, WebHttp, WebServer, WebHpack, WebH2, WebH2Client, WebDeflate, WebEncoding,
		UnitAssert;

	CONST
		bodyN = 30000;
		bombN = 8 * 1024 * 1024;

	TYPE
		H = POINTER TO RECORD (WebServer.Handler) END;
		Job = POINTER TO RECORD (Tasks.Task) op: INTEGER END;

	VAR
		srv: WebServer.Server;
		text: POINTER TO ARRAY OF BYTE;
		bomb: POINTER TO ARRAY OF BYTE; bombLen: INTEGER;
		base: ARRAY 64 OF SHORTCHAR;
		c: WebH2Client.Conn;
		r1, r2: WebH2Client.Response;
		err: INTEGER;
		done: BOOLEAN;
		seed: LONGINT;
		strictN: INTEGER;
		encN: INTEGER;	(* кодирование тела запроса для op 6 *)	(* запросов к /strict *)

	PROCEDURE Rnd (): INTEGER;
	BEGIN
		seed := (seed * 1103515245 + 12345) MOD 2147483648;
		RETURN SHORT(seed DIV 256)
	END Rnd;

	PROCEDURE (h: H) Serve (cn: WebServer.Conn);
		VAR b, n: INTEGER;
	BEGIN
		IF cn.PathIs("/text") THEN cn.ReplyAt(200, "text/html", text^, 0, bodyN)
		ELSIF cn.PathIs("/small") THEN cn.ReplyStr(200, "text/plain", "tiny")
		ELSIF cn.PathIs("/bomb") THEN cn.AddHeader("Content-Encoding", "gzip"); cn.ReplyAt(200, "application/octet-stream", bomb^, 0, bombLen)
		ELSIF cn.PathIs("/bad") THEN cn.AddHeader("Content-Encoding", "deflate"); cn.ReplyAt(200, "application/octet-stream", text^, 0, 1000)
		ELSIF cn.PathIs("/echo") THEN
			IF cn.decoded THEN cn.AddHeader("X-Decoded", "yes") ELSE cn.AddHeader("X-Decoded", "no") END;
			cn.ReplyAt(200, "application/octet-stream", cn.w.in^, cn.w.bodyBeg, cn.w.bodyLen)
		ELSIF cn.PathIs("/strict") THEN	(* не принимает сжатых тел (RFC 7694, 3): 415 с Accept-Encoding: identity *)
			INC(strictN);
			IF cn.HeaderValue("content-encoding", b, n) THEN cn.AddHeader("Accept-Encoding", "identity"); cn.ReplyStr(415, "text/plain", "no")
			ELSE cn.ReplyAt(200, "application/octet-stream", cn.w.in^, cn.w.bodyBeg, cn.w.bodyLen) END
		ELSE cn.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE Pump (ms: LONGINT);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END; srv.Expire UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup*;
		VAR h: H; p, i, w, j: INTEGER; t: ARRAY 8 OF SHORTCHAR; z: ARRAY 65536 OF BYTE; d: WebDeflate.Deflater;
			words: ARRAY 6 OF ARRAY 16 OF CHAR;
	BEGIN
		IF text = NIL THEN
			NEW(text, bodyN + 10);
			words[0] := "<li>alpha</li> "; words[1] := "<p>beta</p> "; words[2] := "gamma "; words[3] := "<td>cell</td> ";
			words[4] := "delta, "; words[5] := "zeta ";
			seed := 3; i := 0;
			WHILE i < bodyN DO
				w := Rnd() MOD 6; j := 0;
				WHILE (words[w][j] # 0X) & (i < bodyN) DO text[i] := S.VAL(BYTE, ORD(words[w][j])); INC(i); INC(j) END
			END;
			d := WebDeflate.NewDeflater(9);
			d.Begin(WebDeflate.fGzip, FALSE);
			FOR i := 0 TO LEN(z) - 1 DO z[i] := 0 END;
			FOR i := 1 TO bombN DIV LEN(z) DO d.Write(z, 0, LEN(z)) END;
			d.Finish;
			NEW(bomb, d.outLen); S.MOVE(S.ADR(d.out[0]), S.ADR(bomb[0]), d.outLen); bombLen := d.outLen
		END;
		srv := WebServer.NewServer(); NEW(h);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.SetCompression(256, 6);
		srv.SetRequestDecoding(TRUE);
		WebH2.Install(srv);
		WebH2.EnableH2c(srv, TRUE, TRUE);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		p := srv.Port();
		t[0] := SHORT(CHR(48 + p DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + p DIV 1000 MOD 10));
		t[2] := SHORT(CHR(48 + p DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + p DIV 10 MOD 10));
		t[4] := SHORT(CHR(48 + p MOD 10)); t[5] := 0X;
		base := "http://127.0.0.1:"; base := base + t;
		c := NIL; r1 := NIL; r2 := NIL; done := FALSE; err := -1
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		srv.CloseAll; Pump(20); srv := NIL; c := NIL
	END Teardown;

	PROCEDURE (t: Job) Run;
		VAR none: ARRAY 1 OF BYTE;
	BEGIN
		err := WebH2Client.Open(base, 3000, NIL, c);
		IF err = WebH2Client.ok THEN
			CASE t.op OF
				1: r1 := c.Get("/text"); r2 := c.Get("/small")
			| 2: c.compress := FALSE; r1 := c.Get("/text")
			| 3: r1 := c.Do("GET", "/text", "Accept-Encoding: identity" + 0DX + 0AX, none, 0);
				r2 := c.Do("GET", "/text", "Accept-Encoding: deflate" + 0DX + 0AX, none, 0)
			| 4: c.maxBody := 1000000; r1 := c.Get("/bomb"); c.maxBody := 16 * 1024 * 1024; r2 := c.Get("/bomb")
			| 5: r1 := c.Get("/bad")
			| 6: c.reqEnc := encN; c.reqMin := 1000; r1 := c.Do("POST", "/echo", "", text^, bodyN);
				c.reqMin := bodyN + 1; r2 := c.Do("POST", "/echo", "", text^, bodyN)
			| 7: c.reqEnc := WebEncoding.gzip; c.reqMin := 1000; r1 := c.Do("POST", "/strict", "", text^, bodyN)
			| 8: c.reqEnc := WebEncoding.gzip; c.reqMin := 0;
				r1 := c.Do("POST", "/echo", "Content-Encoding: identity" + 0DX + 0AX, text^, 300)
			END
		END;
		done := TRUE
	END Run;

	PROCEDURE RunOp (op: INTEGER): BOOLEAN;
		VAR j: Job; t0: LONGINT;
	BEGIN
		NEW(j); j.op := op; done := FALSE; Tasks.Start(j);
		t0 := Kernel.Time();
		WHILE ~done & (Kernel.Time() - t0 < 15000) DO Pump(2) END;
		RETURN done
	END RunOp;

	PROCEDURE SameText (r: WebH2Client.Response): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF r.bodyLen # bodyN THEN RETURN FALSE END;
		FOR i := 0 TO bodyN - 1 DO IF r.body[i] # text[i] THEN RETURN FALSE END END;
		RETURN TRUE
	END SameText;

	PROCEDURE TestDecodes*;
		VAR b, n: INTEGER;
	BEGIN
		UnitAssert.True(RunOp(1), "завершён");
		UnitAssert.EqualInt(WebH2Client.ok, err, "соединение");
		UnitAssert.EqualInt(WebH2Client.ok, r1.err, "без ошибки");
		UnitAssert.EqualInt(200, r1.status, "200");
		UnitAssert.True(r1.decoded, "распаковано");
		UnitAssert.True(SameText(r1), "тело");
		UnitAssert.True(~r1.Header("content-encoding", b, n), "content-encoding снят");
		UnitAssert.True(r1.Header("vary", b, n), "vary остался");
		UnitAssert.True(~r2.decoded, "маленький ответ не сжат");
		UnitAssert.EqualInt(4, r2.bodyLen, "тело маленького")
	END TestDecodes;

	PROCEDURE TestOff*;
		VAR b, n: INTEGER;
	BEGIN
		UnitAssert.True(RunOp(2), "завершён");
		UnitAssert.EqualInt(WebH2Client.ok, r1.err, "без ошибки");
		UnitAssert.EqualInt(bodyN, r1.bodyLen, "без accept-encoding — без сжатия");
		UnitAssert.True(~r1.decoded, "не распаковывалось");
		UnitAssert.True(r1.Header("vary", b, n), "vary и без сжатия")
	END TestOff;

	PROCEDURE TestOwnHeader*;
		(* свой accept-encoding: ответ как пришёл; deflate — тело сжато zlib, клиент не трогает *)
		VAR b, n, r: INTEGER; inf: WebDeflate.Inflater;
	BEGIN
		UnitAssert.True(RunOp(3), "завершён");
		UnitAssert.EqualInt(bodyN, r1.bodyLen, "identity");
		UnitAssert.True(~r2.decoded, "свой заголовок: не распаковано");
		UnitAssert.True(r2.Header("content-encoding", b, n) & WebHttp.NameIs(r2.head^, b, n, "deflate"), "deflate по запросу");
		UnitAssert.True(r2.bodyLen < bodyN, "тело сжато");
		inf := WebDeflate.NewInflater();
		r := inf.Inflate(r2.body^, 0, r2.bodyLen, WebDeflate.fZlib, 1000000);
		UnitAssert.EqualInt(WebDeflate.ok, r, "zlib-поток распаковывается");
		UnitAssert.EqualInt(bodyN, inf.outEnd - inf.outBeg, "длина")
	END TestOwnHeader;

	PROCEDURE TestBomb*;
	BEGIN
		UnitAssert.True(RunOp(4), "завершён");
		UnitAssert.EqualInt(WebH2Client.errTooBig, r1.err, "предел maxBody на результат");
		UnitAssert.EqualInt(WebH2Client.ok, r2.err, "под пределом");
		UnitAssert.EqualInt(bombN, r2.bodyLen, "8 МБ")
	END TestBomb;

	PROCEDURE TestBadBody*;
	BEGIN
		UnitAssert.True(RunOp(5), "завершён");
		UnitAssert.EqualInt(WebH2Client.errEncoding, r1.err, "заявлен deflate, тело не сжато")
	END TestBadBody;

	PROCEDURE TestRequestEncoding*;
		(* тело запроса сжимается клиентом (reqEnc, ADR 0202) — сервер распаковывает его и на потоке h2; короче reqMin — как есть *)
		VAR b, n: INTEGER; name: ARRAY 16 OF SHORTCHAR;
	BEGIN
		FOR encN := WebEncoding.gzip TO WebEncoding.zstd DO
			WebEncoding.Name(encN, name);
			UnitAssert.True(RunOp(6), "завершён");
			UnitAssert.EqualInt(WebH2Client.ok, r1.err, "без ошибки");
			UnitAssert.EqualInt(200, r1.status, "200");
			UnitAssert.True(r1.Header("x-decoded", b, n) & (r1.head[b] = ORD("y")), "сервер распаковал тело " + name);
			UnitAssert.True(SameText(r1), "тело эхом");
			UnitAssert.True(r2.Header("x-decoded", b, n) & (r2.head[b] = ORD("n")), "короче reqMin — без сжатия");
			UnitAssert.True(SameText(r2), "тело эхом без сжатия")
		END
	END TestRequestEncoding;

	PROCEDURE TestRequestOwnEncoding*;
		(* свой Content-Encoding в headers: тело уже закодировано, клиент его не сжимает *)
		VAR b, n: INTEGER;
	BEGIN
		UnitAssert.True(RunOp(8), "завершён");
		UnitAssert.EqualInt(WebH2Client.ok, r1.err, "без ошибки");
		UnitAssert.True(r1.Header("x-decoded", b, n) & (r1.head[b] = ORD("n")), "свой Content-Encoding — без сжатия");
		UnitAssert.EqualInt(300, r1.bodyLen, "тело как есть")
	END TestRequestOwnEncoding;

	PROCEDURE TestRequest415*;
		(* сервер не принимает сжатое тело (415): клиент один раз повторяет запрос без сжатия *)
	BEGIN
		strictN := 0; srv.SetRequestDecoding(FALSE);	(* обработчик видит Content-Encoding *)
		UnitAssert.True(RunOp(7), "завершён");
		UnitAssert.EqualInt(WebH2Client.ok, r1.err, "без ошибки");
		UnitAssert.EqualInt(200, r1.status, "после 415 — повтор без сжатия");
		UnitAssert.EqualInt(2, strictN, "два запроса: сжатый и несжатый");
		UnitAssert.True(SameText(r1), "тело дошло как есть")
	END TestRequest415;

END Web_devH2Compress.

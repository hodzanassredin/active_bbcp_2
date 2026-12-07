MODULE Web_devCompress;
(** Тесты сжатия ответов (ADR 0128) на localhost: WebServer.SetCompression по Accept-Encoding (gzip, deflate, веса,
	«*», identity), типы и размеры, HEAD, ответ с Content-Encoding от обработчика, Vary, без выделений в рабочем режиме;
	WebClient: запрос Accept-Encoding, распаковка gzip и deflate, снятие полей, отключение, собственный Accept-Encoding,
	повреждённое тело и «бомба». Сервер и клиентские задачи крутит один насос: Services.actionHook.Step и Poller.Wait. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, CommStreams, CommTCP, WebHttp, WebDeflate, WebServer, WebClient,
		UnitAssert;

	CONST
		crlf = 0DX + 0AX;
		rxCap = 1024 * 1024;
		bodyN = 20000;
		bombN = 8 * 1024 * 1024;

	TYPE
		H = POINTER TO RECORD (WebServer.Handler) END;
		Job = POINTER TO RECORD (Tasks.Task) op, mode: INTEGER END;

	VAR
		srv: WebServer.Server;
		cli: CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen: INTEGER;
		text, rnd: POINTER TO ARRAY OF BYTE;
		bomb: POINTER TO ARRAY OF BYTE; bombLen: INTEGER;
		inf: WebDeflate.Inflater;
		seed: LONGINT;
		base: ARRAY 64 OF SHORTCHAR;
		cl: WebClient.Client;
		res: WebClient.Response;
		done: BOOLEAN;

	PROCEDURE Rnd (): INTEGER;
	BEGIN
		seed := (seed * 1103515245 + 12345) MOD 2147483648;
		RETURN SHORT(seed DIV 256)
	END Rnd;

	PROCEDURE FillText (n: INTEGER);
		VAR i, w, j: INTEGER; words: ARRAY 8 OF ARRAY 16 OF CHAR;
	BEGIN
		words[0] := "alpha "; words[1] := "beta "; words[2] := "gamma "; words[3] := "<td>cell</td> "; words[4] := "delta, ";
		words[5] := '{"id": 17} '; words[6] := "epsilon "; words[7] := "zeta ";
		seed := 5; i := 0;
		WHILE i < n DO
			w := Rnd() MOD 8; j := 0;
			WHILE (words[w][j] # 0X) & (i < n) DO text[i] := S.VAL(BYTE, ORD(words[w][j])); INC(i); INC(j) END
		END
	END FillText;

	(* --- обработчик ------------------------------------------------------------------------------------- *)

	PROCEDURE (h: H) Serve (c: WebServer.Conn);
	BEGIN
		IF c.PathIs("/text") THEN c.ReplyAt(200, "text/plain", text^, 0, bodyN)
		ELSIF c.PathIs("/json") THEN c.ReplyAt(200, "application/json; charset=utf-8", text^, 0, 5000)
		ELSIF c.PathIs("/svg") THEN c.ReplyAt(200, "image/svg+xml", text^, 0, 3000)
		ELSIF c.PathIs("/small") THEN c.ReplyAt(200, "text/plain", text^, 0, 100)
		ELSIF c.PathIs("/bin") THEN c.ReplyAt(200, "application/octet-stream", text^, 0, bodyN)
		ELSIF c.PathIs("/rand") THEN c.ReplyAt(200, "text/plain", rnd^, 0, 4000)
		ELSIF c.PathIs("/pre") THEN c.AddHeader("Content-Encoding", "br"); c.ReplyAt(200, "text/plain", text^, 0, 3000)
		ELSIF c.PathIs("/range") THEN c.AddHeader("Content-Range", "bytes 0-2999/9999"); c.ReplyAt(206, "text/plain", text^, 0, 3000)
		ELSIF c.PathIs("/nocontent") THEN c.ReplyAt(204, "text/plain", text^, 0, 0)
		ELSIF c.PathIs("/bad") THEN c.AddHeader("Content-Encoding", "gzip"); c.ReplyAt(200, "application/octet-stream", text^, 0, 3000)
		ELSIF c.PathIs("/bomb") THEN c.AddHeader("Content-Encoding", "gzip"); c.ReplyAt(200, "application/octet-stream", bomb^, 0, bombLen)
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE Pump (ms: LONGINT);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END; srv.Expire UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup*;
		VAR h: H; p: INTEGER; t: ARRAY 8 OF SHORTCHAR; i: INTEGER; z: ARRAY 65536 OF BYTE; d: WebDeflate.Deflater;
	BEGIN
		IF text = NIL THEN
			NEW(text, bodyN + 100); NEW(rnd, 4000); FillText(bodyN);
			FOR i := 0 TO 3999 DO rnd[i] := S.VAL(BYTE, Rnd()) END;
			(* «бомба»: 8 МБ нулей, сжатых gzip *)
			d := WebDeflate.NewDeflater(9);
			d.Begin(WebDeflate.fGzip, FALSE);
			FOR i := 0 TO LEN(z) - 1 DO z[i] := 0 END;
			FOR i := 1 TO bombN DIV LEN(z) DO d.Write(z, 0, LEN(z)) END;
			d.Finish;
			NEW(bomb, d.outLen); S.MOVE(S.ADR(d.out[0]), S.ADR(bomb[0]), d.outLen); bombLen := d.outLen;
			inf := WebDeflate.NewInflater()
		END;
		srv := WebServer.NewServer(); NEW(h);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.SetCompression(256, 6);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		p := srv.Port();
		t[0] := SHORT(CHR(48 + p DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + p DIV 1000 MOD 10));
		t[2] := SHORT(CHR(48 + p DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + p DIV 10 MOD 10));
		t[4] := SHORT(CHR(48 + p MOD 10)); t[5] := 0X;
		base := "http://127.0.0.1:"; base := base + t;
		rxLen := 0; cli := NIL; cl := WebClient.New(); res := NIL; done := FALSE
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		IF cl # NIL THEN cl.CloseIdle; cl := NIL END;
		srv.CloseAll; Pump(20); srv := NIL
	END Teardown;

	(* --- сырой клиент ----------------------------------------------------------------------------------- *)

	PROCEDURE Connect (): BOOLEAN;
		VAR r, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		adr := "127.0.0.1:";
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := adr + t;
		CommTCP.NewStream("", adr, cli, r);
		Pump(5);
		rxLen := 0;
		RETURN (r = CommStreams.done) & (cli # NIL)
	END Connect;

	PROCEDURE Send (IN s: ARRAY OF SHORTCHAR);
		VAR b: ARRAY 2048 OF BYTE; n, w, k: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		k := 0;
		WHILE k < n DO cli.WriteBytes(b, k, n - k, w); INC(k, w); IF w = 0 THEN Pump(1) END END
	END Send;

	PROCEDURE Recv;
		VAR n: INTEGER;
	BEGIN
		cli.ReadBytes(rx, rxLen, rxCap - rxLen, n);
		IF n > 0 THEN INC(rxLen, n) END
	END Recv;

	PROCEDURE Find (IN pat: ARRAY OF SHORTCHAR; from: INTEGER): INTEGER;
		(* индекс pat в принятом с позиции from или -1 *)
		VAR i, j, m: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		FOR i := from TO rxLen - m DO
			j := 0;
			WHILE (j < m) & (rx[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN RETURN i END
		END;
		RETURN -1
	END Find;

	PROCEDURE HeadEnd (): INTEGER;
		(* индекс после пустой строки заголовка или -1 *)
		VAR i: INTEGER;
	BEGIN
		i := Find(crlf + crlf, 0);
		IF i < 0 THEN RETURN -1 END;
		RETURN i + 4
	END HeadEnd;

	PROCEDURE ContentLength (): INTEGER;
		VAR i, v, he: INTEGER;
	BEGIN
		i := Find("Content-Length: ", 0);
		IF i < 0 THEN RETURN -1 END;
		INC(i, 16); v := 0;
		WHILE (i < rxLen) & (rx[i] >= 48) & (rx[i] <= 57) DO v := v * 10 + rx[i] - 48; INC(i) END;
		RETURN v
	END ContentLength;

	PROCEDURE Get (IN path, ae: ARRAY OF SHORTCHAR; method: ARRAY OF SHORTCHAR): BOOLEAN;
		(* запрос и ответ целиком (по Content-Length); TRUE, если ответ получен *)
		VAR req: ARRAY 512 OF SHORTCHAR; t0: LONGINT; he, cl: INTEGER;
	BEGIN
		rxLen := 0;
		req := method$ + " "; req := req + path; req := req + " HTTP/1.1" + crlf + "Host: t" + crlf;
		IF ae # "-" THEN req := req + "Accept-Encoding: "; req := req + ae; req := req + crlf END;
		req := req + crlf;
		Send(req);
		t0 := Kernel.Time();
		LOOP
			Pump(1); Recv;
			he := HeadEnd();
			IF he >= 0 THEN
				cl := ContentLength();
				IF (method = "HEAD") OR (cl <= 0) OR (rxLen >= he + cl) THEN RETURN TRUE END
			END;
			IF Kernel.Time() - t0 > 3000 THEN RETURN FALSE END
		END
	END Get;

	PROCEDURE Encoding (): INTEGER;
		(* 0 — без, 1 — gzip, 2 — deflate *)
	BEGIN
		IF Find("Content-Encoding: gzip", 0) >= 0 THEN RETURN 1 END;
		IF Find("Content-Encoding: deflate", 0) >= 0 THEN RETURN 2 END;
		RETURN 0
	END Encoding;

	PROCEDURE SameText (IN b: ARRAY OF BYTE; beg, n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO IF b[beg + i] # text[i] THEN RETURN FALSE END END;
		RETURN TRUE
	END SameText;

	PROCEDURE Check (IN path, ae: ARRAY OF SHORTCHAR; want: INTEGER; n: INTEGER; IN what: ARRAY OF CHAR);
		(* ответ на path с Accept-Encoding ae: кодирование want; тело — первые n байт text *)
		VAR he, r, cl, fmt: INTEGER;
	BEGIN
		UnitAssert.True(Get(path, ae, "GET"), what + ": ответ");
		he := HeadEnd(); cl := ContentLength();
		UnitAssert.EqualInt(want, Encoding(), what + ": кодирование");
		UnitAssert.EqualInt(rxLen - he, cl, what + ": Content-Length = длина тела");
		IF want = 0 THEN
			UnitAssert.EqualInt(n, cl, what + ": длина без сжатия");
			UnitAssert.True(SameText(rx, he, n), what + ": тело")
		ELSE
			UnitAssert.True(cl < n, what + ": сжатое короче");
			IF want = 1 THEN fmt := WebDeflate.fGzip ELSE fmt := WebDeflate.fZlib END;
			inf.Reset;
			r := inf.Inflate(rx, he, cl, fmt, 1000000);
			UnitAssert.EqualInt(WebDeflate.ok, r, what + ": распаковка");
			UnitAssert.EqualInt(n, inf.outEnd - inf.outBeg, what + ": длина после распаковки");
			UnitAssert.True(SameText(inf.out^, inf.outBeg, n), what + ": данные")
		END
	END Check;

	(* --- сервер ----------------------------------------------------------------------------------------- *)

	PROCEDURE TestGzip*;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		Check("/text", "gzip", 1, bodyN, "gzip");
		UnitAssert.True(Find("Vary: Accept-Encoding", 0) >= 0, "Vary");
		Check("/text", "gzip, deflate", 1, bodyN, "gzip, deflate: gzip предпочтителен");
		Check("/json", "gzip", 1, 5000, "json");
		Check("/svg", "gzip", 1, 3000, "svg")
	END TestGzip;

	PROCEDURE TestDeflate*;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		Check("/text", "deflate", 2, bodyN, "deflate");
		Check("/text", "gzip;q=0, deflate", 2, bodyN, "gzip;q=0, deflate");
		Check("/text", "gzip;q=0.5, deflate;q=0.9", 2, bodyN, "deflate весомее");
		Check("/text", "deflate;q=0.1, gzip;q=0.2", 1, bodyN, "gzip весомее")
	END TestDeflate;

	PROCEDURE TestNegotiation*;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		Check("/text", "*", 1, bodyN, "*");
		Check("/text", "identity", 0, bodyN, "identity");
		Check("/text", "gzip;q=0", 0, bodyN, "gzip;q=0");
		Check("/text", "*;q=0, deflate", 2, bodyN, "*;q=0, deflate");
		Check("/text", "br", 0, bodyN, "br — не знаем");
		Check("/text", "GZIP", 1, bodyN, "регистр");
		Check("/text", "-", 0, bodyN, "без Accept-Encoding");
		UnitAssert.True(Find("Vary: Accept-Encoding", 0) >= 0, "Vary и без Accept-Encoding");
		Check("/text", "x-gzip", 1, bodyN, "x-gzip")
	END TestNegotiation;

	PROCEDURE TestNotCompressed*;
		(* маленькое тело, неподходящий тип, несжимаемое, чужое кодирование, 206, 204 *)
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		Check("/small", "gzip", 0, 100, "меньше порога");
		Check("/bin", "gzip", 0, bodyN, "octet-stream");
		UnitAssert.EqualInt(-1, Find("Vary: Accept-Encoding", 0), "для типа без сжатия нет Vary");
		UnitAssert.True(Get("/rand", "gzip", "GET"), "несжимаемое");
		UnitAssert.EqualInt(0, Encoding(), "несжимаемое остаётся как есть");
		UnitAssert.EqualInt(4000, ContentLength(), "длина несжимаемого");
		Check("/pre", "gzip", 0, 3000, "кодирование от обработчика остаётся");
		UnitAssert.True(Find("Content-Encoding: br", 0) >= 0, "br остался");
		UnitAssert.True(Get("/range", "gzip", "GET"), "206");
		UnitAssert.EqualInt(0, Encoding(), "206 не сжат");
		UnitAssert.True(Get("/nocontent", "gzip", "GET"), "204");
		UnitAssert.EqualInt(0, Encoding(), "204 не сжат")
	END TestNotCompressed;

	PROCEDURE TestMutNoVary*;
		(* порча: Vary не ставится — проверка наличия Vary должна краснеть *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutNoVary};
		Check("/text", "gzip", 1, bodyN, "gzip");
		UnitAssert.True(Find("Vary: Accept-Encoding", 0) >= 0, "Vary");
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «без Vary» ловится")
	END TestMutNoVary;

	PROCEDURE TestMutIgnoreQ*;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutIgnoreQ};
		Check("/text", "gzip;q=0", 0, bodyN, "gzip;q=0");
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «вес q=0 не учитывается» ловится")
	END TestMutIgnoreQ;

	PROCEDURE TestMutKeepLarger*;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutKeepLarger};
		UnitAssert.True(Get("/rand", "gzip", "GET"), "несжимаемое");
		UnitAssert.EqualInt(0, Encoding(), "несжимаемое остаётся как есть");
		UnitAssert.EqualInt(4000, ContentLength(), "длина несжимаемого");
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «сжатое длиннее исходного берётся» ловится")
	END TestMutKeepLarger;

	PROCEDURE TestHead*;
		VAR cl, he: INTEGER;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		UnitAssert.True(Get("/text", "gzip", "GET"), "GET");
		cl := ContentLength();
		UnitAssert.True(Get("/text", "gzip", "HEAD"), "HEAD");
		he := HeadEnd();
		UnitAssert.EqualInt(1, Encoding(), "HEAD: кодирование");
		UnitAssert.EqualInt(cl, ContentLength(), "HEAD: та же длина, что у GET");
		Pump(20); Recv;
		UnitAssert.EqualInt(he, rxLen, "HEAD: без тела")
	END TestHead;

	PROCEDURE TestDisabled*;
	BEGIN
		srv.SetCompression(0, 6);
		UnitAssert.True(Connect(), "клиент");
		Check("/text", "gzip", 0, bodyN, "SetCompression(0) выключает");
		UnitAssert.EqualInt(-1, Find("Vary: Accept-Encoding", 0), "без Vary")
	END TestDisabled;

	PROCEDURE TestPipelinedGzip*;
		(* десять запросов подряд на одном соединении: все ответы распаковываются *)
		VAR i, p, cl, he, r, ok: INTEGER; t0: LONGINT;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		rxLen := 0;
		FOR i := 1 TO 10 DO Send("GET /text HTTP/1.1" + crlf + "Host: t" + crlf + "Accept-Encoding: gzip" + crlf + crlf) END;
		t0 := Kernel.Time(); ok := 0; p := 0;
		WHILE (ok < 10) & (Kernel.Time() - t0 < 3000) DO
			Pump(2); Recv;
			(* разбираем ответы по порядку *)
			LOOP
				he := Find(crlf + crlf, p);
				IF he < 0 THEN EXIT END;
				INC(he, 4);
				cl := 0; i := Find("Content-Length: ", p);
				IF (i < 0) OR (i > he) THEN EXIT END;
				INC(i, 16); WHILE (i < rxLen) & (rx[i] >= 48) & (rx[i] <= 57) DO cl := cl * 10 + rx[i] - 48; INC(i) END;
				IF rxLen < he + cl THEN EXIT END;
				inf.Reset;
				r := inf.Inflate(rx, he, cl, WebDeflate.fGzip, 1000000);
				IF (r = WebDeflate.ok) & (inf.outEnd - inf.outBeg = bodyN) & SameText(inf.out^, inf.outBeg, bodyN) THEN INC(ok) END;
				p := he + cl
			END
		END;
		UnitAssert.EqualInt(10, ok, "десять сжатых ответов подряд")
	END TestPipelinedGzip;

	PROCEDURE TestProcNoAllocations*;
		(* после разогрева сжатые ответы не выделяют память *)
		VAR i: INTEGER; a0, a1: LONGINT;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		FOR i := 1 TO 20 DO UnitAssert.True(Get("/text", "gzip", "GET"), "разогрев") END;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 100 DO
			UnitAssert.True(Get("/text", "gzip", "GET"), "ответ");
			UnitAssert.True(Get("/json", "deflate", "GET"), "ответ")
		END;
		a1 := Kernel.AllocCount();
		(* сам тест выделяет немного (строки запроса на стеке — нет); допускаем только выделения клиента Unit *)
		UnitAssert.True(a1 - a0 < 20, "200 сжатых ответов без выделений на стороне сервера")
	END TestProcNoAllocations;

	(* --- клиент ----------------------------------------------------------------------------------------- *)

	PROCEDURE (t: Job) Run;
		VAR u: ARRAY 128 OF SHORTCHAR; none: ARRAY 1 OF BYTE;
	BEGIN
		CASE t.op OF
			1: u := base + "/text"; res := cl.Get(u)
		| 2: u := base + "/bad"; res := cl.Get(u)
		| 3: u := base + "/bomb"; res := cl.Get(u)
		| 4: u := base + "/text"; res := cl.Do("GET", u, "Accept-Encoding: identity" + crlf, none, 0)
		| 5: u := base + "/small"; res := cl.Get(u)
		| 6: u := base + "/text"; res := cl.Do("HEAD", u, "", none, 0)
		END;
		done := TRUE
	END Run;

	PROCEDURE RunOp (op: INTEGER): BOOLEAN;
		VAR j: Job; t0: LONGINT;
	BEGIN
		NEW(j); j.op := op; done := FALSE; Tasks.Start(j);
		t0 := Kernel.Time();
		WHILE ~done & (Kernel.Time() - t0 < 5000) DO Pump(2) END;
		RETURN done
	END RunOp;

	PROCEDURE TestClientDecodes*;
		VAR b, n: INTEGER;
	BEGIN
		UnitAssert.True(RunOp(1), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.EqualInt(200, res.status, "200");
		UnitAssert.True(res.decoded, "распаковано");
		UnitAssert.EqualInt(bodyN, res.bodyLen, "длина");
		UnitAssert.True(SameText(res.body^, 0, bodyN), "тело");
		UnitAssert.True(~res.Header("content-encoding", b, n), "Content-Encoding снят");
		UnitAssert.True(~res.Header("content-length", b, n), "Content-Length снят");
		UnitAssert.True(res.Header("content-type", b, n), "прочие поля остались");
		UnitAssert.True(res.Header("vary", b, n), "Vary остался")
	END TestClientDecodes;

	PROCEDURE TestClientSmall*;
		(* без сжатия ответ идёт как есть *)
		VAR b, n: INTEGER;
	BEGIN
		UnitAssert.True(RunOp(5), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.True(~res.decoded, "не сжато — не распаковано");
		UnitAssert.EqualInt(100, res.bodyLen, "длина");
		UnitAssert.True(res.Header("content-length", b, n), "Content-Length на месте")
	END TestClientSmall;

	PROCEDURE TestClientOff*;
		VAR b, n: INTEGER;
	BEGIN
		cl.compress := FALSE;
		UnitAssert.True(RunOp(1), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.EqualInt(bodyN, res.bodyLen, "без Accept-Encoding сервер не сжимает");
		UnitAssert.True(~res.decoded, "не распаковывалось")
	END TestClientOff;

	PROCEDURE TestClientOwnHeader*;
		(* свой Accept-Encoding: клиент ничего не делает с телом *)
	BEGIN
		UnitAssert.True(RunOp(4), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.EqualInt(bodyN, res.bodyLen, "identity — не сжато");
		UnitAssert.True(~res.decoded, "не распаковывалось")
	END TestClientOwnHeader;

	PROCEDURE TestClientBadBody*;
		(* заявлен gzip, тело — не gzip *)
	BEGIN
		UnitAssert.True(RunOp(2), "завершён");
		UnitAssert.EqualInt(WebClient.errEncoding, res.err, "ошибка кодирования");
		UnitAssert.EqualInt(200, res.status, "статус виден")
	END TestClientBadBody;

	PROCEDURE TestClientBomb*;
		(* 8 МБ нулей в нескольких килобайтах: предел maxBody действует на результат *)
	BEGIN
		cl.maxBody := 1000000;
		UnitAssert.True(RunOp(3), "завершён");
		UnitAssert.EqualInt(WebClient.errTooBig, res.err, "предел размера результата");
		cl.maxBody := 16 * 1024 * 1024;
		UnitAssert.True(RunOp(3), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "под пределом — распаковано");
		UnitAssert.EqualInt(bombN, res.bodyLen, "8 МБ")
	END TestClientBomb;

	PROCEDURE TestClientHead*;
	BEGIN
		UnitAssert.True(RunOp(6), "завершён");
		UnitAssert.EqualInt(WebClient.ok, res.err, "без ошибки");
		UnitAssert.EqualInt(0, res.bodyLen, "HEAD без тела");
		UnitAssert.True(~res.decoded, "не распаковывалось")
	END TestClientHead;

END Web_devCompress.

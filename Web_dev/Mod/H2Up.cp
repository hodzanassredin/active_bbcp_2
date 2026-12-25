MODULE Web_devH2Up;
(** Потоковый приём тела запроса по HTTP/2 (ADR 0133): Handler.BodyLimit > 0 — поток запроса идёт в Handler.Chunk по
	мере прихода DATA, как у HTTP/1.1 (ADR 0126). WebUpload (multipart) принимает 3 МиБ при пределе тела сервера 64 КиБ;
	предел maxTotal действует и для h2 (413 сразу по длине, 413 по ходу, потом RST_STREAM NO_ERROR); окно потока
	возвращается по мере чтения; несходство длины с заголовком, заключительные поля запроса, отказ из Chunk, сброс потока
	клиентом. Обработчик без потока видит тело целиком, как прежде. Клиент кадров — Web_devH2Client по h2c. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, WebHttp, WebMultipart, WebServer, WebH2, WebUpload,
		H := Web_devH2Client, UnitAssert;

	CONST
		mb = 1048576;
		crlf = 0DX + 0AX;
		pre = "--XyZ" + crlf + 'Content-Disposition: form-data; name="note"' + crlf + crlf + "hi" + crlf
			+ "--XyZ" + crlf + 'Content-Disposition: form-data; name="f"; filename="big.bin"' + crlf
			+ "Content-Type: application/octet-stream" + crlf + crlf;
		post = crlf + "--XyZ--" + crlf;
		ctype = "content-type=multipart/form-data; boundary=XyZ";

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;

		(* потоковый обработчик без разбора: считает куски и байты, видит заключительные поля, может отказать *)
		Cnt = POINTER TO RECORD (WebServer.Handler)
			limit: INTEGER;
			chunks, bytes, served: INTEGER;
			empties: INTEGER; tail: ARRAY 32 OF SHORTCHAR;	(* пустые вызовы Chunk и поле, увиденное в них *)
			abortAt: INTEGER;
			streamed: BOOLEAN;
			sum: LONGINT;
			last: WebServer.Conn;		(* соединение последнего куска *)
			same: BOOLEAN			(* Serve на том же соединении, что куски *)
		END;

		Count = POINTER TO RECORD (WebUpload.Receiver)
			parts, ends, dones: INTEGER;
			fileBytes, fieldBytes: LONGINT;
			bad: INTEGER;
			cur: BOOLEAN; pos: INTEGER;
			inLen: INTEGER;
			streamed: BOOLEAN
		END;

	VAR
		srv: WebServer.Server;
		cli: CommStreams.Stream;
		rcv: Count;
		cnt: Cnt;
		big, small: WebUpload.Handler;
		data: POINTER TO ARRAY OF BYTE;
		preLen, postLen: INTEGER;
		tmp: ARRAY 400 OF SHORTCHAR;
		cb: ARRAY 120000 OF BYTE;	(* тело chunked для h2c по Upgrade *)

	PROCEDURE (h: Hd) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work;
	BEGIN
		w := c.w;
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello h2")
		ELSIF c.PathIs("/echo") THEN
			IF w.bodyLen = 0 THEN c.ReplyStr(200, "text/plain", "empty")
			ELSE c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE (h: Cnt) BodyLimit (c: WebServer.Conn): INTEGER;
	BEGIN
		RETURN h.limit
	END BodyLimit;

	PROCEDURE (h: Cnt) Chunk (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, end: INTEGER);
		VAR i: INTEGER;
	BEGIN
		INC(h.chunks); INC(h.bytes, end - beg); h.last := c;
		IF beg = end THEN INC(h.empties); IF c.RequestTrailer("x-checksum", h.tail) THEN END END;
		FOR i := beg TO end - 1 DO INC(h.sum, x[i] MOD 256) END;
		IF (h.abortAt > 0) & (h.bytes >= h.abortAt) THEN c.Abort(422) END
	END Chunk;

	PROCEDURE (h: Cnt) Serve (c: WebServer.Conn);
		VAR t: ARRAY 32 OF SHORTCHAR;
	BEGIN
		INC(h.served); h.streamed := c.Streamed(); h.same := c = h.last;
		IF ~c.RequestTrailer("x-checksum", t) THEN t := "-" END;
		c.ReplyStr(200, "text/plain", "ok " + t)
	END Serve;

	PROCEDURE (r: Count) Begin (IN p: WebMultipart.Parser): BOOLEAN;
	BEGIN
		INC(r.parts); r.cur := p.isFile; r.pos := 0;
		RETURN TRUE
	END Begin;

	PROCEDURE (r: Count) Data (IN x: ARRAY OF BYTE; beg, end: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF r.cur THEN
			FOR i := beg TO end - 1 DO
				IF x[i] MOD 256 # r.pos MOD 251 THEN INC(r.bad) END;
				INC(r.pos)
			END;
			INC(r.fileBytes, end - beg)
		ELSE INC(r.fieldBytes, end - beg) END;
		RETURN TRUE
	END Data;

	PROCEDURE (r: Count) End (): BOOLEAN;
	BEGIN
		INC(r.ends);
		RETURN TRUE
	END End;

	PROCEDURE (r: Count) Done (c: WebServer.Conn);
	BEGIN
		INC(r.dones); r.inLen := LEN(c.w.in^); r.streamed := c.Streamed();
		c.ReplyStr(200, "text/plain", "stored")
	END Done;

	PROCEDURE Must (cond: BOOLEAN; IN m: ARRAY OF CHAR): BOOLEAN;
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

	PROCEDURE Setup*;
		VAR h: Hd;
	BEGIN
		srv := WebServer.NewServer(); NEW(h); NEW(rcv); NEW(cnt);
		big := WebUpload.NewHandler(rcv, 8 * mb, 6 * mb, 4096, 8);
		small := WebUpload.NewHandler(rcv, 10000, 1000, 100, 4);
		cnt.limit := 1000000;
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.Handle("/up", {WebHttp.mPost}, TRUE, big);
		srv.Handle("/small", {WebHttp.mPost}, TRUE, small);
		srv.Handle("/lim", {WebHttp.mPost}, TRUE, cnt);
		srv.SetLimits(1000, 8192, 16384, 65536);
		WebH2.Install(srv);
		WebH2.EnableH2c(srv, TRUE, TRUE);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		H.idle := Pump; cli := NIL; WebUpload.mutations := {};
		NEW(data, 3 * mb + 4096)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		WebUpload.mutations := {};
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL; data := NIL
	END Teardown;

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

	PROCEDURE Start (): BOOLEAN;
	BEGIN
		IF ~Connect() THEN RETURN FALSE END;
		H.Open(cli, TRUE);
		RETURN H.UntilCond(1, 3000) & H.UntilCond(2, 3000)
	END Start;

	PROCEDURE UntilStatus (idx, ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (H.status[idx] = 0) & (H.rst[idx] < 0) & (Kernel.Time() - t0 < ms) DO H.Wait(2) END;
		RETURN H.status[idx] # 0
	END UntilStatus;

	PROCEDURE Num (n: INTEGER; OUT s: ARRAY OF SHORTCHAR);
		VAR d: ARRAY 16 OF SHORTCHAR; i, k: INTEGER;
	BEGIN
		k := 0;
		REPEAT d[k] := SHORT(CHR(48 + n MOD 10)); n := n DIV 10; INC(k) UNTIL n = 0;
		FOR i := 0 TO k - 1 DO s[i] := d[k - 1 - i] END;
		s[k] := 0X
	END Num;

	PROCEDURE Compose (n: INTEGER; closed: BOOLEAN): INTEGER;
		(* data := note + файл в n байт (образец i MOD 251) [+ закрывающая граница]; длина *)
		VAR i, pos: INTEGER; t: ARRAY 400 OF SHORTCHAR;
	BEGIN
		t := pre;
		FOR i := 0 TO preLen - 1 DO data[i] := S.VAL(BYTE, ORD(t[i])) END;
		pos := preLen;
		FOR i := 0 TO n - 1 DO data[pos + i] := S.VAL(BYTE, i MOD 251) END;
		INC(pos, n);
		IF closed THEN
			t := post;
			FOR i := 0 TO postLen - 1 DO data[pos + i] := S.VAL(BYTE, ORD(t[i])) END;
			INC(pos, postLen)
		END;
		RETURN pos
	END Compose;

	PROCEDURE Shift (from, n: INTEGER);
		(* data[from, from + n) — в начало *)
	BEGIN
		S.MOVE(S.ADR(data[from]), S.ADR(data[0]), n)
	END Shift;

	PROCEDURE Post (sid: INTEGER; IN path: ARRAY OF SHORTCHAR; len: INTEGER; withLen: BOOLEAN);
		(* заголовки POST multipart; len — длина тела в заголовке (если withLen) *)
		VAR t: ARRAY 16 OF SHORTCHAR;
	BEGIN
		IF withLen THEN
			Num(len, t);
			H.Request(sid, "POST", path, ctype + "|content-length=" + t, FALSE)
		ELSE H.Request(sid, "POST", path, ctype, FALSE) END
	END Post;

	PROCEDURE Reset;
	BEGIN
		rcv.parts := 0; rcv.ends := 0; rcv.dones := 0; rcv.fileBytes := 0; rcv.fieldBytes := 0; rcv.bad := 0;
		rcv.cur := FALSE; rcv.pos := 0; rcv.inLen := 0; rcv.streamed := FALSE;
		cnt.chunks := 0; cnt.empties := 0; cnt.tail := ""; cnt.bytes := 0; cnt.served := 0; cnt.abortAt := 0; cnt.streamed := FALSE; cnt.sum := 0; cnt.last := NIL; cnt.same := FALSE
	END Reset;

	PROCEDURE BodyIs (sid: INTEGER; IN want: ARRAY OF CHAR): BOOLEAN;
		VAR b: ARRAY 64 OF CHAR;
	BEGIN
		H.Body(sid, b);
		RETURN b = want
	END BodyIs;

	(* --- WebUpload по h2 ------------------------------------------------------------------------------------ *)

	PROCEDURE LargeScenario;
		(* 3 МиБ при maxBody 64 КиБ: целы и верны, соединение не копит тело, окно потока возвращается по ходу чтения *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(3 * mb, TRUE);
		Post(1, "/up", n, TRUE);
		IF ~Must(H.SendBody(1, data^, n, TRUE), "окна: клиент отправил всё тело") THEN RETURN END;
		UnitAssert.True(H.Until(1, 8000), "ответ");
		UnitAssert.EqualInt(200, H.status[0], "200");
		UnitAssert.True(BodyIs(1, "stored"), "ответ получателя");
		UnitAssert.EqualInt(1, rcv.dones, "Done один раз");
		UnitAssert.EqualInt(2, rcv.parts, "две части");
		UnitAssert.True(rcv.fileBytes = 3 * mb, "файл целиком");
		UnitAssert.EqualInt(0, rcv.bad, "байты файла верны");
		UnitAssert.True(rcv.streamed, "тело пришло потоком");
		UnitAssert.True(rcv.inLen <= 131072, "буфер виртуального соединения не вырос вслед за телом")
	END LargeScenario;

	PROCEDURE TestLargeStreamed*;
	BEGIN LargeScenario
	END TestLargeStreamed;

	PROCEDURE TestNoContentLength*;
		(* без длины в заголовке тело идёт chunked в виртуальное соединение; результат тот же *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(300000, TRUE);
		Post(1, "/up", 0, FALSE);
		IF ~Must(H.SendBody(1, data^, n, TRUE), "тело отправлено") THEN RETURN END;
		UnitAssert.True(H.Until(1, 5000), "ответ");
		UnitAssert.EqualInt(200, H.status[0], "200");
		UnitAssert.True(rcv.fileBytes = 300000, "файл целиком");
		UnitAssert.EqualInt(0, rcv.bad, "байты верны");
		UnitAssert.True(rcv.streamed, "потоком")
	END TestNoContentLength;

	PROCEDURE TestIncremental*;
		(* байты доходят до получателя до конца запроса: часть тела уже принята, пока клиент не прислал остальное *)
		VAR n, first: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(600000, TRUE);
		Post(1, "/up", n, TRUE);
		first := 200000;
		IF ~Must(H.SendBody(1, data^, first, FALSE), "первая часть") THEN RETURN END;
		H.Wait(150);
		UnitAssert.True(rcv.fileBytes > 150000, "получатель уже видит файл, запрос не закончен");
		UnitAssert.EqualInt(0, rcv.dones, "ответа ещё нет");
		Shift(first, n - first);
		IF ~Must(H.SendBody(1, data^, n - first, TRUE), "остальное") THEN RETURN END;
		UnitAssert.True(H.Until(1, 5000), "ответ");
		UnitAssert.True(rcv.fileBytes = 600000, "файл целиком");
		UnitAssert.EqualInt(1, rcv.dones, "Done один раз")
	END TestIncremental;

	PROCEDURE TestWindowReturned*;
		(* окно потока возвращается порциями по ходу чтения, а не накапливается и не теряется *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(400000, TRUE);
		Post(1, "/up", n, TRUE);
		IF ~Must(H.SendBody(1, data^, n, TRUE), "тело отправлено") THEN RETURN END;
		UnitAssert.True(H.Until(1, 5000), "ответ");
		UnitAssert.True(H.winUpd[0] >= 400000 DIV 65536, "окно потока обновлялось по ходу (WINDOW_UPDATE на поток)");
		UnitAssert.True(H.connWinUpd >= 400000 DIV 65536, "и окно соединения")
	END TestWindowReturned;

	(* --- пределы ---------------------------------------------------------------------------------------------- *)

	PROCEDURE TestLimitByLength*;
		(* длина в заголовке больше maxTotal: 413 сразу, тело не нужно; сервер просит клиента остановиться (RST NO_ERROR) *)
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		Post(1, "/small", 50000, TRUE);
		IF ~Must(UntilStatus(0, 3000), "ответ без тела запроса") THEN RETURN END;
		UnitAssert.EqualInt(413, H.status[0], "413");
		UnitAssert.True(H.UntilRst(1, 2000), "RST_STREAM");
		UnitAssert.EqualInt(WebH2.eNone, H.rst[0], "NO_ERROR: ответ целый, клиент прекращает отправку");
		UnitAssert.EqualInt(0, rcv.parts, "получатель ничего не видел")
	END TestLimitByLength;

	PROCEDURE TestLimitOnTheFly*;
		(* длины нет: предел сказывается по ходу (413 на куске), клиент ещё шлёт; соединение остаётся годным *)
		VAR n, i: INTEGER; ok: BOOLEAN;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(30000, FALSE);
		Post(1, "/small", 0, FALSE);
		ok := H.SendBody(1, data^, 8000, FALSE);
		FOR i := 1 TO 5 DO IF ok THEN ok := H.SendBody(1, data^, 8000, FALSE) END END;
		IF ~Must(UntilStatus(0, 3000), "ответ") THEN RETURN END;
		UnitAssert.EqualInt(413, H.status[0], "413 по ходу тела");
		UnitAssert.True(H.UntilRst(1, 2000), "RST_STREAM");
		UnitAssert.EqualInt(WebH2.eNone, H.rst[0], "NO_ERROR");
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "следующий поток");
		UnitAssert.EqualInt(200, H.status[1], "соединение живо");
		UnitAssert.EqualInt(1, srv.conns, "виртуальных соединений не осталось")
	END TestLimitOnTheFly;

	PROCEDURE TestAbortFromChunk*;
		(* отказ из Chunk (c.Abort): статус обработчика, потом RST NO_ERROR; соединение живо *)
		VAR n: INTEGER;
	BEGIN
		Reset; cnt.abortAt := 20000;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(60000, FALSE);
		H.Request(1, "POST", "/lim", "", FALSE);
		IF ~Must(H.SendBody(1, data^, 60000, FALSE), "тело") THEN RETURN END;
		IF ~Must(UntilStatus(0, 3000), "ответ") THEN RETURN END;
		UnitAssert.EqualInt(422, H.status[0], "422 из Chunk");
		UnitAssert.True(H.UntilRst(1, 2000), "RST_STREAM");
		UnitAssert.EqualInt(WebH2.eNone, H.rst[0], "NO_ERROR");
		UnitAssert.EqualInt(0, cnt.served, "Serve не звали");
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "следующий поток");
		UnitAssert.EqualInt(200, H.status[1], "соединение живо");
		cnt.abortAt := 0
	END TestAbortFromChunk;

	(* --- ошибки запроса ------------------------------------------------------------------------------------- *)

	PROCEDURE TestShortBody*;
		(* тела меньше, чем в Content-Length: ошибка потока PROTOCOL_ERROR (RFC 9113, 8.1.1) *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(100, FALSE);
		H.Request(1, "POST", "/lim", "content-length=5000", FALSE);
		IF ~Must(H.SendBody(1, data^, 100, TRUE), "тело") THEN RETURN END;
		UnitAssert.True(H.UntilRst(1, 3000), "RST_STREAM");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[0], "PROTOCOL_ERROR");
		UnitAssert.EqualInt(0, cnt.served, "обработчик не отвечал")
	END TestShortBody;

	PROCEDURE TestLongBody*;
		(* тела больше, чем в Content-Length: ошибка потока, лишнее не уходит соединению как следующий запрос *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(300, FALSE);
		H.Request(1, "POST", "/lim", "content-length=100", FALSE);
		IF ~Must(H.SendBody(1, data^, 300, FALSE), "тело без конца потока") THEN RETURN END;
		UnitAssert.True(H.UntilRst(1, 3000), "RST_STREAM сразу, не дожидаясь конца потока");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[0], "PROTOCOL_ERROR");
		UnitAssert.EqualInt(0, cnt.served, "обработчик не отвечал: лишнее не принято за следующий запрос");
		UnitAssert.EqualInt(0, cnt.bytes, "и до обработчика не дошло")
	END TestLongBody;

	PROCEDURE TestNotMultipart*;
		(* тело не multipart: WebUpload не берёт его потоком (предел 0), оно собирается целиком, как прежде: 415 *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(100, FALSE);
		H.Request(1, "POST", "/up", "content-type=text/plain|content-length=100", FALSE);
		IF ~Must(H.SendBody(1, data^, 100, TRUE), "тело") THEN RETURN END;
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(415, H.status[0], "415");
		UnitAssert.EqualInt(0, rcv.parts, "не разбиралось")
	END TestNotMultipart;

	PROCEDURE TestIncomplete*;
		(* multipart без закрывающей границы: поток закончен, Serve — 400 *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(5000, FALSE);
		Post(1, "/up", 0, FALSE);
		IF ~Must(H.SendBody(1, data^, n, TRUE), "тело") THEN RETURN END;
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(400, H.status[0], "400: тело не закончено");
		UnitAssert.EqualInt(0, rcv.dones, "Done не звали")
	END TestIncomplete;

	PROCEDURE TrailersScenario;
		(* заключительные поля запроса после потокового тела видны обработчику в Serve *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(1000, FALSE);
		H.Request(1, "POST", "/lim", "", FALSE);
		IF ~Must(H.SendBody(1, data^, 1000, FALSE), "тело") THEN RETURN END;
		H.Custom(1, "x-checksum=abc|content-length=7", TRUE);
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(200, H.status[0], "200");
		UnitAssert.True(BodyIs(1, "ok abc"), "заключительное поле X-Checksum передано; content-length отброшено");
		UnitAssert.EqualInt(1000, cnt.bytes, "тело целиком");
		UnitAssert.True(cnt.streamed, "потоком");
		UnitAssert.EqualInt(1, cnt.empties, "заключительные поля — один пустой вызов Chunk");
		UnitAssert.True(cnt.tail = "abc", "поле видно в Chunk (тот же путь, что HTTP/1.1)")
	END TrailersScenario;

	PROCEDURE TestRequestTrailers*;
	BEGIN TrailersScenario
	END TestRequestTrailers;

	PROCEDURE TestBigTrailersAfterReply*;
		(* потоковый запрос: обработчик уже ответил (отказ из Chunk), HEADERS ответа ушли, тело ответа ждёт окна (у клиента
		   окно 0); заключительные поля запроса больше hdrList — второго ответа (431) быть не должно (RFC 9113, 8.1): поток
		   сбрасывается, соединение живо *)
		VAR n, i, j, k, before: INTEGER; spec: ARRAY 20000 OF SHORTCHAR;
	BEGIN
		Reset; cnt.abortAt := 500;
		IF ~Must(Start(), "старт") THEN RETURN END;
		H.SetWindow(0); H.Wait(30);
		n := Compose(1000, FALSE);
		H.Request(1, "POST", "/lim", "", FALSE);
		IF ~Must(H.SendBody(1, data^, 1000, FALSE), "тело") THEN RETURN END;
		IF ~Must(UntilStatus(0, 3000), "ответ") THEN RETURN END;
		UnitAssert.EqualInt(422, H.status[0], "422 из Chunk");
		H.Wait(50);
		UnitAssert.EqualInt(-1, H.rst[0], "поток ещё жив: тело ответа ждёт окна");
		before := H.hdrsDone;
		k := 0;
		FOR i := 0 TO 59 DO		(* 60 полей по 4 + 250 байт (+32 на поле): больше hdrList (16384) *)
			IF i > 0 THEN spec[k] := "|"; INC(k) END;
			spec[k] := "x"; spec[k + 1] := SHORT(CHR(97 + i DIV 26)); spec[k + 2] := SHORT(CHR(97 + i MOD 26)); spec[k + 3] := "-";
			spec[k + 4] := "="; INC(k, 5);
			FOR j := 0 TO 249 DO spec[k] := "v"; INC(k) END
		END;
		spec[k] := 0X;
		H.Split(1, spec, 8000, TRUE);
		UnitAssert.True(H.UntilRst(1, 2000), "RST_STREAM");
		UnitAssert.EqualInt(before, H.hdrsDone, "второго HEADERS ответа нет");
		UnitAssert.EqualInt(422, H.status[0], "статус прежний");
		H.SetWindow(65535);
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "следующий поток");
		UnitAssert.EqualInt(200, H.status[1], "соединение живо");
		cnt.abortAt := 0
	END TestBigTrailersAfterReply;

	PROCEDURE TestClientReset*;
		(* клиент сбросил поток посреди загрузки: виртуальное соединение закрыто, соединение h2 годно *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(200000, FALSE);
		Post(1, "/up", 0, FALSE);
		IF ~Must(H.SendBody(1, data^, 70000, FALSE), "часть") THEN RETURN END;
		H.Wait(60);
		UnitAssert.EqualInt(2, srv.conns, "h2 и виртуальное соединение запроса");
		H.Rst(1, WebH2.eCancel);
		H.Wait(100);
		UnitAssert.EqualInt(1, srv.conns, "виртуальное соединение закрыто");
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "следующий поток");
		UnitAssert.EqualInt(200, H.status[1], "соединение живо")
	END TestClientReset;

	PROCEDURE TestParallel*;
		(* два потока загружают одновременно: каждый получает своё *)
		VAR n, half: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(100000, FALSE);
		H.Request(1, "POST", "/lim", "", FALSE);
		H.Request(3, "POST", "/lim", "", FALSE);
		half := 50000;
		IF ~Must(H.SendBody(1, data^, half, FALSE) & H.SendBody(3, data^, half, FALSE), "первые части") THEN RETURN END;
		Shift(half, n - half);
		IF ~Must(H.SendBody(3, data^, n - half, TRUE) & H.SendBody(1, data^, n - half, TRUE), "остальное") THEN RETURN END;
		UnitAssert.True(H.Until(1, 3000) & H.Until(3, 3000), "оба ответа");
		UnitAssert.EqualInt(2, cnt.served, "оба обслужены");
		UnitAssert.EqualInt(2 * n, cnt.bytes, "байты двух потоков")
	END TestParallel;

	(* --- h2c по Upgrade: тело запроса HTTP/1.1 потоком (ADR 0144) ---------------------------------------------- *)

	PROCEDURE SendHead (IN s: ARRAY OF SHORTCHAR);
		VAR b: ARRAY 1024 OF BYTE; n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		H.Raw(b, n)
	END SendHead;

	PROCEDURE UpHead (IN path, extra: ARRAY OF SHORTCHAR);
		(* голова POST с Upgrade: h2c; extra — поля длины или кодирования, каждое с CRLF *)
		VAR t: ARRAY 512 OF SHORTCHAR;
	BEGIN
		H.Open(cli, FALSE);
		t := "POST "; t := t + path + " HTTP/1.1" + crlf + "Host: t" + crlf;
		t := t + extra + "Connection: Upgrade, HTTP2-Settings" + crlf + "Upgrade: h2c" + crlf + "HTTP2-Settings: AAQAAP__" + crlf + crlf;
		SendHead(t)
	END UpHead;

	PROCEDURE Switched (): BOOLEAN;
		(* 101 получен, приглашение клиента послано, SETTINGS сервера и подтверждение наших пришли *)
	BEGIN
		IF ~Must(H.OpenUpgrade(cli), "ответ 101") THEN RETURN FALSE END;
		RETURN Must(H.UntilCond(1, 3000) & H.UntilCond(2, 3000), "SETTINGS после перехода")
	END Switched;

	PROCEDURE NextStream;
		(* после тела HTTP/1.1 и перехода соединение годно для новых потоков *)
		VAR b: ARRAY 64 OF CHAR;
	BEGIN
		H.Request(3, "GET", "/hello", "", TRUE);
		UnitAssert.True(H.Until(3, 3000), "второй поток после перехода");
		H.Body(3, b); UnitAssert.EqualStr("Hello h2", b, "ответ второго потока")
	END NextStream;

	PROCEDURE UpgradeScenario;
		(* 3 МиБ multipart при maxBody 64 КиБ: тело идёт обработчику потоком, ответ — на потоке 1 *)
		VAR n: INTEGER; t: ARRAY 16 OF SHORTCHAR;
	BEGIN
		Reset;
		IF ~Must(Connect(), "клиент") THEN RETURN END;
		n := Compose(3 * mb, TRUE);
		Num(n, t);
		UpHead("/up", "Content-Type: multipart/form-data; boundary=XyZ" + crlf + "Content-Length: " + t + crlf);
		H.Raw(data^, n);
		IF ~Switched() THEN RETURN END;
		UnitAssert.True(H.Until(1, 8000), "ответ на поток 1");
		UnitAssert.EqualInt(200, H.status[0], "200");
		UnitAssert.True(BodyIs(1, "stored"), "ответ получателя");
		UnitAssert.EqualInt(1, rcv.dones, "Done один раз");
		UnitAssert.True(rcv.fileBytes = 3 * mb, "файл целиком");
		UnitAssert.EqualInt(0, rcv.bad, "байты файла верны");
		UnitAssert.True(rcv.streamed, "тело пришло потоком");
		UnitAssert.True(rcv.inLen <= 131072, "буфер виртуального соединения не вырос вслед за телом");
		NextStream
	END UpgradeScenario;

	PROCEDURE TestUpgradeStreamed*;
	BEGIN UpgradeScenario
	END TestUpgradeStreamed;

	PROCEDURE TestUpgradeChunked*;
		(* chunked-тело с заключительным полем: куски по 10000, поле X-Checksum доходит до Serve *)
		VAR i, k, pos: INTEGER; t: ARRAY 64 OF SHORTCHAR;
	BEGIN
		Reset;
		IF ~Must(Connect(), "клиент") THEN RETURN END;
		pos := 0;
		FOR k := 0 TO 9 DO
			t := "2710" + crlf;
			FOR i := 0 TO 5 DO cb[pos] := S.VAL(BYTE, ORD(t[i])); INC(pos) END;
			FOR i := 0 TO 9999 DO cb[pos] := S.VAL(BYTE, (k * 10000 + i) MOD 251); INC(pos) END;
			cb[pos] := 13; cb[pos + 1] := 10; INC(pos, 2)
		END;
		t := "0" + crlf + "X-Checksum: abc" + crlf + "Content-Length: 7" + crlf + crlf;
		i := 0; WHILE t[i] # 0X DO cb[pos] := S.VAL(BYTE, ORD(t[i])); INC(pos); INC(i) END;
		UpHead("/lim", "Transfer-Encoding: chunked" + crlf);
		H.Raw(cb, pos);
		IF ~Switched() THEN RETURN END;
		UnitAssert.True(H.Until(1, 5000), "ответ на поток 1");
		UnitAssert.EqualInt(200, H.status[0], "200");
		UnitAssert.True(BodyIs(1, "ok abc"), "заключительное поле передано");
		UnitAssert.EqualInt(1, cnt.served, "Serve один раз");
		UnitAssert.EqualInt(100000, cnt.bytes, "тело целиком");
		UnitAssert.True(cnt.chunks > 1, "кусками");
		UnitAssert.True(cnt.streamed, "потоком");
		UnitAssert.True(cnt.same, "куски и Serve — одно соединение");
		NextStream
	END TestUpgradeChunked;

	PROCEDURE TestUpgradeIncremental*;
		(* обработчик видит байты до конца тела; ответа до конца нет *)
		VAR n, k: INTEGER; t: ARRAY 16 OF SHORTCHAR;
	BEGIN
		Reset;
		IF ~Must(Connect(), "клиент") THEN RETURN END;
		n := 300000; Num(n, t);
		UpHead("/lim", "Content-Length: " + t + crlf);
		H.Raw(data^, 200000);
		Pump(150);
		UnitAssert.True(cnt.bytes >= 150000, "обработчик уже видит тело");
		UnitAssert.EqualInt(0, cnt.served, "ответа ещё нет");
		cli.ReadBytes(cb, 0, 100, k);
		UnitAssert.EqualInt(0, k, "101 — только после тела (curl, получив 101 посреди тела, перестаёт слать)");
		H.Raw(data^, n - 200000);
		IF ~Switched() THEN RETURN END;
		UnitAssert.True(H.Until(1, 5000), "ответ");
		UnitAssert.True(BodyIs(1, "ok -"), "ответ обработчика");
		UnitAssert.EqualInt(n, cnt.bytes, "тело целиком");
		UnitAssert.EqualInt(1, cnt.served, "Serve один раз");
		UnitAssert.True(cnt.same, "куски и Serve — одно соединение")
	END TestUpgradeIncremental;

	PROCEDURE TestUpgradeEarlyReply*;
		(* отказ из Chunk раньше конца тела: 101 и ответ уходят сразу, остаток тела HTTP/1.1 отбрасывается, после него — кадры *)
		VAR n: INTEGER; t: ARRAY 16 OF SHORTCHAR;
	BEGIN
		Reset; cnt.abortAt := 50000;
		IF ~Must(Connect(), "клиент") THEN RETURN END;
		n := 300000; Num(n, t);
		UpHead("/lim", "Content-Length: " + t + crlf);
		H.Raw(data^, n);
		IF ~Switched() THEN RETURN END;
		UnitAssert.True(UntilStatus(0, 3000), "ответ");
		UnitAssert.EqualInt(422, H.status[0], "отказ обработчика на потоке 1");
		UnitAssert.EqualInt(0, cnt.served, "Serve не звали");
		NextStream
	END TestUpgradeEarlyReply;

	PROCEDURE TestUpgradeBadChunk*;
		(* неверная строка размера куска после перехода: соединение закрывается, обработчик не обслужен *)
	BEGIN
		Reset;
		IF ~Must(Connect(), "клиент") THEN RETURN END;
		UpHead("/lim", "Transfer-Encoding: chunked" + crlf);
		SendHead("5" + crlf + "abcde" + crlf + "zz" + crlf + crlf);
		Pump(100);
		UnitAssert.EqualInt(0, cnt.served, "не обслужен");
		UnitAssert.True(H.Closed(3000), "соединение закрыто")
	END TestUpgradeBadChunk;

	PROCEDURE TestUpgradeWholeBody*;
		(* обработчик без потока: тело принимается целиком до перехода, как прежде *)
		VAR b: ARRAY 64 OF CHAR;
	BEGIN
		Reset;
		IF ~Must(Connect(), "клиент") THEN RETURN END;
		UpHead("/echo", "Content-Length: 5" + crlf);
		SendHead("abcde");
		IF ~Switched() THEN RETURN END;
		UnitAssert.True(H.Until(1, 3000), "ответ");
		H.Body(1, b); UnitAssert.EqualStr("abcde", b, "эхо")
	END TestUpgradeWholeBody;

	(* --- без потока: прежнее поведение ---------------------------------------------------------------------- *)

	PROCEDURE TestWholeBodyUnchanged*;
		(* обработчик без BodyLimit: тело собирается целиком, Serve видит его; больше maxBody — 413 и RST *)
		VAR n: INTEGER;
	BEGIN
		Reset;
		IF ~Must(Start(), "старт") THEN RETURN END;
		n := Compose(500, FALSE);
		H.Request(1, "POST", "/echo", "content-length=500", FALSE);
		IF ~Must(H.SendBody(1, data^, 500, TRUE), "тело") THEN RETURN END;
		UnitAssert.True(H.Until(1, 3000), "ответ");
		UnitAssert.EqualInt(200, H.status[0], "200");
		UnitAssert.EqualInt(500, H.bodyLen[0], "эхо целиком");
		n := Compose(100000, FALSE);
		H.Request(3, "POST", "/echo", "", FALSE);
		IF H.SendBody(3, data^, 100000, TRUE) THEN END;
		UnitAssert.True(UntilStatus(1, 3000), "ответ на большое");
		UnitAssert.EqualInt(413, H.status[1], "413 по maxBody сервера")
	END TestWholeBodyUnchanged;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebUpload.mutations := {m};
		sc;
		WebUpload.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	PROCEDURE TestMutNoStream*;
		(* порча WebUpload.mutNoStream: тело копится целиком (BodyLimit = 0), по h2 это упирается в maxBody — ловится *)
	BEGIN
		UnitAssert.True(Red(WebUpload.mutNoStream, LargeScenario), "тело, копящееся целиком, ловится")
	END TestMutNoStream;

	PROCEDURE TestMutNoTrailerChunk*;
		(* порча WebServer.mutNoTrailerChunk: заключительные поля по h2 не доходят до Chunk — ловится *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutNoTrailerChunk};
		TrailersScenario;
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча ловится")
	END TestMutNoTrailerChunk;

BEGIN
	tmp := pre; preLen := LEN(tmp$);
	tmp := post; postLen := LEN(tmp$)
END Web_devH2Up.

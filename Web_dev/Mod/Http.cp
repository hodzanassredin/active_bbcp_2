MODULE Web_devHttp;
(** Тесты WebHttp: разбор заголовка при любом разрезе потока, пределы 414/431,
	подмена запроса (TE + CL), тело по длине и chunked при любом разрезе,
	дата, запись ответа. *)

	IMPORT S := SYSTEM, WebHttp, UnitAssert;

	CONST cap = 4096;

	VAR buf: ARRAY cap OF BYTE;

	PROCEDURE Load (IN s: ARRAY OF SHORTCHAR; OUT n: INTEGER);
	BEGIN
		n := 0;
		WHILE s[n] # 0X DO buf[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END
	END Load;

	PROCEDURE Parse (IN s: ARRAY OF SHORTCHAR; OUT r: WebHttp.Request; OUT res: INTEGER);
		VAR n: INTEGER;
	BEGIN
		Load(s, n);
		r.Reset; r.Parse(buf, 0, n, WebHttp.defMaxLine, WebHttp.defMaxHeader, res)
	END Parse;

	PROCEDURE TestSimple*;
		VAR r: WebHttp.Request; res, b, l: INTEGER;
	BEGIN
		Parse("GET /a/b?x=1 HTTP/1.1" + 0DX + 0AX + "Host: h" + 0DX + 0AX + "X-A:  v w " + 0DX + 0AX
			+ "Connection: keep-alive" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(WebHttp.done, res, "done");
		UnitAssert.EqualInt(WebHttp.mGet, r.method, "GET");
		UnitAssert.EqualInt(4, r.pathLen, "путь /a/b");
		UnitAssert.EqualInt(8, r.uriLen, "uri с запросом");
		UnitAssert.True(r.Header(buf, "x-a", b, l), "заголовок найден без учёта регистра");
		UnitAssert.EqualInt(3, l, "значение без пробелов по краям");
		UnitAssert.True(~r.closeConn, "keep-alive");
		UnitAssert.EqualInt(-1, r.contentLength, "нет Content-Length")
	END TestSimple;

	PROCEDURE TestHttp10*;
		VAR r: WebHttp.Request; res: INTEGER;
	BEGIN
		Parse("GET / HTTP/1.0" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(WebHttp.done, res, "1.0 без Host разрешён");
		UnitAssert.True(r.closeConn, "1.0 закрывает");
		Parse("GET / HTTP/1.1" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(WebHttp.error, res, "1.1 без Host");
		UnitAssert.EqualInt(400, r.status, "400");
		Parse("GET / HTTP/2.0" + 0DX + 0AX + "Host: a" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(505, r.status, "505")
	END TestHttp10;

	PROCEDURE TestBad*;
		VAR r: WebHttp.Request; res: INTEGER;
	BEGIN
		Parse("GET" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(400, r.status, "нет uri");
		Parse("GET / HTTP/1.1" + 0DX + 0AX + "Host: a" + 0DX + 0AX + "Bad Header: x" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(400, r.status, "пробел в имени");
		Parse("POST / HTTP/1.1" + 0DX + 0AX + "Host: a" + 0DX + 0AX + "Content-Length: 5" + 0DX + 0AX
			+ "Transfer-Encoding: chunked" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(400, r.status, "TE+CL — подмена запроса");
		Parse("POST / HTTP/1.1" + 0DX + 0AX + "Host: a" + 0DX + 0AX + "Content-Length: 5" + 0DX + 0AX
			+ "Content-Length: 6" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(400, r.status, "два разных CL");
		Parse("POST / HTTP/1.1" + 0DX + 0AX + "Host: a" + 0DX + 0AX + "Content-Length: 5x" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(400, r.status, "CL не число");
		Parse("POST / HTTP/1.1" + 0DX + 0AX + "Host: a" + 0DX + 0AX + "Transfer-Encoding: gzip" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(501, r.status, "TE не chunked");
		Parse("GET / HTTP/1.1" + 0DX + 0AX + "Host: a" + 0DX + 0AX + " folded: x" + 0DX + 0AX + 0DX + 0AX, r, res);
		UnitAssert.EqualInt(400, r.status, "obs-fold")
	END TestBad;

	(* Любой разрез потока: до конца заголовка — more, потом done с тем же headEnd *)
	PROCEDURE TestSplits*;
		VAR r: WebHttp.Request; res, n, cut: INTEGER; full: WebHttp.Request;
	BEGIN
		Load("POST /p HTTP/1.1" + 0DX + 0AX + "Host: a" + 0DX + 0AX + "Content-Length: 3" + 0DX + 0AX + 0DX + 0AX + "abc", n);
		full.Reset; full.Parse(buf, 0, n, 8192, 16384, res);
		UnitAssert.EqualInt(WebHttp.done, res, "целиком");
		FOR cut := 0 TO n DO
			r.Reset;
			r.Parse(buf, 0, cut, 8192, 16384, res);
			IF cut < full.headEnd THEN
				UnitAssert.EqualInt(WebHttp.more, res, "до конца заголовка — more")
			ELSE
				UnitAssert.EqualInt(WebHttp.done, res, "после — done");
				UnitAssert.EqualInt(full.headEnd, r.headEnd, "тот же конец заголовка")
			END
		END;
		(* повторные вызовы с растущим окном продолжают поиск, не начиная заново *)
		r.Reset; cut := 1;
		WHILE cut <= n DO
			r.Parse(buf, 0, cut, 8192, 16384, res);
			IF res # WebHttp.more THEN
				UnitAssert.EqualInt(full.headEnd, cut, "done ровно на последнем байте заголовка");
				UnitAssert.EqualInt(WebHttp.done, res, "done");
				cut := n
			END;
			INC(cut)
		END
	END TestSplits;

	PROCEDURE TestLimits*;
		VAR r: WebHttp.Request; res, i, n: INTEGER;
	BEGIN
		(* длинный URI без конца строки: 414 *)
		buf[0] := 71; buf[1] := 69; buf[2] := 84; buf[3] := 32; n := 4;
		FOR i := 1 TO 100 DO buf[n] := 97; INC(n) END;
		r.Reset; r.Parse(buf, 0, n, 50, 16384, res);
		UnitAssert.EqualInt(WebHttp.error, res, "строка длиннее предела");
		UnitAssert.EqualInt(414, r.status, "414");
		(* длинный заголовок: 431 *)
		Load("GET / HTTP/1.1" + 0DX + 0AX + "Host: a" + 0DX + 0AX + "X: ", n);
		FOR i := 1 TO 200 DO buf[n] := 97; INC(n) END;
		r.Reset; r.Parse(buf, 0, n, 8192, 100, res);
		UnitAssert.EqualInt(431, r.status, "431 без конца заголовка");
		(* много заголовков *)
		Load("GET / HTTP/1.1" + 0DX + 0AX + "Host: a" + 0DX + 0AX, n);
		FOR i := 1 TO WebHttp.maxHeaders + 2 DO
			buf[n] := 88; buf[n + 1] := 58; buf[n + 2] := 49; buf[n + 3] := 13; buf[n + 4] := 10; INC(n, 5)
		END;
		buf[n] := 13; buf[n + 1] := 10; INC(n, 2);
		r.Reset; r.Parse(buf, 0, n, 8192, 16384, res);
		UnitAssert.EqualInt(431, r.status, "слишком много заголовков")
	END TestLimits;

	PROCEDURE DechunkAll (n, step: INTEGER; limit: INTEGER; OUT body: ARRAY OF CHAR; OUT res: INTEGER; OUT status: INTEGER);
		(* buf[0, n) — тело chunked; подаём по step байт *)
		VAR r: WebHttp.Request; b: WebHttp.Body; beg, end, out, used, k: INTEGER;
	BEGIN
		r.Reset; r.chunked := TRUE;
		b.Init(r, limit);
		beg := 0; out := 0; res := WebHttp.more; end := 0;
		WHILE (res = WebHttp.more) & (beg < n) DO
			end := beg + step; IF end > n THEN end := n END;
			b.Feed(buf, beg, end, out, used, res);
			INC(beg, used)
		END;
		FOR k := 0 TO out - 1 DO body[k] := CHR(buf[k] MOD 256) END;
		body[out] := 0X;
		status := b.status
	END DechunkAll;

	PROCEDURE TestChunked*;
		VAR body: ARRAY 64 OF CHAR; res, n, step, status: INTEGER; src: ARRAY 128 OF SHORTCHAR;
	BEGIN
		src := "4" + 0DX + 0AX + "Wiki" + 0DX + 0AX + "5;ext=1" + 0DX + 0AX + "pedia" + 0DX + 0AX
			+ "E" + 0DX + 0AX + " in" + 0DX + 0AX + 0DX + 0AX + "chunks." + 0DX + 0AX + "0" + 0DX + 0AX
			+ "Tr: 1" + 0DX + 0AX + 0DX + 0AX;
		FOR step := 1 TO 40 DO
			Load(src, n);
			DechunkAll(n, step, 1000, body, res, status);
			UnitAssert.EqualInt(WebHttp.done, res, "chunked готов при любом шаге");
			UnitAssert.True(body = "Wikipedia in" + 0DX + 0AX + 0DX + 0AX + "chunks.", "тело собрано")
		END
	END TestChunked;

	PROCEDURE TestChunkedErrors*;
		VAR body: ARRAY 64 OF CHAR; res, n, status: INTEGER;
	BEGIN
		Load("zz" + 0DX + 0AX, n);
		DechunkAll(n, 100, 1000, body, res, status);
		UnitAssert.EqualInt(WebHttp.error, res, "не шестнадцатеричная длина");
		UnitAssert.EqualInt(400, status, "400");
		Load("10" + 0DX + 0AX + "aaaaaaaaaaaaaaaa" + 0DX + 0AX + "0" + 0DX + 0AX + 0DX + 0AX, n);
		DechunkAll(n, 100, 8, body, res, status);
		UnitAssert.EqualInt(413, status, "413 по пределу тела");
		Load("1" + 0DX + 0AX + "aXX", n);
		DechunkAll(n, 100, 100, body, res, status);
		UnitAssert.EqualInt(400, status, "нет CRLF после куска");
		Load("FFFFFFFFF" + 0DX + 0AX, n);
		DechunkAll(n, 100, 100, body, res, status);
		UnitAssert.EqualInt(413, status, "переполнение длины куска")
	END TestChunkedErrors;

	PROCEDURE TestChunkedNoTrailer*;
		VAR body: ARRAY 64 OF CHAR; res, n, status: INTEGER;
	BEGIN
		Load("3" + 0DX + 0AX + "abc" + 0DX + 0AX + "0" + 0DX + 0AX + 0DX + 0AX, n);
		DechunkAll(n, 100, 1000, body, res, status);
		UnitAssert.EqualInt(WebHttp.done, res, "без трейлеров: 0 CRLF CRLF — конец");
		UnitAssert.True(body = "abc", "тело")
	END TestChunkedNoTrailer;

	PROCEDURE FeedAll (n, step: INTEGER; VAR b: WebHttp.Body; OUT res: INTEGER);
		(* buf[0, n) — тело chunked, подаём по step байт; остаётся состояние b (в нём заключительные поля) *)
		VAR r: WebHttp.Request; beg, end, out, used: INTEGER;
	BEGIN
		r.Reset; r.chunked := TRUE;
		b.Init(r, 100000);
		beg := 0; out := 0; res := WebHttp.more;
		WHILE (res = WebHttp.more) & (beg < n) DO
			end := beg + step; IF end > n THEN end := n END;
			b.Feed(buf, beg, end, out, used, res);
			INC(beg, used)
		END
	END FeedAll;

	PROCEDURE TrailerIs (IN b: WebHttp.Body; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (s[i] # 0X) & (i < b.trLen) & (b.tr[i] MOD 256 = ORD(s[i])) DO INC(i) END;
		RETURN (s[i] = 0X) & (i = b.trLen)
	END TrailerIs;

	PROCEDURE TestChunkedTrailers*;
		(* заключительные поля сохраняются при любом разрезе; запрещённые (длина, адрес, учётные данные...) отбрасываются *)
		VAR b: WebHttp.Body; res, n, step: INTEGER; src: ARRAY 256 OF SHORTCHAR;
	BEGIN
		src := "3" + 0DX + 0AX + "abc" + 0DX + 0AX + "0" + 0DX + 0AX
			+ "X-Sum: 3 " + 0DX + 0AX + "Content-Length: 9" + 0DX + 0AX + "Host: evil" + 0DX + 0AX
			+ "x-b:" + 9X + "v w" + 0DX + 0AX + "AUTHORIZATION: Bearer z" + 0DX + 0AX + "Transfer-Encoding: chunked" + 0DX + 0AX
			+ 0DX + 0AX;
		FOR step := 1 TO 60 DO
			Load(src, n);
			FeedAll(n, step, b, res);
			UnitAssert.EqualInt(WebHttp.done, res, "хвост разобран при любом шаге");
			UnitAssert.True(TrailerIs(b, "X-Sum: 3" + 0DX + 0AX + "x-b:" + 9X + "v w" + 0DX + 0AX), "остались только допустимые поля")
		END
	END TestChunkedTrailers;

	PROCEDURE TestChunkedTrailersNone*;
		VAR b: WebHttp.Body; res, n: INTEGER;
	BEGIN
		Load("1" + 0DX + 0AX + "a" + 0DX + 0AX + "0" + 0DX + 0AX + 0DX + 0AX, n);
		FeedAll(n, 100, b, res);
		UnitAssert.EqualInt(WebHttp.done, res, "готов");
		UnitAssert.EqualInt(0, b.trLen, "полей нет");
		Load("1" + 0DX + 0AX + "a" + 0DX + 0AX + "0" + 0DX + 0AX + "Host: x" + 0DX + 0AX + 0DX + 0AX, n);
		FeedAll(n, 100, b, res);
		UnitAssert.EqualInt(WebHttp.done, res, "только запрещённое поле — готов");
		UnitAssert.EqualInt(0, b.trLen, "и оно отброшено")
	END TestChunkedTrailersNone;

	PROCEDURE TestChunkedTrailersBad*;
		VAR b: WebHttp.Body; res, n, i: INTEGER; big: ARRAY 600 OF SHORTCHAR;
	BEGIN
		Load("0" + 0DX + 0AX + "no colon" + 0DX + 0AX + 0DX + 0AX, n);
		FeedAll(n, 100, b, res);
		UnitAssert.EqualInt(400, b.status, "строка без двоеточия");
		Load("0" + 0DX + 0AX + "X A: 1" + 0DX + 0AX + 0DX + 0AX, n);
		FeedAll(n, 100, b, res);
		UnitAssert.EqualInt(400, b.status, "пробел в имени");
		Load("0" + 0DX + 0AX + "X-A: 1" + 0DX + 0AX + " fold" + 0DX + 0AX + 0DX + 0AX, n);
		FeedAll(n, 100, b, res);
		UnitAssert.EqualInt(400, b.status, "продолжение строки (obs-fold) запрещено");
		Load("0" + 0DX + 0AX + "X-A: a" + 1X + "b" + 0DX + 0AX + 0DX + 0AX, n);
		FeedAll(n, 100, b, res);
		UnitAssert.EqualInt(400, b.status, "управляющий байт в значении");
		Load("0" + 0DX + 0AX + "X-A: a" + 0DX + "b" + 0DX + 0AX + 0DX + 0AX, n);
		FeedAll(n, 100, b, res);
		UnitAssert.EqualInt(400, b.status, "CR внутри строки");
		(* принятые поля больше предела *)
		FOR i := 0 TO 590 DO big[i] := "v" END; big[591] := 0X;
		Load("0" + 0DX + 0AX + "X-A: " + big + 0DX + 0AX + "X-B: " + big + 0DX + 0AX + "X-C: " + big + 0DX + 0AX
			+ "X-D: " + big + 0DX + 0AX + 0DX + 0AX, n);
		FeedAll(n, 100, b, res);
		UnitAssert.EqualInt(431, b.status, "принятые поля не помещаются в Body.tr")
	END TestChunkedTrailersBad;

	PROCEDURE FeedLines (n: INTEGER; VAR b: WebHttp.Body; OUT res: INTEGER);
		(* «0» CRLF и n раз строка «Host: abc» CRLF (11 байт; поле отбрасывается), без пустой строки в конце *)
		VAR r: WebHttp.Request; out, used, i, k: INTEGER; line: ARRAY 16 OF SHORTCHAR;
	BEGIN
		r.Reset; r.chunked := TRUE; b.Init(r, 100000);
		Load("0" + 0DX + 0AX, k); out := 0; b.Feed(buf, 0, k, out, used, res);
		line := "Host: abc" + 0DX + 0AX;
		i := 0;
		WHILE (res = WebHttp.more) & (i < n) DO
			Load(line, k); out := 0; b.Feed(buf, 0, k, out, used, res); INC(i)
		END
	END FeedLines;

	PROCEDURE TestChunkedTrailersRaw*;
		(* отброшенные поля в Body.tr не копятся, но хвост без предела нельзя: больше 8192 байт — 431 *)
		VAR b: WebHttp.Body; res: INTEGER;
	BEGIN
		FeedLines(700, b, res);
		UnitAssert.EqualInt(WebHttp.more, res, "7700 байт отброшенных полей — в пределе");
		UnitAssert.EqualInt(0, b.trLen, "в Body.tr ничего");
		FeedLines(800, b, res);
		UnitAssert.EqualInt(WebHttp.error, res, "8800 байт — предел");
		UnitAssert.EqualInt(431, b.status, "431")
	END TestChunkedTrailersRaw;

	PROCEDURE TestChunkExtLimit*;
		(* расширение в строке размера куска ограничено: бесконечная строка без LF — 400, а не ожидание *)
		VAR b: WebHttp.Body; res, i, k: INTEGER; r: WebHttp.Request; out, used: INTEGER; x: ARRAY 64 OF BYTE;
	BEGIN
		r.Reset; r.chunked := TRUE; b.Init(r, 100000);
		x[0] := 49; x[1] := 59; FOR i := 2 TO 63 DO x[i] := 97 END;
		out := 0; res := WebHttp.more; k := 0;
		b.Feed(x, 0, 64, out, used, res);
		WHILE (res = WebHttp.more) & (k < 100) DO
			FOR i := 0 TO 63 DO x[i] := 97 END;
			out := 0; b.Feed(x, 0, 64, out, used, res); INC(k)
		END;
		UnitAssert.EqualInt(WebHttp.error, res, "расширение без конца отвергнуто");
		UnitAssert.EqualInt(400, b.status, "400")
	END TestChunkExtLimit;

	PROCEDURE TestLengthBody*;
		VAR r: WebHttp.Request; b: WebHttp.Body; out, used, res: INTEGER;
	BEGIN
		Load("abcdefXYZ", used);
		r.Reset; r.contentLength := 6;
		b.Init(r, 100);
		out := 0;
		b.Feed(buf, 0, 4, out, used, res);
		UnitAssert.EqualInt(WebHttp.more, res, "ещё нужно");
		UnitAssert.EqualInt(4, used, "съедено 4");
		b.Feed(buf, 4, 9, out, used, res);
		UnitAssert.EqualInt(WebHttp.done, res, "готово");
		UnitAssert.EqualInt(2, used, "лишнее — следующему запросу");
		UnitAssert.EqualInt(6, out, "тело 6 байт");
		r.contentLength := 1000;
		b.Init(r, 10);
		out := 0; b.Feed(buf, 0, 9, out, used, res);
		UnitAssert.EqualInt(WebHttp.more, res, "9 из лимита 10");
		b.Feed(buf, 0, 9, out, used, res);
		UnitAssert.EqualInt(413, b.status, "лимит тела")
	END TestLengthBody;

	PROCEDURE Q (IN list, tok: ARRAY OF SHORTCHAR): INTEGER;
		VAR n: INTEGER;
	BEGIN
		Load(list, n);
		RETURN WebHttp.QValue(buf, 0, n, tok)
	END Q;

	PROCEDURE TestQValue*;
		(* веса списка Accept-Encoding (RFC 9110, 12.4.2) *)
	BEGIN
		UnitAssert.EqualInt(1000, Q("gzip", "gzip"), "без q — 1000");
		UnitAssert.EqualInt(500, Q("gzip;q=0.5, deflate", "gzip"), "q=0.5");
		UnitAssert.EqualInt(1000, Q("gzip;q=0.5, deflate", "deflate"), "соседний без q");
		UnitAssert.EqualInt(0, Q("gzip;q=0", "gzip"), "q=0");
		UnitAssert.EqualInt(0, Q("gzip; q=0.000", "gzip"), "q=0.000 с пробелом");
		UnitAssert.EqualInt(123, Q("gzip;q=0.123", "gzip"), "тысячные");
		UnitAssert.EqualInt(1000, Q("gzip;q=1.000", "gzip"), "q=1.000");
		UnitAssert.EqualInt(0, Q("gzip;q=2", "gzip"), "больше 1 — отказ");
		UnitAssert.EqualInt(0, Q("gzip;q=x", "gzip"), "ошибочный вес читается как 0");
		UnitAssert.EqualInt(-1, Q("deflate, br", "gzip"), "токена нет");
		UnitAssert.EqualInt(1000, Q("GZIP", "gzip"), "регистр");
		UnitAssert.EqualInt(0, Q("*;q=0, deflate", "*"), "звёздочка с q=0");
		UnitAssert.EqualInt(-1, Q("", "gzip"), "пустой список");
		UnitAssert.EqualInt(-1, Q("gzipx", "gzip"), "имя целиком")
	END TestQValue;

	PROCEDURE TestDate*;
		VAR s: ARRAY 32 OF SHORTCHAR;
	BEGIN
		WebHttp.FormatDate(784111777, s);
		UnitAssert.True(s = "Sun, 06 Nov 1994 08:49:37 GMT", "пример RFC 9110");
		WebHttp.FormatDate(0, s);
		UnitAssert.True(s = "Thu, 01 Jan 1970 00:00:00 GMT", "эпоха");
		WebHttp.FormatDate(951782400, s);
		UnitAssert.True(s = "Tue, 29 Feb 2000 00:00:00 GMT", "29 февраля 2000")
	END TestDate;

	PROCEDURE TestResponse*;
		VAR out: ARRAY 64 OF BYTE; pos, i: INTEGER; ok: BOOLEAN; s: ARRAY 64 OF CHAR;
	BEGIN
		pos := 0;
		ok := WebHttp.PutStatusLine(out, pos, 404) & WebHttp.Put(out, pos, "Content-Length: ")
			& WebHttp.PutInt(out, pos, 1048576) & WebHttp.PutCrlf(out, pos);
		UnitAssert.True(ok, "поместилось");
		FOR i := 0 TO pos - 1 DO s[i] := CHR(out[i] MOD 256) END; s[pos] := 0X;
		UnitAssert.True(s = "HTTP/1.1 404 Not Found" + 0DX + 0AX + "Content-Length: 1048576" + 0DX + 0AX, "ответ");
		pos := 60;
		UnitAssert.True(~WebHttp.Put(out, pos, "0123456789"), "не поместилось");
		UnitAssert.EqualInt(60, pos, "pos не двигается")
	END TestResponse;

END Web_devHttp.

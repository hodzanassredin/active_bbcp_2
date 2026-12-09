MODULE WebClient;
(** Клиент HTTP/1.1 для задач: запрос «блокирует» задачу, не главный цикл.

	- пул keep-alive соединений по host:port (maxIdle штук, лишние закрываются);
	- перенаправления 301/302/303/307/308 с пределом (по умолчанию 10);
	- тела с Content-Length, chunked и «до закрытия»; предел размера тела;
	- три срока: соединение (connectMs), ожидание данных (readMs), весь запрос (totalMs);
	- повтор на свежем соединении, если пойманное из пула умерло, не дав ни байта ответа;
	- сжатие (ADR 0128, 0202): запрос несёт «Accept-Encoding: gzip, deflate, br, zstd», ответ с Content-Encoding gzip,
	  deflate, br или zstd распаковывается (Response.decoded; размер результата ограничен maxBody — защита от «бомбы»); свой Accept-Encoding
	  в headers отключает распаковку (тело остаётся как пришло); compress := FALSE выключает совсем. Тело запроса
	  сжимается, если задано reqEnc (WebEncoding.gzip, br, zstd, deflate) и тело не короче reqMin: поле Content-Encoding,
	  Content-Length — длина сжатого; свой Content-Encoding в headers отключает сжатие (тело уже закодировано); ответ 415 на
	  сжатое тело — один повтор без сжатия (RFC 7694, 3).

	Вызывать только из задачи (Tasks). Схема https пока не поддержана: err = errUrl.
	Ответ — запись Response: строка состояния, сырые заголовки и тело; значение
	заголовка — Response.Header. *)

	IMPORT Kernel, Tasks, Poller, AsyncIO, CommStreams, CommTCP, WebHttp, WebEncoding;

	CONST
		(* Response.err *)
		ok* = 0; errUrl* = 1; errConnect* = 2; errTimeout* = 3; errProto* = 4;
		errTooBig* = 5; errRedirects* = 6; errClosed* = 7;
		errEncoding* = 8;	(* Content-Encoding заявлен (gzip, deflate), но тело не распаковывается *)

		maxIdle = 16;
		maxHead = 65536;
		defBody = 16 * 1024 * 1024;

	TYPE
		Bytes* = POINTER TO ARRAY OF BYTE;

		Response* = POINTER TO RECORD
			err-: INTEGER;
			status-: INTEGER;
			head-: Bytes;			(* сырые заголовки: «Имя: значение» CRLF ... *)
			headLen-: INTEGER;
			body-: Bytes;
			bodyLen-: INTEGER;
			redirects-: INTEGER;
			reused-: BOOLEAN;		(* ответ пришёл по соединению из пула *)
			decoded-: BOOLEAN		(* тело распаковано по Content-Encoding (поля Content-Encoding и Content-Length сняты) *)
		END;

		Link = POINTER TO RECORD
			s: CommStreams.Stream;
			host: ARRAY 128 OF SHORTCHAR;
			port: INTEGER;
			buf: Bytes;			(* принятое, ещё не разобранное: buf[pos, end) *)
			pos, end: INTEGER
		END;

		Client* = POINTER TO RECORD
			connectMs*, readMs*, totalMs*: LONGINT;
			maxRedirects*: INTEGER;
			maxBody*: INTEGER;
			compress*: BOOLEAN;		(* просить gzip, deflate, br и zstd и распаковывать ответ; по умолчанию да *)
			reqEnc*, reqMin*: INTEGER;	(* сжатие тела запроса: кодирование (WebEncoding, none — нет) и наименьшая длина тела *)
			codec: WebEncoding.Codec;
			idle: ARRAY maxIdle OF Link;
			nIdle-: INTEGER;
			connects-, reuses-: INTEGER
		END;

		Url = RECORD
			host: ARRAY 128 OF SHORTCHAR;
			port: INTEGER;
			path: ARRAY 2048 OF SHORTCHAR
		END;

	PROCEDURE New* (): Client;
		VAR c: Client;
	BEGIN
		NEW(c);
		c.connectMs := 5000; c.readMs := 15000; c.totalMs := 60000;
		c.maxRedirects := 10; c.maxBody := defBody; c.compress := TRUE;
		RETURN c
	END New;

	PROCEDURE (c: Client) CloseIdle*, NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO c.nIdle - 1 DO c.idle[i].s.Close; c.idle[i] := NIL END;
		c.nIdle := 0
	END CloseIdle;

	(* --- адрес --------------------------------------------------------------- *)

	PROCEDURE Starts (IN s, p: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (p[i] # 0X) & (s[i] = p[i]) DO INC(i) END;
		RETURN p[i] = 0X
	END Starts;

	PROCEDURE ParseUrl (IN s: ARRAY OF SHORTCHAR; OUT u: Url): BOOLEAN;
		(* http://host[:port][/path] *)
		VAR i, n, p: INTEGER;
	BEGIN
		IF ~Starts(s, "http://") THEN RETURN FALSE END;
		i := 7; n := 0;
		WHILE (s[i] # 0X) & (s[i] # "/") & (s[i] # ":") & (s[i] # "?") DO
			IF n >= LEN(u.host) - 1 THEN RETURN FALSE END;
			u.host[n] := s[i]; INC(n); INC(i)
		END;
		u.host[n] := 0X;
		IF n = 0 THEN RETURN FALSE END;
		u.port := 80;
		IF s[i] = ":" THEN
			INC(i); p := 0;
			IF (s[i] < "0") OR (s[i] > "9") THEN RETURN FALSE END;
			WHILE (s[i] >= "0") & (s[i] <= "9") & (p < 65536) DO p := p * 10 + ORD(s[i]) - 48; INC(i) END;
			IF (p < 1) OR (p > 65535) THEN RETURN FALSE END;
			u.port := p
		END;
		n := 0;
		IF s[i] # "/" THEN u.path[0] := "/"; n := 1 END;
		WHILE (s[i] # 0X) & (s[i] # "#") DO
			IF n >= LEN(u.path) - 1 THEN RETURN FALSE END;
			u.path[n] := s[i]; INC(n); INC(i)
		END;
		u.path[n] := 0X;
		RETURN TRUE
	END ParseUrl;

	(* --- время и ввод-вывод со сроками -------------------------------------------- *)

	PROCEDURE Left (deadline: LONGINT): LONGINT;
		VAR l: LONGINT;
	BEGIN
		l := deadline - Kernel.Time();
		IF l < 0 THEN l := 0 END;
		RETURN l
	END Left;

	PROCEDURE Min (a, b: LONGINT): LONGINT;
	BEGIN
		IF a < b THEN RETURN a ELSE RETURN b END
	END Min;

	PROCEDURE WriteAll (s: CommStreams.Stream; IN x: ARRAY OF BYTE; len: INTEGER; deadline: LONGINT): INTEGER;
		(* ok / errTimeout / errClosed *)
		VAR k, w, fd: INTEGER; l: LONGINT;
	BEGIN
		k := 0;
		WHILE k < len DO
			s.WriteBytes(x, k, len - k, w); INC(k, w);
			IF k < len THEN
				IF ~s.IsConnected() THEN RETURN errClosed END;
				l := Left(deadline);
				IF l = 0 THEN RETURN errTimeout END;
				fd := s.Handle();
				IF fd < 0 THEN Tasks.Sleep(1) ELSE AsyncIO.WaitFdFor(fd, Poller.Out, Min(l, 1000)) END
			END
		END;
		RETURN ok
	END WriteAll;

	PROCEDURE (l: Link) Fill (deadline: LONGINT): INTEGER, NEW;
		(* Дочитать хотя бы байт в l.buf; ok / errTimeout / errClosed. *)
		VAR n, fd: INTEGER; left: LONGINT; nb: Bytes; i: INTEGER;
	BEGIN
		IF l.pos > 0 THEN	(* сдвиг *)
			FOR i := l.pos TO l.end - 1 DO l.buf[i - l.pos] := l.buf[i] END;
			DEC(l.end, l.pos); l.pos := 0
		END;
		IF l.end = LEN(l.buf^) THEN
			NEW(nb, 2 * LEN(l.buf^));
			FOR i := 0 TO l.end - 1 DO nb[i] := l.buf[i] END;
			l.buf := nb
		END;
		LOOP
			l.s.ReadBytes(l.buf^, l.end, LEN(l.buf^) - l.end, n);
			IF n > 0 THEN INC(l.end, n); RETURN ok END;
			IF ~l.s.IsConnected() THEN RETURN errClosed END;
			left := Left(deadline);
			IF left = 0 THEN RETURN errTimeout END;
			fd := l.s.Handle();
			IF fd < 0 THEN Tasks.Sleep(1) ELSE AsyncIO.WaitFdFor(fd, Poller.In, left) END
		END
	END Fill;

	(* --- соединения ------------------------------------------------------------ *)

	PROCEDURE (c: Client) Take (IN host: ARRAY OF SHORTCHAR; port: INTEGER): Link, NEW;
		VAR i: INTEGER; l: Link;
	BEGIN
		FOR i := c.nIdle - 1 TO 0 BY -1 DO
			l := c.idle[i];
			IF (l.port = port) & (l.host$ = host$) THEN
				c.idle[i] := c.idle[c.nIdle - 1]; c.idle[c.nIdle - 1] := NIL; DEC(c.nIdle);
				IF l.s.IsConnected() & (l.end = l.pos) THEN INC(c.reuses); RETURN l END;
				l.s.Close
			END
		END;
		RETURN NIL
	END Take;

	PROCEDURE (c: Client) Put (l: Link), NEW;
	BEGIN
		IF c.nIdle = maxIdle THEN	(* вытесняем самое старое *)
			c.idle[0].s.Close;
			c.idle[0] := c.idle[maxIdle - 1]; c.idle[maxIdle - 1] := NIL; DEC(c.nIdle)
		END;
		c.idle[c.nIdle] := l; INC(c.nIdle)
	END Put;

	PROCEDURE (c: Client) Connect (IN host: ARRAY OF SHORTCHAR; port: INTEGER; deadline: LONGINT; OUT l: Link): INTEGER, NEW;
		VAR s: CommStreams.Stream; res, fd: INTEGER; adr: ARRAY 160 OF CHAR; t: ARRAY 8 OF CHAR;
			t0, lim: LONGINT;
	BEGIN
		l := NIL;
		adr := host$ + ":";
		t[0] := CHR(48 + port DIV 10000 MOD 10); t[1] := CHR(48 + port DIV 1000 MOD 10);
		t[2] := CHR(48 + port DIV 100 MOD 10); t[3] := CHR(48 + port DIV 10 MOD 10); t[4] := CHR(48 + port MOD 10); t[5] := 0X;
		adr := adr + t;
		CommTCP.NewStream("", adr, s, res);
		IF (res # CommStreams.done) OR (s = NIL) THEN RETURN errConnect END;
		INC(c.connects);
		(* ждём завершения connect: запись готова *)
		lim := Min(deadline, Kernel.Time() + c.connectMs);
		fd := s.Handle();
		t0 := Left(lim);
		IF (fd >= 0) & (t0 > 0) THEN AsyncIO.WaitFdFor(fd, Poller.Out, t0) END;
		IF ~s.IsConnected() THEN s.Close; RETURN errConnect END;
		NEW(l); l.s := s; l.port := port; l.host := host$;
		NEW(l.buf, 4096); l.pos := 0; l.end := 0;
		RETURN ok
	END Connect;

	(* --- разбор ответа ------------------------------------------------------------ *)

	PROCEDURE FindEnd (l: Link): INTEGER;
		(* индекс после CRLFCRLF в l.buf[pos, end) или -1 *)
		VAR i: INTEGER;
	BEGIN
		i := l.pos;
		WHILE i + 3 < l.end DO
			IF (l.buf[i + 3] = 10) & (l.buf[i + 2] = 13) & (l.buf[i + 1] = 10) & (l.buf[i] = 13) THEN RETURN i + 4 END;
			INC(i)
		END;
		RETURN -1
	END FindEnd;

	PROCEDURE LineEnd (IN b: ARRAY OF BYTE; beg, end: INTEGER): INTEGER;
		(* индекс CR строки, начинающейся с beg *)
		VAR i: INTEGER;
	BEGIN
		i := beg;
		WHILE (i < end) & (b[i] # 13) DO INC(i) END;
		RETURN i
	END LineEnd;

	PROCEDURE (r: Response) Header* (IN name: ARRAY OF SHORTCHAR; OUT beg, len: INTEGER): BOOLEAN, NEW;
		(** Значение заголовка в r.head[beg, beg+len). *)
		VAR i, e, c, ve: INTEGER;
	BEGIN
		i := 0;
		WHILE i < r.headLen DO
			e := LineEnd(r.head^, i, r.headLen);
			c := i; WHILE (c < e) & (r.head[c] # 58) DO INC(c) END;
			IF (c < e) & WebHttp.NameIs(r.head^, i, c - i, name) THEN
				INC(c); WHILE (c < e) & ((r.head[c] = 32) OR (r.head[c] = 9)) DO INC(c) END;
				ve := e; WHILE (ve > c) & ((r.head[ve - 1] = 32) OR (r.head[ve - 1] = 9)) DO DEC(ve) END;
				beg := c; len := ve - c;
				RETURN TRUE
			END;
			i := e + 2
		END;
		RETURN FALSE
	END Header;

	PROCEDURE ParseNum (IN b: ARRAY OF BYTE; beg, len: INTEGER; OUT v: INTEGER): BOOLEAN;
		VAR i, d: INTEGER;
	BEGIN
		v := 0;
		IF len = 0 THEN RETURN FALSE END;
		FOR i := beg TO beg + len - 1 DO
			d := b[i] MOD 256 - 48;
			IF (d < 0) OR (d > 9) OR (v > (MAX(INTEGER) - 9) DIV 10) THEN RETURN FALSE END;
			v := v * 10 + d
		END;
		RETURN TRUE
	END ParseNum;

	PROCEDURE ParseHex (IN b: ARRAY OF BYTE; beg, end: INTEGER; OUT v: INTEGER; OUT stop: INTEGER): BOOLEAN;
		(* hex до первого не-hex; stop — индекс этого байта *)
		VAR i, d, ch: INTEGER;
	BEGIN
		v := 0; i := beg;
		LOOP
			IF i >= end THEN EXIT END;
			ch := b[i] MOD 256;
			IF (ch >= 48) & (ch <= 57) THEN d := ch - 48
			ELSIF (ch >= 97) & (ch <= 102) THEN d := ch - 87
			ELSIF (ch >= 65) & (ch <= 70) THEN d := ch - 55
			ELSE EXIT END;
			IF v > (MAX(INTEGER) - 15) DIV 16 THEN RETURN FALSE END;
			v := v * 16 + d; INC(i)
		END;
		stop := i;
		RETURN i > beg
	END ParseHex;

	PROCEDURE Grow (VAR b: Bytes; used, need: INTEGER);
		VAR nb: Bytes; n, i: INTEGER;
	BEGIN
		IF (b # NIL) & (LEN(b^) >= need) THEN RETURN END;
		n := 4096;
		IF b # NIL THEN n := 2 * LEN(b^) END;
		WHILE n < need DO n := 2 * n END;
		NEW(nb, n);
		FOR i := 0 TO used - 1 DO nb[i] := b[i] END;
		b := nb
	END Grow;

	PROCEDURE (c: Client) ReadBody (l: Link; r: Response; head: BOOLEAN; deadline: LONGINT;
			OUT keep: BOOLEAN): INTEGER, NEW;
		VAR b, n, len, got, chunk, stop, e, k: INTEGER; te, cl: BOOLEAN; res: INTEGER; i: INTEGER;
	BEGIN
		keep := TRUE; r.bodyLen := 0;
		IF head OR (r.status = 204) OR (r.status = 304) OR ((r.status >= 100) & (r.status < 200)) THEN RETURN ok END;
		te := r.Header("transfer-encoding", b, n) & WebHttp.HasToken(r.head^, b, n, "chunked");
		cl := FALSE;
		IF ~te & r.Header("content-length", b, n) THEN
			IF ~ParseNum(r.head^, b, n, len) THEN RETURN errProto END;
			cl := TRUE
		END;
		IF te THEN
			LOOP
				(* строка размера куска *)
				e := LineEnd(l.buf^, l.pos, l.end);
				WHILE (e + 1 >= l.end) & (e - l.pos < 4096) DO
					res := l.Fill(deadline); IF res # ok THEN RETURN res END;
					e := LineEnd(l.buf^, l.pos, l.end)
				END;
				IF e - l.pos >= 4096 THEN RETURN errProto END;
				IF ~ParseHex(l.buf^, l.pos, e, chunk, stop) THEN RETURN errProto END;
				l.pos := e + 2;
				IF chunk = 0 THEN
					(* трейлеры до пустой строки *)
					LOOP
						e := LineEnd(l.buf^, l.pos, l.end);
						WHILE e + 1 >= l.end DO
							res := l.Fill(deadline); IF res # ok THEN RETURN res END;
							e := LineEnd(l.buf^, l.pos, l.end)
						END;
						IF e = l.pos THEN l.pos := e + 2; RETURN ok END;
						l.pos := e + 2
					END
				END;
				IF r.bodyLen + chunk > c.maxBody THEN RETURN errTooBig END;
				Grow(r.body, r.bodyLen, r.bodyLen + chunk);
				got := 0;
				WHILE got < chunk + 2 DO	(* кусок и CRLF после него *)
					WHILE (l.pos = l.end) DO res := l.Fill(deadline); IF res # ok THEN RETURN res END END;
					k := l.end - l.pos; IF k > chunk + 2 - got THEN k := chunk + 2 - got END;
					FOR i := 0 TO k - 1 DO
						IF got + i < chunk THEN r.body[r.bodyLen + got + i] := l.buf[l.pos + i] END
					END;
					INC(got, k); INC(l.pos, k)
				END;
				INC(r.bodyLen, chunk)
			END
		ELSIF cl THEN
			IF len > c.maxBody THEN RETURN errTooBig END;
			Grow(r.body, 0, len);
			got := 0;
			WHILE got < len DO
				WHILE l.pos = l.end DO res := l.Fill(deadline); IF res # ok THEN RETURN res END END;
				k := l.end - l.pos; IF k > len - got THEN k := len - got END;
				FOR i := 0 TO k - 1 DO r.body[got + i] := l.buf[l.pos + i] END;
				INC(got, k); INC(l.pos, k)
			END;
			r.bodyLen := len;
			RETURN ok
		ELSE
			(* до закрытия соединения *)
			keep := FALSE;
			LOOP
				IF l.pos < l.end THEN
					k := l.end - l.pos;
					IF r.bodyLen + k > c.maxBody THEN RETURN errTooBig END;
					Grow(r.body, r.bodyLen, r.bodyLen + k);
					FOR i := 0 TO k - 1 DO r.body[r.bodyLen + i] := l.buf[l.pos + i] END;
					INC(r.bodyLen, k); l.pos := l.end
				END;
				res := l.Fill(deadline);
				IF res = errClosed THEN RETURN ok END;
				IF res # ok THEN RETURN res END
			END
		END;
		RETURN ok
	END ReadBody;

	PROCEDURE HasField (IN lines, name: ARRAY OF SHORTCHAR): BOOLEAN;
		(* среди строк «Имя: значение» CRLF есть поле name (строчные буквы), регистр не важен *)
		VAR i, j, c: INTEGER;
	BEGIN
		i := 0;
		WHILE lines[i] # 0X DO
			j := 0;
			LOOP
				IF name[j] = 0X THEN IF lines[i + j] = ":" THEN RETURN TRUE END; EXIT END;
				c := ORD(lines[i + j]); IF (c >= 65) & (c <= 90) THEN INC(c, 32) END;
				IF c # ORD(name[j]) THEN EXIT END;
				INC(j)
			END;
			WHILE (lines[i] # 0X) & (lines[i] # 0AX) DO INC(i) END;
			IF lines[i] = 0AX THEN INC(i) END
		END;
		RETURN FALSE
	END HasField;

	PROCEDURE (c: Client) Decode (r: Response; head: BOOLEAN): INTEGER, NEW;
		(* тело по Content-Encoding (gzip, deflate, br, zstd); поля Content-Encoding и Content-Length снимаются *)
		VAR b, n, fmt, res, i, k, e, hl, c1: INTEGER; nb: Bytes; nh: Bytes; name: BOOLEAN;
	BEGIN
		IF head OR (r.bodyLen = 0) OR ~r.Header("content-encoding", b, n) THEN RETURN ok END;
		fmt := WebEncoding.Parse(r.head^, b, n);
		IF fmt <= 0 THEN RETURN ok END;
		IF c.codec = NIL THEN c.codec := WebEncoding.NewCodec() END;
		res := c.codec.Decode(fmt, r.body^, 0, r.bodyLen, c.maxBody);
		IF res = WebEncoding.errTooBig THEN RETURN errTooBig END;
		IF res # WebEncoding.ok THEN RETURN errEncoding END;
		n := c.codec.outLen;
		NEW(nb, n + 1);
		IF n > 0 THEN FOR i := 0 TO n - 1 DO nb[i] := c.codec.out[c.codec.outBeg + i] END END;
		r.body := nb; r.bodyLen := n; r.decoded := TRUE;
		(* поля без Content-Encoding и Content-Length *)
		NEW(nh, r.headLen + 1); hl := 0; i := 0;
		WHILE i < r.headLen DO
			e := LineEnd(r.head^, i, r.headLen);
			k := i; WHILE (k < e) & (r.head[k] # 58) DO INC(k) END;
			IF ~((k < e) & (WebHttp.NameIs(r.head^, i, k - i, "content-encoding") OR WebHttp.NameIs(r.head^, i, k - i, "content-length"))) THEN
				FOR c1 := i TO e + 1 DO IF c1 < r.headLen THEN nh[hl] := r.head[c1]; INC(hl) END END
			END;
			i := e + 2
		END;
		r.head := nh; r.headLen := hl;
		RETURN ok
	END Decode;

	(* --- один обмен без перенаправлений ---------------------------------------------- *)

	PROCEDURE (c: Client) Zips (IN extra: ARRAY OF SHORTCHAR; bodyLen: INTEGER): BOOLEAN, NEW;
		(* тело запроса сжимается: задано reqEnc, тело не короче reqMin, своего Content-Encoding нет *)
	BEGIN
		RETURN (c.reqEnc > WebEncoding.none) & (bodyLen > 0) & (bodyLen >= c.reqMin) & ~HasField(extra, "content-encoding")
	END Zips;

	PROCEDURE (c: Client) Exchange (IN method: ARRAY OF SHORTCHAR; IN u: Url; IN extra: ARRAY OF SHORTCHAR;
			IN body: ARRAY OF BYTE; bodyLen: INTEGER; plain: BOOLEAN; deadline: LONGINT; r: Response): INTEGER, NEW;
		(* plain — тело как есть, без сжатия reqEnc (повтор после 415) *)
		VAR l: Link; req: Bytes; pos, res, e, i, sl, hend, b, n, st: INTEGER; head, keep, ok1: BOOLEAN;
			tries, sendLen: INTEGER; zip: BOOLEAN; ename: ARRAY 16 OF SHORTCHAR;
	BEGIN
		head := method$ = "HEAD";
		zip := ~plain & c.Zips(extra, bodyLen);
		sendLen := bodyLen;
		IF zip THEN
			IF c.codec = NIL THEN c.codec := WebEncoding.NewCodec() END;
			c.codec.Encode(c.reqEnc, 6, body, 0, bodyLen);
			sendLen := c.codec.outLen; WebEncoding.Name(c.reqEnc, ename)
		END;
		NEW(req, 512 + LEN(u.path$) + LEN(extra$) + sendLen);
		tries := 0;
		LOOP
			INC(tries);
			l := c.Take(u.host, u.port); r.reused := l # NIL;
			IF l = NIL THEN
				res := c.Connect(u.host, u.port, deadline, l);
				IF res # ok THEN RETURN res END
			END;
			(* запрос *)
			pos := 0;
			ok1 := WebHttp.Put(req^, pos, method) & WebHttp.Put(req^, pos, " ") & WebHttp.Put(req^, pos, u.path)
				& WebHttp.Put(req^, pos, " HTTP/1.1" + 0DX + 0AX + "Host: ") & WebHttp.Put(req^, pos, u.host);
			IF u.port # 80 THEN ok1 := ok1 & WebHttp.Put(req^, pos, ":") & WebHttp.PutInt(req^, pos, u.port) END;
			ok1 := ok1 & WebHttp.Put(req^, pos, 0DX + 0AX + "User-Agent: abb-webclient" + 0DX + 0AX
				+ "Accept: */*" + 0DX + 0AX);
			IF c.compress & ~HasField(extra, "accept-encoding") THEN
				ok1 := ok1 & WebHttp.Put(req^, pos, "Accept-Encoding: gzip, deflate, br, zstd" + 0DX + 0AX)
			END;
			ok1 := ok1 & WebHttp.Put(req^, pos, extra);
			IF zip THEN ok1 := ok1 & WebHttp.Put(req^, pos, "Content-Encoding: ") & WebHttp.Put(req^, pos, ename) & WebHttp.PutCrlf(req^, pos) END;
			IF (bodyLen > 0) OR (method$ = "POST") OR (method$ = "PUT") THEN
				ok1 := ok1 & WebHttp.Put(req^, pos, "Content-Length: ") & WebHttp.PutInt(req^, pos, sendLen)
					& WebHttp.PutCrlf(req^, pos)
			END;
			ok1 := ok1 & WebHttp.PutCrlf(req^, pos);
			IF zip THEN ok1 := ok1 & WebHttp.PutBytes(req^, pos, c.codec.out^, 0, sendLen)
			ELSIF bodyLen > 0 THEN ok1 := ok1 & WebHttp.PutBytes(req^, pos, body, 0, bodyLen) END;
			IF ~ok1 THEN l.s.Close; RETURN errUrl END;
			res := WriteAll(l.s, req^, pos, deadline);
			IF res = ok THEN
				(* заголовки ответа *)
				LOOP
					hend := FindEnd(l);
					IF hend >= 0 THEN EXIT END;
					IF l.end - l.pos > maxHead THEN res := errProto; EXIT END;
					res := l.Fill(deadline);
					IF res # ok THEN EXIT END
				END
			END;
			IF res # ok THEN
				l.s.Close;
				(* соединение из пула умерло, не дав ни байта: пробуем свежее (один раз) *)
				IF r.reused & (tries = 1) & (l.end = l.pos) & ((res = errClosed)) THEN
					(* повтор *)
				ELSE RETURN res END
			ELSE EXIT END
		END;
		(* строка состояния *)
		e := LineEnd(l.buf^, l.pos, hend);
		IF (e - l.pos < 12) OR ~WebHttp.NameIs(l.buf^, l.pos, 5, "HTTP/") THEN l.s.Close; RETURN errProto END;
		sl := l.pos + 9;
		IF ~ParseNum(l.buf^, sl, 3, st) THEN l.s.Close; RETURN errProto END;
		r.status := st;
		r.headLen := hend - 2 - (e + 2);
		IF r.headLen < 0 THEN r.headLen := 0 END;
		NEW(r.head, r.headLen + 1);
		FOR i := 0 TO r.headLen - 1 DO r.head[i] := l.buf[e + 2 + i] END;
		keep := (l.buf[l.pos + 7] = 49) & ~(r.Header("connection", b, n) & WebHttp.HasToken(r.head^, b, n, "close"));
		l.pos := hend;
		IF (r.status >= 100) & (r.status < 200) & (r.status # 101) THEN l.s.Close; RETURN errProto END;
		res := c.ReadBody(l, r, head, deadline, ok1);
		IF res # ok THEN l.s.Close; RETURN res END;
		IF keep & ok1 THEN c.Put(l) ELSE l.s.Close END;
		IF c.compress & ~HasField(extra, "accept-encoding") THEN RETURN c.Decode(r, head) END;
		RETURN ok
	END Exchange;

	(* --- перенаправления ------------------------------------------------------------- *)

	PROCEDURE Resolve (IN cur: Url; IN loc: ARRAY OF SHORTCHAR; OUT u: Url): BOOLEAN;
		VAR full: ARRAY 2200 OF SHORTCHAR; i, j, n: INTEGER; t: ARRAY 8 OF SHORTCHAR; p: INTEGER;
	BEGIN
		IF Starts(loc, "http://") THEN RETURN ParseUrl(loc, u) END;
		IF Starts(loc, "https://") THEN RETURN FALSE END;
		full := "http://"; n := 7;
		FOR i := 0 TO LEN(cur.host$) - 1 DO full[n] := cur.host[i]; INC(n) END;
		IF cur.port # 80 THEN
			full[n] := ":"; INC(n);
			p := cur.port; t[0] := SHORT(CHR(48 + p DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + p DIV 1000 MOD 10));
			t[2] := SHORT(CHR(48 + p DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + p DIV 10 MOD 10)); t[4] := SHORT(CHR(48 + p MOD 10));
			FOR j := 0 TO 4 DO full[n] := t[j]; INC(n) END
		END;
		IF Starts(loc, "//") THEN
			full := "http:"; n := 5;
			i := 0; WHILE (loc[i] # 0X) & (n < LEN(full) - 1) DO full[n] := loc[i]; INC(n); INC(i) END
		ELSIF loc[0] = "/" THEN
			i := 0; WHILE (loc[i] # 0X) & (n < LEN(full) - 1) DO full[n] := loc[i]; INC(n); INC(i) END
		ELSE
			(* относительно каталога текущего пути *)
			j := LEN(cur.path$) - 1;
			WHILE (j > 0) & (cur.path[j] # "/") DO DEC(j) END;
			FOR i := 0 TO j DO IF n < LEN(full) - 1 THEN full[n] := cur.path[i]; INC(n) END END;
			i := 0; WHILE (loc[i] # 0X) & (n < LEN(full) - 1) DO full[n] := loc[i]; INC(n); INC(i) END
		END;
		full[n] := 0X;
		RETURN ParseUrl(full, u)
	END Resolve;

	PROCEDURE Fail (err: INTEGER): Response;
		VAR r: Response;
	BEGIN
		NEW(r); r.err := err;
		RETURN r
	END Fail;

	PROCEDURE (c: Client) Do* (IN method, url, headers: ARRAY OF SHORTCHAR;
			IN body: ARRAY OF BYTE; bodyLen: INTEGER): Response, NEW;
		(** Запрос с перенаправлениями. headers — готовые строки «Имя: значение» CRLF
			(можно ""). Всегда возвращает ответ; смотреть r.err (ok — получен ответ). *)
		VAR u, nu: Url; r: Response; deadline: LONGINT; res, hops, b, n: INTEGER;
			m: ARRAY 8 OF SHORTCHAR; loc: ARRAY 2048 OF SHORTCHAR; i: INTEGER; bl: INTEGER; plain: BOOLEAN;
	BEGIN
		ASSERT(Tasks.InTask(), 20);
		IF ~ParseUrl(url, u) THEN RETURN Fail(errUrl) END;
		m := method$; bl := bodyLen; plain := FALSE;
		deadline := Kernel.Time() + c.totalMs;
		hops := 0;
		LOOP
			NEW(r); r.redirects := hops;
			res := c.Exchange(m, u, headers, body, bl, plain, deadline, r);
			IF res # ok THEN r.err := res; RETURN r END;
			IF (r.status = 415) & ~plain & c.Zips(headers, bl) THEN
				(* сервер не принял сжатое тело (RFC 7694, 3): один повтор тем же запросом без сжатия *)
				plain := TRUE
			ELSIF ((r.status = 301) OR (r.status = 302) OR (r.status = 303) OR (r.status = 307) OR (r.status = 308))
					& r.Header("location", b, n) THEN
				IF hops >= c.maxRedirects THEN r.err := errRedirects; RETURN r END;
				IF n >= LEN(loc) THEN r.err := errProto; RETURN r END;
				FOR i := 0 TO n - 1 DO loc[i] := SHORT(CHR(r.head[b + i] MOD 256)) END;
				loc[n] := 0X;
				IF ~Resolve(u, loc, nu) THEN r.err := errUrl; RETURN r END;
				u := nu;
				IF (r.status <= 303) & (m # "HEAD") & (m # "GET") THEN m := "GET"; bl := 0
				ELSIF (r.status <= 303) & (m = "GET") THEN bl := 0 END;
				INC(hops)
			ELSE r.err := ok; RETURN r END
		END
	END Do;

	PROCEDURE (c: Client) Get* (IN url: ARRAY OF SHORTCHAR): Response, NEW;
		VAR none: ARRAY 1 OF BYTE;
	BEGIN
		RETURN c.Do("GET", url, "", none, 0)
	END Get;

	PROCEDURE (c: Client) Post* (IN url, ctype: ARRAY OF SHORTCHAR; IN body: ARRAY OF BYTE; len: INTEGER): Response, NEW;
		VAR h: ARRAY 256 OF SHORTCHAR;
	BEGIN
		h := "Content-Type: "; h := h + ctype; h := h + (0DX + 0AX);
		RETURN c.Do("POST", url, h, body, len)
	END Post;

END WebClient.

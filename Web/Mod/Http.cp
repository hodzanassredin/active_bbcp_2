MODULE WebHttp;
(** HTTP/1.1: разбор запроса и тела, запись ответа. Без задач и без выделений:
	все записи без указателей, разбор идёт по смещениям в буфере вызывающего.

	Запрос разбирается целиком, когда в буфере есть пустая строка (CRLFCRLF); до
	этого Parse возвращает more и помнит, докуда уже искал. Предельные размеры
	строки запроса и заголовка превращаются в статусы 414 и 431. Тело — по
	Content-Length или chunked — разбирается на месте (BodyFeed): декодированные
	байты пишутся в тот же буфер левее нерасобранных, поэтому второго буфера нет.

	Байты — BYTE со знаком: сравнивать через MOD 256. *)

	IMPORT S := SYSTEM;

	CONST
		(* результат разбора *)
		more* = 0; done* = 1; error* = 2;

		(* методы *)
		mOther* = 0; mGet* = 1; mHead* = 2; mPost* = 3; mPut* = 4; mDelete* = 5;
		mOptions* = 6; mPatch* = 7;
		mConnect* = 8;	(* CONNECT (RFC 9110, 9.3.6): цель — «хост:порт»; вне WebServer.allMethods, маршруты его не видят *)

		maxHeaders* = 48;

		(* предельные размеры по умолчанию *)
		defMaxLine* = 8192;		(* строка запроса: больше — 414 *)
		defMaxHeader* = 16384;	(* заголовок целиком: больше — 431 *)

		(* режимы тела *)
		bodyNone* = 0; bodyLength* = 1; bodyChunked* = 2;

		(* заключительные поля chunked-тела запроса (ADR 0133) *)
		maxTrailer* = 2048;			(* принятые поля «имя: значение» CRLF: больше — 431 *)
		maxTrailerRaw = 8192;		(* весь хвост после нулевого куска, с отброшенными полями: больше — 431 *)
		maxChunkExt = 1024;			(* расширение в строке размера куска: больше — 400 *)

		CR = 13; LF = 10;

	TYPE
		Request* = RECORD
			scan: INTEGER;			(* докуда искали CRLFCRLF, от beg *)
			method*: INTEGER;
			minor*: INTEGER;		(* HTTP/1.minor *)
			uriBeg*, uriLen*: INTEGER;
			pathLen*: INTEGER;		(* путь — uriLen до «?» *)
			nh*: INTEGER;
			hnBeg*, hnLen*, hvBeg*, hvLen*: ARRAY maxHeaders OF INTEGER;
			contentLength*: INTEGER;	(* -1 — заголовка нет *)
			chunked*: BOOLEAN;
			closeConn*: BOOLEAN;		(* Connection: close, либо HTTP/1.0 без keep-alive *)
			expect100*: BOOLEAN;
			upgrade*: BOOLEAN;			(* есть Upgrade *)
			hostBeg*, hostLen*: INTEGER;
			headEnd*: INTEGER;			(* смещение первого байта после заголовка *)
			status*: INTEGER			(* при error: статус ответа *)
		END;

		(* состояние разбора тела *)
		Body* = RECORD
			mode*: INTEGER;
			remaining: INTEGER;		(* осталось в куске/теле *)
			cstate: INTEGER;		(* см. BodyFeed *)
			size: INTEGER;			(* длина куска, набираемая из шестнадцатеричных цифр *)
			digits: INTEGER;
			total*: INTEGER;		(* принято байт тела *)
			limit*: INTEGER;		(* предел тела; 413 при превышении *)
			status*: INTEGER;
			ext: INTEGER;			(* байт расширения в строке размера куска *)
			(* заключительные поля chunked-тела: строки «имя: значение» CRLF в tr[0, trLen); поля, которым нельзя быть
			   заключительными, отброшены (RFC 9110, 6.5.1) *)
			tr*: ARRAY maxTrailer OF BYTE;
			trLen*: INTEGER;
			trRaw, lineBeg, lineLen: INTEGER;	(* принято в хвосте; начало и длина строки в разборе *)
			sawCr: BOOLEAN
		END;

	(* --- мелкие операции над байтами ------------------------------------- *)

	PROCEDURE Low* (b: INTEGER): INTEGER;
	BEGIN
		b := b MOD 256;
		IF (b >= 65) & (b <= 90) THEN RETURN b + 32 END;
		RETURN b
	END Low;

	PROCEDURE NameIs* (IN buf: ARRAY OF BYTE; beg, len: INTEGER; IN name: ARRAY OF SHORTCHAR): BOOLEAN;
		(** Сравнение без учёта регистра ASCII. *)
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < len) & (name[i] # 0X) DO
			IF Low(buf[beg + i]) # Low(ORD(name[i])) THEN RETURN FALSE END;
			INC(i)
		END;
		RETURN (i = len) & (name[i] = 0X)
	END NameIs;

	PROCEDURE HasToken* (IN buf: ARRAY OF BYTE; beg, len: INTEGER; IN tok: ARRAY OF SHORTCHAR): BOOLEAN;
		(** Значение — список через запятую; есть ли в нём токен (регистр не важен). *)
		VAR i, j, e: INTEGER;
	BEGIN
		i := beg; e := beg + len;
		WHILE i < e DO
			WHILE (i < e) & ((buf[i] = 32) OR (buf[i] = 9) OR (buf[i] = 44)) DO INC(i) END;
			j := i;
			WHILE (j < e) & (buf[j] # 44) DO INC(j) END;
			WHILE (j > i) & ((buf[j - 1] = 32) OR (buf[j - 1] = 9)) DO DEC(j) END;
			IF (j > i) & NameIs(buf, i, j - i, tok) THEN RETURN TRUE END;
			i := j
		END;
		RETURN FALSE
	END HasToken;

	PROCEDURE QValue* (IN buf: ARRAY OF BYTE; beg, len: INTEGER; IN tok: ARRAY OF SHORTCHAR): INTEGER;
		(** Список с весами (Accept-Encoding: «gzip;q=0.5, deflate, *;q=0»): вес токена в тысячных (0..1000), без «q» —
			1000; -1 — токена в списке нет. Ошибочный вес читается как 0 (токен не принят). *)
		VAR i, j, e, k, nb, v, d, frac: INTEGER;
	BEGIN
		i := beg; e := beg + len;
		WHILE i < e DO
			WHILE (i < e) & ((buf[i] = 32) OR (buf[i] = 9) OR (buf[i] = 44)) DO INC(i) END;
			j := i;
			WHILE (j < e) & (buf[j] # 44) DO INC(j) END;
			(* элемент [i, j): имя до «;» или пробела *)
			nb := i; WHILE (nb < j) & (buf[nb] # 59) & (buf[nb] # 32) & (buf[nb] # 9) DO INC(nb) END;
			IF (nb > i) & NameIs(buf, i, nb - i, tok) THEN
				k := nb;
				WHILE (k < j) & ((buf[k] = 32) OR (buf[k] = 9) OR (buf[k] = 59)) DO INC(k) END;
				IF (k + 1 < j) & ((buf[k] = 113) OR (buf[k] = 81)) & (buf[k + 1] = 61) THEN
					INC(k, 2); v := 0; d := 0; frac := 0;
					WHILE (k < j) & (buf[k] >= 48) & (buf[k] <= 57) DO v := v * 10 + buf[k] - 48; INC(k); IF v > 1 THEN RETURN 0 END END;
					IF (k < j) & (buf[k] = 46) THEN
						INC(k); frac := 100;
						WHILE (k < j) & (buf[k] >= 48) & (buf[k] <= 57) DO
							IF frac > 0 THEN d := d + (buf[k] - 48) * frac; frac := frac DIV 10 END;
							INC(k)
						END
					END;
					IF (k < j) & (buf[k] # 32) & (buf[k] # 9) & (buf[k] # 59) THEN RETURN 0 END;
					v := v * 1000 + d;
					IF v > 1000 THEN RETURN 0 END;
					RETURN v
				END;
				RETURN 1000
			END;
			i := j
		END;
		RETURN -1
	END QValue;

	PROCEDURE ParseUInt (IN buf: ARRAY OF BYTE; beg, len: INTEGER; OUT v: INTEGER): BOOLEAN;
		(** Десятичное число; переполнение 31 бита — отказ. *)
		VAR i, d: INTEGER;
	BEGIN
		v := 0;
		IF len = 0 THEN RETURN FALSE END;
		FOR i := beg TO beg + len - 1 DO
			d := buf[i] MOD 256 - 48;
			IF (d < 0) OR (d > 9) OR (v > (MAX(INTEGER) - 9) DIV 10) THEN RETURN FALSE END;
			v := v * 10 + d
		END;
		RETURN TRUE
	END ParseUInt;

	PROCEDURE NameIsExact* (IN buf: ARRAY OF BYTE; beg, len: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		(** Точное сравнение (регистр важен). *)
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < len) & (s[i] # 0X) DO
			IF buf[beg + i] MOD 256 # ORD(s[i]) THEN RETURN FALSE END;
			INC(i)
		END;
		RETURN (i = len) & (s[i] = 0X)
	END NameIsExact;

	PROCEDURE (VAR r: Request) Reset*, NEW;
	BEGIN
		r.scan := 0; r.method := mOther; r.minor := 1; r.nh := 0;
		r.uriBeg := 0; r.uriLen := 0; r.pathLen := 0;
		r.contentLength := -1; r.chunked := FALSE; r.closeConn := FALSE;
		r.expect100 := FALSE; r.upgrade := FALSE; r.hostBeg := 0; r.hostLen := 0;
		r.headEnd := 0; r.status := 0
	END Reset;

	PROCEDURE (VAR r: Request) Header* (IN buf: ARRAY OF BYTE; IN name: ARRAY OF SHORTCHAR;
			OUT beg, len: INTEGER): BOOLEAN, NEW;
		(** Первое значение заголовка по имени. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO r.nh - 1 DO
			IF NameIs(buf, r.hnBeg[i], r.hnLen[i], name) THEN
				beg := r.hvBeg[i]; len := r.hvLen[i]; RETURN TRUE
			END
		END;
		beg := 0; len := 0;
		RETURN FALSE
	END Header;

	PROCEDURE (VAR r: Request) PathIs* (IN buf: ARRAY OF BYTE; IN p: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
	BEGIN
		RETURN NameIsExact(buf, r.uriBeg, r.pathLen, p)
	END PathIs;

	PROCEDURE (VAR r: Request) Fail (status: INTEGER), NEW;
	BEGIN
		r.status := status
	END Fail;

	PROCEDURE MethodOf (IN buf: ARRAY OF BYTE; beg, len: INTEGER): INTEGER;
	BEGIN
		IF NameIsExact(buf, beg, len, "GET") THEN RETURN mGet
		ELSIF NameIsExact(buf, beg, len, "POST") THEN RETURN mPost
		ELSIF NameIsExact(buf, beg, len, "HEAD") THEN RETURN mHead
		ELSIF NameIsExact(buf, beg, len, "PUT") THEN RETURN mPut
		ELSIF NameIsExact(buf, beg, len, "DELETE") THEN RETURN mDelete
		ELSIF NameIsExact(buf, beg, len, "OPTIONS") THEN RETURN mOptions
		ELSIF NameIsExact(buf, beg, len, "PATCH") THEN RETURN mPatch
		ELSIF NameIsExact(buf, beg, len, "CONNECT") THEN RETURN mConnect
		END;
		RETURN mOther
	END MethodOf;

	PROCEDURE IsTokenChar (b: INTEGER): BOOLEAN;
	BEGIN
		b := b MOD 256;
		RETURN (b > 32) & (b < 127) & (b # 58) & (b # 40) & (b # 41) & (b # 44) & (b # 47)
			& (b # 59) & (b # 60) & (b # 61) & (b # 62) & (b # 63) & (b # 64) & (b # 91)
			& (b # 92) & (b # 93) & (b # 123) & (b # 125) & (b # 34)
	END IsTokenChar;

	PROCEDURE (VAR r: Request) Parse* (IN buf: ARRAY OF BYTE; beg, end, maxLine, maxHeader: INTEGER;
			OUT res: INTEGER), NEW;
		(** Разобрать заголовок запроса в buf[beg, end). more — пустой строки ещё нет;
			done — r заполнен, r.headEnd — смещение после CRLFCRLF; error — r.status.
			Повторный вызов после more с большим end не начинает поиск заново. *)
		VAR i, e, lineEnd, sp1, sp2, ns, ne, vs, ve, c, k: INTEGER; first: BOOLEAN;
	BEGIN
		res := more;
		(* найти CRLFCRLF; начинаем с места, где остановились (минус три байта) *)
		i := beg + r.scan - 3;
		IF i < beg THEN i := beg END;
		e := -1;
		WHILE (i + 3 < end) & (e < 0) DO
			IF (buf[i] = CR) & (buf[i + 1] = LF) & (buf[i + 2] = CR) & (buf[i + 3] = LF) THEN e := i + 4 END;
			INC(i)
		END;
		IF e < 0 THEN
			r.scan := end - beg;
			(* строка запроса уже длиннее предела? *)
			k := beg;
			WHILE (k < end) & (buf[k] # LF) & (k - beg <= maxLine) DO INC(k) END;
			IF (k - beg > maxLine) & ~((k < end) & (buf[k] = LF)) THEN r.Fail(414); res := error; RETURN END;
			IF end - beg > maxHeader THEN r.Fail(431); res := error END;
			RETURN
		END;
		IF e - beg > maxHeader THEN r.Fail(431); res := error; RETURN END;
		(* пустые строки перед запросом (RFC 9112 §2.2) пропускаем *)
		WHILE (beg + 1 < e) & (buf[beg] = CR) & (buf[beg + 1] = LF) DO INC(beg, 2) END;
		r.Reset; r.headEnd := e;
		(* строка запроса *)
		lineEnd := beg;
		WHILE buf[lineEnd] # CR DO INC(lineEnd) END;
		IF lineEnd - beg > maxLine THEN r.Fail(414); res := error; RETURN END;
		sp1 := beg;
		WHILE (sp1 < lineEnd) & (buf[sp1] # 32) DO INC(sp1) END;
		IF (sp1 = beg) OR (sp1 >= lineEnd) THEN r.Fail(400); res := error; RETURN END;
		FOR k := beg TO sp1 - 1 DO
			IF ~IsTokenChar(buf[k]) THEN r.Fail(400); res := error; RETURN END
		END;
		r.method := MethodOf(buf, beg, sp1 - beg);
		sp2 := lineEnd;
		WHILE (sp2 > sp1 + 1) & (buf[sp2 - 1] # 32) DO DEC(sp2) END;
		(* sp2 — позиция после последнего пробела; версия — [sp2, lineEnd) *)
		IF (sp2 <= sp1 + 1) OR (buf[sp2 - 1] # 32) THEN r.Fail(400); res := error; RETURN END;
		r.uriBeg := sp1 + 1; r.uriLen := sp2 - 1 - r.uriBeg;
		IF r.uriLen <= 0 THEN r.Fail(400); res := error; RETURN END;
		IF (lineEnd - sp2 # 8) OR ~NameIsExact(buf, sp2, 7, "HTTP/1.") THEN
			IF (lineEnd - sp2 = 8) & NameIsExact(buf, sp2, 5, "HTTP/") THEN r.Fail(505) ELSE r.Fail(400) END;
			res := error; RETURN
		END;
		c := buf[sp2 + 7] MOD 256;
		IF c = 49 THEN r.minor := 1 ELSIF c = 48 THEN r.minor := 0 ELSE r.Fail(505); res := error; RETURN END;
		FOR k := r.uriBeg TO r.uriBeg + r.uriLen - 1 DO
			c := buf[k] MOD 256;
			IF (c <= 32) OR (c = 127) THEN r.Fail(400); res := error; RETURN END
		END;
		r.pathLen := 0;
		WHILE (r.pathLen < r.uriLen) & (buf[r.uriBeg + r.pathLen] # 63) DO INC(r.pathLen) END;
		(* заголовки *)
		r.closeConn := r.minor = 0;
		i := lineEnd + 2; first := TRUE;
		WHILE i < e - 2 DO
			lineEnd := i;
			WHILE buf[lineEnd] # CR DO INC(lineEnd) END;
			IF (buf[i] = 32) OR (buf[i] = 9) THEN r.Fail(400); res := error; RETURN END;	(* obs-fold запрещён *)
			ns := i; ne := i;
			WHILE (ne < lineEnd) & (buf[ne] # 58) DO INC(ne) END;
			IF (ne = ns) OR (ne >= lineEnd) THEN r.Fail(400); res := error; RETURN END;
			FOR k := ns TO ne - 1 DO
				IF ~IsTokenChar(buf[k]) THEN r.Fail(400); res := error; RETURN END
			END;
			vs := ne + 1; ve := lineEnd;
			WHILE (vs < ve) & ((buf[vs] = 32) OR (buf[vs] = 9)) DO INC(vs) END;
			WHILE (ve > vs) & ((buf[ve - 1] = 32) OR (buf[ve - 1] = 9)) DO DEC(ve) END;
			IF r.nh >= maxHeaders THEN r.Fail(431); res := error; RETURN END;
			r.hnBeg[r.nh] := ns; r.hnLen[r.nh] := ne - ns; r.hvBeg[r.nh] := vs; r.hvLen[r.nh] := ve - vs;
			INC(r.nh);
			IF NameIs(buf, ns, ne - ns, "content-length") THEN
				IF ~ParseUInt(buf, vs, ve - vs, k) THEN r.Fail(400); res := error; RETURN END;
				IF (r.contentLength >= 0) & (r.contentLength # k) THEN r.Fail(400); res := error; RETURN END;
				r.contentLength := k
			ELSIF NameIs(buf, ns, ne - ns, "transfer-encoding") THEN
				IF HasToken(buf, vs, ve - vs, "chunked") THEN r.chunked := TRUE
				ELSIF ve > vs THEN r.Fail(501); res := error; RETURN END
			ELSIF NameIs(buf, ns, ne - ns, "connection") THEN
				IF HasToken(buf, vs, ve - vs, "close") THEN r.closeConn := TRUE
				ELSIF HasToken(buf, vs, ve - vs, "keep-alive") THEN r.closeConn := FALSE END
			ELSIF NameIs(buf, ns, ne - ns, "host") THEN
				IF r.hostLen > 0 THEN r.Fail(400); res := error; RETURN END;
				r.hostBeg := vs; r.hostLen := ve - vs
			ELSIF NameIs(buf, ns, ne - ns, "expect") THEN
				IF HasToken(buf, vs, ve - vs, "100-continue") THEN r.expect100 := TRUE END
			ELSIF NameIs(buf, ns, ne - ns, "upgrade") THEN
				r.upgrade := TRUE
			END;
			i := lineEnd + 2
		END;
		(* Transfer-Encoding вместе с Content-Length — подмена запроса (RFC 9112 §6.3) *)
		IF r.chunked & (r.contentLength >= 0) THEN r.Fail(400); res := error; RETURN END;
		IF (r.minor = 1) & (r.hostLen = 0) THEN r.Fail(400); res := error; RETURN END;
		res := done
	END Parse;

	(* --- тело ------------------------------------------------------------- *)

	PROCEDURE (VAR b: Body) Init* (IN r: Request; limit: INTEGER), NEW;
		(** Тело запроса r; limit — предел байт (больше — 413). *)
	BEGIN
		b.total := 0; b.limit := limit; b.status := 0; b.cstate := 0; b.size := 0; b.digits := 0; b.ext := 0;
		b.trLen := 0; b.trRaw := 0; b.lineBeg := 0; b.lineLen := 0; b.sawCr := FALSE;
		IF r.chunked THEN b.mode := bodyChunked; b.remaining := 0
		ELSIF r.contentLength > 0 THEN b.mode := bodyLength; b.remaining := r.contentLength
		ELSE b.mode := bodyNone; b.remaining := 0 END
	END Init;

	PROCEDURE IsTchar (c: INTEGER): BOOLEAN;
	BEGIN
		c := c MOD 256;
		IF ((c >= 48) & (c <= 57)) OR ((c >= 97) & (c <= 122)) OR ((c >= 65) & (c <= 90)) THEN RETURN TRUE END;
		CASE c OF
			33, 35, 36, 37, 38, 39, 42, 43, 45, 46, 94, 95, 96, 124, 126: RETURN TRUE
		ELSE RETURN FALSE END
	END IsTchar;

	PROCEDURE NoTrailer* (IN b: ARRAY OF BYTE; nb, nl: INTEGER): BOOLEAN;
		(** Поле, которому нельзя быть заключительным (RFC 9110, 6.5.1: длина и кодирование тела, адрес, учётные данные,
			условия, управление кэшем и запросом, поля соединения): отбрасывается — у HTTP/1.1, HTTP/2 (WebH2) и HTTP/3 (WebH3). *)
	BEGIN
		RETURN NameIs(b, nb, nl, "content-length") OR NameIs(b, nb, nl, "transfer-encoding") OR NameIs(b, nb, nl, "connection")
			OR NameIs(b, nb, nl, "keep-alive") OR NameIs(b, nb, nl, "upgrade") OR NameIs(b, nb, nl, "proxy-connection")
			OR NameIs(b, nb, nl, "content-type") OR NameIs(b, nb, nl, "content-encoding") OR NameIs(b, nb, nl, "content-range")
			OR NameIs(b, nb, nl, "host") OR NameIs(b, nb, nl, "authorization") OR NameIs(b, nb, nl, "proxy-authorization")
			OR NameIs(b, nb, nl, "cookie") OR NameIs(b, nb, nl, "set-cookie") OR NameIs(b, nb, nl, "cache-control")
			OR NameIs(b, nb, nl, "expect") OR NameIs(b, nb, nl, "range") OR NameIs(b, nb, nl, "max-forwards")
			OR NameIs(b, nb, nl, "te") OR NameIs(b, nb, nl, "trailer") OR NameIs(b, nb, nl, "if-match")
			OR NameIs(b, nb, nl, "if-none-match") OR NameIs(b, nb, nl, "if-modified-since")
			OR NameIs(b, nb, nl, "if-unmodified-since") OR NameIs(b, nb, nl, "if-range") OR NameIs(b, nb, nl, "priority")
	END NoTrailer;

	PROCEDURE (VAR b: Body) EndTrailerLine (): BOOLEAN, NEW;
		(* строка поля tr[lineBeg, lineBeg + lineLen) прочитана: имя — токен, затем «:»; FALSE — строка неверна (400).
		   Годное поле остаётся в tr как «имя:значение» CRLF (пробелы по краям значения сняты), запрещённое — убирается. *)
		VAR s, e, colon, ve, i: INTEGER;
	BEGIN
		s := b.lineBeg; e := s + b.lineLen;
		colon := s;
		WHILE (colon < e) & (b.tr[colon] # 58) DO INC(colon) END;
		IF (colon = s) OR (colon = e) THEN RETURN FALSE END;
		FOR i := s TO colon - 1 DO
			IF ~IsTchar(b.tr[i]) THEN RETURN FALSE END
		END;
		IF NoTrailer(b.tr, s, colon - s) THEN b.trLen := s; RETURN TRUE END;
		ve := e;
		WHILE (ve > colon + 1) & ((b.tr[ve - 1] = 32) OR (b.tr[ve - 1] = 9)) DO DEC(ve) END;
		b.tr[ve] := CR; b.tr[ve + 1] := LF; b.trLen := ve + 2;
		RETURN TRUE
	END EndTrailerLine;

	PROCEDURE (VAR b: Body) Feed* (VAR buf: ARRAY OF BYTE; beg, end: INTEGER; VAR out: INTEGER;
			OUT used, res: INTEGER), NEW;
		(** Разобрать buf[beg, end) и дописать тело в buf[out...]; out <= beg на входе
			(левее нерасобранных байт), растёт на число принятых байт тела. used — сколько
			байт входа израсходовано; после done остаток — следующий запрос.
			Состояния chunked: 0 длина куска, 1 расширение до LF, 2 данные, 3 CR после данных,
			4 LF после данных, 5 хвост (трейлеры, строки до пустой), 6 конец. Заключительные поля копятся в Body.tr
			(не в buf: тело может уходить обработчику кусками), хвост больше maxTrailerRaw — 431, расширение куска
			больше maxChunkExt — 400. *)
		VAR i, c, n: INTEGER;
	BEGIN
		res := more; i := beg;
		IF b.mode = bodyNone THEN used := 0; res := done; RETURN END;
		IF b.mode = bodyLength THEN
			n := end - beg;
			IF n > b.remaining THEN n := b.remaining END;
			IF b.total + n > b.limit THEN b.status := 413; used := 0; res := error; RETURN END;
			FOR c := 0 TO n - 1 DO buf[out + c] := buf[beg + c] END;
			INC(out, n); INC(b.total, n); DEC(b.remaining, n); used := n;
			IF b.remaining = 0 THEN res := done END;
			RETURN
		END;
		WHILE (i < end) & (res = more) DO
			c := buf[i] MOD 256;
			CASE b.cstate OF
				0:	(* набор длины куска *)
					IF (c >= 48) & (c <= 57) THEN n := c - 48
					ELSIF (c >= 97) & (c <= 102) THEN n := c - 87
					ELSIF (c >= 65) & (c <= 70) THEN n := c - 55
					ELSE n := -1 END;
					IF n >= 0 THEN
						IF b.size > (MAX(INTEGER) - 15) DIV 16 THEN b.status := 413; res := error
						ELSE b.size := b.size * 16 + n; INC(b.digits) END
					ELSIF (c = 59) & (b.digits > 0) THEN b.cstate := 1
					ELSIF (c = CR) & (b.digits > 0) THEN b.cstate := 1
					ELSE b.status := 400; res := error END;
					INC(i)
			|	1:	(* до LF *)
					IF c = LF THEN
						IF b.size = 0 THEN b.cstate := 5; b.digits := 0
						ELSE
							IF b.total + b.size > b.limit THEN b.status := 413; res := error
							ELSE b.remaining := b.size; b.cstate := 2 END
						END
					ELSE
						INC(b.ext);
						IF b.ext > maxChunkExt THEN b.status := 400; res := error END
					END;
					INC(i)
			|	2:	(* данные куска *)
					n := end - i;
					IF n > b.remaining THEN n := b.remaining END;
					FOR c := 0 TO n - 1 DO buf[out + c] := buf[i + c] END;
					INC(out, n); INC(b.total, n); DEC(b.remaining, n); INC(i, n);
					IF b.remaining = 0 THEN b.cstate := 3 END
			|	3:	IF c = CR THEN b.cstate := 4; INC(i) ELSE b.status := 400; res := error END
			|	4:	IF c = LF THEN b.cstate := 0; b.size := 0; b.digits := 0; b.ext := 0; INC(i)
					ELSE b.status := 400; res := error END
			|	5:	(* хвост: строки заключительных полей до пустой строки; пустая строка (CRLF, допустим и голый LF) — конец *)
					INC(b.trRaw);
					IF b.trRaw > maxTrailerRaw THEN b.status := 431; res := error
					ELSIF b.sawCr & (c # LF) THEN b.status := 400; res := error
					ELSIF c = CR THEN b.sawCr := TRUE
					ELSIF c = LF THEN
						b.sawCr := FALSE;
						IF b.lineLen = 0 THEN b.cstate := 6; res := done
						ELSIF b.EndTrailerLine() THEN b.lineLen := 0; b.lineBeg := b.trLen
						ELSE b.status := 400; res := error END
					ELSIF ((c < 32) & (c # 9)) OR (c = 127) THEN b.status := 400; res := error
					ELSIF b.lineBeg + b.lineLen + 2 > LEN(b.tr) THEN b.status := 431; res := error
					ELSE b.tr[b.lineBeg + b.lineLen] := S.VAL(BYTE, c); INC(b.lineLen) END;
					INC(i)
			ELSE b.status := 400; res := error END
		END;
		used := i - beg
	END Feed;

	(* --- запись ответа ------------------------------------------------------ *)

	PROCEDURE Put* (VAR buf: ARRAY OF BYTE; VAR pos: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		(** Дописать строку; FALSE — не поместилась (pos не меняется). *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO INC(n) END;
		IF pos + n > LEN(buf) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO buf[pos + i] := S.VAL(BYTE, ORD(s[i])) END;
		INC(pos, n);
		RETURN TRUE
	END Put;

	PROCEDURE PutBytes* (VAR buf: ARRAY OF BYTE; VAR pos: INTEGER; IN x: ARRAY OF BYTE;
			beg, len: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF pos + len > LEN(buf) THEN RETURN FALSE END;
		FOR i := 0 TO len - 1 DO buf[pos + i] := x[beg + i] END;
		INC(pos, len);
		RETURN TRUE
	END PutBytes;

	PROCEDURE PutInt* (VAR buf: ARRAY OF BYTE; VAR pos: INTEGER; v: INTEGER): BOOLEAN;
		VAR t: ARRAY 12 OF BYTE; n, i: INTEGER;
	BEGIN
		IF v < 0 THEN RETURN FALSE END;
		n := 0;
		REPEAT t[n] := S.VAL(BYTE, 48 + v MOD 10); v := v DIV 10; INC(n) UNTIL v = 0;
		IF pos + n > LEN(buf) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO buf[pos + i] := t[n - 1 - i] END;
		INC(pos, n);
		RETURN TRUE
	END PutInt;

	PROCEDURE PutHex* (VAR buf: ARRAY OF BYTE; VAR pos: INTEGER; v: INTEGER): BOOLEAN;
		VAR t: ARRAY 10 OF BYTE; n, i, d: INTEGER;
	BEGIN
		IF v < 0 THEN RETURN FALSE END;
		n := 0;
		REPEAT
			d := v MOD 16;
			IF d < 10 THEN t[n] := S.VAL(BYTE, 48 + d) ELSE t[n] := S.VAL(BYTE, 87 + d) END;
			v := v DIV 16; INC(n)
		UNTIL v = 0;
		IF pos + n > LEN(buf) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO buf[pos + i] := t[n - 1 - i] END;
		INC(pos, n);
		RETURN TRUE
	END PutHex;

	PROCEDURE PutCrlf* (VAR buf: ARRAY OF BYTE; VAR pos: INTEGER): BOOLEAN;
	BEGIN
		IF pos + 2 > LEN(buf) THEN RETURN FALSE END;
		buf[pos] := CR; buf[pos + 1] := LF; INC(pos, 2);
		RETURN TRUE
	END PutCrlf;

	PROCEDURE Reason* (status: INTEGER; OUT s: ARRAY OF SHORTCHAR);
	BEGIN
		CASE status OF
			100: s := "Continue"
		|	101: s := "Switching Protocols"
		|	102: s := "Processing"
		|	103: s := "Early Hints"
		|	200: s := "OK"
		|	201: s := "Created"
		|	204: s := "No Content"
		|	206: s := "Partial Content"
		|	301: s := "Moved Permanently"
		|	302: s := "Found"
		|	303: s := "See Other"
		|	304: s := "Not Modified"
		|	307: s := "Temporary Redirect"
		|	308: s := "Permanent Redirect"
		|	400: s := "Bad Request"
		|	403: s := "Forbidden"
		|	404: s := "Not Found"
		|	405: s := "Method Not Allowed"
		|	408: s := "Request Timeout"
		|	411: s := "Length Required"
		|	413: s := "Content Too Large"
		|	414: s := "URI Too Long"
		|	415: s := "Unsupported Media Type"
		|	416: s := "Range Not Satisfiable"
		|	422: s := "Unprocessable Content"
		|	425: s := "Too Early"
		|	431: s := "Request Header Fields Too Large"
		|	500: s := "Internal Server Error"
		|	501: s := "Not Implemented"
		|	503: s := "Service Unavailable"
		|	505: s := "HTTP Version Not Supported"
		ELSE s := "Unknown" END
	END Reason;

	PROCEDURE PutStatusLine* (VAR buf: ARRAY OF BYTE; VAR pos: INTEGER; status: INTEGER): BOOLEAN;
		VAR r: ARRAY 40 OF SHORTCHAR;
	BEGIN
		Reason(status, r);
		RETURN Put(buf, pos, "HTTP/1.1 ") & PutInt(buf, pos, status) & Put(buf, pos, " ")
			& Put(buf, pos, r) & PutCrlf(buf, pos)
	END PutStatusLine;

	(** Дата для заголовка Date: «Sun, 06 Nov 1994 08:49:37 GMT» (29 байт) из секунд эпохи. *)
	PROCEDURE FormatDate* (t: LONGINT; OUT s: ARRAY OF SHORTCHAR);
		VAR days, secs, z, era, doe, yoe, y, doy, mp, d, m, wd, h, mi, sec: INTEGER;
			dn: ARRAY 22 OF SHORTCHAR; mn: ARRAY 37 OF SHORTCHAR;
			tt: LONGINT;

		PROCEDURE Two (v, at: INTEGER);
		BEGIN s[at] := SHORT(CHR(48 + v DIV 10)); s[at + 1] := SHORT(CHR(48 + v MOD 10)) END Two;
	BEGIN
		dn := "SunMonTueWedThuFriSat"; mn := "JanFebMarAprMayJunJulAugSepOctNovDec";
		tt := t DIV 86400; days := SHORT(tt); secs := SHORT(t MOD 86400);
		wd := (days + 4) MOD 7;
		z := days + 719468;
		era := z DIV 146097;
		doe := z - era * 146097;
		yoe := (doe - doe DIV 1460 + doe DIV 36524 - doe DIV 146096) DIV 365;
		y := yoe + era * 400;
		doy := doe - (365 * yoe + yoe DIV 4 - yoe DIV 100);
		mp := (5 * doy + 2) DIV 153;
		d := doy - (153 * mp + 2) DIV 5 + 1;
		IF mp < 10 THEN m := mp + 3 ELSE m := mp - 9 END;
		IF m <= 2 THEN INC(y) END;
		h := secs DIV 3600; mi := secs DIV 60 MOD 60; sec := secs MOD 60;
		s[0] := dn[wd * 3]; s[1] := dn[wd * 3 + 1]; s[2] := dn[wd * 3 + 2]; s[3] := ","; s[4] := " ";
		Two(d, 5); s[7] := " ";
		s[8] := mn[(m - 1) * 3]; s[9] := mn[(m - 1) * 3 + 1]; s[10] := mn[(m - 1) * 3 + 2]; s[11] := " ";
		Two(y DIV 100, 12); Two(y MOD 100, 14); s[16] := " ";
		Two(h, 17); s[19] := ":"; Two(mi, 20); s[22] := ":"; Two(sec, 23);
		s[25] := " "; s[26] := "G"; s[27] := "M"; s[28] := "T"; s[29] := 0X
	END FormatDate;

	(* --- приоритеты (RFC 9218): общее для HTTP/2 и HTTP/3 --- *)

	PROCEDURE ParsePriority* (IN b: ARRAY OF BYTE; beg, len: INTEGER; OUT urg: INTEGER; OUT incr: BOOLEAN): BOOLEAN;
		(** Значение поля Priority (словарь Structured Fields, RFC 9218, 4; общее для HTTP/2 и HTTP/3): «u» — срочность 0..7 (по умолчанию 3; вне
			диапазона — член игнорируется), «i» — инкрементальность (без значения или ?1 — да). Чужие ключи и параметры
			пропускаются. FALSE — разбор не удался: urg = 3, incr = FALSE. *)
		VAR i, e, ke, ve, vs, v, c, k: INTEGER; afterComma, neg: BOOLEAN;

		PROCEDURE Skip (stopAtSemi: BOOLEAN);
			(* до «,» (и «;», если stopAtSemi) вне строки в кавычках *)
		BEGIN
			WHILE (i < e) & (b[i] # 44) & ~(stopAtSemi & (b[i] = 59)) DO
				IF b[i] = 34 THEN
					INC(i);
					WHILE (i < e) & (b[i] # 34) DO IF b[i] = 92 THEN INC(i) END; INC(i) END
				END;
				INC(i)
			END;
			IF i > e THEN i := e END
		END Skip;

		PROCEDURE Ows;
		BEGIN
			WHILE (i < e) & ((b[i] = 32) OR (b[i] = 9)) DO INC(i) END
		END Ows;
	BEGIN
		urg := 3; incr := FALSE; i := beg; e := beg + len; afterComma := FALSE;
		LOOP
			Ows;
			IF i >= e THEN
				IF afterComma THEN urg := 3; incr := FALSE; RETURN FALSE END;
				RETURN TRUE
			END;
			c := b[i] MOD 256;
			IF ~(((c >= 97) & (c <= 122)) OR (c = 42)) THEN urg := 3; incr := FALSE; RETURN FALSE END;
			ke := i + 1; c := 0; IF ke < e THEN c := b[ke] MOD 256 END;
			WHILE (ke < e) & (((c >= 97) & (c <= 122)) OR ((c >= 48) & (c <= 57)) OR (c = 95) OR (c = 45) OR (c = 46) OR (c = 42)) DO
				INC(ke); IF ke < e THEN c := b[ke] MOD 256 END
			END;
			k := i; i := ke;
			IF (i < e) & (b[i] = 61) THEN
				INC(i); vs := i; Skip(TRUE); ve := i;
				WHILE (ve > vs) & ((b[ve - 1] = 32) OR (b[ve - 1] = 9)) DO DEC(ve) END;
				IF (ke - k = 1) & (b[k] = 117) THEN
					(* u: целое *)
					neg := (ve > vs) & (b[vs] = 45); v := 0;
					IF neg THEN INC(vs) END;
					IF (ve = vs) OR (ve - vs > 15) THEN urg := 3; incr := FALSE; RETURN FALSE END;
					WHILE vs < ve DO
						c := b[vs] MOD 256 - 48;
						IF (c < 0) OR (c > 9) THEN urg := 3; incr := FALSE; RETURN FALSE END;
						v := v * 10 + c; INC(vs)
					END;
					IF ~neg & (v <= 7) THEN urg := v END
				ELSIF (ke - k = 1) & (b[k] = 105) THEN
					IF (ve - vs = 2) & (b[vs] = 63) & (b[vs + 1] = 49) THEN incr := TRUE
					ELSIF (ve - vs = 2) & (b[vs] = 63) & (b[vs + 1] = 48) THEN incr := FALSE
					ELSE urg := 3; incr := FALSE; RETURN FALSE END
				END
			ELSIF (ke - k = 1) & (b[k] = 105) THEN incr := TRUE
			ELSIF (ke - k = 1) & (b[k] = 117) THEN urg := 3; incr := FALSE; RETURN FALSE
			END;
			Skip(FALSE);	(* параметры *)
			IF i < e THEN INC(i); afterComma := TRUE ELSE afterComma := FALSE END
		END
	END ParsePriority;

	PROCEDURE PrioBefore* (ua: INTEGER; ia: BOOLEAN; ida: LONGINT; ub: INTEGER; ib: BOOLEAN; idb: LONGINT): BOOLEAN;
		(** Поток a обслуживается раньше b (RFC 9218, 4): ниже срочность, затем неинкрементальный, затем меньший номер. *)
	BEGIN
		IF ua # ub THEN RETURN ua < ub END;
		IF ia # ib THEN RETURN ~ia END;
		RETURN ida < idb
	END PrioBefore;

	PROCEDURE TrailerOk* (IN b: ARRAY OF BYTE; nb, nl, vb, vl: INTEGER): BOOLEAN;
		(** Заключительное поле HTTP/2 и HTTP/3 b[nb, nb + nl): b[vb, vb + vl) годно (RFC 9113, 8.1, 8.2.1; RFC 9114, 4.1.2):
			имя непустое, не псевдозаголовок, из tchar строчными; в значении нет NUL, CR, LF; не поле соединения. FALSE — ошибка
			запроса. *)
		VAR k, c: INTEGER;
	BEGIN
		IF (nl = 0) OR (b[nb] = 58) THEN RETURN FALSE END;
		FOR k := 0 TO nl - 1 DO
			c := b[nb + k] MOD 256;
			IF ~IsTchar(c) OR (c >= 65) & (c <= 90) THEN RETURN FALSE END
		END;
		FOR k := 0 TO vl - 1 DO
			IF (b[vb + k] = 0) OR (b[vb + k] = 10) OR (b[vb + k] = 13) THEN RETURN FALSE END
		END;
		RETURN ~(NameIsExact(b, nb, nl, "connection") OR NameIsExact(b, nb, nl, "keep-alive")
			OR NameIsExact(b, nb, nl, "proxy-connection") OR NameIsExact(b, nb, nl, "transfer-encoding")
			OR NameIsExact(b, nb, nl, "upgrade"))
	END TrailerOk;

END WebHttp.

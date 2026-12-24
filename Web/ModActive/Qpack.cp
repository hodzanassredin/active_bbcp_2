MODULE WebQpack;
(** QPACK (RFC 9204) для HTTP/3. Prefix, Encode, Decode — блоки только со статической таблицей (приложение A, 99 записей) и
	литералами: Decode отвергает ссылки на динамическую таблицу. Dec и Enc (ADR 0139) — динамическая таблица одного направления:
	Dec — декодер (наши SETTINGS_QPACK_MAX_TABLE_CAPACITY и BLOCKED_STREAMS), принимает инструкции потока кодировщика
	собеседника (Feed), декодирует блоки со ссылками (Decode; blocked — вставки ещё не пришли, блок ждёт) и копит инструкции
	своего потока декодировщика (out: Section Acknowledgment, Insert Count Increment, Stream Cancellation). Enc — кодировщик:
	вставляет поля в таблицу инструкциями своего потока кодировщика (out), ссылается на подтверждённые записи, а на
	неподтверждённые — только пока блокированных потоков у собеседника не больше его SETTINGS_QPACK_BLOCKED_STREAMS (из равных
	записей — подтверждённую); строки — Huffman (WebHpack.PutStr), записи этого же блока — индексами после базы, имя без
	статической записи — по динамической (ADR 0182);
	запись, на которую ссылается неподтверждённый блок или которую декодер ещё не подтвердил, не вытесняется. Huffman — код
	HPACK. Поля — в WebHpack.Fields. Всё в записях: в горячем пути нет выделений. *)

	IMPORT S := SYSTEM, WebHpack;

	CONST
		ok* = 0; malformed* = 1; tooBig* = 2; blocked* = 3;
		staticCount* = 99;
		tabMax* = 4096;					(* наибольшая ёмкость динамической таблицы (наш SETTINGS и предел кодировщика) *)
		blockedMax* = 16;				(* наш SETTINGS_QPACK_BLOCKED_STREAMS *)
		entMax = tabMax DIV 32;			(* записей не больше: каждая не меньше 32 байт *)
		maxSec = 64;					(* неподтверждённых блоков со ссылками у кодировщика *)
		maxSecFields = 64;
		rOk = 0; rNeed = 1; rBad = 2; rBig = 3;
		(* порчи кодировщика (для тестов, ADR 0182) *)
		mutNoHuff* = 0;			(** строки литералами, без Huffman *)
		mutNoPostBase* = 1;		(** Base — после вставок блока (без индексов после базы) *)
		mutNoDynName* = 2;		(** без ссылок на имя динамической таблицы *)
		mutNewestRef* = 3;		(** ссылка на новейшую запись, даже если есть подтверждённая *)
		mutNameBlocks* = 4;		(** ссылка на имя неподтверждённой записи без предела блокированных собеседника *)

	TYPE
		(* динамическая таблица: кольцо байтов и записей; номера записей абсолютные (RFC 9204, 3.2.4), живые — [drop, ins) *)
		Table = RECORD
			cap, size, ins, drop, wpos: INTEGER;
			data: ARRAY tabMax OF BYTE;
			eoff, enl, evl: ARRAY entMax OF INTEGER
		END;

		(** Декодер с динамической таблицей. *)
		Dec* = RECORD
			t: Table;
			max-, blockedMax-: INTEGER;	(* наши SETTINGS *)
			acked: INTEGER;				(* Insert Count, о котором кодировщик уже знает от нас *)
			inb: ARRAY 8192 OF BYTE; inLen: INTEGER;	(* недочитанная инструкция потока кодировщика собеседника *)
			out-: ARRAY 2048 OF BYTE; outLen-: INTEGER;	(* инструкции нашего потока декодировщика к отправке *)
			ric-: INTEGER				(* Required Insert Count последнего декодированного блока *)
		END;

		(** Кодировщик с динамической таблицей. *)
		Enc* = RECORD
			t: Table;
			peerMax-, peerBlocked-: INTEGER;	(* SETTINGS собеседника (ёмкость — не больше tabMax) *)
			peerSet: LONGINT;			(* SETTINGS_QPACK_MAX_TABLE_CAPACITY как есть: по нему MaxEntries кодирования RIC *)
			krc: INTEGER;				(* Known Received Count *)
			capSet: BOOLEAN;
			inb: ARRAY 64 OF BYTE; inLen: INTEGER;	(* недочитанная инструкция потока декодировщика собеседника *)
			out-: ARRAY 8192 OF BYTE; outLen-: INTEGER;	(* инструкции нашего потока кодировщика к отправке *)
			ssid: ARRAY maxSec OF LONGINT; sric, smin: ARRAY maxSec OF INTEGER; ns: INTEGER;	(* неподтверждённые блоки по порядку *)
			fb: ARRAY 16384 OF BYTE; fbLen: INTEGER;	(* поля блока между Begin и End *)
			fnb, fnl, fvb, fvl: ARRAY maxSecFields OF INTEGER; fn: INTEGER
		END;

	VAR
		mutations*: SET;				(** порчи для тестов *)
		tmp: WebHpack.Fields;			(* имя и значение разбираемой инструкции кодировщика *)
		eb: ARRAY tabMax OF BYTE;		(* копия записи таблицы *)
		lb: ARRAY 65536 OF BYTE;		(* строки блока до префикса *)
		sName: ARRAY 99 OF ARRAY 40 OF SHORTCHAR;
		sVal: ARRAY 99 OF ARRAY 64 OF SHORTCHAR;

	PROCEDURE S1 (i: INTEGER; IN n, v: ARRAY OF SHORTCHAR);
	BEGIN
		sName[i] := n$; sVal[i] := v$
	END S1;

	PROCEDURE InitTable;
	BEGIN
		S1(0, ":authority", "");
		S1(1, ":path", "/");
		S1(2, "age", "0");
		S1(3, "content-disposition", "");
		S1(4, "content-length", "0");
		S1(5, "cookie", "");
		S1(6, "date", "");
		S1(7, "etag", "");
		S1(8, "if-modified-since", "");
		S1(9, "if-none-match", "");
		S1(10, "last-modified", "");
		S1(11, "link", "");
		S1(12, "location", "");
		S1(13, "referer", "");
		S1(14, "set-cookie", "");
		S1(15, ":method", "CONNECT");
		S1(16, ":method", "DELETE");
		S1(17, ":method", "GET");
		S1(18, ":method", "HEAD");
		S1(19, ":method", "OPTIONS");
		S1(20, ":method", "POST");
		S1(21, ":method", "PUT");
		S1(22, ":scheme", "http");
		S1(23, ":scheme", "https");
		S1(24, ":status", "103");
		S1(25, ":status", "200");
		S1(26, ":status", "304");
		S1(27, ":status", "404");
		S1(28, ":status", "503");
		S1(29, "accept", "*/*");
		S1(30, "accept", "application/dns- message");
		S1(31, "accept-encoding", "gzip, deflate, br");
		S1(32, "accept-ranges", "bytes");
		S1(33, "access-control-allow-headers", "cache-control");
		S1(34, "access-control-allow-headers", "content-type");
		S1(35, "access-control-allow-origin", "*");
		S1(36, "cache-control", "max-age=0");
		S1(37, "cache-control", "max-age=2592000");
		S1(38, "cache-control", "max-age=604800");
		S1(39, "cache-control", "no-cache");
		S1(40, "cache-control", "no-store");
		S1(41, "cache-control", "public, max- age=31536000");
		S1(42, "content-encoding", "br");
		S1(43, "content-encoding", "gzip");
		S1(44, "content-type", "application/dns- message");
		S1(45, "content-type", "application/ javascript");
		S1(46, "content-type", "application/json");
		S1(47, "content-type", "application/x-www-form-urlencoded");
		S1(48, "content-type", "image/gif");
		S1(49, "content-type", "image/jpeg");
		S1(50, "content-type", "image/png");
		S1(51, "content-type", "text/css");
		S1(52, "content-type", "text/html; charset=utf-8");
		S1(53, "content-type", "text/plain");
		S1(54, "content-type", "text/ plain;charset=utf-8");
		S1(55, "range", "bytes=0-");
		S1(56, "strict-transport-security", "max-age=31536000");
		S1(57, "strict-transport-security", "max-age=31536000; includesubdomains");
		S1(58, "strict-transport-security", "max-age=31536000; includesubdomains; preload");
		S1(59, "vary", "accept-encoding");
		S1(60, "vary", "origin");
		S1(61, "x-content-type-options", "nosniff");
		S1(62, "x-xss-protection", "1; mode=block");
		S1(63, ":status", "100");
		S1(64, ":status", "204");
		S1(65, ":status", "206");
		S1(66, ":status", "302");
		S1(67, ":status", "400");
		S1(68, ":status", "403");
		S1(69, ":status", "421");
		S1(70, ":status", "425");
		S1(71, ":status", "500");
		S1(72, "accept-language", "");
		S1(73, "access-control-allow-credentials", "FALSE");
		S1(74, "access-control-allow-credentials", "TRUE");
		S1(75, "access-control-allow-headers", "*");
		S1(76, "access-control-allow-methods", "get");
		S1(77, "access-control-allow-methods", "get, post, options");
		S1(78, "access-control-allow-methods", "options");
		S1(79, "access-control-expose-headers", "content-length");
		S1(80, "access-control-request-headers", "content-type");
		S1(81, "access-control-request-method", "get");
		S1(82, "access-control-request-method", "post");
		S1(83, "alt-svc", "clear");
		S1(84, "authorization", "");
		S1(85, "content-security-policy", "script-src 'none'; object-src 'none'; base-uri 'none'");
		S1(86, "early-data", "1");
		S1(87, "expect-ct", "");
		S1(88, "forwarded", "");
		S1(89, "if-range", "");
		S1(90, "origin", "");
		S1(91, "purpose", "prefetch");
		S1(92, "server", "");
		S1(93, "timing-allow-origin", "*");
		S1(94, "upgrade-insecure-requests", "1");
		S1(95, "user-agent", "");
		S1(96, "x-forwarded-for", "");
		S1(97, "x-frame-options", "deny");
		S1(98, "x-frame-options", "sameorigin");
	END InitTable;

	PROCEDURE Same (IN a: ARRAY OF BYTE; ab, al: INTEGER; IN t: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < al) & (t[i] # 0X) DO
			IF a[ab + i] MOD 256 # ORD(t[i]) THEN RETURN FALSE END;
			INC(i)
		END;
		RETURN (i = al) & (t[i] = 0X)
	END Same;

	PROCEDURE Len (IN s: ARRAY OF SHORTCHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END;
		RETURN i
	END Len;

	PROCEDURE Str (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; IN s: ARRAY OF SHORTCHAR; n: INTEGER): BOOLEAN;
		(* строка без Huffman: длина (7 бит) и байты *)
		VAR i: INTEGER;
	BEGIN
		IF ~WebHpack.PutInt(out, pos, 7, 0, n) THEN RETURN FALSE END;
		IF pos + n > LEN(out) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO out[pos + i] := S.VAL(BYTE, ORD(s[i])) END;
		INC(pos, n);
		RETURN TRUE
	END Str;

	(** Начало блока полей: Required Insert Count 0, Delta Base 0. *)
	PROCEDURE Prefix* (VAR out: ARRAY OF BYTE; VAR pos: INTEGER): BOOLEAN;
	BEGIN
		IF pos + 2 > LEN(out) THEN RETURN FALSE END;
		out[pos] := 0; out[pos + 1] := 0; INC(pos, 2);
		RETURN TRUE
	END Prefix;

	(** Строка поля блока: имя строчными буквами (RFC 9114, 4.2). *)
	PROCEDURE Encode* (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; IN name, val: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, nameAt, nl, vl, k: INTEGER;
	BEGIN
		nl := Len(name); vl := Len(val); nameAt := -1;
		FOR i := 0 TO staticCount - 1 DO
			IF sName[i] = name THEN
				IF nameAt < 0 THEN nameAt := i END;
				IF sVal[i] = val THEN
					RETURN WebHpack.PutInt(out, pos, 6, 0C0H, i)		(* индексированная строка, T = 1 *)
				END
			END
		END;
		IF nameAt >= 0 THEN
			IF ~WebHpack.PutInt(out, pos, 4, 050H, nameAt) THEN RETURN FALSE END		(* литерал, имя по индексу, T = 1 *)
		ELSE
			IF ~WebHpack.PutInt(out, pos, 3, 020H, nl) THEN RETURN FALSE END;		(* литерал с литеральным именем *)
			IF pos + nl > LEN(out) THEN RETURN FALSE END;
			FOR k := 0 TO nl - 1 DO out[pos + k] := S.VAL(BYTE, ORD(name[k])) END;
			INC(pos, nl)
		END;
		RETURN Str(out, pos, val, vl)
	END Encode;

	PROCEDURE StaticName (idx: INTEGER; VAR f: WebHpack.Fields; OUT nstart, vstart: INTEGER): BOOLEAN;
		(* имя записи idx в конец f.buf *)
		VAR t: ARRAY 64 OF BYTE; i, n: INTEGER;
	BEGIN
		nstart := f.len;
		n := Len(sName[idx]);
		FOR i := 0 TO n - 1 DO t[i] := S.VAL(BYTE, ORD(sName[idx][i])) END;
		IF ~f.PutBytes(t, 0, n) THEN RETURN FALSE END;
		vstart := f.len;
		RETURN TRUE
	END StaticName;

	PROCEDURE Static (idx: INTEGER; VAR f: WebHpack.Fields; OUT nstart, vstart: INTEGER): BOOLEAN;
		(* имя и значение записи idx в конец f.buf *)
		VAR t: ARRAY 64 OF BYTE; i, n: INTEGER;
	BEGIN
		IF ~StaticName(idx, f, nstart, vstart) THEN RETURN FALSE END;
		n := Len(sVal[idx]);
		FOR i := 0 TO n - 1 DO t[i] := S.VAL(BYTE, ORD(sVal[idx][i])) END;
		RETURN f.PutBytes(t, 0, n)
	END Static;

	PROCEDURE ValueStr (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end: INTEGER; VAR f: WebHpack.Fields; OUT res: INTEGER);
		(* значение: флаг Huffman и длина (7 бит) *)
	BEGIN
		WebHpack.GetString(b, pos, end, f, res)
	END ValueStr;

	(** Блок полей b[beg, beg+len) в f (поля дописываются). malformed — ошибка сжатия (QPACK_DECOMPRESSION_FAILED). *)
	PROCEDURE Decode* (IN b: ARRAY OF BYTE; beg, len: INTEGER; VAR f: WebHpack.Fields): INTEGER;
		VAR pos, end, first, idx, ns, vs, res, v, nl: INTEGER; t: BOOLEAN;
	BEGIN
		pos := beg; end := beg + len;
		(* Required Insert Count: таблицы нет, ссылаться не на что *)
		IF ~WebHpack.GetInt(b, pos, end, 8, v) OR (v # 0) THEN RETURN malformed END;
		IF pos >= end THEN RETURN malformed END;
		IF ~WebHpack.GetInt(b, pos, end, 7, v) THEN RETURN malformed END;
		WHILE pos < end DO
			first := b[pos] MOD 256;
			IF first >= 128 THEN
				(* индексированная строка: 1 T индекс(6) *)
				t := first >= 192;
				IF ~WebHpack.GetInt(b, pos, end, 6, idx) THEN RETURN malformed END;
				IF ~t OR (idx >= staticCount) THEN RETURN malformed END;
				IF ~Static(idx, f, ns, vs) THEN RETURN tooBig END;
				IF ~f.Mark(ns, vs) THEN RETURN tooBig END
			ELSIF first >= 64 THEN
				(* литерал, имя по индексу: 01 N T индекс(4) *)
				t := (first DIV 16) MOD 2 = 1;
				IF ~WebHpack.GetInt(b, pos, end, 4, idx) THEN RETURN malformed END;
				IF ~t OR (idx >= staticCount) THEN RETURN malformed END;
				ns := f.len;
				IF ~StaticName(idx, f, ns, vs) THEN RETURN tooBig END;
				ValueStr(b, pos, end, f, res);
				IF res # WebHpack.ok THEN IF res = WebHpack.tooBig THEN RETURN tooBig ELSE RETURN malformed END END;
				IF ~f.Mark(ns, vs) THEN RETURN tooBig END
			ELSIF first >= 32 THEN
				(* литерал с литеральным именем: 001 N H длина(3) *)
				ns := f.len;
				IF first MOD 16 >= 8 THEN
					IF ~WebHpack.GetInt(b, pos, end, 3, nl) OR (nl > end - pos) THEN RETURN malformed END;
					IF ~WebHpack.HuffGet(b, pos, pos + nl, f) THEN RETURN malformed END;
					INC(pos, nl)
				ELSE
					IF ~WebHpack.GetInt(b, pos, end, 3, nl) OR (nl > end - pos) THEN RETURN malformed END;
					IF ~f.PutBytes(b, pos, nl) THEN RETURN tooBig END;
					INC(pos, nl)
				END;
				vs := f.len;
				ValueStr(b, pos, end, f, res);
				IF res # WebHpack.ok THEN IF res = WebHpack.tooBig THEN RETURN tooBig ELSE RETURN malformed END END;
				IF ~f.Mark(ns, vs) THEN RETURN tooBig END
			ELSE
				RETURN malformed				(* ссылка на динамическую таблицу (post-base) *)
			END
		END;
		RETURN ok
	END Decode;

	(* --- динамическая таблица --- *)

	PROCEDURE (VAR t: Table) Reset (cap: INTEGER), NEW;
	BEGIN
		t.cap := cap; t.size := 0; t.ins := 0; t.drop := 0; t.wpos := 0
	END Reset;

	PROCEDURE (VAR t: Table) ESize (a: INTEGER): INTEGER, NEW;
	BEGIN
		RETURN 32 + t.enl[a MOD entMax] + t.evl[a MOD entMax]
	END ESize;

	PROCEDURE (VAR t: Table) Evict, NEW;
	BEGIN
		DEC(t.size, t.ESize(t.drop)); INC(t.drop)
	END Evict;

	PROCEDURE (VAR t: Table) SetCap (c: INTEGER), NEW;
	BEGIN
		t.cap := c;
		WHILE (t.drop < t.ins) & (t.size > t.cap) DO t.Evict END
	END SetCap;

	PROCEDURE (VAR t: Table) CanFit (sz, lim: INTEGER): BOOLEAN, NEW;
		(* поместится ли запись sz, если вытеснять только записи с номером меньше lim *)
		VAR s, a: INTEGER;
	BEGIN
		s := t.size; a := t.drop;
		WHILE (s + sz > t.cap) & (a < lim) & (a < t.ins) DO DEC(s, t.ESize(a)); INC(a) END;
		RETURN s + sz <= t.cap
	END CanFit;

	PROCEDURE (VAR t: Table) Insert (IN x: ARRAY OF BYTE; nb, nl, vb, vl: INTEGER), NEW;
		(* место проверено вызывающим: sz <= cap *)
		VAR i, e: INTEGER;
	BEGIN
		WHILE (t.drop < t.ins) & (t.size + 32 + nl + vl > t.cap) DO t.Evict END;
		e := t.ins MOD entMax;
		t.eoff[e] := t.wpos; t.enl[e] := nl; t.evl[e] := vl;
		FOR i := 0 TO nl - 1 DO t.data[(t.wpos + i) MOD tabMax] := x[nb + i] END;
		FOR i := 0 TO vl - 1 DO t.data[(t.wpos + nl + i) MOD tabMax] := x[vb + i] END;
		t.wpos := (t.wpos + nl + vl) MOD tabMax;
		INC(t.size, 32 + nl + vl); INC(t.ins)
	END Insert;

	PROCEDURE (VAR t: Table) Same (a, from: INTEGER; IN x: ARRAY OF BYTE; xb, xl: INTEGER): BOOLEAN, NEW;
		VAR k, p: INTEGER;
	BEGIN
		p := t.eoff[a MOD entMax] + from;
		FOR k := 0 TO xl - 1 DO
			IF t.data[(p + k) MOD tabMax] # x[xb + k] THEN RETURN FALSE END
		END;
		RETURN TRUE
	END Same;

	PROCEDURE (VAR t: Table) Find (IN n: ARRAY OF BYTE; nb, nl: INTEGER; IN v: ARRAY OF BYTE; vb, vl, top: INTEGER): INTEGER, NEW;
		(* абсолютный номер самой новой записи с номером меньше top с тем же именем и значением; -1 — нет *)
		VAR a, e: INTEGER;
	BEGIN
		a := top - 1; IF a >= t.ins THEN a := t.ins - 1 END;
		WHILE a >= t.drop DO
			e := a MOD entMax;
			IF (t.enl[e] = nl) & (t.evl[e] = vl) & t.Same(a, 0, n, nb, nl) & t.Same(a, nl, v, vb, vl) THEN RETURN a END;
			DEC(a)
		END;
		RETURN -1
	END Find;

	PROCEDURE (VAR t: Table) FindName (IN n: ARRAY OF BYTE; nb, nl, top: INTEGER): INTEGER, NEW;
		(* то же по имени *)
		VAR a, e: INTEGER;
	BEGIN
		a := top - 1; IF a >= t.ins THEN a := t.ins - 1 END;
		WHILE a >= t.drop DO
			e := a MOD entMax;
			IF (t.enl[e] = nl) & t.Same(a, 0, n, nb, nl) THEN RETURN a END;
			DEC(a)
		END;
		RETURN -1
	END FindName;

	PROCEDURE (VAR t: Table) Put (a: INTEGER; name: BOOLEAN; VAR f: WebHpack.Fields): BOOLEAN, NEW;
		(* имя или значение записи a в конец f.buf *)
		VAR e, k, n, from: INTEGER;
	BEGIN
		e := a MOD entMax;
		IF name THEN n := t.enl[e]; from := 0 ELSE n := t.evl[e]; from := t.enl[e] END;
		FOR k := 0 TO n - 1 DO eb[k] := t.data[(t.eoff[e] + from + k) MOD tabMax] END;
		RETURN f.PutBytes(eb, 0, n)
	END Put;

	PROCEDURE Int (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end, prefix: INTEGER; OUT v: INTEGER): INTEGER;
		(* целое с префиксом: rOk, rNeed — байты кончились, rBad — больше 2^28 *)
		VAR mask, m, x: INTEGER;
	BEGIN
		v := 0;
		IF pos >= end THEN RETURN rNeed END;
		mask := ASH(1, prefix) - 1;
		v := b[pos] MOD 256 MOD (mask + 1); INC(pos);
		IF v < mask THEN RETURN rOk END;
		m := 0;
		LOOP
			IF pos >= end THEN RETURN rNeed END;
			x := b[pos] MOD 256; INC(pos);
			IF m > 21 THEN RETURN rBad END;
			INC(v, ASH(x MOD 128, m)); INC(m, 7);
			IF v > 268435456 THEN RETURN rBad END;
			IF x < 128 THEN RETURN rOk END
		END
	END Int;

	PROCEDURE GetStr (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end, prefix: INTEGER; VAR f: WebHpack.Fields): INTEGER;
		(* строка: флаг Huffman — бит prefix первого байта, длина — prefix бит *)
		VAR huff: BOOLEAN; n, r: INTEGER;
	BEGIN
		IF pos >= end THEN RETURN rNeed END;
		huff := ASH(b[pos] MOD 256, -prefix) MOD 2 = 1;
		r := Int(b, pos, end, prefix, n);
		IF r # rOk THEN RETURN r END;
		IF n > end - pos THEN RETURN rNeed END;
		IF huff THEN
			IF ~WebHpack.HuffGet(b, pos, pos + n, f) THEN
				IF f.len >= LEN(f.buf^) THEN RETURN rBig END;
				RETURN rBad
			END
		ELSIF ~f.PutBytes(b, pos, n) THEN RETURN rBig END;
		INC(pos, n);
		RETURN rOk
	END GetStr;

	PROCEDURE Put (VAR out: ARRAY OF BYTE; VAR len: INTEGER; prefix, flags, v: INTEGER);
		(* инструкция в очередь потока; не поместилась — не пишется (потеря подтверждения лишь задержит ссылки собеседника) *)
		VAR p: INTEGER;
	BEGIN
		p := len;
		IF WebHpack.PutInt(out, p, prefix, flags, v) THEN len := p END
	END Put;

	PROCEDURE PutS (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; prefix, flags: INTEGER; IN x: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN;
		(* строка кодировщика: Huffman WebHpack, если короче (флаг H — бит над длиной в prefix бит) *)
	BEGIN
		IF ~(mutNoHuff IN mutations) THEN RETURN WebHpack.PutStr(out, pos, prefix, flags, x, beg, len) END;
		IF ~WebHpack.PutInt(out, pos, prefix, flags, len) OR (pos + len > LEN(out)) THEN RETURN FALSE END;
		IF len > 0 THEN S.MOVE(S.ADR(x[beg]), S.ADR(out[pos]), len) END;
		INC(pos, len);
		RETURN TRUE
	END PutS;

	PROCEDURE Drain (VAR out: ARRAY OF BYTE; VAR len: INTEGER; n: INTEGER);
	BEGIN
		IF n <= 0 THEN RETURN END;
		IF n > len THEN n := len END;
		IF n < len THEN S.MOVE(S.ADR(out[n]), S.ADR(out[0]), len - n) END;
		DEC(len, n)
	END Drain;

	(* --- декодер --- *)

	(** Декодер: наша ёмкость max (не больше tabMax) и предел блокированных потоков; таблица пуста, ёмкость 0. *)
	PROCEDURE (VAR d: Dec) Init* (max, blocked: INTEGER), NEW;
	BEGIN
		IF max > tabMax THEN max := tabMax END;
		IF max < 0 THEN max := 0 END;
		d.max := max; d.blockedMax := blocked; d.t.Reset(0);
		d.acked := 0; d.inLen := 0; d.outLen := 0; d.ric := 0
	END Init;

	PROCEDURE (VAR d: Dec) Inserted* (): INTEGER, NEW;
		(** Insert Count: вставок за всё время. *)
	BEGIN
		RETURN d.t.ins
	END Inserted;

	PROCEDURE (VAR d: Dec) Size* (): INTEGER, NEW;
	BEGIN
		RETURN d.t.size
	END Size;

	(** n байт out отправлены. *)
	PROCEDURE (VAR d: Dec) Sent* (n: INTEGER), NEW;
	BEGIN
		Drain(d.out, d.outLen, n)
	END Sent;

	PROCEDURE (VAR d: Dec) Add (vs: INTEGER): INTEGER, NEW;
		(* запись из tmp: имя [0, vs), значение [vs, len) *)
	BEGIN
		IF 32 + tmp.len > d.t.cap THEN RETURN rBad END;
		d.t.Insert(tmp.buf^, 0, vs, vs, tmp.len - vs);
		RETURN rOk
	END Add;

	PROCEDURE (VAR d: Dec) Instr (VAR p: INTEGER): INTEGER, NEW;
		(* одна инструкция потока кодировщика с d.inb[p] *)
		VAR first, idx, r, vs, n: INTEGER; i: INTEGER;
	BEGIN
		first := d.inb[p] MOD 256; tmp.Clear;
		IF first >= 128 THEN
			(* вставка с именем по индексу: 1 T индекс(6), значение *)
			r := Int(d.inb, p, d.inLen, 6, idx); IF r # rOk THEN RETURN r END;
			IF first >= 192 THEN
				IF idx >= staticCount THEN RETURN rBad END;
				n := Len(sName[idx]);
				FOR i := 0 TO n - 1 DO eb[i] := S.VAL(BYTE, ORD(sName[idx][i])) END;
				IF ~tmp.PutBytes(eb, 0, n) THEN RETURN rBad END
			ELSE
				IF idx >= d.t.ins - d.t.drop THEN RETURN rBad END;
				IF ~d.t.Put(d.t.ins - 1 - idx, TRUE, tmp) THEN RETURN rBad END
			END;
			vs := tmp.len;
			r := GetStr(d.inb, p, d.inLen, 7, tmp); IF r = rBig THEN RETURN rBad ELSIF r # rOk THEN RETURN r END;
			RETURN d.Add(vs)
		ELSIF first >= 64 THEN
			(* вставка с литеральным именем: 01 H длина(5), значение *)
			r := GetStr(d.inb, p, d.inLen, 5, tmp); IF r = rBig THEN RETURN rBad ELSIF r # rOk THEN RETURN r END;
			vs := tmp.len;
			r := GetStr(d.inb, p, d.inLen, 7, tmp); IF r = rBig THEN RETURN rBad ELSIF r # rOk THEN RETURN r END;
			RETURN d.Add(vs)
		ELSIF first >= 32 THEN
			(* ёмкость: 001 ёмкость(5) *)
			r := Int(d.inb, p, d.inLen, 5, n); IF r # rOk THEN RETURN r END;
			IF n > d.max THEN RETURN rBad END;
			d.t.SetCap(n);
			RETURN rOk
		ELSE
			(* дубликат: 000 индекс(5) *)
			r := Int(d.inb, p, d.inLen, 5, idx); IF r # rOk THEN RETURN r END;
			IF idx >= d.t.ins - d.t.drop THEN RETURN rBad END;
			IF ~d.t.Put(d.t.ins - 1 - idx, TRUE, tmp) THEN RETURN rBad END;
			vs := tmp.len;
			IF ~d.t.Put(d.t.ins - 1 - idx, FALSE, tmp) THEN RETURN rBad END;
			RETURN d.Add(vs)
		END
	END Instr;

	(** Байты потока кодировщика собеседника (в любых границах). malformed — QPACK_ENCODER_STREAM_ERROR. После вставок в out
		ложится Insert Count Increment.
		Пред: 0 <= beg, 0 <= len <= LEN(b) - beg — 20. *)
	PROCEDURE (VAR d: Dec) Feed* (IN b: ARRAY OF BYTE; beg, len: INTEGER): INTEGER, NEW;
		VAR k, pos, p, r: INTEGER;
	BEGIN
		ASSERT((beg >= 0) & (len >= 0) & (len <= LEN(b) - beg), 20);	(* b[beg, beg+len) без переноса beg + len *)
		WHILE len > 0 DO
			k := LEN(d.inb) - d.inLen; IF k > len THEN k := len END;
			S.MOVE(S.ADR(b[beg]), S.ADR(d.inb[d.inLen]), k); INC(d.inLen, k); INC(beg, k); DEC(len, k);
			pos := 0;
			LOOP
				IF pos >= d.inLen THEN EXIT END;
				p := pos; r := d.Instr(p);
				IF r = rNeed THEN EXIT ELSIF r # rOk THEN RETURN malformed END;
				pos := p
			END;
			IF (pos = 0) & (d.inLen = LEN(d.inb)) THEN RETURN malformed END;		(* инструкция длиннее буфера *)
			Drain(d.inb, d.inLen, pos)
		END;
		IF d.t.ins > d.acked THEN Put(d.out, d.outLen, 6, 0, d.t.ins - d.acked); d.acked := d.t.ins END;
		RETURN ok
	END Feed;

	PROCEDURE (VAR d: Dec) Line (a: INTEGER; name: BOOLEAN; VAR f: WebHpack.Fields): INTEGER, NEW;
		(* имя или имя и значение записи a; ссылка проверена вызывающим *)
	BEGIN
		IF ~d.t.Put(a, TRUE, f) THEN RETURN rBig END;
		IF ~name & ~d.t.Put(a, FALSE, f) THEN RETURN rBig END;
		RETURN rOk
	END Line;

	(** Блок полей b[beg, beg+len) потока sid в f (поля дописываются). blocked — нужных вставок ещё нет (f не тронут; звать снова
		после Feed); malformed — QPACK_DECOMPRESSION_FAILED. Блок со ссылками подтверждается в out. *)
	PROCEDURE (VAR d: Dec) Decode* (IN b: ARRAY OF BYTE; beg, len: INTEGER; sid: LONGINT; VAR f: WebHpack.Fields): INTEGER, NEW;
		VAR pos, end, e, maxE, full, maxV, ric, delta, base, first, idx, a, ns, vs, r: INTEGER; sign, t: BOOLEAN;
	BEGIN
		pos := beg; end := beg + len;
		IF Int(b, pos, end, 8, e) # rOk THEN RETURN malformed END;
		maxE := d.max DIV 32;
		IF e = 0 THEN ric := 0
		ELSE
			IF maxE = 0 THEN RETURN malformed END;
			full := 2 * maxE;
			IF e > full THEN RETURN malformed END;
			maxV := d.t.ins + maxE;
			ric := (maxV DIV full) * full + e - 1;
			IF ric > maxV THEN
				IF ric <= full THEN RETURN malformed END;
				DEC(ric, full)
			END;
			IF ric = 0 THEN RETURN malformed END
		END;
		IF pos >= end THEN RETURN malformed END;
		sign := b[pos] MOD 256 >= 128;
		IF Int(b, pos, end, 7, delta) # rOk THEN RETURN malformed END;
		IF sign THEN
			IF ric <= delta THEN RETURN malformed END;
			base := ric - delta - 1
		ELSE base := ric + delta END;
		IF ric > d.t.ins THEN RETURN blocked END;
		d.ric := ric;
		WHILE pos < end DO
			first := b[pos] MOD 256; ns := f.len; r := rOk;
			IF first >= 64 THEN
				(* 1 T индекс(6) — поле; 01 N T индекс(4) — имя по индексу и литерал *)
				IF first >= 128 THEN t := first >= 192; r := Int(b, pos, end, 6, idx)
				ELSE t := (first DIV 16) MOD 2 = 1; r := Int(b, pos, end, 4, idx) END;
				IF r # rOk THEN RETURN malformed END;
				IF t THEN
					IF idx >= staticCount THEN RETURN malformed END;
					IF first >= 128 THEN
						IF ~Static(idx, f, ns, vs) THEN RETURN tooBig END
					ELSIF ~StaticName(idx, f, ns, vs) THEN RETURN tooBig END
				ELSE
					a := base - 1 - idx;
					IF (a < d.t.drop) OR (a >= ric) THEN RETURN malformed END;
					r := d.Line(a, first < 128, f); vs := ns + d.t.enl[a MOD entMax]
				END
			ELSIF first >= 32 THEN
				(* 001 N H длина(3): литеральное имя *)
				r := GetStr(b, pos, end, 3, f); vs := f.len
			ELSE
				(* 0001 индекс(4) — поле после базы; 0000 N индекс(3) — имя после базы *)
				IF first >= 16 THEN r := Int(b, pos, end, 4, idx) ELSE r := Int(b, pos, end, 3, idx) END;
				IF r # rOk THEN RETURN malformed END;
				a := base + idx;
				IF (a < d.t.drop) OR (a >= ric) THEN RETURN malformed END;
				r := d.Line(a, first < 16, f); vs := ns + d.t.enl[a MOD entMax]
			END;
			IF r = rBig THEN RETURN tooBig ELSIF r # rOk THEN RETURN malformed END;
			IF (first < 128) & ~((first >= 16) & (first < 32)) THEN
				(* литеральное значение *)
				r := GetStr(b, pos, end, 7, f);
				IF r = rBig THEN RETURN tooBig ELSIF r # rOk THEN RETURN malformed END
			END;
			IF ~f.Mark(ns, vs) THEN RETURN tooBig END
		END;
		IF ric > 0 THEN
			Put(d.out, d.outLen, 7, 80H, SHORT(sid));
			IF ric > d.acked THEN d.acked := ric END
		END;
		RETURN ok
	END Decode;

	(** Поток sid сброшен или брошен до конца своего блока: Stream Cancellation в out. *)
	PROCEDURE (VAR d: Dec) Cancel* (sid: LONGINT), NEW;
	BEGIN
		IF d.max > 0 THEN Put(d.out, d.outLen, 6, 40H, SHORT(sid)) END
	END Cancel;

	(* --- кодировщик --- *)

	PROCEDURE (VAR e: Enc) Init*, NEW;
		(** Таблицы нет, пока SetPeer не разрешит. *)
	BEGIN
		e.t.Reset(0); e.peerMax := 0; e.peerSet := 0; e.peerBlocked := 0; e.krc := 0; e.capSet := FALSE;
		e.inLen := 0; e.outLen := 0; e.ns := 0; e.fbLen := 0; e.fn := 0
	END Init;

	(** SETTINGS собеседника: ёмкость его таблицы и предел блокированных потоков. *)
	PROCEDURE (VAR e: Enc) SetPeer* (cap, blocked: LONGINT), NEW;
	BEGIN
		IF cap < 0 THEN cap := 0 END;
		e.peerSet := cap;
		IF cap > tabMax THEN cap := tabMax END;
		IF blocked > 65536 THEN blocked := 65536 END;
		e.peerMax := SHORT(cap); e.peerBlocked := SHORT(blocked)
	END SetPeer;

	PROCEDURE (VAR e: Enc) Inserted* (): INTEGER, NEW;
	BEGIN
		RETURN e.t.ins
	END Inserted;

	PROCEDURE (VAR e: Enc) Known* (): INTEGER, NEW;
		(** Known Received Count: вставки, о которых знает декодер. *)
	BEGIN
		RETURN e.krc
	END Known;

	PROCEDURE (VAR e: Enc) Sent* (n: INTEGER), NEW;
	BEGIN
		Drain(e.out, e.outLen, n)
	END Sent;

	PROCEDURE (VAR e: Enc) Remove (i: INTEGER), NEW;
		VAR k: INTEGER;
	BEGIN
		FOR k := i TO e.ns - 2 DO e.ssid[k] := e.ssid[k + 1]; e.sric[k] := e.sric[k + 1]; e.smin[k] := e.smin[k + 1] END;
		DEC(e.ns)
	END Remove;

	PROCEDURE (VAR e: Enc) Instr (VAR p: INTEGER): INTEGER, NEW;
		(* одна инструкция потока декодировщика собеседника *)
		VAR first, v, r, i: INTEGER;
	BEGIN
		first := e.inb[p] MOD 256;
		IF first >= 128 THEN
			(* Section Acknowledgment: самый ранний неподтверждённый блок потока *)
			r := Int(e.inb, p, e.inLen, 7, v); IF r # rOk THEN RETURN r END;
			i := 0; WHILE (i < e.ns) & (e.ssid[i] # v) DO INC(i) END;
			IF i = e.ns THEN RETURN rBad END;
			IF e.sric[i] > e.krc THEN e.krc := e.sric[i] END;
			e.Remove(i)
		ELSIF first >= 64 THEN
			(* Stream Cancellation *)
			r := Int(e.inb, p, e.inLen, 6, v); IF r # rOk THEN RETURN r END;
			i := 0;
			WHILE i < e.ns DO IF e.ssid[i] = v THEN e.Remove(i) ELSE INC(i) END END
		ELSE
			(* Insert Count Increment *)
			r := Int(e.inb, p, e.inLen, 6, v); IF r # rOk THEN RETURN r END;
			IF (v = 0) OR (e.krc + v > e.t.ins) THEN RETURN rBad END;
			INC(e.krc, v)
		END;
		RETURN rOk
	END Instr;

	(** Байты потока декодировщика собеседника b[beg, beg+len). malformed — QPACK_DECODER_STREAM_ERROR.
		Пред: 0 <= beg, 0 <= len <= LEN(b) - beg — 20. *)
	PROCEDURE (VAR e: Enc) Feed* (IN b: ARRAY OF BYTE; beg, len: INTEGER): INTEGER, NEW;
		VAR k, pos, p, r: INTEGER;
	BEGIN
		ASSERT((beg >= 0) & (len >= 0) & (len <= LEN(b) - beg), 20);	(* b[beg, beg+len) без переноса beg + len *)
		WHILE len > 0 DO
			k := LEN(e.inb) - e.inLen; IF k > len THEN k := len END;
			S.MOVE(S.ADR(b[beg]), S.ADR(e.inb[e.inLen]), k); INC(e.inLen, k); INC(beg, k); DEC(len, k);
			pos := 0;
			LOOP
				IF pos >= e.inLen THEN EXIT END;
				p := pos; r := e.Instr(p);
				IF r = rNeed THEN EXIT ELSIF r # rOk THEN RETURN malformed END;
				pos := p
			END;
			IF (pos = 0) & (e.inLen = LEN(e.inb)) THEN RETURN malformed END;
			Drain(e.inb, e.inLen, pos)
		END;
		RETURN ok
	END Feed;

	(** Начать блок полей. *)
	PROCEDURE (VAR e: Enc) Begin*, NEW;
	BEGIN
		e.fbLen := 0; e.fn := 0
	END Begin;

	(** Поле блока: имя n[nb, nb+nl) (строчными), значение v[vb, vb+vl); FALSE — блок переполнен.
		Пред: 0 <= nb, 0 <= nl <= LEN(n) - nb — 20; 0 <= vb, 0 <= vl <= LEN(v) - vb — 21 (без переноса nb + nl). *)
	PROCEDURE (VAR e: Enc) FieldB* (IN n: ARRAY OF BYTE; nb, nl: INTEGER; IN v: ARRAY OF BYTE; vb, vl: INTEGER): BOOLEAN, NEW;
	BEGIN
		ASSERT((nb >= 0) & (nl >= 0) & (nl <= LEN(n) - nb), 20);
		ASSERT((vb >= 0) & (vl >= 0) & (vl <= LEN(v) - vb), 21);
		IF (e.fn = maxSecFields) OR (nl > LEN(e.fb) - e.fbLen) OR (vl > LEN(e.fb) - e.fbLen - nl) THEN RETURN FALSE END;
		e.fnb[e.fn] := e.fbLen; e.fnl[e.fn] := nl;
		IF nl > 0 THEN S.MOVE(S.ADR(n[nb]), S.ADR(e.fb[e.fbLen]), nl) END;
		INC(e.fbLen, nl);
		e.fvb[e.fn] := e.fbLen; e.fvl[e.fn] := vl;
		IF vl > 0 THEN S.MOVE(S.ADR(v[vb]), S.ADR(e.fb[e.fbLen]), vl) END;
		INC(e.fbLen, vl); INC(e.fn);
		RETURN TRUE
	END FieldB;

	PROCEDURE (VAR e: Enc) Field* (IN name, val: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR nb: ARRAY 256 OF BYTE; i, nl, vl: INTEGER;
	BEGIN
		nl := Len(name); vl := Len(val);
		IF (nl > LEN(nb)) OR (e.fn = maxSecFields) OR (e.fbLen + nl + vl > LEN(e.fb)) THEN RETURN FALSE END;
		FOR i := 0 TO nl - 1 DO nb[i] := S.VAL(BYTE, ORD(name[i])) END;
		e.fnb[e.fn] := e.fbLen; e.fnl[e.fn] := nl;
		FOR i := 0 TO nl - 1 DO e.fb[e.fbLen + i] := nb[i] END;
		INC(e.fbLen, nl);
		e.fvb[e.fn] := e.fbLen; e.fvl[e.fn] := vl;
		FOR i := 0 TO vl - 1 DO e.fb[e.fbLen + i] := S.VAL(BYTE, ORD(val[i])) END;
		INC(e.fbLen, vl); INC(e.fn);
		RETURN TRUE
	END Field;

	PROCEDURE NameIs (IN a: ARRAY OF BYTE; ab, al: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		RETURN Same(a, ab, al, s)
	END NameIs;

	PROCEDURE Never (IN a: ARRAY OF BYTE; ab, al: INTEGER): BOOLEAN;
		(* секрет: литерал с N = 1, в таблицу не кладётся *)
	BEGIN
		RETURN NameIs(a, ab, al, "cookie") OR NameIs(a, ab, al, "set-cookie") OR NameIs(a, ab, al, "authorization")
			OR NameIs(a, ab, al, "proxy-authorization")
	END Never;

	PROCEDURE Volatile (IN a: ARRAY OF BYTE; ab, al: INTEGER): BOOLEAN;
		(* значение почти каждый раз новое: в таблицу не кладётся *)
	BEGIN
		RETURN NameIs(a, ab, al, "content-length") OR NameIs(a, ab, al, "date") OR NameIs(a, ab, al, "etag")
			OR NameIs(a, ab, al, "last-modified") OR NameIs(a, ab, al, "expires") OR NameIs(a, ab, al, "age")
			OR NameIs(a, ab, al, "location") OR NameIs(a, ab, al, "content-range") OR NameIs(a, ab, al, ":path")
			OR NameIs(a, ab, al, "if-modified-since") OR NameIs(a, ab, al, "if-none-match") OR NameIs(a, ab, al, "range")
	END Volatile;

	PROCEDURE StaticFind (IN n: ARRAY OF BYTE; nb, nl: INTEGER; IN v: ARRAY OF BYTE; vb, vl: INTEGER; OUT nameAt: INTEGER): INTEGER;
		(* индекс статической записи с тем же именем и значением, -1 — нет; nameAt — первая с тем же именем или -1 *)
		VAR i: INTEGER;
	BEGIN
		nameAt := -1;
		FOR i := 0 TO staticCount - 1 DO
			IF Same(n, nb, nl, sName[i]) THEN
				IF nameAt < 0 THEN nameAt := i END;
				IF Same(v, vb, vl, sVal[i]) THEN RETURN i END
			END
		END;
		RETURN -1
	END StaticFind;

	PROCEDURE (VAR e: Enc) Blocking (sid: LONGINT): INTEGER, NEW;
		(* потоков, кроме sid, с блоками, которые ждут вставок *)
		VAR i, k, c: INTEGER; seen: BOOLEAN;
	BEGIN
		c := 0;
		FOR i := 0 TO e.ns - 1 DO
			IF (e.ssid[i] # sid) & (e.sric[i] > e.krc) THEN
				seen := FALSE;
				FOR k := 0 TO i - 1 DO IF (e.ssid[k] = e.ssid[i]) & (e.sric[k] > e.krc) THEN seen := TRUE END END;
				IF ~seen THEN INC(c) END
			END
		END;
		RETURN c
	END Blocking;

	PROCEDURE (VAR e: Enc) Keep (): INTEGER, NEW;
		(* вытеснять можно записи с номером меньше этого: подтверждённые и без ссылок неподтверждённых блоков *)
		VAR i, m: INTEGER;
	BEGIN
		m := e.krc;
		FOR i := 0 TO e.ns - 1 DO IF e.smin[i] < m THEN m := e.smin[i] END END;
		RETURN m
	END Keep;

	PROCEDURE (VAR e: Enc) TryInsert (i, nameAt: INTEGER), NEW;
		(* вставка поля i, если влезает в таблицу и в очередь потока кодировщика; имя — по статической записи nameAt, иначе по
		   динамической записи с тем же именем (поток кодировщика упорядочен: ссылка на любую живую запись не блокирует), иначе
		   литералом; строки — Huffman, если короче *)
		VAR nb, nl, vb, vl, p, na: INTEGER; ok: BOOLEAN;
	BEGIN
		nb := e.fnb[i]; nl := e.fnl[i]; vb := e.fvb[i]; vl := e.fvl[i];
		IF (32 + nl + vl > e.t.cap) OR ~e.t.CanFit(32 + nl + vl, e.Keep()) THEN RETURN END;
		IF e.outLen + nl + vl + 16 > LEN(e.out) THEN RETURN END;
		p := e.outLen; na := -1;
		IF (nameAt < 0) & ~(mutNoDynName IN mutations) THEN na := e.t.FindName(e.fb, nb, nl, e.t.ins) END;
		IF nameAt >= 0 THEN ok := WebHpack.PutInt(e.out, p, 6, 0C0H, nameAt)
		ELSIF na >= 0 THEN ok := WebHpack.PutInt(e.out, p, 6, 080H, e.t.ins - 1 - na)
		ELSE ok := PutS(e.out, p, 5, 40H, e.fb, nb, nl) END;
		ok := ok & PutS(e.out, p, 7, 0, e.fb, vb, vl);
		IF ~ok THEN RETURN END;
		e.outLen := p;
		e.t.Insert(e.fb, nb, nl, vb, vl)
	END TryInsert;

	PROCEDURE (VAR e: Enc) Ref (a: INTEGER; VAR ric, minA: INTEGER), NEW;
	BEGIN
		IF a + 1 > ric THEN ric := a + 1 END;
		IF a < minA THEN minA := a END
	END Ref;

	(** Закончить блок: префикс и строки в out[pos...] (для кадра HEADERS потока sid); вставки — в e.out. FALSE — нет места.
		Base — число вставок до блока: записи, вставленные этим блоком, — индексами после базы. Для поля и для имени берётся
		подтверждённая запись, если есть, неподтверждённая — только пока собеседник разрешает ещё один блокированный поток. *)
	PROCEDURE (VAR e: Enc) End* (sid: LONGINT; VAR out: ARRAY OF BYTE; VAR pos: INTEGER): BOOLEAN, NEW;
		VAR i, c, si, nameAt, a, na, base, ric, minA, lp, nb, nl, vb, vl, p: INTEGER; canRef, blockOk, nameOk, never, ok: BOOLEAN;
	BEGIN
		IF ~e.capSet & (e.peerMax > 0) & (e.outLen + 4 <= LEN(e.out)) THEN
			c := e.peerMax;
			Put(e.out, e.outLen, 5, 20H, c); e.t.SetCap(c); e.capSet := TRUE
		END;
		canRef := e.capSet & (e.ns < maxSec);
		blockOk := canRef & (e.Blocking(sid) < e.peerBlocked);
		nameOk := canRef & ~(mutNoDynName IN mutations);
		base := e.t.ins;
		(* проход 1: вставки *)
		IF canRef THEN
			FOR i := 0 TO e.fn - 1 DO
				nb := e.fnb[i]; nl := e.fnl[i]; vb := e.fvb[i]; vl := e.fvl[i];
				si := StaticFind(e.fb, nb, nl, e.fb, vb, vl, nameAt);
				IF (si < 0) & ~Never(e.fb, nb, nl) & ~Volatile(e.fb, nb, nl) & (e.t.Find(e.fb, nb, nl, e.fb, vb, vl, e.t.ins) < 0) THEN
					e.TryInsert(i, nameAt)
				END
			END
		END;
		IF mutNoPostBase IN mutations THEN base := e.t.ins END;
		(* проход 2: строки по таблице после вставок *)
		ric := 0; minA := MAX(INTEGER); lp := 0; ok := TRUE;
		FOR i := 0 TO e.fn - 1 DO
			nb := e.fnb[i]; nl := e.fnl[i]; vb := e.fvb[i]; vl := e.fvl[i];
			si := StaticFind(e.fb, nb, nl, e.fb, vb, vl, nameAt);
			never := Never(e.fb, nb, nl);
			a := -1; na := -1;
			IF (si < 0) & canRef THEN
				IF mutNewestRef IN mutations THEN
					a := e.t.Find(e.fb, nb, nl, e.fb, vb, vl, e.t.ins);
					IF (a >= e.krc) & ~blockOk THEN a := -1 END
				ELSE
					a := e.t.Find(e.fb, nb, nl, e.fb, vb, vl, e.krc);
					IF (a < 0) & blockOk THEN a := e.t.Find(e.fb, nb, nl, e.fb, vb, vl, e.t.ins) END
				END
			END;
			IF (si < 0) & (a < 0) & (nameAt < 0) & nameOk THEN
				IF mutNewestRef IN mutations THEN
					na := e.t.FindName(e.fb, nb, nl, e.t.ins);
					IF (na >= e.krc) & ~blockOk & ~(mutNameBlocks IN mutations) THEN na := -1 END
				ELSE
					na := e.t.FindName(e.fb, nb, nl, e.krc);
					IF (na < 0) & (blockOk OR (mutNameBlocks IN mutations)) THEN na := e.t.FindName(e.fb, nb, nl, e.t.ins) END
				END
			END;
			IF si >= 0 THEN ok := ok & WebHpack.PutInt(lb, lp, 6, 0C0H, si)
			ELSIF a >= 0 THEN
				IF a < base THEN ok := ok & WebHpack.PutInt(lb, lp, 6, 080H, base - 1 - a)		(* 1 T=0 индекс *)
				ELSE ok := ok & WebHpack.PutInt(lb, lp, 4, 010H, a - base) END;					(* 0001 индекс после базы *)
				e.Ref(a, ric, minA)
			ELSE
				IF nameAt >= 0 THEN
					IF never THEN ok := ok & WebHpack.PutInt(lb, lp, 4, 070H, nameAt)
					ELSE ok := ok & WebHpack.PutInt(lb, lp, 4, 050H, nameAt) END
				ELSIF na >= 0 THEN
					IF na < base THEN														(* 01 N T=0 индекс *)
						IF never THEN ok := ok & WebHpack.PutInt(lb, lp, 4, 060H, base - 1 - na)
						ELSE ok := ok & WebHpack.PutInt(lb, lp, 4, 040H, base - 1 - na) END
					ELSE																		(* 0000 N индекс после базы *)
						IF never THEN ok := ok & WebHpack.PutInt(lb, lp, 3, 008H, na - base)
						ELSE ok := ok & WebHpack.PutInt(lb, lp, 3, 0, na - base) END
					END;
					e.Ref(na, ric, minA)
				ELSIF never THEN ok := ok & PutS(lb, lp, 3, 030H, e.fb, nb, nl)
				ELSE ok := ok & PutS(lb, lp, 3, 020H, e.fb, nb, nl) END;
				ok := ok & PutS(lb, lp, 7, 0, e.fb, vb, vl)
			END
		END;
		IF ~ok THEN RETURN FALSE END;
		p := pos;
		IF ric = 0 THEN ok := WebHpack.PutInt(out, p, 8, 0, 0) & WebHpack.PutInt(out, p, 7, 0, 0)
		ELSE
			ok := WebHpack.PutInt(out, p, 8, 0, SHORT(ric MOD (2 * (e.peerSet DIV 32)) + 1));
			IF base >= ric THEN ok := ok & WebHpack.PutInt(out, p, 7, 0, base - ric)
			ELSE ok := ok & WebHpack.PutInt(out, p, 7, 080H, ric - base - 1) END
		END;
		IF ~ok OR (p + lp > LEN(out)) THEN RETURN FALSE END;
		IF lp > 0 THEN S.MOVE(S.ADR(lb[0]), S.ADR(out[p]), lp) END;
		pos := p + lp;
		IF ric > 0 THEN
			e.ssid[e.ns] := sid; e.sric[e.ns] := ric; e.smin[e.ns] := minA; INC(e.ns)
		END;
		RETURN TRUE
	END End;

BEGIN
	InitTable;
	tmp.Init(16384)
END WebQpack.

MODULE WebQpack;
(** QPACK (RFC 9204) для HTTP/3 без динамической таблицы: SETTINGS_QPACK_MAX_TABLE_CAPACITY = 0 и
	SETTINGS_QPACK_BLOCKED_STREAMS = 0, поэтому блок заголовков не ссылается ни на что, кроме статической таблицы
	(приложение A, 99 записей) и литералов. Декодер принимает Huffman (код тот же, что в HPACK) и отвергает ссылки на
	динамическую таблицу и ненулевой Required Insert Count. Кодировщик пишет индекс статической таблицы или литерал
	(имя по индексу статической таблицы, если оно там есть) без Huffman. Поля — в WebHpack.Fields. *)

	IMPORT S := SYSTEM, WebHpack;

	CONST
		ok* = 0; malformed* = 1; tooBig* = 2;
		staticCount* = 99;

	VAR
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

BEGIN
	InitTable
END WebQpack.

MODULE Web_devWs;
(** Тесты WebWs: ключ рукопожатия (пример RFC 6455), заголовки кадров, маска, UTF-8, коды закрытия. *)

	IMPORT S := SYSTEM, WebWs, UnitAssert;

	PROCEDURE TestAccept*;
		VAR acc: ARRAY 40 OF SHORTCHAR;
	BEGIN
		WebWs.AcceptKey("dGhlIHNhbXBsZSBub25jZQ==", acc);
		UnitAssert.True(acc = "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", "пример из RFC 6455 §1.3")
	END TestAccept;

	PROCEDURE Hdr (VAR b: ARRAY OF BYTE; fin: BOOLEAN; op: INTEGER; plen: LONGINT; masked: BOOLEAN): INTEGER;
		VAR pos: INTEGER;
	BEGIN
		pos := 0;
		RETURN WebWs.PutHeader(b, pos, fin, op, plen, masked, 01020304H)
	END Hdr;

	PROCEDURE RoundTrip (plen: LONGINT; masked: BOOLEAN; expectLen: INTEGER);
		VAR b: ARRAY 32 OF BYTE; n, hl, op, maskAt: INTEGER; fin: BOOLEAN; pl: LONGINT;
	BEGIN
		n := Hdr(b, TRUE, WebWs.opBin, plen, masked);
		UnitAssert.EqualInt(expectLen, n, "длина заголовка");
		UnitAssert.EqualInt(WebWs.ok, WebWs.ParseHeader(b, 0, n, 1000000000, masked, fin, op, hl, pl, maskAt), "разбор");
		UnitAssert.EqualInt(n, hl, "hdrLen");
		UnitAssert.True(pl = plen, "plen");
		UnitAssert.True(fin, "fin");
		UnitAssert.EqualInt(WebWs.opBin, op, "opcode");
		IF masked THEN UnitAssert.EqualInt(n - 4, maskAt, "маска") ELSE UnitAssert.EqualInt(-1, maskAt, "без маски") END
	END RoundTrip;

	PROCEDURE TestHeaders*;
	BEGIN
		RoundTrip(0, FALSE, 2); RoundTrip(125, FALSE, 2); RoundTrip(126, FALSE, 4); RoundTrip(65535, FALSE, 4);
		RoundTrip(65536, FALSE, 10); RoundTrip(100000, TRUE, 14); RoundTrip(5, TRUE, 6)
	END TestHeaders;

	PROCEDURE TestPartialHeader*;
		VAR b: ARRAY 32 OF BYTE; n, k, hl, op, maskAt: INTEGER; fin: BOOLEAN; pl: LONGINT;
	BEGIN
		n := Hdr(b, TRUE, WebWs.opText, 70000, TRUE);
		FOR k := 0 TO n - 1 DO
			UnitAssert.EqualInt(WebWs.need, WebWs.ParseHeader(b, 0, k, 1000000, TRUE, fin, op, hl, pl, maskAt), "неполный заголовок")
		END
	END TestPartialHeader;

	PROCEDURE TestViolations*;
		VAR b: ARRAY 32 OF BYTE; n, hl, op, maskAt: INTEGER; fin: BOOLEAN; pl: LONGINT;
	BEGIN
		(* RSV1 *)
		n := Hdr(b, TRUE, WebWs.opText, 3, TRUE); b[0] := S.VAL(BYTE, 0C1H);
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeader(b, 0, n, 100, TRUE, fin, op, hl, pl, maskAt), "RSV1");
		(* резервный код *)
		n := Hdr(b, TRUE, 3, 3, TRUE);
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeader(b, 0, n, 100, TRUE, fin, op, hl, pl, maskAt), "резервный opcode");
		(* управляющий кадр без FIN и слишком длинный *)
		n := Hdr(b, FALSE, WebWs.opPing, 3, TRUE);
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeader(b, 0, n, 100, TRUE, fin, op, hl, pl, maskAt), "ping без FIN");
		n := Hdr(b, TRUE, WebWs.opPing, 126, TRUE);
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeader(b, 0, n, 1000, TRUE, fin, op, hl, pl, maskAt), "ping 126");
		(* маска не так *)
		n := Hdr(b, TRUE, WebWs.opText, 3, FALSE);
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeader(b, 0, n, 100, TRUE, fin, op, hl, pl, maskAt), "клиент без маски");
		n := Hdr(b, TRUE, WebWs.opText, 3, TRUE);
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeader(b, 0, n, 100, FALSE, fin, op, hl, pl, maskAt), "сервер с маской");
		(* больше предела *)
		n := Hdr(b, TRUE, WebWs.opBin, 101, TRUE);
		UnitAssert.EqualInt(WebWs.tooBig, WebWs.ParseHeader(b, 0, n, 100, TRUE, fin, op, hl, pl, maskAt), "предел")
	END TestViolations;

	PROCEDURE TestMask*;
		VAR b: ARRAY 16 OF BYTE; i: INTEGER;
	BEGIN
		b[0] := 1; b[1] := 2; b[2] := 3; b[3] := 4;	(* маска *)
		FOR i := 0 TO 6 DO b[4 + i] := S.VAL(BYTE, 10 + i) END;
		WebWs.Unmask(b, 0, 4, 7);
		UnitAssert.EqualInt(11, b[4] MOD 256, "10 xor 1");
		UnitAssert.EqualInt(9, b[5] MOD 256, "11 xor 2");
		UnitAssert.EqualInt(15, b[6] MOD 256, "12 xor 3");
		UnitAssert.EqualInt(9, b[7] MOD 256, "13 xor 4");
		UnitAssert.EqualInt(15, b[8] MOD 256, "14 xor 1 (маска по кругу)");
		WebWs.Unmask(b, 0, 4, 7);
		UnitAssert.EqualInt(10, b[4] MOD 256, "обратно");
		UnitAssert.EqualInt(16, b[10] MOD 256, "обратно, хвост")
	END TestMask;

	PROCEDURE V (n, a, b, c, d: INTEGER): BOOLEAN;
		VAR x: ARRAY 4 OF BYTE;
	BEGIN
		x[0] := S.VAL(BYTE, a); x[1] := S.VAL(BYTE, b); x[2] := S.VAL(BYTE, c); x[3] := S.VAL(BYTE, d);
		RETURN WebWs.ValidUtf8(x, 0, n)
	END V;

	PROCEDURE TestUtf8*;
	BEGIN
		UnitAssert.True(V(1, 61H, 0, 0, 0), "ASCII");
		UnitAssert.True(V(2, 0D0H, 0BFH, 0, 0), "двухбайтный");
		UnitAssert.True(V(3, 0E2H, 82H, 0ACH, 0), "трёхбайтный");
		UnitAssert.True(V(4, 0F0H, 9FH, 98H, 80H), "четырёхбайтный");
		UnitAssert.True(V(3, 0EDH, 9FH, 0BFH, 0), "U+D7FF допустима");
		UnitAssert.True(V(4, 0F4H, 8FH, 0BFH, 0BFH), "U+10FFFF допустима");
		UnitAssert.True(~V(1, 0C3H, 0, 0, 0), "оборванный");
		UnitAssert.True(~V(2, 0C0H, 0AFH, 0, 0), "длинная форма C0");
		UnitAssert.True(~V(3, 0E0H, 80H, 0AFH, 0), "длинная форма E0");
		UnitAssert.True(~V(3, 0EDH, 0A0H, 80H, 0), "суррогат");
		UnitAssert.True(~V(4, 0F4H, 90H, 80H, 80H), "выше 10FFFF");
		UnitAssert.True(~V(1, 0FFH, 0, 0, 0), "FF");
		UnitAssert.True(~V(1, 80H, 0, 0, 0), "продолжение без начала");
		UnitAssert.True(~V(2, 0C3H, 28H, 0, 0), "не продолжение")
	END TestUtf8;

	PROCEDURE TestUtf8Prefix*;
		VAR b: ARRAY 8 OF BYTE;
	BEGIN
		b[0] := S.VAL(BYTE, 0E2H); b[1] := S.VAL(BYTE, 82H);
		UnitAssert.True(WebWs.ValidUtf8Prefix(b, 0, 2), "обрыв трёхбайтной последовательности допустим");
		UnitAssert.True(~WebWs.ValidUtf8(b, 0, 2), "а целиком — нет");
		b[1] := S.VAL(BYTE, 41H);
		UnitAssert.True(~WebWs.ValidUtf8Prefix(b, 0, 2), "плохой продолжающий байт виден сразу");
		b[0] := S.VAL(BYTE, 0F4H); b[1] := S.VAL(BYTE, 90H);
		UnitAssert.True(~WebWs.ValidUtf8Prefix(b, 0, 2), "выше U+10FFFF виден по второму байту")
	END TestUtf8Prefix;

	PROCEDURE TestUtf8Tail*;
		VAR b: ARRAY 8 OF BYTE;
	BEGIN
		b[0] := S.VAL(BYTE, 61H); UnitAssert.EqualInt(0, WebWs.Utf8Tail(b, 0, 1), "ASCII на границе");
		b[1] := S.VAL(BYTE, 0E2H); UnitAssert.EqualInt(1, WebWs.Utf8Tail(b, 0, 2), "лидер без продолжения");
		b[2] := S.VAL(BYTE, 82H); UnitAssert.EqualInt(2, WebWs.Utf8Tail(b, 0, 3), "лидер и один байт");
		b[3] := S.VAL(BYTE, 0ACH); UnitAssert.EqualInt(0, WebWs.Utf8Tail(b, 0, 4), "знак закончен")
	END TestUtf8Tail;

	PROCEDURE TestCloseCodes*;
	BEGIN
		UnitAssert.True(WebWs.ValidCloseCode(1000), "1000");
		UnitAssert.True(WebWs.ValidCloseCode(1011), "1011");
		UnitAssert.True(WebWs.ValidCloseCode(3000), "3000");
		UnitAssert.True(WebWs.ValidCloseCode(4999), "4999");
		UnitAssert.True(~WebWs.ValidCloseCode(999), "999");
		UnitAssert.True(~WebWs.ValidCloseCode(1004), "1004");
		UnitAssert.True(~WebWs.ValidCloseCode(1005), "1005");
		UnitAssert.True(~WebWs.ValidCloseCode(1006), "1006");
		UnitAssert.True(~WebWs.ValidCloseCode(1012), "1012");
		UnitAssert.True(~WebWs.ValidCloseCode(2999), "2999");
		UnitAssert.True(~WebWs.ValidCloseCode(5000), "5000")
	END TestCloseCodes;

END Web_devWs.

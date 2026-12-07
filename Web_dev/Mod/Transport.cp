MODULE Web_devTransport;
(** WebTransport: общие куски без провода (ADR 0137) — коды ошибок приложения в пространстве HTTP/3, капсула CLOSE, строгий UTF-8,
	разбор капсул из потока байт кусками любого размера, пределы. *)

	IMPORT S := SYSTEM, T := WebTransport, W := WebQuicWire, UnitAssert;

	PROCEDURE TestAppCodeEnds*;
		(* границы пространства: 0 -> 0x52e4a40fa8db, 0xffffffff -> 0x52e5ac983162 (draft-ietf-webtrans-http3, 4.4) *)
	BEGIN
		UnitAssert.True(T.AppToHttp(0) = 91141958510811, "0");
		UnitAssert.True(T.AppToHttp(4294967295) = 91146396643682, "0xffffffff")
	END TestAppCodeEnds;

	PROCEDURE TestAppCodeSkipsReserved*;
		(* код HTTP/3 вида 0x1f * N + 0x21 зарезервирован: по пути от 0 вверх такого значения нет, соседние коды приложения не слипаются *)
		VAR n, h, back: LONGINT; reserved: INTEGER;
	BEGIN
		reserved := 0;
		FOR n := 0 TO 5000 DO
			h := T.AppToHttp(n);
			IF (h - 33) MOD 31 = 0 THEN INC(reserved) END;
			UnitAssert.True(T.HttpToApp(h, back), "обратное");
			UnitAssert.True(back = n, "круг");
			IF n > 0 THEN UnitAssert.True(h > T.AppToHttp(n - 1), "возрастает") END
		END;
		UnitAssert.EqualInt(0, reserved, "зарезервированных нет")
	END TestAppCodeSkipsReserved;

	PROCEDURE TestHttpCodeOutside*;
		VAR c: LONGINT;
	BEGIN
		UnitAssert.True(~T.HttpToApp(0, c), "малый");
		UnitAssert.True(~T.HttpToApp(91141958510810, c), "перед диапазоном");
		UnitAssert.True(~T.HttpToApp(91146396643683, c), "после диапазона")
	END TestHttpCodeOutside;

	PROCEDURE TestHttpCodeReservedRejected*;
		(* 0x1f * N + 0x21 внутри диапазона — зарезервированный код: не код приложения *)
		VAR c, h: LONGINT; k: INTEGER; found: BOOLEAN;
	BEGIN
		found := FALSE;
		FOR k := 0 TO 40 DO
			h := 91141958510811 + k;
			IF (h - 33) MOD 31 = 0 THEN
				found := TRUE;
				UnitAssert.True(~T.HttpToApp(h, c), "зарезервирован")
			END
		END;
		UnitAssert.True(found, "в окне есть зарезервированный код")
	END TestHttpCodeReservedRejected;

	PROCEDURE TestCloseRoundTrip*;
		VAR b: ARRAY 1100 OF BYTE; p, q: INTEGER; typ, len, code: LONGINT; msg: ARRAY 256 OF SHORTCHAR;
	BEGIN
		p := 0; T.PutClose(b, p, 4242, "bye");
		q := 0;
		UnitAssert.True(W.GetVar(b, q, p, typ) & W.GetVar(b, q, p, len), "заголовок");
		UnitAssert.True(typ = T.cClose, "тип");
		UnitAssert.True(len = 7, "длина: 4 + 3");
		UnitAssert.True(T.ParseClose(b, q, SHORT(len), code, msg), "разбор");
		UnitAssert.True(code = 4242, "код");
		UnitAssert.True(msg = "bye", "сообщение")
	END TestCloseRoundTrip;

	PROCEDURE TestCloseCodeClamp*;
		VAR b: ARRAY 1100 OF BYTE; p, q: INTEGER; typ, len, code: LONGINT; msg: ARRAY 8 OF SHORTCHAR;
	BEGIN
		p := 0; T.PutClose(b, p, 9999999999, "");
		q := 0;
		UnitAssert.True(W.GetVar(b, q, p, typ) & W.GetVar(b, q, p, len), "заголовок");
		UnitAssert.True(T.ParseClose(b, q, SHORT(len), code, msg), "разбор");
		UnitAssert.True(code = 4294967295, "32 бита")
	END TestCloseCodeClamp;

	PROCEDURE TestCloseTruncatesOnCharBoundary*;
		(* сообщение длиннее 1024 байт обрезается так, чтобы не рвать знак UTF-8 («я» — два байта) *)
		VAR b: ARRAY 1200 OF BYTE; long: POINTER TO ARRAY OF SHORTCHAR; p, q, i: INTEGER; typ, len, code: LONGINT; msg: ARRAY 1100 OF SHORTCHAR;
	BEGIN
		NEW(long, 1300);
		long[0] := "a";
		FOR i := 0 TO 599 DO long[1 + 2 * i] := SHORT(CHR(0D1H)); long[2 + 2 * i] := SHORT(CHR(08FH)) END;
		long[1201] := 0X;
		p := 0; T.PutClose(b, p, 1, long^);
		q := 0;
		UnitAssert.True(W.GetVar(b, q, p, typ) & W.GetVar(b, q, p, len), "заголовок");
		UnitAssert.True(len <= 4 + T.maxCloseMsg, "не больше предела");
		UnitAssert.True(T.ParseClose(b, q, SHORT(len), code, msg), "разобрано: UTF-8 цел");
		UnitAssert.EqualInt(1 + 2 * ((T.maxCloseMsg - 1) DIV 2), SHORT(len) - 4, "обрезано на границе знака")
	END TestCloseTruncatesOnCharBoundary;

	PROCEDURE TestParseCloseRejects*;
		VAR b: ARRAY 1200 OF BYTE; code: LONGINT; msg: ARRAY 64 OF SHORTCHAR; i: INTEGER;
	BEGIN
		FOR i := 0 TO 1199 DO b[i] := 65 END;
		b[0] := 0; b[1] := 0; b[2] := 0; b[3] := 1;
		UnitAssert.True(~T.ParseClose(b, 0, 3, code, msg), "короче четырёх байт");
		UnitAssert.True(T.ParseClose(b, 0, 4, code, msg), "ровно код");
		UnitAssert.True(~T.ParseClose(b, 0, 4 + T.maxCloseMsg + 1, code, msg), "сообщение длиннее предела");
		b[4] := S.VAL(BYTE, 0C3H); b[5] := 41H;
		UnitAssert.True(~T.ParseClose(b, 0, 6, code, msg), "после ведущего байта нет продолжения");
		b[4] := S.VAL(BYTE, 0FFH);
		UnitAssert.True(~T.ParseClose(b, 0, 5, code, msg), "недопустимый байт")
	END TestParseCloseRejects;

	PROCEDURE Utf (IN b: ARRAY OF BYTE; n: INTEGER): BOOLEAN;
	BEGIN
		RETURN T.ValidUtf8(b, 0, n)
	END Utf;

	PROCEDURE TestUtf8*;
		VAR b: ARRAY 8 OF BYTE;
	BEGIN
		b[0] := 65; UnitAssert.True(Utf(b, 1), "ASCII");
		b[0] := S.VAL(BYTE, 0C3H); b[1] := S.VAL(BYTE, 0A9H); UnitAssert.True(Utf(b, 2), "é");
		b[0] := S.VAL(BYTE, 0E2H); b[1] := S.VAL(BYTE, 082H); b[2] := S.VAL(BYTE, 0ACH); UnitAssert.True(Utf(b, 3), "€");
		b[0] := S.VAL(BYTE, 0F0H); b[1] := S.VAL(BYTE, 09FH); b[2] := S.VAL(BYTE, 098H); b[3] := S.VAL(BYTE, 080H);
		UnitAssert.True(Utf(b, 4), "U+1F600");
		b[0] := S.VAL(BYTE, 0C0H); b[1] := S.VAL(BYTE, 080H); UnitAssert.True(~Utf(b, 2), "избыточная кодировка");
		b[0] := S.VAL(BYTE, 0E0H); b[1] := S.VAL(BYTE, 080H); b[2] := S.VAL(BYTE, 080H); UnitAssert.True(~Utf(b, 3), "избыточная трёхбайтная");
		b[0] := S.VAL(BYTE, 0EDH); b[1] := S.VAL(BYTE, 0A0H); b[2] := S.VAL(BYTE, 080H); UnitAssert.True(~Utf(b, 3), "суррогат");
		b[0] := S.VAL(BYTE, 0F4H); b[1] := S.VAL(BYTE, 090H); b[2] := S.VAL(BYTE, 080H); b[3] := S.VAL(BYTE, 080H);
		UnitAssert.True(~Utf(b, 4), "больше U+10FFFF");
		b[0] := S.VAL(BYTE, 0E2H); b[1] := S.VAL(BYTE, 082H); UnitAssert.True(~Utf(b, 2), "обрыв");
		b[0] := S.VAL(BYTE, 080H); UnitAssert.True(~Utf(b, 1), "продолжение без начала")
	END TestUtf8;

	PROCEDURE PutCap (VAR b: ARRAY OF BYTE; VAR p: INTEGER; typ: LONGINT; n: INTEGER; fill: INTEGER);
		VAR i: INTEGER;
	BEGIN
		T.PutHead(b, p, typ, n);
		FOR i := 0 TO n - 1 DO b[p + i] := S.VAL(BYTE, SHORT((fill + i) MOD 251)) END;
		INC(p, n)
	END PutCap;

	PROCEDURE Chunks (step: INTEGER);
		(* три капсула (пустой, средний 300 байт, один на 5000) по кускам step байт: все приходят целыми и по порядку *)
		VAR b: ARRAY 6000 OF BYTE; p, total, i, k, got, r, beg, len, j: INTEGER; typ: LONGINT; cp: T.CapParser; buf: T.Bytes; ok: BOOLEAN;
	BEGIN
		p := 0;
		PutCap(b, p, T.cPadding, 0, 0); PutCap(b, p, T.cDatagram, 300, 7); PutCap(b, p, T.cMaxData, 5000, 1);
		total := p; got := 0; i := 0;
		WHILE i < total DO
			k := step; IF k > total - i THEN k := total - i END;
			UnitAssert.True(cp.Add(b, i, k), "принят");
			INC(i, k);
			LOOP
				r := cp.Next(typ, beg, len);
				IF r # T.capReady THEN UnitAssert.True(r = T.capNeed, "ждём"); EXIT END;
				buf := cp.Buf();
				INC(got);
				IF got = 1 THEN UnitAssert.True((typ = T.cPadding) & (len = 0), "первый") END;
				IF got = 2 THEN
					UnitAssert.True((typ = T.cDatagram) & (len = 300), "второй");
					ok := TRUE; FOR j := 0 TO 299 DO IF buf[beg + j] MOD 256 # (7 + j) MOD 251 THEN ok := FALSE END END;
					UnitAssert.True(ok, "тело второго")
				END;
				IF got = 3 THEN
					UnitAssert.True((typ = T.cMaxData) & (len = 5000), "третий");
					ok := TRUE; FOR j := 0 TO 4999 DO IF buf[beg + j] MOD 256 # (1 + j) MOD 251 THEN ok := FALSE END END;
					UnitAssert.True(ok, "тело третьего")
				END;
				cp.Done
			END
		END;
		UnitAssert.EqualInt(3, got, "всего капсул");
		UnitAssert.EqualInt(0, cp.Pending(), "ничего не осталось")
	END Chunks;

	PROCEDURE TestCapsuleChunks*;
	BEGIN
		Chunks(1); Chunks(2); Chunks(7); Chunks(100); Chunks(5400)
	END TestCapsuleChunks;

	PROCEDURE TestCapsuleTooBig*;
		VAR b: ARRAY 16 OF BYTE; p: INTEGER; cp: T.CapParser; typ: LONGINT; beg, len: INTEGER;
	BEGIN
		p := 0; T.PutHead(b, p, T.cStream, T.maxCapsule + 1);
		UnitAssert.True(cp.Add(b, 0, p), "заголовок принят");
		UnitAssert.EqualInt(T.capBad, cp.Next(typ, beg, len), "длина больше предела")
	END TestCapsuleTooBig;

	PROCEDURE TestCapsuleBufferLimit*;
		(* накопление без разбора ограничено: поток мусора не растёт без предела *)
		VAR b: ARRAY 4096 OF BYTE; cp: T.CapParser; i, n: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR i := 0 TO 4095 DO b[i] := S.VAL(BYTE, 0FFH) END;
		b[0] := S.VAL(BYTE, 0BFH);			(* заголовок, который не дочитать: длина 8 байт — первые же байты дальше FF *)
		ok := TRUE; n := 0;
		WHILE ok & (n < 1000) DO ok := cp.Add(b, 0, 4096); INC(n) END;
		UnitAssert.True(~ok, "предел сработал");
		UnitAssert.True(n < 100, "раньше, чем накоплен мегабайт")
	END TestCapsuleBufferLimit;

	PROCEDURE TestEndpointLimits*;
		VAR ep: T.Endpoint;
	BEGIN
		ep := T.NewEndpoint(NIL);
		UnitAssert.EqualInt(1, ep.maxPerConn, "по умолчанию одна сессия на соединение");
		UnitAssert.EqualInt(64, ep.maxTotal, "всего 64");
		UnitAssert.EqualInt(0, ep.n, "пусто")
	END TestEndpointLimits;

BEGIN
END Web_devTransport.

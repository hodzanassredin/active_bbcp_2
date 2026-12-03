MODULE Web_devJson;
(** Тесты WebJson: событийный разборщик
	(строки с `u и суррогатами, числа, пределы, ошибки, круговой обмен). *)

	IMPORT S := SYSTEM, WebJson, JsonWrite, UnitAssert;

	TYPE
		Log = POINTER TO RECORD (WebJson.Handler) END;

	VAR
		log: ARRAY 512 OF CHAR;
		logLen: INTEGER;
		reals: INTEGER;
		lastReal: REAL;

	PROCEDURE Add (IN s: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (s[i] # 0X) & (logLen < LEN(log) - 1) DO log[logLen] := s[i]; INC(logLen); INC(i) END;
		log[logLen] := 0X
	END Add;

	PROCEDURE AddHex (IN x: ARRAY OF BYTE; n: INTEGER);
		VAR i, d: INTEGER; c: ARRAY 2 OF CHAR;
	BEGIN
		c[1] := 0X;
		FOR i := 0 TO n - 1 DO
			d := x[i] MOD 256 DIV 16; IF d < 10 THEN c[0] := CHR(48 + d) ELSE c[0] := CHR(87 + d) END; Add(c);
			d := x[i] MOD 16; IF d < 10 THEN c[0] := CHR(48 + d) ELSE c[0] := CHR(87 + d) END; Add(c)
		END
	END AddHex;

	PROCEDURE AddInt (v: LONGINT);
		VAR t: ARRAY 24 OF CHAR; n, i: INTEGER; c: ARRAY 2 OF CHAR;
	BEGIN
		c[1] := 0X;
		IF v < 0 THEN c[0] := "-"; Add(c); v := -v END;
		n := 0; REPEAT t[n] := CHR(48 + SHORT(v MOD 10)); v := v DIV 10; INC(n) UNTIL v = 0;
		FOR i := n - 1 TO 0 BY -1 DO c[0] := t[i]; Add(c) END
	END AddInt;

	PROCEDURE (h: Log) BeginObject; BEGIN Add("{") END BeginObject;
	PROCEDURE (h: Log) EndObject; BEGIN Add("}") END EndObject;
	PROCEDURE (h: Log) BeginArray; BEGIN Add("[") END BeginArray;
	PROCEDURE (h: Log) EndArray; BEGIN Add("]") END EndArray;
	PROCEDURE (h: Log) Key (IN s: ARRAY OF BYTE; len: INTEGER); BEGIN Add("K:"); AddHex(s, len); Add(",") END Key;
	PROCEDURE (h: Log) Str (IN s: ARRAY OF BYTE; len: INTEGER); BEGIN Add("S:"); AddHex(s, len); Add(",") END Str;
	PROCEDURE (h: Log) Int (v: LONGINT); BEGIN Add("I:"); AddInt(v); Add(",") END Int;
	PROCEDURE (h: Log) Real (x: REAL); BEGIN INC(reals); lastReal := x; Add("R,") END Real;
	PROCEDURE (h: Log) Bool (v: BOOLEAN); BEGIN IF v THEN Add("T,") ELSE Add("F,") END END Bool;
	PROCEDURE (h: Log) Null; BEGIN Add("N,") END Null;

	PROCEDURE Parse (IN s: ARRAY OF SHORTCHAR; limit, scratchLen: INTEGER; OUT err: INTEGER);
		VAR b: ARRAY 256 OF BYTE; sc: ARRAY 64 OF BYTE; n, pos: INTEGER; h: Log;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); IF s[n] = '`' THEN b[n] := 92 END; INC(n) END;
		logLen := 0; log[0] := 0X; reals := 0; NEW(h);
		IF scratchLen < LEN(sc) THEN
			err := WebJson.Parse(b, 0, n, h, limit, sc, pos)
		END
	END Parse;

	PROCEDURE ParseSmall (IN s: ARRAY OF SHORTCHAR; limit: INTEGER; OUT err: INTEGER);
		VAR b: ARRAY 256 OF BYTE; sc: ARRAY 8 OF BYTE; n, pos: INTEGER; h: Log;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); IF s[n] = '`' THEN b[n] := 92 END; INC(n) END;
		logLen := 0; log[0] := 0X; NEW(h);
		err := WebJson.Parse(b, 0, n, h, limit, sc, pos)
	END ParseSmall;

	PROCEDURE P (IN s: ARRAY OF SHORTCHAR; limit: INTEGER): INTEGER;
		VAR e: INTEGER;
	BEGIN
		Parse(s, limit, 0, e);
		RETURN e
	END P;

	(* ---------- писатель ---------- *)

	PROCEDURE Is (IN b: ARRAY OF BYTE; n: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO
			IF (s[i] = 0X) OR (b[i] MOD 256 # ORD(s[i])) & ~((s[i] = '`') & (b[i] = 92)) THEN RETURN FALSE END
		END;
		RETURN s[n] = 0X
	END Is;

	(* ---------- разборщик ---------- *)

	PROCEDURE TestParseStructure*;
	BEGIN
		UnitAssert.EqualInt(0, P('{"a":1,"b":[true,false,null],"c":"x"}', 64), "разобрано");
		UnitAssert.True(log = "{K:61,I:1,K:62,[T,F,N,]K:63,S:78,}", "события")
	END TestParseStructure;

	PROCEDURE TestParseWhitespace*;
	BEGIN
		UnitAssert.EqualInt(0, P(' [ 1 ,' + 0AX + ' 2 ] ', 64), "пробелы");
		UnitAssert.True(log = "[I:1,I:2,]", "события")
	END TestParseWhitespace;

	PROCEDURE TestParseEscapes*;
	BEGIN
		UnitAssert.EqualInt(0, P('["a`"b``c`/d`n`t`b`f`r"]', 64), "простые");
		UnitAssert.True(log = "[S:6122625c632f640a09080c0d,]", "раскодировано");
		UnitAssert.EqualInt(0, P('["`u00e9`u20AC"]', 64), "escape-u");
		UnitAssert.True(log = "[S:c3a9e282ac,]", "UTF-8 из `u");
		UnitAssert.EqualInt(0, P('["`ud83d`ude00"]', 64), "pair");
		UnitAssert.True(log = "[S:f09f9880,]", "суррогатная пара — 4 байта")
	END TestParseEscapes;

	PROCEDURE TestParseRawUtf8*;
		VAR b: ARRAY 16 OF BYTE; sc: ARRAY 16 OF BYTE; h: Log; pos, e: INTEGER;
	BEGIN
		NEW(h);
		b[0] := 34; b[1] := S.VAL(BYTE, 0D0H); b[2] := S.VAL(BYTE, 0B4H); b[3] := 34;	(* "д" *)
		logLen := 0; log[0] := 0X;
		e := WebJson.Parse(b, 0, 4, h, 8, sc, pos);
		UnitAssert.EqualInt(0, e, "прямой UTF-8");
		UnitAssert.True(log = "S:d0b4,", "байты сохранены");
		b[1] := S.VAL(BYTE, 0C0H); b[2] := S.VAL(BYTE, 0AFH);	(* длинная форма *)
		e := WebJson.Parse(b, 0, 4, h, 8, sc, pos);
		UnitAssert.EqualInt(WebJson.errUtf8, e, "длинная форма отвергнута");
		b[1] := S.VAL(BYTE, 0FFH);
		e := WebJson.Parse(b, 0, 4, h, 8, sc, pos);
		UnitAssert.EqualInt(WebJson.errUtf8, e, "FF отвергнут")
	END TestParseRawUtf8;

	PROCEDURE TestParseBadSurrogates*;
	BEGIN
		UnitAssert.EqualInt(WebJson.errUtf8, P('["`ud83d"]', 64), "одиночный старший");
		UnitAssert.EqualInt(WebJson.errUtf8, P('["`ude00"]', 64), "одиночный младший");
		UnitAssert.EqualInt(WebJson.errUtf8, P('["`ud83dx"]', 64), "старший без пары");
		UnitAssert.EqualInt(WebJson.errUtf8, P('["`ud83d`u0041"]', 64), "старший с не-младшим")
	END TestParseBadSurrogates;

	PROCEDURE TestParseNumbers*;
	BEGIN
		UnitAssert.EqualInt(0, P("[0,-0,12,-34,9223372036854775807]", 64), "целые");
		UnitAssert.True(log = "[I:0,I:0,I:12,I:-34,I:9223372036854775807,]", "значения");
		UnitAssert.EqualInt(0, P("[1.5,2e3,-1.25E-2,12345678901234567890]", 64), "вещественные");
		UnitAssert.EqualInt(4, reals, "четыре вещественных");
		UnitAssert.EqualInt(0, P("[1e2]", 64), "1e2"); UnitAssert.True(ABS(lastReal - 100) < 1.0E-9, "100");
		UnitAssert.EqualInt(0, P("[-1.25E-2]", 64), "-1.25E-2"); UnitAssert.True(ABS(lastReal + 0.0125) < 1.0E-12, "-0.0125")
	END TestParseNumbers;

	PROCEDURE TestParseErrors*;
	BEGIN
		UnitAssert.EqualInt(WebJson.errSyntax, P("[1,]", 64), "запятая перед ]");
		UnitAssert.EqualInt(WebJson.errSyntax, P('{"a"}', 64), "нет значения");
		UnitAssert.EqualInt(WebJson.errSyntax, P('{"a":1,}', 64), "запятая перед }");
		UnitAssert.EqualInt(WebJson.errSyntax, P("{a:1}", 64), "ключ без кавычек");
		UnitAssert.EqualInt(WebJson.errSyntax, P("[1 2]", 64), "нет запятой");
		UnitAssert.EqualInt(WebJson.errSyntax, P("tru", 64), "обрезанное true");
		UnitAssert.EqualInt(WebJson.errSyntax, P("[+1]", 64), "плюс");
		UnitAssert.EqualInt(WebJson.errSyntax, P("[1.]", 64), "точка без цифр");
		UnitAssert.EqualInt(WebJson.errSyntax, P("[.5]", 64), "точка в начале");
		UnitAssert.EqualInt(WebJson.errSyntax, P("[1e]", 64), "e без цифр");
		UnitAssert.EqualInt(WebJson.errSyntax, P('["`x"]', 64), "неизвестный escape");
		UnitAssert.EqualInt(WebJson.errSyntax, P('["a' + 0AX + 'b"]', 64), "сырой перевод строки в строке");
		UnitAssert.EqualInt(WebJson.errEnd, P('["abc', 64), "оборванная строка");
		UnitAssert.EqualInt(WebJson.errEnd, P("[1,2", 64), "оборванный массив");
		UnitAssert.EqualInt(WebJson.errEnd, P("", 64), "пусто");
		UnitAssert.EqualInt(WebJson.errTrailing, P("[1] x", 64), "мусор после значения");
		UnitAssert.EqualInt(WebJson.errTrailing, P("01", 64), "ведущий нуль")
	END TestParseErrors;

	PROCEDURE TestParseDepth*;
		VAR s: ARRAY 200 OF SHORTCHAR; i: INTEGER;
	BEGIN
		FOR i := 0 TO 9 DO s[i] := "[" END;
		FOR i := 10 TO 19 DO s[i] := "]" END; s[20] := 0X;
		UnitAssert.EqualInt(0, P(s, 10), "глубина 10 при пределе 10");
		UnitAssert.EqualInt(WebJson.errDepth, P(s, 9), "глубина 10 при пределе 9")
	END TestParseDepth;

	PROCEDURE TestParseTooLong*;
		VAR e: INTEGER;
	BEGIN
		ParseSmall('["1234567"]', 8, e);
		UnitAssert.EqualInt(0, e, "7 байт в scratch 8 — влезает");
		ParseSmall('["123456789012"]', 8, e);
		UnitAssert.EqualInt(WebJson.errTooLong, e, "длинная строка");
		ParseSmall('{"123456789012":1}', 8, e);
		UnitAssert.EqualInt(WebJson.errTooLong, e, "длинный ключ")
	END TestParseTooLong;

	PROCEDURE TestRoundTrip*;
		VAR w: JsonWrite.Writer; d: POINTER TO ARRAY OF SHORTCHAR; n, i, pos, e: INTEGER; sc: ARRAY 64 OF BYTE; h: Log;
			b: ARRAY 256 OF BYTE; z: ARRAY 4 OF SHORTCHAR;
	BEGIN
		JsonWrite.New(w);
		w.BeginObj; w.KeyS("msg"); z[0] := 22X; z[1] := 0AX; z[2] := "z"; z[3] := 0X; w.StringS(z);
		w.KeyS("n"); w.Long(-42);
		w.KeyS("list"); w.BeginArr; w.Bool(TRUE); w.Null; w.EndArr; w.EndObj;
		w.GetData(d, n);
		FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, ORD(d[i])) END;
		NEW(h); logLen := 0; log[0] := 0X;
		e := WebJson.Parse(b, 0, n, h, 8, sc, pos);
		UnitAssert.EqualInt(0, e, "разбор записанного");
		UnitAssert.True(log = "{K:6d7367,S:220a7a,K:6e,I:-42,K:6c697374,[T,N,]}", "круг замкнулся")
	END TestRoundTrip;

END Web_devJson.

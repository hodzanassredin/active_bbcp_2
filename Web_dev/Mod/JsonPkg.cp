MODULE Web_devJsonPkg;
(** Тесты пакета Json (JsonWrite, JsonNative) в 64-битной версии: экранирование, Unicode, числа до 64 бит,
	компактный режим, повторное использование буфера, проверка и выборка по адресу. *)

	IMPORT S := SYSTEM, JsonWrite, JsonNative, UnitAssert;

	PROCEDURE Map (c: SHORTCHAR): SHORTCHAR;
	BEGIN
		IF c = 60X THEN RETURN 5CX ELSE RETURN c END
	END Map;

	PROCEDURE Is (w: JsonWrite.Writer; IN exp: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR b: POINTER TO ARRAY OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		w.GetData(b, n);
		i := 0; WHILE (exp[i] # 0X) & (i < n) & (b[i] = Map(exp[i])) DO INC(i) END;
		RETURN (exp[i] = 0X) & (i = n)
	END Is;

	PROCEDURE TestStructure*;
		VAR w: JsonWrite.Writer;
	BEGIN
		JsonWrite.New(w);
		w.BeginObj; w.Key("a"); w.Int(1); w.Key("b"); w.BeginArr; w.Bool(TRUE); w.Null; w.String("x"); w.EndArr; w.EndObj;
		UnitAssert.True(Is(w, '{"a": 1, "b": [true, null, "x"]}'), "по умолчанию разделители с пробелом, как в оригинале")
	END TestStructure;

	PROCEDURE TestCompact*;
		VAR w: JsonWrite.Writer;
	BEGIN
		JsonWrite.New(w); w.compact := TRUE;
		w.BeginObj; w.KeyS("message"); w.StringS("Hello, World!"); w.KeyS("n"); w.Long(-5); w.EndObj;
		UnitAssert.True(Is(w, '{"message":"Hello, World!","n":-5}'), "компактный")
	END TestCompact;

	PROCEDURE TestEscape*;
		VAR w: JsonWrite.Writer; s: ARRAY 8 OF SHORTCHAR;
	BEGIN
		JsonWrite.New(w);
		s[0] := 22X; s[1] := 5CX; s[2] := 0AX; s[3] := 09X; s[4] := 01X; s[5] := "z"; s[6] := 0X;
		w.StringS(s);
		UnitAssert.True(Is(w, '"`"```n`t`u0001z"'), "кавычка, обратная черта, управляющие")
	END TestEscape;

	PROCEDURE TestUnicode*;
		VAR w: JsonWrite.Writer; s: ARRAY 4 OF CHAR;
	BEGIN
		JsonWrite.New(w);
		s[0] := CHR(1055); s[1] := CHR(0E9H); s[2] := 0X;
		w.String(s);
		UnitAssert.True(Is(w, '"`u041F`u00E9"'), "не-ASCII как u-escape")
	END TestUnicode;

	PROCEDURE TestLong*;
		VAR w: JsonWrite.Writer;
	BEGIN
		JsonWrite.New(w); w.compact := TRUE;
		w.BeginArr;
		w.Long(0); w.Long(7); w.Long(-120); w.Long(2147483648); w.Long(9223372036854775807); w.Long(MIN(LONGINT)); w.Int(-2147483647);
		w.EndArr;
		UnitAssert.True(Is(w, '[0,7,-120,2147483648,9223372036854775807,-9223372036854775808,-2147483647]'), "целые до 64 бит")
	END TestLong;

	PROCEDURE TestReuse*;
		VAR w: JsonWrite.Writer; b: POINTER TO ARRAY OF SHORTCHAR; n, i: INTEGER; p0, p1: LONGINT;
	BEGIN
		JsonWrite.New(w); w.compact := TRUE;
		w.BeginObj; w.KeyS("k"); w.Long(1); w.EndObj;
		w.GetData(b, n); p0 := S.VAL(LONGINT, b);
		FOR i := 1 TO 1000 DO
			JsonWrite.Reset(w);
			w.BeginObj; w.KeyS("k"); w.Long(i); w.EndObj
		END;
		w.GetData(b, n); p1 := S.VAL(LONGINT, b);
		UnitAssert.True(p0 = p1, "буфер не пересоздаётся");
		UnitAssert.True(Is(w, '{"k":1000}'), "после Reset пишется заново")
	END TestReuse;

	PROCEDURE TestGrow*;
		VAR w: JsonWrite.Writer; i, n: INTEGER; b: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		JsonWrite.New(w); w.compact := TRUE;
		w.BeginArr; FOR i := 1 TO 5000 DO w.Long(i) END; w.EndArr;
		w.GetData(b, n);
		UnitAssert.True(n > 20000, "вырос за начальную ёмкость");
		UnitAssert.EqualInt(0, JsonNative.ValidateBuffer(S.ADR(b[0]), n), "результат — допустимый JSON")
	END TestGrow;

	PROCEDURE TestValidate*;
		VAR a: ARRAY 64 OF SHORTCHAR;
		PROCEDURE V (IN s: ARRAY OF SHORTCHAR): INTEGER;
			VAR i: INTEGER;
		BEGIN
			i := 0; WHILE s[i] # 0X DO a[i] := s[i]; INC(i) END;
			RETURN JsonNative.ValidateBuffer(S.ADR(a[0]), i)
		END V;
	BEGIN
		UnitAssert.EqualInt(0, V('{"a": [1, 2.5, "x", null, true]}'), "верный");
		UnitAssert.True(V('{"a": }') # 0, "значения нет");
		UnitAssert.True(V('[1, 2') # 0, "не закрыт");
		UnitAssert.True(V('{"a" 1}') # 0, "нет двоеточия")
	END TestValidate;

END Web_devJsonPkg.

MODULE Web_devJsonDom;
(** Тесты JsonDom: числа вне диапазона INTEGER и показатель степени со строчной e (прогон верификатора 13). *)

	IMPORT S := SYSTEM, JsonDom, UnitAssert;

	VAR buf: ARRAY 256 OF SHORTCHAR;

	PROCEDURE P (IN src: ARRAY OF SHORTCHAR; OUT root: JsonDom.Node): INTEGER;
		VAR n: INTEGER;
	BEGIN
		n := 0; WHILE src[n] # 0X DO buf[n] := src[n]; INC(n) END;
		RETURN JsonDom.Parse(S.ADR(buf[0]), n, root)
	END P;

	PROCEDURE TestBigReal*;
		VAR r: JsonDom.Node; v: INTEGER; x: REAL;
	BEGIN
		UnitAssert.EqualInt(0, P("1E20", r), "1E20 разбирается");
		UnitAssert.True(~JsonDom.GetInt(r, v), "GetInt(1E20) = FALSE, без трапа");
		UnitAssert.EqualInt(0, v, "v = 0");
		UnitAssert.True(JsonDom.GetReal(r, x) & (x = 1.0E20), "GetReal(1E20)");
		UnitAssert.EqualInt(0, P("-1E20", r), "-1E20");
		UnitAssert.True(~JsonDom.GetInt(r, v), "GetInt(-1E20) = FALSE");
		UnitAssert.EqualInt(0, P("2147483647.5", r), "2147483647.5");
		UnitAssert.True(JsonDom.GetInt(r, v) & (v = MAX(INTEGER)), "ENTIER у верхней границы");
		UnitAssert.EqualInt(0, P("-2147483648.5", r), "-2147483648.5");
		UnitAssert.True(~JsonDom.GetInt(r, v), "ниже MIN(INTEGER)");
		UnitAssert.EqualInt(0, P("-3.5", r), "-3.5");
		UnitAssert.True(JsonDom.GetInt(r, v) & (v = -4), "ENTIER(-3.5) = -4")
	END TestBigReal;

	PROCEDURE TestLowerE*;
		VAR r: JsonDom.Node; x: REAL; v: INTEGER;
	BEGIN
		UnitAssert.EqualInt(0, P("1e20", r), "1e20 — корректный JSON");
		UnitAssert.True(JsonDom.GetReal(r, x) & (x = 1.0E20), "1e20 = 1E20");
		UnitAssert.True(~JsonDom.GetInt(r, v), "GetInt(1e20) = FALSE");
		UnitAssert.EqualInt(0, P("2.5e-1", r), "2.5e-1");
		UnitAssert.True(JsonDom.GetReal(r, x) & (x = 0.25), "2.5e-1 = 0.25");
		UnitAssert.EqualInt(0, P("3e+2", r), "3e+2");
		UnitAssert.True(JsonDom.GetInt(r, v) & (v = 300), "3e+2 = 300")
	END TestLowerE;

	PROCEDURE TestBigInt*;
		VAR r: JsonDom.Node; v: INTEGER; x: REAL;
	BEGIN
		UnitAssert.EqualInt(0, P("2147483647", r), "MAX(INTEGER)");
		UnitAssert.True(JsonDom.GetInt(r, v) & (v = MAX(INTEGER)), "MAX(INTEGER) целым");
		UnitAssert.EqualInt(0, P("-2147483648", r), "MIN(INTEGER)");
		UnitAssert.True(JsonDom.GetInt(r, v) & (v = MIN(INTEGER)), "MIN(INTEGER) целым");
		UnitAssert.EqualInt(0, P("2147483648", r), "MAX(INTEGER)+1");
		UnitAssert.True(~JsonDom.GetInt(r, v), "MAX(INTEGER)+1 не заворачивается");
		UnitAssert.True(JsonDom.GetReal(r, x) & (x = 2147483648.0), "MAX(INTEGER)+1 как REAL");
		UnitAssert.EqualInt(0, P("123456789012345678901234567890", r), "30 цифр");
		UnitAssert.True(~JsonDom.GetInt(r, v), "30 цифр не в INTEGER");
		UnitAssert.True(JsonDom.GetReal(r, x) & (x > 1.2E29) & (x < 1.3E29), "30 цифр как REAL");
		UnitAssert.EqualInt(0, P('{"a": [1, -7]}', r), "объект");
		UnitAssert.True(JsonDom.GetInt(JsonDom.Lookup(r, "a").firstChild.next, v) & (v = -7), "вложенное целое")
	END TestBigInt;

END Web_devJsonDom.

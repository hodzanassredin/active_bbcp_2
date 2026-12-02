MODULE WebJson;
(** JSON (RFC 8259): событийный разборщик без дерева. Писатель — JsonWrite из пакета Json (Json/Mod64).

	Parse обходит текст один раз и зовёт методы Handler. Строки раскодируются
	(\n, \uXXXX и суррогатные пары) в scratch вызывающего, поэтому длина строки ограничена
	его размером. Пределы: maxDepth вложенности, размер scratch; ошибки не трапают.
	Числа: целые, влезающие в LONGINT, идут в Int, остальные — в Real. *)

	IMPORT S := SYSTEM;

	CONST
		maxDepth* = 64;

		(* результат Parse *)
		ok* = 0; errSyntax* = 1; errDepth* = 2; errTooLong* = 3; errUtf8* = 4; errTrailing* = 5; errEnd* = 6;

	TYPE
		Handler* = POINTER TO ABSTRACT RECORD END;

	PROCEDURE B (x: INTEGER): BYTE;
	BEGIN
		RETURN S.VAL(BYTE, x MOD 256)
	END B;

	(* ===================== разборщик ===================== *)

	PROCEDURE (h: Handler) BeginObject*, NEW, EMPTY;
	PROCEDURE (h: Handler) EndObject*, NEW, EMPTY;
	PROCEDURE (h: Handler) BeginArray*, NEW, EMPTY;
	PROCEDURE (h: Handler) EndArray*, NEW, EMPTY;
	PROCEDURE (h: Handler) Key* (IN s: ARRAY OF BYTE; len: INTEGER), NEW, EMPTY;
	PROCEDURE (h: Handler) Str* (IN s: ARRAY OF BYTE; len: INTEGER), NEW, EMPTY;
	PROCEDURE (h: Handler) Int* (v: LONGINT), NEW, EMPTY;
	PROCEDURE (h: Handler) Real* (x: REAL), NEW, EMPTY;
	PROCEDURE (h: Handler) Bool* (v: BOOLEAN), NEW, EMPTY;
	PROCEDURE (h: Handler) Null*, NEW, EMPTY;

	PROCEDURE Ws (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end: INTEGER);
	BEGIN
		WHILE (pos < end) & ((b[pos] = 32) OR (b[pos] = 9) OR (b[pos] = 10) OR (b[pos] = 13)) DO INC(pos) END
	END Ws;

	PROCEDURE HexVal (c: INTEGER): INTEGER;
	BEGIN
		c := c MOD 256;
		IF (c >= 48) & (c <= 57) THEN RETURN c - 48
		ELSIF (c >= 97) & (c <= 102) THEN RETURN c - 87
		ELSIF (c >= 65) & (c <= 70) THEN RETURN c - 55
		ELSE RETURN -1 END
	END HexVal;

	PROCEDURE PutCp (VAR sc: ARRAY OF BYTE; VAR n: INTEGER; cp: INTEGER): BOOLEAN;
		(* кодовая точка в scratch как UTF-8; FALSE — не поместилась *)
		VAR need: INTEGER;
	BEGIN
		IF cp < 128 THEN need := 1 ELSIF cp < 2048 THEN need := 2 ELSIF cp < 65536 THEN need := 3 ELSE need := 4 END;
		IF n + need > LEN(sc) THEN RETURN FALSE END;
		IF need = 1 THEN sc[n] := B(cp)
		ELSIF need = 2 THEN sc[n] := B(0C0H + cp DIV 64); sc[n + 1] := B(80H + cp MOD 64)
		ELSIF need = 3 THEN
			sc[n] := B(0E0H + cp DIV 4096); sc[n + 1] := B(80H + cp DIV 64 MOD 64); sc[n + 2] := B(80H + cp MOD 64)
		ELSE
			sc[n] := B(0F0H + cp DIV 262144); sc[n + 1] := B(80H + cp DIV 4096 MOD 64);
			sc[n + 2] := B(80H + cp DIV 64 MOD 64); sc[n + 3] := B(80H + cp MOD 64)
		END;
		INC(n, need);
		RETURN TRUE
	END PutCp;

	PROCEDURE Hex4 (IN b: ARRAY OF BYTE; pos, end: INTEGER; OUT v: INTEGER): BOOLEAN;
		VAR i, d: INTEGER;
	BEGIN
		v := 0;
		IF pos + 4 > end THEN RETURN FALSE END;
		FOR i := 0 TO 3 DO
			d := HexVal(b[pos + i]);
			IF d < 0 THEN RETURN FALSE END;
			v := v * 16 + d
		END;
		RETURN TRUE
	END Hex4;

	PROCEDURE Utf8Seq (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end: INTEGER; VAR sc: ARRAY OF BYTE; VAR n: INTEGER): BOOLEAN;
		(* многобайтовая последовательность UTF-8 из входа в scratch, со строгой проверкой *)
		VAR c, c1, k, i: INTEGER;
	BEGIN
		c := b[pos] MOD 256;
		IF (c >= 0C2H) & (c <= 0DFH) THEN k := 1
		ELSIF (c >= 0E0H) & (c <= 0EFH) THEN k := 2
		ELSIF (c >= 0F0H) & (c <= 0F4H) THEN k := 3
		ELSE RETURN FALSE END;
		IF pos + k >= end THEN RETURN FALSE END;
		c1 := b[pos + 1] MOD 256;
		IF (c1 < 80H) OR (c1 > 0BFH) THEN RETURN FALSE END;
		IF (c = 0E0H) & (c1 < 0A0H) THEN RETURN FALSE END;
		IF (c = 0EDH) & (c1 > 9FH) THEN RETURN FALSE END;
		IF (c = 0F0H) & (c1 < 90H) THEN RETURN FALSE END;
		IF (c = 0F4H) & (c1 > 8FH) THEN RETURN FALSE END;
		FOR i := 2 TO k DO IF (b[pos + i] MOD 256 < 80H) OR (b[pos + i] MOD 256 > 0BFH) THEN RETURN FALSE END END;
		IF n + k + 1 > LEN(sc) THEN RETURN FALSE END;
		FOR i := 0 TO k DO sc[n + i] := b[pos + i] END;
		INC(n, k + 1); INC(pos, k + 1);
		RETURN TRUE
	END Utf8Seq;

	PROCEDURE ParseString (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end: INTEGER; VAR sc: ARRAY OF BYTE;
			OUT n: INTEGER): INTEGER;
		(* pos на открывающей кавычке; результат в sc[0, n) *)
		VAR c, cp, lo: INTEGER;
	BEGIN
		n := 0; INC(pos);
		LOOP
			IF pos >= end THEN RETURN errEnd END;
			c := b[pos] MOD 256;
			IF c = 34 THEN INC(pos); RETURN ok
			ELSIF c < 32 THEN RETURN errSyntax
			ELSIF c = 92 THEN
				INC(pos);
				IF pos >= end THEN RETURN errEnd END;
				c := b[pos] MOD 256; INC(pos);
				CASE c OF
					34, 92, 47: cp := c
				| 98: cp := 8
				| 102: cp := 12
				| 110: cp := 10
				| 114: cp := 13
				| 116: cp := 9
				| 117:
					IF ~Hex4(b, pos, end, cp) THEN RETURN errSyntax END;
					INC(pos, 4);
					IF (cp >= 0D800H) & (cp <= 0DBFFH) THEN
						IF (pos + 6 <= end) & (b[pos] = 92) & (b[pos + 1] = 117) & Hex4(b, pos + 2, end, lo)
								& (lo >= 0DC00H) & (lo <= 0DFFFH) THEN
							cp := 10000H + (cp - 0D800H) * 1024 + (lo - 0DC00H); INC(pos, 6)
						ELSE RETURN errUtf8 END
					ELSIF (cp >= 0DC00H) & (cp <= 0DFFFH) THEN RETURN errUtf8 END
				ELSE RETURN errSyntax
				END;
				IF ~PutCp(sc, n, cp) THEN RETURN errTooLong END
			ELSIF c < 128 THEN
				IF n >= LEN(sc) THEN RETURN errTooLong END;
				sc[n] := b[pos]; INC(n); INC(pos)
			ELSE
				IF n + 4 > LEN(sc) THEN RETURN errTooLong END;
				IF ~Utf8Seq(b, pos, end, sc, n) THEN RETURN errUtf8 END
			END
		END
	END ParseString;

	PROCEDURE ParseNumber (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end: INTEGER; h: Handler): INTEGER;
		VAR neg, isInt: BOOLEAN; mant: LONGINT; digits, exp, e10, d: INTEGER; x: REAL; fracDigits, expSign, ev: INTEGER;
			overflow: BOOLEAN;
	BEGIN
		neg := FALSE; isInt := TRUE; mant := 0; digits := 0; fracDigits := 0; overflow := FALSE; x := 0;
		IF b[pos] = 45 THEN neg := TRUE; INC(pos) END;
		IF pos >= end THEN RETURN errEnd END;
		IF b[pos] = 48 THEN INC(pos); digits := 1
		ELSIF (b[pos] >= 49) & (b[pos] <= 57) THEN
			WHILE (pos < end) & (b[pos] >= 48) & (b[pos] <= 57) DO
				d := b[pos] - 48;
				IF mant > (MAX(LONGINT) - d) DIV 10 THEN overflow := TRUE; x := x * 10 + d ELSE mant := mant * 10 + d; x := x * 10 + d END;
				INC(pos); INC(digits)
			END
		ELSE RETURN errSyntax END;
		IF (pos < end) & (b[pos] = 46) THEN
			isInt := FALSE; INC(pos);
			IF (pos >= end) OR (b[pos] < 48) OR (b[pos] > 57) THEN RETURN errSyntax END;
			WHILE (pos < end) & (b[pos] >= 48) & (b[pos] <= 57) DO
				x := x * 10 + (b[pos] - 48); INC(fracDigits); INC(pos)
			END
		ELSE
			IF digits > 0 THEN END
		END;
		exp := 0;
		IF (pos < end) & ((b[pos] = 101) OR (b[pos] = 69)) THEN
			isInt := FALSE; INC(pos); expSign := 1;
			IF (pos < end) & ((b[pos] = 43) OR (b[pos] = 45)) THEN IF b[pos] = 45 THEN expSign := -1 END; INC(pos) END;
			IF (pos >= end) OR (b[pos] < 48) OR (b[pos] > 57) THEN RETURN errSyntax END;
			ev := 0;
			WHILE (pos < end) & (b[pos] >= 48) & (b[pos] <= 57) DO
				IF ev < 10000 THEN ev := ev * 10 + (b[pos] - 48) END; INC(pos)
			END;
			exp := expSign * ev
		END;
		IF isInt & ~overflow THEN
			IF neg THEN mant := -mant END;
			h.Int(mant)
		ELSE
			e10 := exp - fracDigits;
			WHILE (e10 > 0) & (x < 1.0E308) DO x := x * 10; DEC(e10) END;
			WHILE (e10 < 0) & (x > 1.0E-308) DO x := x / 10; INC(e10) END;
			IF neg THEN x := -x END;
			h.Real(x)
		END;
		RETURN ok
	END ParseNumber;

	PROCEDURE Lit (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE s[i] # 0X DO
			IF (pos + i >= end) OR (b[pos + i] MOD 256 # ORD(s[i])) THEN RETURN FALSE END;
			INC(i)
		END;
		INC(pos, i);
		RETURN TRUE
	END Lit;

	PROCEDURE Value (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end: INTEGER; h: Handler; depth, limit: INTEGER;
			VAR sc: ARRAY OF BYTE): INTEGER;
		VAR c, n, r: INTEGER;
	BEGIN
		Ws(b, pos, end);
		IF pos >= end THEN RETURN errEnd END;
		c := b[pos] MOD 256;
		IF c = 123 THEN	(* { *)
			IF depth >= limit THEN RETURN errDepth END;
			INC(pos); h.BeginObject; Ws(b, pos, end);
			IF (pos < end) & (b[pos] = 125) THEN INC(pos); h.EndObject; RETURN ok END;
			LOOP
				Ws(b, pos, end);
				IF pos >= end THEN RETURN errEnd END;
				IF b[pos] # 34 THEN RETURN errSyntax END;
				r := ParseString(b, pos, end, sc, n); IF r # ok THEN RETURN r END;
				h.Key(sc, n);
				Ws(b, pos, end);
				IF pos >= end THEN RETURN errEnd END;
				IF b[pos] # 58 THEN RETURN errSyntax END;
				INC(pos);
				r := Value(b, pos, end, h, depth + 1, limit, sc); IF r # ok THEN RETURN r END;
				Ws(b, pos, end);
				IF pos >= end THEN RETURN errEnd END;
				IF b[pos] = 44 THEN INC(pos)
				ELSIF b[pos] = 125 THEN INC(pos); h.EndObject; RETURN ok
				ELSE RETURN errSyntax END
			END
		ELSIF c = 91 THEN	(* [ *)
			IF depth >= limit THEN RETURN errDepth END;
			INC(pos); h.BeginArray; Ws(b, pos, end);
			IF (pos < end) & (b[pos] = 93) THEN INC(pos); h.EndArray; RETURN ok END;
			LOOP
				r := Value(b, pos, end, h, depth + 1, limit, sc); IF r # ok THEN RETURN r END;
				Ws(b, pos, end);
				IF pos >= end THEN RETURN errEnd END;
				IF b[pos] = 44 THEN INC(pos)
				ELSIF b[pos] = 93 THEN INC(pos); h.EndArray; RETURN ok
				ELSE RETURN errSyntax END
			END
		ELSIF c = 34 THEN
			r := ParseString(b, pos, end, sc, n); IF r # ok THEN RETURN r END;
			h.Str(sc, n); RETURN ok
		ELSIF c = 116 THEN IF Lit(b, pos, end, "true") THEN h.Bool(TRUE); RETURN ok ELSE RETURN errSyntax END
		ELSIF c = 102 THEN IF Lit(b, pos, end, "false") THEN h.Bool(FALSE); RETURN ok ELSE RETURN errSyntax END
		ELSIF c = 110 THEN IF Lit(b, pos, end, "null") THEN h.Null; RETURN ok ELSE RETURN errSyntax END
		ELSIF (c = 45) OR ((c >= 48) & (c <= 57)) THEN RETURN ParseNumber(b, pos, end, h)
		ELSE RETURN errSyntax END
	END Value;

	PROCEDURE Parse* (IN b: ARRAY OF BYTE; beg, len: INTEGER; h: Handler; limit: INTEGER;
			VAR scratch: ARRAY OF BYTE; OUT errPos: INTEGER): INTEGER;
		(** Разобрать один JSON-документ b[beg, beg+len); события — в h. limit — предел вложенности
			(не больше 1000); scratch — место под раскодированные строки (его длина — предел длины строки и ключа).
			errPos — смещение ошибки. Лишние байты после значения — errTrailing. *)
		VAR pos, end, r: INTEGER;
	BEGIN
		pos := beg; end := beg + len;
		IF limit > 1000 THEN limit := 1000 END;
		r := Value(b, pos, end, h, 0, limit, scratch);
		IF r = ok THEN
			Ws(b, pos, end);
			IF pos < end THEN r := errTrailing END
		END;
		errPos := pos;
		RETURN r
	END Parse;

END WebJson.

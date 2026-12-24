MODULE Crypto_devOsRandom;
(** Источник энтропии ОС (CryptoOsRandom, ADR 0085): на Linux /dev/urandom, на Windows BCryptGenRandom.
	Проверки не зависят от платформы: заполнение без повторов, границы, кусок больше внутреннего шага, нулевая длина. *)

	IMPORT OsRandom := CryptoOsRandom, UnitAssert;

	CONST
		big = 200000;	(* много шагов делегата Windows и больше 64 КБ *)

	VAR
		buf: ARRAY big OF SHORTCHAR;

	PROCEDURE Distinct (IN a, b: ARRAY OF SHORTCHAR; n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < n) & (a[i] = b[i]) DO INC(i) END;
		RETURN i < n
	END Distinct;

	PROCEDURE TestFillTwiceDiffers*;
		VAR a, b: ARRAY 32 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(OsRandom.Fill(a, 0, 32), "first fill");
		UnitAssert.True(OsRandom.Fill(b, 0, 32), "second fill");
		UnitAssert.True(Distinct(a, b, 32), "two 32-byte blocks differ")
	END TestFillTwiceDiffers;

	PROCEDURE TestOffsetKeepsOutside*;
		VAR a: ARRAY 16 OF SHORTCHAR; i: INTEGER; edge: BOOLEAN;
	BEGIN
		FOR i := 0 TO 15 DO a[i] := 0X END;
		UnitAssert.True(OsRandom.Fill(a, 4, 8), "fill in the middle");
		edge := (a[0] = 0X) & (a[1] = 0X) & (a[2] = 0X) & (a[3] = 0X) & (a[12] = 0X) & (a[13] = 0X) & (a[14] = 0X) & (a[15] = 0X);
		UnitAssert.True(edge, "bytes outside [4, 12) are untouched")
	END TestOffsetKeepsOutside;

	PROCEDURE TestBounds*;
		VAR a: ARRAY 8 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(OsRandom.Fill(a, 0, 0), "empty fill is fine");
		UnitAssert.True(~OsRandom.Fill(a, 4, 8), "past the end is refused");
		UnitAssert.True(~OsRandom.Fill(a, -1, 4), "negative offset is refused");
		UnitAssert.True(~OsRandom.Fill(a, 0, -1), "negative length is refused")
	END TestBounds;

	PROCEDURE TestBoundsOverflow*;
	(* ofs + len переполнялось: ofs = 4, len = MAX(INTEGER) давали отрицательную сумму, проверка пропускала,
		делегат писал за конец буфера. Отказ и нетронутый буфер-сторож. *)
		VAR g: RECORD a: ARRAY 8 OF SHORTCHAR; guard: ARRAY 64 OF SHORTCHAR END; i: INTEGER; intact: BOOLEAN;
	BEGIN
		FOR i := 0 TO 7 DO g.a[i] := 0X END;
		FOR i := 0 TO 63 DO g.guard[i] := 5AX END;
		UnitAssert.True(~OsRandom.Fill(g.a, 4, MAX(INTEGER)), "ofs + len overflow is refused");
		UnitAssert.True(~OsRandom.Fill(g.a, MAX(INTEGER), 1), "huge offset is refused");
		intact := TRUE;
		FOR i := 0 TO 7 DO IF g.a[i] # 0X THEN intact := FALSE END END;
		FOR i := 0 TO 63 DO IF g.guard[i] # 5AX THEN intact := FALSE END END;
		UnitAssert.True(intact, "buffer and guard untouched")
	END TestBoundsOverflow;

	PROCEDURE TestBigChunk*;
		VAR i, zeros, runs: INTEGER;
	BEGIN
		FOR i := 0 TO big - 1 DO buf[i] := 0X END;
		UnitAssert.True(OsRandom.Fill(buf, 0, big), "fill of 200000 bytes");
		zeros := 0; runs := 0;
		FOR i := 0 TO big - 1 DO
			IF buf[i] = 0X THEN INC(zeros) END;
			IF (i > 0) & (buf[i] # buf[i - 1]) THEN INC(runs) END
		END;
		UnitAssert.True((zeros > 400) & (zeros < 2000), "zero bytes about 1/256 of the buffer (780 expected)");
		UnitAssert.True(runs > big - 2000, "neighbouring bytes differ almost always");
		(* хвост за пределом первого шага заполнен тоже *)
		zeros := 0; FOR i := 150000 TO big - 1 DO IF buf[i] = 0X THEN INC(zeros) END END;
		UnitAssert.True(zeros < 700, "the tail of the buffer is random too")
	END TestBigChunk;

END Crypto_devOsRandom.

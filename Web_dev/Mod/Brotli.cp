MODULE Web_devBrotli;
(** Тесты WebBrotli (RFC 7932, ADR 0202): потоки эталонной библиотеки (Web_devBrotliData: качество 0–11, окна 10–24,
	режимы text и font, слова статического словаря с преобразованиями, несжимаемые данные, UTF-8), отказы на
	повреждённых потоках (усечение, хвост за потоком, предел вывода, неверное окно), круг «упаковать — распаковать»
	по видам и размерам данных (несколько метаблоков), степень сжатия, работа без выделений, порчи WebBrotli.mutations. *)

	IMPORT S := SYSTEM, Kernel, Strings, WebBrotli, Web_devBrotliData, Z := Web_devZstd, UnitAssert;

	CONST
		bigN = 700000;

	VAR
		hexP, hexC: ARRAY 80000 OF CHAR;
		comp: ARRAY 40000 OF BYTE;
		src: POINTER TO ARRAY OF BYTE;
		dec: WebBrotli.Decoder;
		enc: WebBrotli.Encoder;
		seed: LONGINT;

	PROCEDURE Rnd (): INTEGER;
	BEGIN
		seed := (seed * 1103515245 + 12345) MOD 2147483648;
		RETURN SHORT(seed DIV 256)
	END Rnd;

	PROCEDURE Prepare;
	BEGIN
		IF dec = NIL THEN dec := WebBrotli.NewDecoder() END;
		IF enc = NIL THEN enc := WebBrotli.NewEncoder() END;
		IF src = NIL THEN NEW(src, bigN + 1000) END
	END Prepare;

	PROCEDURE Plain (gen: INTEGER; OUT n: INTEGER);
	BEGIN
		IF gen > 0 THEN n := Z.Lines(gen, src^) ELSE n := Z.Load(hexP, src^) END
	END Plain;

	PROCEDURE TestVectors*;
		VAR i, n, m, res, gen: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		Prepare;
		FOR i := 0 TO Web_devBrotliData.Count - 1 DO
			Web_devBrotliData.Get(i, name, hexP, hexC, gen);
			Plain(gen, n); m := Z.Load(hexC, comp);
			res := dec.Decode(comp, 0, m, 10000000);
			UnitAssert.EqualInt(WebBrotli.ok, res, name);
			IF res = WebBrotli.ok THEN
				UnitAssert.EqualInt(n, dec.outLen, name + ": длина");
				UnitAssert.True(Z.Same(src^, 0, dec.out^, 0, n), name + ": данные")
			END
		END
	END TestVectors;

	PROCEDURE TestTruncated*;
		VAR k, n, m, res, gen, cut, bad: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		Prepare;
		FOR k := 0 TO 2 DO
			IF k = 0 THEN Web_devBrotliData.Get(2, name, hexP, hexC, gen)
			ELSIF k = 1 THEN Web_devBrotliData.Get(9, name, hexP, hexC, gen)
			ELSE Web_devBrotliData.Get(12, name, hexP, hexC, gen) END;
			Plain(gen, n); m := Z.Load(hexC, comp); bad := 0;
			FOR cut := 0 TO m - 1 DO
				res := dec.Decode(comp, 0, cut, 10000000);
				IF res = WebBrotli.ok THEN INC(bad) END
			END;
			UnitAssert.EqualInt(0, bad, name + ": префиксов принято")
		END
	END TestTruncated;

	PROCEDURE TestBad*;
		VAR n, m, gen: INTEGER; name: ARRAY 64 OF CHAR; b: ARRAY 4 OF BYTE;
	BEGIN
		Prepare;
		Web_devBrotliData.Get(9, name, hexP, hexC, gen);		(* text q9 *)
		Plain(gen, n); m := Z.Load(hexC, comp);
		UnitAssert.EqualInt(WebBrotli.ok, dec.Decode(comp, 0, m, n), "предел ровно");
		UnitAssert.EqualInt(WebBrotli.errTooBig, dec.Decode(comp, 0, m, n - 1), "предел на байт меньше");
		comp[m] := 0;
		UnitAssert.EqualInt(WebBrotli.errData, dec.Decode(comp, 0, m + 1, n), "байт за концом потока");
		b[0] := 11H;		(* WBITS: 1, 000, 001 — недопустимо *)
		UnitAssert.EqualInt(WebBrotli.errData, dec.Decode(b, 0, 1, 100), "неверное окно");
		UnitAssert.True(dec.Decode(b, 0, 0, 100) # WebBrotli.ok, "пустой вход")
	END TestBad;

	PROCEDURE TestFuzz*;
		VAR i, k, n, m, res, gen, p, j: INTEGER; name: ARRAY 64 OF CHAR; keep: BYTE;
	BEGIN
		Prepare;
		FOR j := 0 TO 2 DO
			IF j = 0 THEN k := 11 ELSIF j = 1 THEN k := 13 ELSE k := 19 END;
			Web_devBrotliData.Get(k, name, hexP, hexC, gen);
			Plain(gen, n); m := Z.Load(hexC, comp);
			seed := 5 + j;
			FOR i := 1 TO 300 DO
				p := Rnd() MOD m; keep := comp[p];
				comp[p] := S.VAL(BYTE, Rnd());
				res := dec.Decode(comp, 0, m, 2 * n + 100);
				IF res = WebBrotli.ok THEN UnitAssert.True(dec.outLen <= 2 * n + 100, name) END;
				comp[p] := keep
			END
		END
	END TestFuzz;

	PROCEDURE RoundTrip (kind, n: INTEGER; IN what: ARRAY OF CHAR): INTEGER;
		VAR res: INTEGER; w, t: ARRAY 80 OF CHAR;
	BEGIN
		w := what$ + " K"; Strings.IntToString(kind, t); w := w + t;
		w := w + " N"; Strings.IntToString(n, t); w := w + t;
		Z.Fill(kind, n, src^);
		enc.Compress(src^, 0, n);
		res := dec.Decode(enc.out^, 0, enc.outLen, bigN * 2);
		UnitAssert.EqualInt(WebBrotli.ok, res, w + ": распаковка");
		IF res = WebBrotli.ok THEN
			UnitAssert.EqualInt(n, dec.outLen, w + ": длина");
			UnitAssert.True(Z.Same(src^, 0, dec.out^, 0, n), w + ": данные")
		END;
		RETURN enc.outLen
	END RoundTrip;

	PROCEDURE TestRoundTrip*;
		VAR i, kind, c: INTEGER; sizes: ARRAY 12 OF INTEGER;
	BEGIN
		Prepare;
		sizes[0] := 0; sizes[1] := 1; sizes[2] := 4; sizes[3] := 5; sizes[4] := 100; sizes[5] := 65536; sizes[6] := 65537;
		sizes[7] := 262144; sizes[8] := 262145; sizes[9] := 600000; sizes[10] := 1000; sizes[11] := 16;
		FOR kind := 0 TO 5 DO
			FOR i := 0 TO 11 DO c := RoundTrip(kind, sizes[i], "круг") END
		END
	END TestRoundTrip;

	PROCEDURE TestRatio*;
		VAR c: INTEGER;
	BEGIN
		Prepare;
		c := RoundTrip(0, 100000, "нули"); UnitAssert.True(c < 200, "100000 нулей — меньше 200 байт");
		c := RoundTrip(2, 100000, "слова"); UnitAssert.True(c < 100000 DIV 3, "слова сжимаются втрое");
		c := RoundTrip(1, 100000, "случайные"); UnitAssert.True(c <= 100000 + 8, "случайные не растут (несжатый метаблок)");
		c := RoundTrip(3, 600000, "повтор через 200 КБ"); UnitAssert.True(c < 200000 + 4000, "дальняя ссылка 200 КБ")
	END TestRatio;

	PROCEDURE TestProcNoAllocations*;
		VAR a0, a1: LONGINT; i, n, res: INTEGER;
	BEGIN
		Prepare;
		Z.Fill(2, 300000, src^); n := 300000;
		FOR i := 1 TO 3 DO enc.Compress(src^, 0, n); res := dec.Decode(enc.out^, 0, enc.outLen, bigN) END;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 20 DO
			enc.Compress(src^, 0, n - i * 100); res := dec.Decode(enc.out^, 0, enc.outLen, bigN)
		END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "20 сжатий и распаковок без выделений")
	END TestProcNoAllocations;

	PROCEDURE Red (mut: INTEGER): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN; c: INTEGER;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebBrotli.mutations := {mut};
		IF mut = WebBrotli.mutNoLimit THEN TestBad
		ELSIF mut = WebBrotli.mutNoUncompressed THEN c := RoundTrip(1, 5000, "порча");
			UnitAssert.True(c <= 5000 + 8, "случайные не растут")
		ELSE TestVectors END;
		WebBrotli.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	PROCEDURE TestMutations*;
	BEGIN
		Prepare;
		UnitAssert.True(Red(WebBrotli.mutNoLimit), "порча «нет предела вывода» ловится");
		UnitAssert.True(Red(WebBrotli.mutNoTransform), "порча «слово словаря без преобразования» ловится");
		UnitAssert.True(Red(WebBrotli.mutNoRingPush), "порча «расстояние не в кольце» ловится");
		UnitAssert.True(Red(WebBrotli.mutNoUncompressed), "порча «нет несжатого метаблока» ловится")
	END TestMutations;

END Web_devBrotli.

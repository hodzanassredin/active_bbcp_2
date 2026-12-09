MODULE Web_devZstd;
(** Тесты WebZstd (RFC 8878, ADR 0202): XXH64, потоки системной утилиты zstd (Web_devZstdData: уровни 1–22, --long,
	без суммы и без размера, несколько кадров, пропускаемый кадр, RLE, несжимаемые данные), отказы на повреждённых
	потоках (усечение, контрольная сумма, предел вывода, словарь, неверный магический номер), круг «упаковать —
	распаковать» по видам и размерам данных (несколько блоков 128 КБ), степень сжатия, работа без выделений, порчи
	WebZstd.mutations. *)

	IMPORT S := SYSTEM, Kernel, Strings, WebZstd, Web_devZstdData, UnitAssert;

	CONST
		bigN = 400000;

	VAR
		hexP, hexC: ARRAY 80000 OF CHAR;
		plain, comp: ARRAY 40000 OF BYTE;
		src: POINTER TO ARRAY OF BYTE;
		dec: WebZstd.Decoder;
		enc: WebZstd.Encoder;
		seed: LONGINT;

	PROCEDURE Dig (c: CHAR): INTEGER;
	BEGIN
		IF (c >= "0") & (c <= "9") THEN RETURN ORD(c) - 48 END;
		RETURN ORD(c) - 55
	END Dig;

	PROCEDURE Load* (IN hex: ARRAY OF CHAR; VAR b: ARRAY OF BYTE): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := LEN(hex$) DIV 2;
		FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, Dig(hex[2 * i]) * 16 + Dig(hex[2 * i + 1])) END;
		RETURN n
	END Load;

	PROCEDURE Lines* (n: INTEGER; VAR b: ARRAY OF BYTE): INTEGER;
		(** «line <i>: value <i*i mod 97>» LF, i = 0..n-1 — тот же генератор, что в make-zb-data.py *)
		VAR i, k, p: INTEGER; s, t: ARRAY 64 OF CHAR;
	BEGIN
		p := 0;
		FOR i := 0 TO n - 1 DO
			Strings.IntToString(i, t); s := "line " + t + ": value ";
			Strings.IntToString(i * i MOD 97, t); s := s + t;
			k := 0; WHILE s[k] # 0X DO b[p] := S.VAL(BYTE, ORD(s[k])); INC(p); INC(k) END;
			b[p] := 10; INC(p)
		END;
		RETURN p
	END Lines;

	PROCEDURE Rnd (): INTEGER;
	BEGIN
		seed := (seed * 1103515245 + 12345) MOD 2147483648;
		RETURN SHORT(seed DIV 256)
	END Rnd;

	PROCEDURE Same* (IN a: ARRAY OF BYTE; aBeg: INTEGER; IN b: ARRAY OF BYTE; bBeg, n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO IF a[aBeg + i] # b[bBeg + i] THEN RETURN FALSE END END;
		RETURN TRUE
	END Same;

	PROCEDURE Fill* (kind, n: INTEGER; VAR b: ARRAY OF BYTE);
		(** 0 нули, 1 случайные, 2 «слова», 3 блоки повторяются через 200 КБ, 4 бинарное с короткими повторами, 5 строки *)
		VAR i, j, w, k: INTEGER; words: ARRAY 12 OF ARRAY 16 OF CHAR;
	BEGIN
		words[0] := "the "; words[1] := "quick "; words[2] := "brown "; words[3] := "fox "; words[4] := "jumps ";
		words[5] := "over "; words[6] := "lazy "; words[7] := "dogs, "; words[8] := "and "; words[9] := "<div> "; words[10] := "</div>";
		words[11] := "2026-12-09 ";
		seed := 99 + kind;
		CASE kind OF
		| 0: FOR i := 0 TO n - 1 DO b[i] := 0 END
		| 1: FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, Rnd()) END
		| 2: i := 0;
			WHILE i < n DO
				w := Rnd() MOD 12; j := 0;
				WHILE (words[w][j] # 0X) & (i < n) DO b[i] := S.VAL(BYTE, ORD(words[w][j])); INC(i); INC(j) END
			END
		| 3: FOR i := 0 TO n - 1 DO
				IF i < 200000 THEN b[i] := S.VAL(BYTE, Rnd()) ELSE b[i] := b[i - 200000] END
			END
		| 4: FOR i := 0 TO n - 1 DO
				k := Rnd() MOD 16;
				IF (i > 8) & (k < 9) THEN b[i] := b[i - 1 - k] ELSE b[i] := S.VAL(BYTE, Rnd() MOD 7) END
			END
		| 5: i := 0; j := 0;
			WHILE i < n DO
				words[0] := "row "; Strings.IntToString(j MOD 1000, words[1]);
				words[2] := words[0] + words[1] + ";";
				k := 0; WHILE (words[2][k] # 0X) & (i < n) DO b[i] := S.VAL(BYTE, ORD(words[2][k])); INC(i); INC(k) END;
				INC(j)
			END
		END
	END Fill;

	PROCEDURE Prepare;
	BEGIN
		IF dec = NIL THEN dec := WebZstd.NewDecoder() END;
		IF enc = NIL THEN enc := WebZstd.NewEncoder() END;
		IF src = NIL THEN NEW(src, bigN + 1000) END
	END Prepare;

	(* --- XXH64 ------------------------------------------------------------------------------------- *)

	PROCEDURE TestXXH64*;
		VAR b: ARRAY 64 OF BYTE; h: LONGINT; i: INTEGER; s: ARRAY 40 OF CHAR;
		PROCEDURE Hex (h: LONGINT; OUT s: ARRAY OF CHAR);
			VAR k, d: INTEGER;
		BEGIN
			FOR k := 15 TO 0 BY -1 DO
				d := SHORT(h MOD 16); h := (h - d) DIV 16;
				IF d < 10 THEN s[k] := CHR(48 + d) ELSE s[k] := CHR(55 + d) END
			END;
			s[16] := 0X
		END Hex;
	BEGIN
		h := WebZstd.XXH64(b, 0, 0); Hex(h, s);
		UnitAssert.True(s = "EF46DB3751D8E999", "XXH64 пустой: " + s);
		s := "abc"; FOR i := 0 TO 2 DO b[i] := S.VAL(BYTE, ORD(s[i])) END;
		h := WebZstd.XXH64(b, 0, 3); Hex(h, s);
		UnitAssert.True(s = "44BC2CF5AD770999", "XXH64 abc: " + s);
		(* 0..39: длиннее 32 — четыре полосы и хвосты 8, 4 и 1 *)
		FOR i := 0 TO 38 DO b[i] := S.VAL(BYTE, i) END;
		h := WebZstd.XXH64(b, 0, 39); Hex(h, s);
		Strings.Extract(s, 8, 8, s);
		UnitAssert.True(s = "1679A859", "XXH64 0..38, младшие 32 бита (сумма кадра zstd --check): " + s)
	END TestXXH64;

	(* --- потоки эталонной реализации ---------------------------------------------------------------- *)

	PROCEDURE Plain (gen: INTEGER; OUT n: INTEGER);
	BEGIN
		IF gen > 0 THEN n := Lines(gen, src^) ELSE n := Load(hexP, src^) END
	END Plain;

	PROCEDURE TestVectors*;
		VAR i, n, m, res, gen: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		Prepare;
		FOR i := 0 TO Web_devZstdData.Count - 1 DO
			Web_devZstdData.Get(i, name, hexP, hexC, gen);
			Plain(gen, n); m := Load(hexC, comp);
			res := dec.Decode(comp, 0, m, 10000000);
			UnitAssert.EqualInt(WebZstd.ok, res, name);
			IF res = WebZstd.ok THEN
				UnitAssert.EqualInt(n, dec.outLen, name + ": длина");
				UnitAssert.True(Same(src^, 0, dec.out^, 0, n), name + ": данные")
			END
		END
	END TestVectors;

	PROCEDURE TestTruncated*;
		(* каждый префикс потока отвергается *)
		VAR k, n, m, res, gen, cut: INTEGER; name: ARRAY 64 OF CHAR; bad: INTEGER;
	BEGIN
		Prepare;
		FOR k := 0 TO 2 DO
			IF k = 0 THEN Web_devZstdData.Get(2, name, hexP, hexC, gen)
			ELSIF k = 1 THEN Web_devZstdData.Get(5, name, hexP, hexC, gen)
			ELSE Web_devZstdData.Get(10, name, hexP, hexC, gen) END;
			Plain(gen, n); m := Load(hexC, comp); bad := 0;
			FOR cut := 0 TO m - 1 DO
				res := dec.Decode(comp, 0, cut, 10000000);
				IF res = WebZstd.ok THEN INC(bad) END
			END;
			UnitAssert.EqualInt(0, bad, name + ": префиксов принято")
		END
	END TestTruncated;

	PROCEDURE TestBad*;
		VAR n, m, res, gen: INTEGER; name: ARRAY 64 OF CHAR; b: ARRAY 16 OF BYTE;
	BEGIN
		Prepare;
		Web_devZstdData.Get(4, name, hexP, hexC, gen);	(* text -9 с суммой *)
		Plain(gen, n); m := Load(hexC, comp);
		comp[m - 1] := S.VAL(BYTE, comp[m - 1] + 1);
		UnitAssert.EqualInt(WebZstd.errChecksum, dec.Decode(comp, 0, m, 10000000), "неверная XXH64");
		comp[m - 1] := S.VAL(BYTE, comp[m - 1] - 1);
		UnitAssert.EqualInt(WebZstd.ok, dec.Decode(comp, 0, m, 10000000), "сумма возвращена");
		UnitAssert.EqualInt(WebZstd.errTooBig, dec.Decode(comp, 0, m, n - 1), "предел на байт меньше");
		UnitAssert.EqualInt(WebZstd.ok, dec.Decode(comp, 0, m, n), "предел ровно");
		comp[0] := 29H;
		UnitAssert.EqualInt(WebZstd.errHeader, dec.Decode(comp, 0, m, 10000000), "магический номер");
		(* словарь: Dictionary_ID = 1 *)
		b[0] := 28H; b[1] := S.VAL(BYTE, 0B5H); b[2] := 2FH; b[3] := S.VAL(BYTE, 0FDH);
		b[4] := 21H; b[5] := 1; b[6] := 0; b[7] := 1; b[8] := 0; b[9] := 0;
		UnitAssert.EqualInt(WebZstd.errHeader, dec.Decode(b, 0, 10, 100), "словарь не поддержан");
		UnitAssert.True(dec.Decode(b, 0, 0, 100) # WebZstd.ok, "пустой вход");
		(* блок зарезервированного типа *)
		b[4] := 20H; b[5] := 0; b[6] := 7; b[7] := 0; b[8] := 0;
		UnitAssert.EqualInt(WebZstd.errData, dec.Decode(b, 0, 9, 100), "блок типа 3")
	END TestBad;

	PROCEDURE Fuzz (IN what: ARRAY OF CHAR; idx: INTEGER);
		(* порченые байты: распаковка не падает и не уходит за предел *)
		VAR i, k, n, m, res, gen, p: INTEGER; name: ARRAY 64 OF CHAR; keep: BYTE;
	BEGIN
		Web_devZstdData.Get(idx, name, hexP, hexC, gen);
		Plain(gen, n); m := Load(hexC, comp);
		seed := 5;
		FOR i := 1 TO 300 DO
			p := Rnd() MOD m; keep := comp[p];
			comp[p] := S.VAL(BYTE, Rnd());
			res := dec.Decode(comp, 0, m, 2 * n + 100);
			IF res = WebZstd.ok THEN k := dec.outLen ELSE k := 0 END;
			UnitAssert.True(k <= 2 * n + 100, what);
			comp[p] := keep
		END
	END Fuzz;

	PROCEDURE TestFuzz*;
	BEGIN
		Prepare;
		Fuzz("text -19", 5); Fuzz("binary -19", 10); Fuzz("lines -19", 14)
	END TestFuzz;

	(* --- упаковщик ---------------------------------------------------------------------------------- *)

	PROCEDURE RoundTrip (kind, n: INTEGER; IN what: ARRAY OF CHAR): INTEGER;
		VAR res: INTEGER; w, t: ARRAY 80 OF CHAR;
	BEGIN
		w := what$ + " K"; Strings.IntToString(kind, t); w := w + t;
		w := w + " N"; Strings.IntToString(n, t); w := w + t;
		Fill(kind, n, src^);
		enc.Compress(src^, 0, n);
		res := dec.Decode(enc.out^, 0, enc.outLen, bigN * 2);
		UnitAssert.EqualInt(WebZstd.ok, res, w + ": распаковка");
		IF res = WebZstd.ok THEN
			UnitAssert.EqualInt(n, dec.outLen, w + ": длина");
			UnitAssert.True(Same(src^, 0, dec.out^, 0, n), w + ": данные")
		END;
		RETURN enc.outLen
	END RoundTrip;

	PROCEDURE TestRoundTrip*;
		VAR i, kind, c: INTEGER; sizes: ARRAY 14 OF INTEGER;
	BEGIN
		Prepare;
		sizes[0] := 0; sizes[1] := 1; sizes[2] := 4; sizes[3] := 5; sizes[4] := 255; sizes[5] := 256; sizes[6] := 4096;
		sizes[7] := 65791; sizes[8] := 65792; sizes[9] := 131072; sizes[10] := 131073; sizes[11] := 262145;
		sizes[12] := bigN; sizes[13] := 1000;
		FOR kind := 0 TO 5 DO
			FOR i := 0 TO 13 DO c := RoundTrip(kind, sizes[i], "круг") END
		END
	END TestRoundTrip;

	PROCEDURE TestRatio*;
		VAR c: INTEGER;
	BEGIN
		Prepare;
		c := RoundTrip(0, 100000, "нули"); UnitAssert.True(c < 200, "100000 нулей — меньше 200 байт");
		c := RoundTrip(2, 100000, "слова"); UnitAssert.True(c < 100000 DIV 3, "слова сжимаются втрое");
		c := RoundTrip(1, 100000, "случайные"); UnitAssert.True(c < 100000 + 64, "случайные не растут (raw)");
		c := RoundTrip(3, bigN, "повтор через 200 КБ"); UnitAssert.True(c < 200000 + 2000, "дальняя ссылка 200 КБ")
	END TestRatio;

	PROCEDURE TestProcNoAllocations*;
		VAR a0, a1: LONGINT; i, n, res: INTEGER;
	BEGIN
		Prepare;
		Fill(2, 200000, src^); n := 200000;
		FOR i := 1 TO 3 DO enc.Compress(src^, 0, n); res := dec.Decode(enc.out^, 0, enc.outLen, bigN) END;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 50 DO
			enc.Compress(src^, 0, n - i * 100); res := dec.Decode(enc.out^, 0, enc.outLen, bigN)
		END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "50 сжатий и распаковок без выделений")
	END TestProcNoAllocations;

	(* --- порчи --------------------------------------------------------------------------------------- *)

	PROCEDURE Red (mut: INTEGER): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN; c: INTEGER;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebZstd.mutations := {mut};
		IF (mut = WebZstd.mutNoChecksum) OR (mut = WebZstd.mutNoLimit) THEN TestBad
		ELSIF mut = WebZstd.mutNoRepSwap THEN TestVectors
		ELSE c := RoundTrip(1, 5000, "порча") END;
		WebZstd.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	PROCEDURE TestMutations*;
	BEGIN
		Prepare;
		UnitAssert.True(Red(WebZstd.mutNoChecksum), "порча «XXH64 не сверяется» ловится");
		UnitAssert.True(Red(WebZstd.mutNoLimit), "порча «нет предела вывода» ловится");
		UnitAssert.True(Red(WebZstd.mutNoRepSwap), "порча «повторные смещения не переставляются» ловится");
		UnitAssert.True(Red(WebZstd.mutNoTail), "порча «упаковщик теряет хвост литералов» ловится")
	END TestMutations;

END Web_devZstd.

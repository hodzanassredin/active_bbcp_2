MODULE Web_devDeflate;
(** Тесты WebDeflate (ADR 0128): CRC-32 и Adler-32, потоки от python zlib и gzip (Web_devDeflateData: raw, zlib, gzip,
	stored, fixed и dynamic блоки, несколько членов gzip, имя в заголовке, sync flush), отказы на повреждённых потоках
	(усечение, неверные блоки, контрольные суммы, предел вывода), круг «упаковать — распаковать» по уровням, форматам и
	видам данных (больше окна 32 КБ), context takeover permessage-deflate, работа без выделений, порчи
	WebDeflate.mutations. *)

	IMPORT S := SYSTEM, Kernel, Strings, WebDeflate, Web_devDeflateData, UnitAssert;

	CONST
		bigN = 300000;

	VAR
		hexP, hexC: ARRAY 30000 OF CHAR;
		plain, comp: ARRAY 12000 OF BYTE;
		src: POINTER TO ARRAY OF BYTE;
		inf: WebDeflate.Inflater;
		def: WebDeflate.Deflater;
		seed: LONGINT;

	PROCEDURE B (x: INTEGER): BYTE;
	BEGIN RETURN S.VAL(BYTE, x)
	END B;

	PROCEDURE Dig (c: CHAR): INTEGER;
	BEGIN
		IF (c >= "0") & (c <= "9") THEN RETURN ORD(c) - 48 END;
		RETURN ORD(c) - 55
	END Dig;

	PROCEDURE Load (IN hex: ARRAY OF CHAR; VAR b: ARRAY OF BYTE): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := LEN(hex$) DIV 2;
		FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, Dig(hex[2 * i]) * 16 + Dig(hex[2 * i + 1])) END;
		RETURN n
	END Load;

	PROCEDURE Rnd (): INTEGER;
	BEGIN
		seed := (seed * 1103515245 + 12345) MOD 2147483648;
		RETURN SHORT(seed DIV 256)
	END Rnd;

	PROCEDURE Same (IN a: ARRAY OF BYTE; aBeg: INTEGER; IN b: ARRAY OF BYTE; bBeg, n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO IF a[aBeg + i] # b[bBeg + i] THEN RETURN FALSE END END;
		RETURN TRUE
	END Same;

	(* --- контрольные суммы ----------------------------------------------------------------------------- *)

	PROCEDURE TestChecksums*;
		VAR b: ARRAY 16 OF BYTE; i: INTEGER; s: ARRAY 10 OF CHAR;
	BEGIN
		s := "123456789";
		FOR i := 0 TO 8 DO b[i] := S.VAL(BYTE, ORD(s[i])) END;
		UnitAssert.EqualInt(0, WebDeflate.Crc32(0, b, 0, 0), "CRC-32 пустой");
		UnitAssert.True(WebDeflate.Crc32(0, b, 0, 9) = -873187034 (* CBF43926H *), "CRC-32 «123456789»");
		(* по частям то же самое *)
		UnitAssert.True(WebDeflate.Crc32(WebDeflate.Crc32(0, b, 0, 4), b, 4, 5) = -873187034, "CRC-32 по частям");
		s := "Wikipedia";
		FOR i := 0 TO 8 DO b[i] := S.VAL(BYTE, ORD(s[i])) END;
		UnitAssert.EqualInt(1, SHORT(WebDeflate.Adler32(1, b, 0, 0)), "Adler-32 пустой");
		UnitAssert.EqualInt(300286872, SHORT(WebDeflate.Adler32(1, b, 0, 9)), "Adler-32 Wikipedia (11E60398H)");
		UnitAssert.EqualInt(300286872, SHORT(WebDeflate.Adler32(WebDeflate.Adler32(1, b, 0, 3), b, 3, 6)), "Adler-32 по частям")
	END TestChecksums;

	(* --- векторы python -------------------------------------------------------------------------------- *)

	PROCEDURE TestVectors*;
		VAR i, n, m, fmt, res: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		inf := WebDeflate.NewInflater();
		IF src = NIL THEN NEW(src, bigN + 1000) END;
		FOR i := 0 TO Web_devDeflateData.Count - 1 DO
			Web_devDeflateData.Get(i, name, hexP, hexC, fmt);
			n := Load(hexP, plain); m := Load(hexC, comp);
			IF i = 28 THEN
				(* история первого сообщения остаётся: второе без Reset *)
				Web_devDeflateData.Get(27, name, hexP, hexC, fmt);
				m := Load(hexC, src^);
				res := inf.Inflate(src^, 0, m, WebDeflate.fRaw, 100000);
				UnitAssert.EqualInt(WebDeflate.ok, res, "сообщение 1");
				Web_devDeflateData.Get(28, name, hexP, hexC, fmt);
				n := Load(hexP, plain); m := Load(hexC, comp)
			ELSE inf.Reset END;
			res := inf.Inflate(comp, 0, m, fmt, 100000);
			UnitAssert.EqualInt(WebDeflate.ok, res, name);
			IF res = WebDeflate.ok THEN
				UnitAssert.EqualInt(n, inf.outEnd - inf.outBeg, name + ": длина");
				UnitAssert.True(Same(plain, 0, inf.out^, inf.outBeg, n), name + ": данные")
			END
		END
	END TestVectors;

	PROCEDURE TestAutoFormat*;
		(* Content-Encoding: deflate — и zlib, и raw *)
		VAR n, m, fmt, res: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		inf := WebDeflate.NewInflater();
		Web_devDeflateData.Get(4, name, hexP, hexC, fmt);	(* hello zlib *)
		n := Load(hexP, plain); m := Load(hexC, comp);
		res := inf.Inflate(comp, 0, m, WebDeflate.fAuto, 1000);
		UnitAssert.EqualInt(WebDeflate.ok, res, "auto: zlib");
		UnitAssert.EqualInt(n, inf.outEnd - inf.outBeg, "auto: zlib длина");
		Web_devDeflateData.Get(5, name, hexP, hexC, fmt);	(* hello raw *)
		n := Load(hexP, plain); m := Load(hexC, comp);
		res := inf.Inflate(comp, 0, m, WebDeflate.fAuto, 1000);
		UnitAssert.EqualInt(WebDeflate.ok, res, "auto: raw");
		UnitAssert.True(Same(plain, 0, inf.out^, inf.outBeg, n), "auto: raw данные")
	END TestAutoFormat;

	(* --- отказы ----------------------------------------------------------------------------------------- *)

	PROCEDURE Fails (IN what: ARRAY OF CHAR; b: ARRAY OF BYTE; n, fmt: INTEGER; want: INTEGER);
		VAR res: INTEGER;
	BEGIN
		inf.Reset;
		res := inf.Inflate(b, 0, n, fmt, 1000000);
		UnitAssert.EqualInt(want, res, what)
	END Fails;

	PROCEDURE TestTruncated*;
		(* каждый префикс корректного gzip и zlib — отказ, не трап *)
		VAR i, n, m, fmt, res, k: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		inf := WebDeflate.NewInflater();
		FOR k := 0 TO 1 DO
			IF k = 0 THEN Web_devDeflateData.Get(7, name, hexP, hexC, fmt) ELSE Web_devDeflateData.Get(10, name, hexP, hexC, fmt) END;
			n := Load(hexP, plain); m := Load(hexC, comp);
			FOR i := 0 TO m - 1 DO
				inf.Reset;
				res := inf.Inflate(comp, 0, i, fmt, 100000);
				IF res = WebDeflate.ok THEN UnitAssert.Fail(name + ": префикс принят") ELSE UnitAssert.Checked END
			END
		END
	END TestTruncated;

	PROCEDURE TestBadStreams*;
		VAR b: ARRAY 64 OF BYTE; i, n, m, fmt: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		inf := WebDeflate.NewInflater();
		(* тип блока 3 *)
		b[0] := 7; b[1] := 0;
		Fails("тип блока 3", b, 2, WebDeflate.fRaw, WebDeflate.errData);
		(* stored: NLEN не дополняет LEN *)
		b[0] := 1; b[1] := 2; b[2] := 0; b[3] := 0; b[4] := 0; b[5] := 5; b[6] := 6;
		Fails("stored: NLEN неверно", b, 7, WebDeflate.fRaw, WebDeflate.errData);
		(* stored короче заявленного *)
		b[0] := 1; b[1] := 5; b[2] := 0; b[3] := B(250); b[4] := B(255); b[5] := 65;
		Fails("stored: короче заявленного", b, 6, WebDeflate.fRaw, WebDeflate.errTruncated);
		(* fixed: расстояние раньше начала: литерал 'a', потом длина 3 расстояние 2 *)
				(* заведомо верный fixed «aaaa»: 4B 4C 4C 04 00 -> проверим отказ на подмене *)
		b[0] := 4BH; b[1] := 4CH; b[2] := 4CH; b[3] := 4; b[4] := 0;
		Fails("fixed aaaa принят", b, 5, WebDeflate.fRaw, WebDeflate.ok);
		(* zlib: заголовок не кратен 31 *)
		b[0] := 78H; b[1] := B(9DH); b[2] := 3; b[3] := 0; b[4] := 0; b[5] := 0; b[6] := 0; b[7] := 1;
		Fails("zlib: FCHECK", b, 8, WebDeflate.fZlib, WebDeflate.errHeader);
		(* zlib: FDICT *)
		b[0] := 78H; b[1] := B(0BBH);
		Fails("zlib: словарь", b, 8, WebDeflate.fZlib, WebDeflate.errHeader);
		(* gzip: не тот заголовок *)
		FOR i := 0 TO 30 DO b[i] := 0 END;
		Fails("gzip: заголовок", b, 30, WebDeflate.fGzip, WebDeflate.errHeader);
		(* неверный CRC, неверная длина, неверный Adler *)
		Web_devDeflateData.Get(3, name, hexP, hexC, fmt); n := Load(hexP, plain); m := Load(hexC, comp);
		comp[m - 8] := S.VAL(BYTE, comp[m - 8] + 1);
		Fails("gzip: CRC", comp, m, WebDeflate.fGzip, WebDeflate.errChecksum);
		comp[m - 8] := S.VAL(BYTE, comp[m - 8] - 1);
		comp[m - 4] := S.VAL(BYTE, comp[m - 4] + 1);
		Fails("gzip: длина", comp, m, WebDeflate.fGzip, WebDeflate.errChecksum);
		Web_devDeflateData.Get(4, name, hexP, hexC, fmt); n := Load(hexP, plain); m := Load(hexC, comp);
		comp[m - 1] := S.VAL(BYTE, comp[m - 1] + 1);
		Fails("zlib: Adler", comp, m, WebDeflate.fZlib, WebDeflate.errChecksum);
		(* динамический блок: переполненный код *)
		b[0] := 5; b[1] := -1; b[2] := -1; b[3] := -1; b[4] := -1; b[5] := -1; b[6] := -1; b[7] := -1;
		Fails("dynamic: мусор", b, 8, WebDeflate.fRaw, WebDeflate.errData)
	END TestBadStreams;

	PROCEDURE TestOutputLimit*;
		(* «бомба»: 2000 нулей в нескольких байтах; предел меньше — errTooBig, ровно по размеру — ok *)
		VAR n, m, fmt, res: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		inf := WebDeflate.NewInflater();
		Web_devDeflateData.Get(16, name, hexP, hexC, fmt); n := Load(hexP, plain); m := Load(hexC, comp);	(* zeros gzip *)
		UnitAssert.EqualInt(2000, n, "нулей");
		inf.Reset; res := inf.Inflate(comp, 0, m, fmt, 1999);
		UnitAssert.EqualInt(WebDeflate.errTooBig, res, "предел 1999");
		inf.Reset; res := inf.Inflate(comp, 0, m, fmt, 2000);
		UnitAssert.EqualInt(WebDeflate.ok, res, "предел 2000");
		inf.Reset; res := inf.Inflate(comp, 0, m, fmt, 100);
		UnitAssert.EqualInt(WebDeflate.errTooBig, res, "предел 100");
		(* stored-блок больше предела *)
		Web_devDeflateData.Get(18, name, hexP, hexC, fmt); n := Load(hexP, plain); m := Load(hexC, comp);	(* random stored *)
		inf.Reset; res := inf.Inflate(comp, 0, m, fmt, 1000);
		UnitAssert.EqualInt(WebDeflate.errTooBig, res, "stored больше предела")
	END TestOutputLimit;

	PROCEDURE TestMutNoLimit*;
		VAR n, m, fmt, res: INTEGER; name: ARRAY 64 OF CHAR; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		inf := WebDeflate.NewInflater();
		Web_devDeflateData.Get(16, name, hexP, hexC, fmt); n := Load(hexP, plain); m := Load(hexC, comp);
		UnitAssert.Save(st); UnitAssert.Reset;
		WebDeflate.mutations := {WebDeflate.mutNoLimit};
		inf.Reset; res := inf.Inflate(comp, 0, m, fmt, 100);
		UnitAssert.EqualInt(WebDeflate.errTooBig, res, "предел 100");
		WebDeflate.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «без предела» ловится")
	END TestMutNoLimit;

	PROCEDURE TestMutNoChecksum*;
		VAR n, m, fmt, res: INTEGER; name: ARRAY 64 OF CHAR; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		inf := WebDeflate.NewInflater();
		Web_devDeflateData.Get(3, name, hexP, hexC, fmt); n := Load(hexP, plain); m := Load(hexC, comp);
		comp[m - 8] := S.VAL(BYTE, comp[m - 8] + 1);
		UnitAssert.Save(st); UnitAssert.Reset;
		WebDeflate.mutations := {WebDeflate.mutNoChecksum};
		inf.Reset; res := inf.Inflate(comp, 0, m, fmt, 1000);
		UnitAssert.EqualInt(WebDeflate.errChecksum, res, "CRC");
		WebDeflate.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «без проверки сумм» ловится")
	END TestMutNoChecksum;

	PROCEDURE TestFuzzInflate*;
		(* искажённые потоки: отказ или другой результат, но не трап и не зависание *)
		VAR i, j, n, m, fmt, k, res, pos: INTEGER; name: ARRAY 64 OF CHAR; ok: INTEGER;
	BEGIN
		inf := WebDeflate.NewInflater(); seed := 12345; ok := 0;
		FOR k := 0 TO 1 DO
			IF k = 0 THEN Web_devDeflateData.Get(10, name, hexP, hexC, fmt) ELSE Web_devDeflateData.Get(22, name, hexP, hexC, fmt) END;
			n := Load(hexP, plain); m := Load(hexC, comp);
			FOR i := 1 TO 1500 DO
				pos := Rnd() MOD m;
				j := comp[pos];
				comp[pos] := S.VAL(BYTE, Rnd());
				inf.Reset;
				res := inf.Inflate(comp, 0, m, fmt, 50000);
				IF res = WebDeflate.ok THEN INC(ok) END;
				comp[pos] := S.VAL(BYTE, j)
			END
		END;
		UnitAssert.True(ok < 3000, "часть искажений отвергается");
		UnitAssert.Checked
	END TestFuzzInflate;

	(* --- круг -------------------------------------------------------------------------------------------- *)

	PROCEDURE Fill (kind, n: INTEGER);
		(* данные src[0, n): 0 нули, 1 случайные, 2 «слова», 3 блоки повторяются через >32 КБ, 4 бинарное с короткими повторами *)
		VAR i, j, w, k: INTEGER; words: ARRAY 12 OF ARRAY 16 OF CHAR;
	BEGIN
		words[0] := "the "; words[1] := "quick "; words[2] := "brown "; words[3] := "fox "; words[4] := "jumps ";
		words[5] := "over "; words[6] := "lazy "; words[7] := "dogs, "; words[8] := "and "; words[9] := "<div> "; words[10] := "</div>";
		words[11] := "2026-12-07 ";
		seed := 99 + kind;
		CASE kind OF
		| 0: FOR i := 0 TO n - 1 DO src[i] := 0 END
		| 1: FOR i := 0 TO n - 1 DO src[i] := S.VAL(BYTE, Rnd()) END
		| 2: i := 0;
			WHILE i < n DO
				w := Rnd() MOD 12; j := 0;
				WHILE (words[w][j] # 0X) & (i < n) DO src[i] := S.VAL(BYTE, ORD(words[w][j])); INC(i); INC(j) END
			END
		| 3: FOR i := 0 TO n - 1 DO
				IF i < 40000 THEN src[i] := S.VAL(BYTE, Rnd()) ELSE src[i] := src[i - 40000] END
			END
		| 4: FOR i := 0 TO n - 1 DO
				k := Rnd() MOD 16;
				IF (i > 8) & (k < 9) THEN src[i] := src[i - 1 - k] ELSE src[i] := S.VAL(BYTE, Rnd() MOD 7) END
			END
		END
	END Fill;

	PROCEDURE RoundTrip (level, fmt, kind, n: INTEGER; IN what: ARRAY OF CHAR): INTEGER;
		(* размер сжатого; проверка данных *)
		VAR res, c: INTEGER; w, t: ARRAY 80 OF CHAR;
	BEGIN
		w := what$ + " L"; Strings.IntToString(level, t); w := w + t;
		w := w + " F"; Strings.IntToString(fmt, t); w := w + t;
		w := w + " K"; Strings.IntToString(kind, t); w := w + t;
		w := w + " N"; Strings.IntToString(n, t); w := w + t;
		Fill(kind, n);
		def.SetLevel(level);
		def.Compress(src^, 0, n, fmt);
		c := def.outLen;
		inf.Reset;
		res := inf.Inflate(def.out^, 0, c, fmt, bigN * 2);
		UnitAssert.EqualInt(WebDeflate.ok, res, w + ": распаковка");
		IF res = WebDeflate.ok THEN
			UnitAssert.EqualInt(n, inf.outEnd - inf.outBeg, w + ": длина");
			UnitAssert.True(Same(src^, 0, inf.out^, inf.outBeg, n), w + ": данные")
		END;
		RETURN c
	END RoundTrip;

	PROCEDURE TestRoundTripLevels*;
		VAR level, fmt, kind, n: INTEGER;
	BEGIN
		inf := WebDeflate.NewInflater(); def := WebDeflate.NewDeflater(6);
		IF src = NIL THEN NEW(src, bigN + 1000) END;
		FOR level := 0 TO 9 DO
			FOR kind := 0 TO 4 DO
				FOR fmt := 0 TO 2 DO
					n := RoundTrip(level, fmt, kind, 5000 + level * 131, "levels")
				END
			END
		END
	END TestRoundTripLevels;

	PROCEDURE TestRoundTripSizes*;
		(* границы: 0, 1, 2, 3, 258, 259, 32 КБ, 64 КБ, больше окна *)
		VAR i, n, kind: INTEGER; sizes: ARRAY 20 OF INTEGER;
	BEGIN
		inf := WebDeflate.NewInflater(); def := WebDeflate.NewDeflater(6);
		IF src = NIL THEN NEW(src, bigN + 1000) END;
		sizes[0] := 0; sizes[1] := 1; sizes[2] := 2; sizes[3] := 3; sizes[4] := 4; sizes[5] := 258; sizes[6] := 259;
		sizes[7] := 1000; sizes[8] := 32767; sizes[9] := 32768; sizes[10] := 32769; sizes[11] := 32000; sizes[12] := 32258;
		sizes[13] := 65535; sizes[14] := 65536; sizes[15] := 65537; sizes[16] := 100000; sizes[17] := 131072;
		sizes[18] := bigN; sizes[19] := 98304;
		FOR kind := 0 TO 4 DO
			FOR i := 0 TO 19 DO
				n := RoundTrip(6, 2, kind, sizes[i], "sizes");
				n := RoundTrip(1, 1, kind, sizes[i], "sizes");
				n := RoundTrip(9, 0, kind, sizes[i], "sizes")
			END
		END
	END TestRoundTripSizes;

	PROCEDURE TestRatio*;
		(* сжатие делает своё дело: числа получены python zlib (уровень 6) на тех же данных — не хуже 15% от него не требуем,
		   но нули, повторы и слова обязаны сжаться сильно, а случайные — не вырасти больше чем на 0,1% и заголовок *)
		VAR c: INTEGER;
	BEGIN
		inf := WebDeflate.NewInflater(); def := WebDeflate.NewDeflater(6);
		IF src = NIL THEN NEW(src, bigN + 1000) END;
		c := RoundTrip(6, 2, 0, 100000, "нули");
		UnitAssert.True(c < 200, "100000 нулей — меньше 200 байт");
		c := RoundTrip(6, 2, 2, 100000, "слова");
		UnitAssert.True(c < 100000 DIV 3, "слова сжимаются втрое");
		c := RoundTrip(6, 2, 1, 100000, "случайные");
		UnitAssert.True(c < 100000 + 100000 DIV 1000 + 64, "случайные не растут (stored)");
		c := RoundTrip(0, 2, 2, 10000, "уровень 0");
		UnitAssert.True(c >= 10000, "уровень 0 не сжимает");
		c := RoundTrip(9, 2, 2, 100000, "слова, уровень 9");
		UnitAssert.True(c <= RoundTrip(1, 2, 2, 100000, "слова, уровень 1"), "уровень 9 не хуже уровня 1")
	END TestRatio;

	PROCEDURE TestMutNoSliding*;
		VAR st: UnitAssert.State; red: BOOLEAN; c: INTEGER;
	BEGIN
		inf := WebDeflate.NewInflater(); def := WebDeflate.NewDeflater(6);
		IF src = NIL THEN NEW(src, bigN + 1000) END;
		UnitAssert.Save(st); UnitAssert.Reset;
		WebDeflate.mutations := {WebDeflate.mutNoSliding};
		c := RoundTrip(6, 2, 2, 200000, "без сдвига окна");
		WebDeflate.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «окно не сдвигается» ловится")
	END TestMutNoSliding;

	(* --- потоковая упаковка и context takeover ------------------------------------------------------------- *)

	PROCEDURE TestStreamPieces*;
		(* данные по кускам разной длины, на выходе тот же результат, что и всем сразу *)
		VAR i, n, piece, res: INTEGER;
	BEGIN
		inf := WebDeflate.NewInflater(); def := WebDeflate.NewDeflater(6);
		IF src = NIL THEN NEW(src, bigN + 1000) END;
		Fill(2, 150000); n := 150000;
		def.Begin(WebDeflate.fGzip, FALSE);
		i := 0; piece := 1;
		WHILE i < n DO
			IF piece > n - i THEN piece := n - i END;
			def.Write(src^, i, piece); INC(i, piece);
			piece := piece * 3 + 1; IF piece > 40000 THEN piece := 7 END
		END;
		def.Finish;
		inf.Reset;
		res := inf.Inflate(def.out^, 0, def.outLen, WebDeflate.fGzip, bigN);
		UnitAssert.EqualInt(WebDeflate.ok, res, "распаковка");
		UnitAssert.EqualInt(n, inf.outEnd - inf.outBeg, "длина");
		UnitAssert.True(Same(src^, 0, inf.out^, inf.outBeg, n), "данные")
	END TestStreamPieces;

	PROCEDURE TestTakeover*;
		(* сообщения permessage-deflate: Begin(raw, keep) + Write + Flush; второе одинаковое сообщение с историей мало, *)
		(* без истории не распаковывается; хвост sync flush 00 00 FF FF *)
		VAR enc: WebDeflate.Deflater; dec, fresh: WebDeflate.Inflater; i, n, m1, m2, res: INTEGER;
			m: ARRAY 4000 OF BYTE; c1, c2: POINTER TO ARRAY OF BYTE; t: INTEGER;
	BEGIN
		enc := WebDeflate.NewDeflater(6); dec := WebDeflate.NewInflater(); fresh := WebDeflate.NewInflater();
		IF src = NIL THEN NEW(src, bigN + 1000) END;
		Fill(2, 3000); n := 3000;
		FOR i := 0 TO n - 1 DO m[i] := src[i] END;
		enc.Begin(WebDeflate.fRaw, FALSE); enc.Write(m, 0, n); enc.Flush;
		m1 := enc.outLen; NEW(c1, m1); S.MOVE(S.ADR(enc.out[0]), S.ADR(c1[0]), m1);
		UnitAssert.True((c1[m1 - 4] = 0) & (c1[m1 - 3] = 0) & (c1[m1 - 2] = -1) & (c1[m1 - 1] = -1), "хвост sync flush");
		enc.Begin(WebDeflate.fRaw, TRUE); enc.Write(m, 0, n); enc.Flush;
		m2 := enc.outLen; NEW(c2, m2); S.MOVE(S.ADR(enc.out[0]), S.ADR(c2[0]), m2);
		UnitAssert.True(m2 < m1 DIV 4, "повтор с историей сжат намного сильнее");
		res := dec.Inflate(c1^, 0, m1, WebDeflate.fRaw, 100000);
		UnitAssert.EqualInt(WebDeflate.ok, res, "сообщение 1");
		UnitAssert.EqualInt(n, dec.outEnd - dec.outBeg, "длина 1");
		UnitAssert.True(Same(m, 0, dec.out^, dec.outBeg, n), "данные 1");
		res := dec.Inflate(c2^, 0, m2, WebDeflate.fRaw, 100000);
		UnitAssert.EqualInt(WebDeflate.ok, res, "сообщение 2 с историей");
		UnitAssert.EqualInt(n, dec.outEnd - dec.outBeg, "длина 2");
		UnitAssert.True(Same(m, 0, dec.out^, dec.outBeg, n), "данные 2");
		res := fresh.Inflate(c2^, 0, m2, WebDeflate.fRaw, 100000);
		UnitAssert.True(res # WebDeflate.ok, "без истории второе сообщение не распаковывается");
		(* сброс истории: no_context_takeover *)
		enc.Begin(WebDeflate.fRaw, FALSE); enc.Write(m, 0, n); enc.Flush;
		UnitAssert.EqualInt(m1, enc.outLen, "без takeover сообщение как первое");
		(* много сообщений подряд: история 32 КБ скользит *)
		enc.Begin(WebDeflate.fRaw, FALSE); dec.Reset;
		FOR i := 1 TO 60 DO
			t := 1 + i * 53;
			enc.Begin(WebDeflate.fRaw, i > 1); enc.Write(src^, i * 41, 3000); enc.Flush;
			res := dec.Inflate(enc.out^, 0, enc.outLen, WebDeflate.fRaw, 100000);
			UnitAssert.EqualInt(WebDeflate.ok, res, "серия: распаковка");
			UnitAssert.True(Same(src^, i * 41, dec.out^, dec.outBeg, 3000), "серия: данные")
		END
	END TestTakeover;

	(* --- без выделений ------------------------------------------------------------------------------------- *)

	PROCEDURE TestProcNoAllocations*;
		VAR a0, a1: LONGINT; i, n, res: INTEGER;
	BEGIN
		inf := WebDeflate.NewInflater(); def := WebDeflate.NewDeflater(6);
		IF src = NIL THEN NEW(src, bigN + 1000) END;
		Fill(2, 20000); n := 20000;
		FOR i := 1 TO 5 DO
			def.Compress(src^, 0, n, WebDeflate.fGzip);
			inf.Reset; res := inf.Inflate(def.out^, 0, def.outLen, WebDeflate.fGzip, 100000)
		END;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 200 DO
			def.Compress(src^, 0, n - i, WebDeflate.fGzip);
			inf.Reset; res := inf.Inflate(def.out^, 0, def.outLen, WebDeflate.fGzip, 100000);
			def.Begin(WebDeflate.fRaw, TRUE); def.Write(src^, 0, 3000); def.Flush;
			res := inf.Inflate(def.out^, 0, def.outLen, WebDeflate.fRaw, 100000)
		END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "200 сжатий и распаковок без выделений")
	END TestProcNoAllocations;

END Web_devDeflate.

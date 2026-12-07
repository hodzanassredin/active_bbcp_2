MODULE Web_devMultipart;
(** WebMultipart (ADR 0126): multipart/form-data потоком. Разбор при любом разрезе тела (граница разрезана между
	кусками), двоичные данные с неполными разделителями, имя файла без пути, пределы (файл, поле, число частей),
	отказ получателя, оборванное тело, граница из Content-Type, ноль выделений на кусок. Порчи WebMultipart.mutations
	краснеют: потеря совпавшего начала разделителя на границе кусков, потеря несовпавшего начала, пределы, путь в имени. *)

	IMPORT S := SYSTEM, Kernel, WebMultipart, UnitAssert;

	CONST
		crlf = 0DX + 0AX;
		bnd = "bo123";
		cap = 4096;
		maxParts = 8;

	TYPE
		Rec = POINTER TO RECORD (WebMultipart.Sink)
			cnt: INTEGER;				(* частей начато *)
			ends: INTEGER;
			nm, fl, ct: ARRAY maxParts OF ARRAY 64 OF SHORTCHAR;
			isF: ARRAY maxParts OF BOOLEAN;
			beg, len: ARRAY maxParts OF INTEGER;
			data: ARRAY cap OF BYTE; dn: INTEGER;
			refuse: ARRAY 16 OF SHORTCHAR;	(* имя части, которую отвергает Begin *)
			stopAfter: INTEGER				(* Data после стольких байт возвращает FALSE; -1 — нет *)
		END;

	VAR
		body: ARRAY cap OF BYTE; bl: INTEGER;
		tbeg, tlen: INTEGER;	(* где в теле лежит Tricky *)
		rec: Rec;

	PROCEDURE (r: Rec) Begin (IN p: WebMultipart.Parser): BOOLEAN;
	BEGIN
		IF r.refuse = p.name THEN RETURN FALSE END;
		IF r.cnt < maxParts THEN
			r.nm[r.cnt] := p.name$; r.fl[r.cnt] := p.file$; r.ct[r.cnt] := p.ctype$; r.isF[r.cnt] := p.isFile;
			r.beg[r.cnt] := r.dn; r.len[r.cnt] := 0
		END;
		INC(r.cnt);
		RETURN TRUE
	END Begin;

	PROCEDURE (r: Rec) Data (IN x: ARRAY OF BYTE; beg, end: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := beg TO end - 1 DO
			IF r.dn < cap THEN r.data[r.dn] := x[i]; INC(r.dn) END;
			IF (r.cnt > 0) & (r.cnt <= maxParts) THEN INC(r.len[r.cnt - 1]) END
		END;
		RETURN (r.stopAfter < 0) OR (r.dn <= r.stopAfter)
	END Data;

	PROCEDURE (r: Rec) End (): BOOLEAN;
	BEGIN
		INC(r.ends);
		RETURN TRUE
	END End;

	PROCEDURE ResetRec;
	BEGIN
		rec.cnt := 0; rec.ends := 0; rec.dn := 0; rec.refuse := ""; rec.stopAfter := -1
	END ResetRec;

	(* --- тела ---------------------------------------------------------------------------------------- *)

	PROCEDURE Add (IN s: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE s[i] # 0X DO body[bl] := S.VAL(BYTE, ORD(s[i])); INC(bl); INC(i) END
	END Add;

	PROCEDURE Tricky;
		(* данные файла: неполные разделители в разных местах, CR, LF, «--», близкие к границе строки *)
	BEGIN
		Add("x" + crlf + "--bo12" + crlf + "--b" + 0DX + 0DX + crlf + "-" + crlf + "--bo1" + "--bo123" + crlf + "-x"
			+ crlf + crlf + "--bo" + 0DX + 0AX)
	END Tricky;

	PROCEDURE Sample;
		(* три части: поле title, файл (двоичный, путь в имени), пустой файл; преамбула и эпилог *)
	BEGIN
		bl := 0;
		Add("preamble" + crlf);
		Add("--" + bnd + crlf + 'Content-Disposition: form-data; name="title"' + crlf + crlf + "hello");
		Add(crlf + "--" + bnd + crlf + 'Content-Disposition: form-data; name="up"; filename="C:\dir\a b.bin"' + crlf
			+ "Content-Type: application/octet-stream" + crlf + crlf);
		tbeg := bl; Tricky; tlen := bl - tbeg;
		Add(crlf + "--" + bnd + crlf + 'Content-Disposition: form-data; name="empty"; filename=""' + crlf + crlf);
		Add(crlf + "--" + bnd + "--" + crlf + "epilogue")
	END Sample;

	PROCEDURE Feed2 (VAR p: WebMultipart.Parser; cut: INTEGER): INTEGER;
		(* тело двумя кусками; cut <= 0 — одним *)
		VAR r: INTEGER;
	BEGIN
		IF (cut <= 0) OR (cut >= bl) THEN RETURN p.Feed(body, 0, bl, rec) END;
		r := p.Feed(body, 0, cut, rec);
		IF r = WebMultipart.more THEN r := p.Feed(body, cut, bl, rec) END;
		RETURN r
	END Feed2;

	PROCEDURE Fresh (VAR p: WebMultipart.Parser; maxFile, maxField, parts: INTEGER);
	BEGIN
		ResetRec;
		UnitAssert.True(p.Init(bnd, maxFile, maxField, parts), "граница годится")
	END Fresh;

	PROCEDURE SameBytes (k: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		(* данные части k — ровно s *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO INC(n) END;
		IF rec.len[k] # n THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO IF rec.data[rec.beg[k] + i] # S.VAL(BYTE, ORD(s[i])) THEN RETURN FALSE END END;
		RETURN TRUE
	END SameBytes;

	PROCEDURE CheckSample (IN what: ARRAY OF CHAR);
		(* результат разбора Sample, одинаковый при любом разрезе *)
	BEGIN
		UnitAssert.EqualInt(3, rec.cnt, what + ": частей");
		UnitAssert.EqualInt(3, rec.ends, what + ": концов частей");
		UnitAssert.True((rec.nm[0] = "title") & ~rec.isF[0] & (rec.fl[0] = "") & (rec.ct[0] = ""), what + ": поле");
		UnitAssert.True(SameBytes(0, "hello"), what + ": значение поля");
		UnitAssert.True((rec.nm[1] = "up") & rec.isF[1] & (rec.fl[1] = "a b.bin") & (rec.ct[1] = "application/octet-stream"),
			what + ": файл без пути, тип");
		UnitAssert.True(rec.len[2] = 0, what + ": пустой файл");
		UnitAssert.True(rec.isF[2] & (rec.nm[2] = "empty") & (rec.fl[2] = ""), what + ": пустое имя файла")
	END CheckSample;

	PROCEDURE TrickyBytes (): BOOLEAN;
		(* данные части 1 равны вставленному в тело Tricky *)
		VAR i: INTEGER;
	BEGIN
		IF rec.len[1] # tlen THEN RETURN FALSE END;
		FOR i := 0 TO tlen - 1 DO IF rec.data[rec.beg[1] + i] # body[tbeg + i] THEN RETURN FALSE END END;
		RETURN TRUE
	END TrickyBytes;

	(* --- сценарии ------------------------------------------------------------------------------------- *)

	PROCEDURE WholeScenario;
		VAR p: WebMultipart.Parser;
	BEGIN
		Sample;
		Fresh(p, 1000, 100, 8);
		UnitAssert.EqualInt(WebMultipart.done, Feed2(p, 0), "целиком — done");
		CheckSample("целиком");
		UnitAssert.True(p.Complete(), "тело полно");
		UnitAssert.True(TrickyBytes(), "двоичные данные с неполными разделителями целы")
	END WholeScenario;

	PROCEDURE SplitScenario;
		(* любой разрез на два куска и побайтово: тот же результат *)
		VAR p: WebMultipart.Parser; cut, i, r: INTEGER; ok: BOOLEAN;
	BEGIN
		Sample;
		ok := TRUE;
		FOR cut := 1 TO bl - 1 DO
			Fresh(p, 1000, 100, 8);
			r := Feed2(p, cut);
			IF (r # WebMultipart.done) OR (rec.cnt # 3) OR (rec.ends # 3) OR ~SameBytes(0, "hello") OR ~TrickyBytes()
					OR (rec.len[2] # 0) THEN ok := FALSE END
		END;
		UnitAssert.True(ok, "разрез на любом байте не меняет результат");
		Fresh(p, 1000, 100, 8);
		r := WebMultipart.more; i := 0;
		WHILE (i < bl) & (r = WebMultipart.more) DO r := p.Feed(body, i, i + 1, rec); INC(i) END;
		UnitAssert.EqualInt(WebMultipart.done, r, "побайтово — done");
		CheckSample("побайтово");
		UnitAssert.True(TrickyBytes(), "побайтово: двоичные данные целы")
	END SplitScenario;

	PROCEDURE LimitScenario;
		VAR p: WebMultipart.Parser;
	BEGIN
		Sample;
		Fresh(p, 1000, 5, 8);
		UnitAssert.EqualInt(WebMultipart.done, Feed2(p, 0), "поле ровно в предел — верно");
		Fresh(p, 1000, 4, 8);
		UnitAssert.EqualInt(WebMultipart.error, Feed2(p, 0), "поле на байт больше предела");
		UnitAssert.EqualInt(413, p.status, "поле: 413");
		Fresh(p, 1000, 100, 2);
		UnitAssert.EqualInt(WebMultipart.error, Feed2(p, 0), "частей больше предела");
		UnitAssert.EqualInt(413, p.status, "части: 413");
		Fresh(p, tlen - 1, 100, 8);
		UnitAssert.EqualInt(WebMultipart.error, Feed2(p, 0), "файл больше предела");
		UnitAssert.EqualInt(413, p.status, "файл: 413");
		UnitAssert.EqualInt(WebMultipart.error, p.Feed(body, 0, 1, rec), "после ошибки — error");
		Fresh(p, tlen, 100, 8);
		UnitAssert.EqualInt(WebMultipart.done, Feed2(p, 0), "файл ровно в предел — верно")
	END LimitScenario;

	PROCEDURE PathScenario;
		VAR p: WebMultipart.Parser;
	BEGIN
		Sample;
		Fresh(p, 1000, 100, 8);
		UnitAssert.EqualInt(WebMultipart.done, Feed2(p, 0), "разбор");
		UnitAssert.True(rec.fl[1] = "a b.bin", "путь в имени файла отрезан")
	END PathScenario;

	PROCEDURE FlushScenario;
		(* только несовпавшие начала разделителей: данные целы *)
		VAR p: WebMultipart.Parser;
	BEGIN
		bl := 0;
		Add("--" + bnd + crlf + 'Content-Disposition: form-data; name="f"; filename="x"' + crlf + crlf);
		Add(crlf + "--bo12" + crlf + "--b" + crlf + "-" + crlf + "--bo1" + crlf);
		Add(crlf + "--" + bnd + "--");
		Fresh(p, 1000, 100, 8);
		UnitAssert.EqualInt(WebMultipart.done, Feed2(p, 0), "разбор");
		UnitAssert.EqualInt(1, rec.cnt, "одна часть");
		UnitAssert.True(SameBytes(0, crlf + "--bo12" + crlf + "--b" + crlf + "-" + crlf + "--bo1" + crlf), "данные целы")
	END FlushScenario;

	PROCEDURE ErrorsScenario;
		VAR p: WebMultipart.Parser;
	BEGIN
		(* без name *)
		bl := 0; Add("--" + bnd + crlf + 'Content-Disposition: form-data; filename="x"' + crlf + crlf + "v" + crlf + "--" + bnd + "--");
		Fresh(p, 1000, 100, 8);
		UnitAssert.EqualInt(WebMultipart.error, Feed2(p, 0), "часть без name"); UnitAssert.EqualInt(400, p.status, "без name: 400");
		(* нет заголовка части *)
		bl := 0; Add("--" + bnd + crlf + crlf + "v" + crlf + "--" + bnd + "--");
		Fresh(p, 1000, 100, 8);
		UnitAssert.EqualInt(WebMultipart.error, Feed2(p, 0), "часть без заголовка"); UnitAssert.EqualInt(400, p.status, "без заголовка: 400");
		(* после границы мусор *)
		bl := 0; Add("--" + bnd + "x");
		Fresh(p, 1000, 100, 8);
		UnitAssert.EqualInt(WebMultipart.error, Feed2(p, 0), "мусор после границы"); UnitAssert.EqualInt(400, p.status, "мусор: 400");
		(* оборванное тело *)
		bl := 0; Add("--" + bnd + crlf + 'Content-Disposition: form-data; name="a"' + crlf + crlf + "val");
		Fresh(p, 1000, 100, 8);
		UnitAssert.EqualInt(WebMultipart.more, Feed2(p, 0), "оборванное тело — ещё ждёт");
		UnitAssert.True(~p.Complete(), "оборванное тело не полно");
		(* отказ получателя *)
		Sample;
		Fresh(p, 1000, 100, 8); rec.refuse := "up";
		UnitAssert.EqualInt(WebMultipart.error, Feed2(p, 0), "Begin отверг"); UnitAssert.EqualInt(422, p.status, "отказ: 422");
		Fresh(p, 1000, 100, 8); rec.stopAfter := 6;
		UnitAssert.EqualInt(WebMultipart.error, Feed2(p, 0), "Data остановил"); UnitAssert.EqualInt(422, p.status, "остановка: 422");
		(* длинный заголовок части *)
		bl := 0; Add("--" + bnd + crlf + 'Content-Disposition: form-data; name="a"' + crlf);
		FOR bl := bl TO bl + 1100 DO body[bl] := 97 END;
		Fresh(p, 1000, 100, 8);
		UnitAssert.EqualInt(WebMultipart.error, Feed2(p, 0), "заголовок части длиннее предела"); UnitAssert.EqualInt(400, p.status, "длинный заголовок: 400")
	END ErrorsScenario;

	PROCEDURE Hdr (IN s: ARRAY OF SHORTCHAR; OUT b: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR x: ARRAY 256 OF BYTE; n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO x[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		RETURN WebMultipart.Boundary(x, 0, n, b)
	END Hdr;

	PROCEDURE BoundaryScenario;
		VAR b: ARRAY 100 OF SHORTCHAR; long: ARRAY 200 OF SHORTCHAR; i: INTEGER;
	BEGIN
		UnitAssert.True(Hdr("multipart/form-data; boundary=abc123", b) & (b = "abc123"), "без кавычек");
		UnitAssert.True(Hdr("Multipart/Form-Data;Boundary=----WebKit-1", b) & (b = "----WebKit-1"), "регистр и без пробела");
		UnitAssert.True(Hdr('multipart/form-data; charset=utf-8; boundary="a b:c"; x=y', b) & (b = "a b:c"), "в кавычках, другие параметры");
		UnitAssert.True(Hdr("multipart/form-data; boundary=ab; x=y", b) & (b = "ab"), "до «;»");
		UnitAssert.True(~Hdr("application/json; boundary=ab", b), "не multipart");
		UnitAssert.True(~Hdr("multipart/form-data", b), "нет границы");
		UnitAssert.True(~Hdr("multipart/form-data; boundary=", b), "пустая граница");
		UnitAssert.True(~Hdr('multipart/form-data; boundary=""', b), "пустая граница в кавычках");
		UnitAssert.True(~Hdr('multipart/form-data; boundary="abc', b), "кавычка не закрыта");
		UnitAssert.True(~Hdr("multipart/form-data; boundary=a<b", b), "знак вне набора");
		long := "multipart/form-data; boundary=";
		FOR i := 30 TO 30 + 70 DO long[i] := "a" END; long[30 + 71] := 0X;
		UnitAssert.True(~Hdr(long, b), "граница длиннее 70");
		long[30 + 70] := 0X;
		UnitAssert.True(Hdr(long, b), "граница в 70 знаков")
	END BoundaryScenario;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		(* сценарий при порче m обязан дать провал *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebMultipart.mutations := {m};
		sc;
		WebMultipart.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	(* --- тесты ------------------------------------------------------------------------------------------ *)

	PROCEDURE Setup*;
	BEGIN
		WebMultipart.mutations := {};
		IF rec = NIL THEN NEW(rec) END;
		ResetRec
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		WebMultipart.mutations := {}
	END Teardown;

	PROCEDURE TestWhole*;
	BEGIN WholeScenario
	END TestWhole;

	PROCEDURE TestSplitEverywhere*;
	BEGIN SplitScenario
	END TestSplitEverywhere;

	PROCEDURE TestLimits*;
	BEGIN LimitScenario
	END TestLimits;

	PROCEDURE TestPathStripped*;
	BEGIN PathScenario
	END TestPathStripped;

	PROCEDURE TestPartialDelimiterIsData*;
	BEGIN FlushScenario
	END TestPartialDelimiterIsData;

	PROCEDURE TestErrors*;
	BEGIN ErrorsScenario
	END TestErrors;

	PROCEDURE TestBoundaryHeader*;
	BEGIN BoundaryScenario
	END TestBoundaryHeader;

	PROCEDURE TestNoAllocations*;
		(* ноль выделений на кусок: те же тела снова и снова, после прогрева *)
		VAR p: WebMultipart.Parser; a0, a1: LONGINT; i, r: INTEGER;
	BEGIN
		Sample;
		FOR i := 1 TO 20 DO Fresh(p, 1000, 100, 8); r := Feed2(p, i) END;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 400 DO Fresh(p, 1000, 100, 8); r := Feed2(p, 1 + i MOD (bl - 1)) END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, a1 - a0, "ноль выделений на кусок");
		UnitAssert.EqualInt(WebMultipart.done, r, "последний разбор верен")
	END TestNoAllocations;

	(* --- порчи ---------------------------------------------------------------------------------------- *)

	PROCEDURE TestMutNoCarry*;
	BEGIN UnitAssert.True(Red(WebMultipart.mutNoCarry, SplitScenario), "потеря начала разделителя на границе кусков ловится")
	END TestMutNoCarry;

	PROCEDURE TestMutNoFlush*;
	BEGIN UnitAssert.True(Red(WebMultipart.mutNoFlush, FlushScenario), "потеря несовпавшего начала ловится")
	END TestMutNoFlush;

	PROCEDURE TestMutNoLimit*;
	BEGIN UnitAssert.True(Red(WebMultipart.mutNoLimit, LimitScenario), "непроверка пределов ловится")
	END TestMutNoLimit;

	PROCEDURE TestMutKeepPath*;
	BEGIN UnitAssert.True(Red(WebMultipart.mutKeepPath, PathScenario), "путь в имени файла ловится")
	END TestMutKeepPath;

END Web_devMultipart.

MODULE Web_devQpack;
(** WebQpack (RFC 9204) без динамической таблицы: кодирование строк статической таблицей и литералами с побайтовой
	проверкой, декодирование блока с Huffman (пример RFC 7541, C.4.1: www.example.com), круг «кодировщик → декодер»,
	отказ при ссылках на динамическую таблицу и Required Insert Count не 0. *)

	IMPORT S := SYSTEM, WebQpack, WebHpack, UnitAssert;

	VAR
		b: ARRAY 512 OF BYTE;
		pos: INTEGER;
		f: WebHpack.Fields;

	PROCEDURE Start;
	BEGIN
		pos := 0;
		UnitAssert.True(WebQpack.Prefix(b, pos), "префикс");
		f.Init(4096)
	END Start;

	PROCEDURE Byte (i, v: INTEGER; IN what: ARRAY OF CHAR);
	BEGIN
		UnitAssert.EqualInt(v, b[i] MOD 256, what)
	END Byte;

	PROCEDURE TestStaticIndexed*;
	BEGIN
		Start;
		UnitAssert.True(WebQpack.Encode(b, pos, ":path", "/"), "кодирование");
		UnitAssert.EqualInt(3, pos, "длина");
		Byte(0, 0, "RIC"); Byte(1, 0, "Delta Base"); Byte(2, 0C1H, ":path / — индекс 1")
	END TestStaticIndexed;

	PROCEDURE TestSeveralIndexed*;
	BEGIN
		Start;
		UnitAssert.True(WebQpack.Encode(b, pos, ":method", "GET"), "GET");
		UnitAssert.True(WebQpack.Encode(b, pos, ":scheme", "https"), "https");
		UnitAssert.True(WebQpack.Encode(b, pos, ":status", "200"), "200");
		UnitAssert.EqualInt(5, pos, "длина");
		Byte(2, 0D1H, ":method GET — индекс 17");
		Byte(3, 0D7H, ":scheme https — индекс 23");
		Byte(4, 0D9H, ":status 200 — индекс 25")
	END TestSeveralIndexed;

	PROCEDURE TestNameReference*;
		VAR n, v: ARRAY 64 OF SHORTCHAR;
	BEGIN
		(* content-type есть в таблице (индекс 44, 45...), значение своё: литерал с именем по индексу *)
		Start;
		UnitAssert.True(WebQpack.Encode(b, pos, "content-type", "text/x-demo"), "кодирование");
		Byte(2, 050H + 0FH, "01 N=0 T=1, индекс не умещается в 4 бита: первые 4 бита единицы");
		pos := 0;
		UnitAssert.True(WebQpack.Prefix(b, pos), "префикс");
		UnitAssert.True(WebQpack.Encode(b, pos, "content-type", "text/x-demo"), "ещё раз");
		UnitAssert.EqualInt(WebQpack.ok, WebQpack.Decode(b, 0, pos, f), "декодирование");
		UnitAssert.EqualInt(1, f.n, "одно поле");
		f.Get(0, n, v);
		UnitAssert.True(n = "content-type", "имя");
		UnitAssert.True(v = "text/x-demo", "значение")
	END TestNameReference;

	PROCEDURE TestLiteralName*;
		VAR n, v: ARRAY 64 OF SHORTCHAR;
	BEGIN
		Start;
		UnitAssert.True(WebQpack.Encode(b, pos, "x-demo-header", "some value"), "кодирование");
		UnitAssert.EqualInt(WebQpack.ok, WebQpack.Decode(b, 0, pos, f), "декодирование");
		f.Get(0, n, v);
		UnitAssert.True(n = "x-demo-header", "имя");
		UnitAssert.True(v = "some value", "значение")
	END TestLiteralName;

	PROCEDURE TestRoundTrip*;
		VAR n, v: ARRAY 64 OF SHORTCHAR; i: INTEGER;
	BEGIN
		Start;
		UnitAssert.True(WebQpack.Encode(b, pos, ":status", "404"), "404");
		UnitAssert.True(WebQpack.Encode(b, pos, "content-length", "12345"), "content-length");
		UnitAssert.True(WebQpack.Encode(b, pos, "server", "agent"), "server");
		UnitAssert.True(WebQpack.Encode(b, pos, "x-a", ""), "пустое значение");
		UnitAssert.True(WebQpack.Encode(b, pos, "cache-control", "no-cache"), "cache-control no-cache (в таблице целиком)");
		UnitAssert.EqualInt(WebQpack.ok, WebQpack.Decode(b, 0, pos, f), "декодирование");
		UnitAssert.EqualInt(5, f.n, "полей");
		f.Get(0, n, v); UnitAssert.True((n = ":status") & (v = "404"), "поле 0");
		f.Get(1, n, v); UnitAssert.True((n = "content-length") & (v = "12345"), "поле 1");
		f.Get(2, n, v); UnitAssert.True((n = "server") & (v = "agent"), "поле 2");
		f.Get(3, n, v); UnitAssert.True((n = "x-a") & (v = ""), "поле 3");
		f.Get(4, n, v); UnitAssert.True((n = "cache-control") & (v = "no-cache"), "поле 4");
		i := 0
	END TestRoundTrip;

	PROCEDURE SetB (VAR x: ARRAY OF BYTE; at: INTEGER; v: INTEGER);
	BEGIN
		x[at] := S.VAL(BYTE, SHORT(v))
	END SetB;

	PROCEDURE TestHuffmanValue*;
		(* :authority = www.example.com: значение по Huffman (RFC 7541, C.4.1), имя — индекс 0 *)
		VAR n, v: ARRAY 64 OF SHORTCHAR;
	BEGIN
		f.Init(4096);
		SetB(b, 0, 0); SetB(b, 1, 0);
		SetB(b, 2, 050H);
		SetB(b, 3, 08CH);
		SetB(b, 4, 0F1H); SetB(b, 5, 0E3H); SetB(b, 6, 0C2H); SetB(b, 7, 0E5H); SetB(b, 8, 0F2H); SetB(b, 9, 03AH);
		SetB(b, 10, 06BH); SetB(b, 11, 0A0H); SetB(b, 12, 0ABH); SetB(b, 13, 090H); SetB(b, 14, 0F4H); SetB(b, 15, 0FFH);
		UnitAssert.EqualInt(WebQpack.ok, WebQpack.Decode(b, 0, 16, f), "декодирование");
		UnitAssert.EqualInt(1, f.n, "поле");
		f.Get(0, n, v);
		UnitAssert.True(n = ":authority", "имя");
		UnitAssert.True(v = "www.example.com", "значение")
	END TestHuffmanValue;

	PROCEDURE TestHuffmanName*;
		(* литеральное имя по Huffman: «custom-key» (RFC 7541, C.4.2) значение «custom-value» без Huffman *)
		VAR n, v: ARRAY 64 OF SHORTCHAR; i: INTEGER; cv: ARRAY 16 OF CHAR;
	BEGIN
		f.Init(4096); cv := "custom-value";
		SetB(b, 0, 0); SetB(b, 1, 0);
		SetB(b, 2, 02FH); SetB(b, 3, 1);			(* 001 0 H=1, длина 7 + 1 = 8 *)
		SetB(b, 4, 025H); SetB(b, 5, 0A8H); SetB(b, 6, 049H); SetB(b, 7, 0E9H); SetB(b, 8, 05BH); SetB(b, 9, 0A9H);
		SetB(b, 10, 07DH); SetB(b, 11, 07FH);
		SetB(b, 12, 12);
		FOR i := 0 TO 11 DO SetB(b, 13 + i, ORD(cv[i])) END;
		UnitAssert.EqualInt(WebQpack.ok, WebQpack.Decode(b, 0, 25, f), "декодирование");
		f.Get(0, n, v);
		UnitAssert.True(n = "custom-key", "имя");
		UnitAssert.True(v = "custom-value", "значение")
	END TestHuffmanName;

	PROCEDURE Bad (len: INTEGER; IN what: ARRAY OF CHAR);
	BEGIN
		f.Init(4096);
		UnitAssert.EqualInt(WebQpack.malformed, WebQpack.Decode(b, 0, len, f), what)
	END Bad;

	PROCEDURE TestRejectDynamic*;
	BEGIN
		SetB(b, 0, 1); SetB(b, 1, 0);
		Bad(2, "Required Insert Count 1");
		SetB(b, 0, 0); SetB(b, 1, 0); SetB(b, 2, 080H);
		Bad(3, "индексированная ссылка на динамическую таблицу");
		SetB(b, 2, 010H);
		Bad(3, "индекс после базы");
		SetB(b, 2, 040H); SetB(b, 3, 0);
		Bad(4, "имя по индексу динамической таблицы");
		SetB(b, 2, 000H); SetB(b, 3, 0);
		Bad(4, "имя после базы");
		SetB(b, 2, 0FFH); SetB(b, 3, 0FFH);
		Bad(4, "индекс вне статической таблицы");
		SetB(b, 2, 0C1H);
		f.Init(4096);
		UnitAssert.EqualInt(WebQpack.ok, WebQpack.Decode(b, 0, 3, f), "контроль: :path / проходит")
	END TestRejectDynamic;

	PROCEDURE TestTruncated*;
	BEGIN
		SetB(b, 0, 0); SetB(b, 1, 0); SetB(b, 2, 051H); SetB(b, 3, 5);
		SetB(b, 4, ORD("a"));
		Bad(5, "значение короче объявленной длины");
		Bad(1, "блок без Delta Base")
	END TestTruncated;

BEGIN
	f.Init(4096)
END Web_devQpack.

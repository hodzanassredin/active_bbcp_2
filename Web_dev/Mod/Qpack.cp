MODULE Web_devQpack;
(** WebQpack (RFC 9204) без динамической таблицы: кодирование строк статической таблицей и литералами с побайтовой
	проверкой, декодирование блока с Huffman (пример RFC 7541, C.4.1: www.example.com), круг «кодировщик → декодер»,
	отказ при ссылках на динамическую таблицу и Required Insert Count не 0. Динамическая таблица (Dec, Enc, ADR 0139): примеры
	RFC 9204, приложение B.2–B.3 (байты потоков кодировщика и декодировщика), блокированный блок, побайтовая подача инструкций,
	ошибки потоков кодировщика и декодировщика, запрет вытеснения записи, на которую ссылается неподтверждённый блок. Кодировщик
	(ADR 0182): Huffman в строках блока и вставок, индексы после базы, ссылки на имя динамической таблицы (во вставке и в строке
	блока), ссылка на подтверждённую запись вместо неподтверждённой, без ссылок на неподтверждённое при пределе собеседника 0;
	замер байтов на 100 одинаковых запросов и ответов. *)

	IMPORT S := SYSTEM, WebQpack, WebHpack, Console, Strings, UnitAssert;

	VAR
		b: ARRAY 512 OF BYTE;
		pos: INTEGER;
		f: WebHpack.Fields;
		dec: WebQpack.Dec;
		enc: WebQpack.Enc;
		x: ARRAY 4096 OF BYTE;
		enc2: WebQpack.Enc; dec2: WebQpack.Dec;		(* второе направление (ответы) в замере *)
		streamBytes: INTEGER;							(* байты потоков кодировщика в замере *)
		long: ARRAY 171 OF SHORTCHAR;					(* значение, которое не помещается в таблицу 200 *)
		ex: WebQpack.Enc; small: ARRAY 8 OF BYTE; fieldOk: BOOLEAN;	(* предусловия FieldB и Feed *)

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


	(* --- динамическая таблица --- *)

	PROCEDURE Hex (IN h: ARRAY OF SHORTCHAR; VAR out: ARRAY OF BYTE): INTEGER;
		VAR i, n, d, v: INTEGER; c: SHORTCHAR;
	BEGIN
		i := 0; n := 0; v := 0; d := 0;
		WHILE h[i] # 0X DO
			c := h[i]; INC(i);
			IF (c >= "0") & (c <= "9") THEN v := v * 16 + ORD(c) - 48; INC(d)
			ELSIF (c >= "a") & (c <= "f") THEN v := v * 16 + ORD(c) - 87; INC(d) END;
			IF d = 2 THEN out[n] := S.VAL(BYTE, v); INC(n); v := 0; d := 0 END
		END;
		RETURN n
	END Hex;

	PROCEDURE FieldIs (i: INTEGER; IN name, val: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
	BEGIN
		UnitAssert.True((i >= 0) & (i < f.n) & f.Is(i, name) & f.ValueIs(i, val), what)
	END FieldIs;

	PROCEDURE TestRfcB2*;
		(* RFC 9204, B.2: ёмкость 220, две вставки по имени статической таблицы, блок с индексами после базы *)
		VAR n: INTEGER;
	BEGIN
		dec.Init(220, 16); f.Init(4096);
		n := Hex("3fbd01 c00f7777772e6578616d706c652e636f6d c10c2f73616d706c652f70617468", x);
		UnitAssert.EqualInt(WebQpack.ok, dec.Feed(x, 0, n), "поток кодировщика B.2");
		UnitAssert.EqualInt(2, dec.Inserted(), "две вставки");
		UnitAssert.EqualInt(1, dec.outLen, "одна инструкция декодировщика");
		UnitAssert.EqualInt(2, dec.out[0] MOD 256, "Insert Count Increment 2");
		dec.Sent(dec.outLen);
		n := Hex("03811011", x);
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(x, 0, n, 4, f), "блок B.2");
		UnitAssert.EqualInt(2, f.n, "два поля");
		FieldIs(0, ":authority", "www.example.com", "поле 0");
		FieldIs(1, ":path", "/sample/path", "поле 1");
		UnitAssert.EqualInt(1, dec.outLen, "подтверждение блока");
		UnitAssert.EqualInt(84H, dec.out[0] MOD 256, "Section Acknowledgment потока 4");
		dec.Sent(dec.outLen);
		(* B.3: вставка с литеральным именем *)
		n := Hex("4a637573746f6d2d6b65790c637573746f6d2d76616c7565", x);
		UnitAssert.EqualInt(WebQpack.ok, dec.Feed(x, 0, n), "поток кодировщика B.3");
		UnitAssert.EqualInt(3, dec.Inserted(), "третья вставка");
		UnitAssert.EqualInt(1, dec.outLen, "приращение");
		UnitAssert.EqualInt(1, dec.out[0] MOD 256, "Insert Count Increment 1");
		UnitAssert.EqualInt(160, dec.Size(), "размер таблицы B.3 (57 + 49 + 54)")
	END TestRfcB2;

	PROCEDURE TestBlocked*;
		VAR n, m: INTEGER;
	BEGIN
		dec.Init(220, 16); f.Init(4096);
		n := Hex("3fbd01 c00f7777772e6578616d706c652e636f6d c10c2f73616d706c652f70617468", x);
		m := Hex("03811011", b);
		UnitAssert.EqualInt(WebQpack.blocked, dec.Decode(b, 0, m, 4, f), "вставок ещё нет: блок ждёт");
		UnitAssert.EqualInt(0, f.n, "поля не тронуты");
		UnitAssert.EqualInt(0, dec.outLen, "подтверждения нет");
		UnitAssert.EqualInt(WebQpack.ok, dec.Feed(x, 0, 5), "часть инструкций");
		UnitAssert.EqualInt(WebQpack.blocked, dec.Decode(b, 0, m, 4, f), "вставка не дочитана: ещё ждёт");
		UnitAssert.EqualInt(WebQpack.ok, dec.Feed(x, 5, n - 5), "остаток");
		dec.Sent(dec.outLen);
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, m, 4, f), "дождался");
		FieldIs(1, ":path", "/sample/path", "поле после ожидания")
	END TestBlocked;

	PROCEDURE TestByteByByte*;
		VAR n, i, r: INTEGER;
	BEGIN
		dec.Init(220, 16);
		n := Hex("3fbd01 c00f7777772e6578616d706c652e636f6d c10c2f73616d706c652f70617468 4a637573746f6d2d6b65790c637573746f6d2d76616c7565", x);
		FOR i := 0 TO n - 1 DO
			r := dec.Feed(x, i, 1);
			IF r # WebQpack.ok THEN UnitAssert.EqualInt(WebQpack.ok, r, "байт") END
		END;
		UnitAssert.EqualInt(3, dec.Inserted(), "три вставки по байту");
		UnitAssert.EqualInt(160, dec.Size(), "размер")
	END TestByteByByte;

	PROCEDURE BadEnc (IN h: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR n: INTEGER;
	BEGIN
		dec.Init(220, 16);
		n := Hex(h, x);
		UnitAssert.EqualInt(WebQpack.malformed, dec.Feed(x, 0, n), what)
	END BadEnc;

	PROCEDURE TestEncoderStreamErrors*;
		VAR n: INTEGER;
	BEGIN
		BadEnc("3fbe01", "ёмкость 221 больше нашей 220");
		BadEnc("00", "дубликат при пустой таблице");
		BadEnc("3fbd01 80", "вставка по имени динамической таблицы, которой нет");
		BadEnc("3fbd01 ff63", "индекс статической таблицы 99 и больше");
		BadEnc("21 c0 0f7777772e6578616d706c652e636f6d", "запись больше ёмкости 1");
		dec.Init(4096, 16);
		n := Hex("20", x);
		UnitAssert.EqualInt(WebQpack.ok, dec.Feed(x, 0, n), "ёмкость 0 (Chromium) принимается");
		dec.Init(0, 0);
		UnitAssert.EqualInt(WebQpack.ok, dec.Feed(x, 0, n), "ёмкость 0 при нашей 0");
		n := Hex("21", x);
		UnitAssert.EqualInt(WebQpack.malformed, dec.Feed(x, 0, n), "ёмкость 1 при нашей 0")
	END TestEncoderStreamErrors;

	PROCEDURE TestDecodeErrors*;
		VAR n, m: INTEGER;
	BEGIN
		dec.Init(220, 16); f.Init(4096);
		n := Hex("3fbd01 c00f7777772e6578616d706c652e636f6d", x);
		UnitAssert.EqualInt(WebQpack.ok, dec.Feed(x, 0, n), "одна вставка");
		m := Hex("0e00", b);
		UnitAssert.EqualInt(WebQpack.malformed, dec.Decode(b, 0, m, 0, f), "RIC больше полного круга");
		m := Hex("020010", b);
		UnitAssert.EqualInt(WebQpack.malformed, dec.Decode(b, 0, m, 0, f), "индекс после базы не меньше RIC");
		m := Hex("020081", b);
		UnitAssert.EqualInt(WebQpack.malformed, dec.Decode(b, 0, m, 0, f), "относительный индекс за пределом");
		m := Hex("028180", b);
		UnitAssert.EqualInt(WebQpack.malformed, dec.Decode(b, 0, m, 0, f), "база отрицательна");
		m := Hex("020080", b);
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, m, 0, f), "контроль: индекс 0 при базе 1");
		FieldIs(0, ":authority", "www.example.com", "поле контроля")
	END TestDecodeErrors;

	PROCEDURE PumpX (VAR e: WebQpack.Enc; VAR d: WebQpack.Dec);
		(* инструкции кодировщика — декодеру, инструкции декодировщика — кодировщику *)
	BEGIN
		IF e.outLen > 0 THEN
			INC(streamBytes, e.outLen);
			UnitAssert.EqualInt(WebQpack.ok, d.Feed(e.out, 0, e.outLen), "поток кодировщика");
			e.Sent(e.outLen)
		END;
		IF d.outLen > 0 THEN
			UnitAssert.EqualInt(WebQpack.ok, e.Feed(d.out, 0, d.outLen), "поток декодировщика");
			d.Sent(d.outLen)
		END
	END PumpX;

	PROCEDURE Pump;
	BEGIN
		PumpX(enc, dec)
	END Pump;

	PROCEDURE Section (sid: INTEGER; IN v: ARRAY OF SHORTCHAR; OUT len: INTEGER);
	BEGIN
		enc.Begin;
		UnitAssert.True(enc.Field(":status", "200"), "статус");
		UnitAssert.True(enc.Field("x-custom", v), "поле");
		UnitAssert.True(enc.Field("server", "bb"), "server");
		pos := 0;
		UnitAssert.True(enc.End(sid, b, pos), "конец блока");
		len := pos
	END Section;

	PROCEDURE TestRoundTripDynamic*;
		VAR l1, l2, ins: INTEGER;
	BEGIN
		enc.Init; dec.Init(4096, 16); f.Init(4096);
		enc.SetPeer(4096, 16);
		Section(0, "abcdefghij", l1);
		UnitAssert.True(enc.outLen > 0, "вставки в поток кодировщика");
		UnitAssert.True(b[0] # 0, "блок ссылается на таблицу: RIC не 0");
		Pump;
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, l1, 0, f), "первый блок");
		FieldIs(1, "x-custom", "abcdefghij", "поле первого блока");
		FieldIs(2, "server", "bb", "server первого блока");
		Pump;
		UnitAssert.EqualInt(dec.Inserted(), enc.Known(), "кодировщик знает о всех вставках");
		ins := enc.Inserted();
		Section(4, "abcdefghij", l2);
		UnitAssert.EqualInt(0, enc.outLen, "второй раз без вставок");
		UnitAssert.EqualInt(ins, enc.Inserted(), "таблица та же");
		UnitAssert.True(l2 <= l1, "второй блок не длиннее");
		UnitAssert.True(l1 < 12, "поля — индексами, без литералов");
		f.Clear;
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, l2, 4, f), "второй блок");
		FieldIs(1, "x-custom", "abcdefghij", "поле второго блока");
		Pump
	END TestRoundTripDynamic;

	PROCEDURE TestNoBlockingWhenPeerForbids*;
		VAR l1: INTEGER;
	BEGIN
		enc.Init; dec.Init(4096, 0); f.Init(4096);
		enc.SetPeer(4096, 0);
		Section(0, "abcdefghij", l1);
		UnitAssert.EqualInt(0, b[0] MOD 256, "без подтверждения ссылок нет: RIC 0");
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, l1, 0, f), "блок без ожидания");
		Pump;
		f.Clear;
		Section(4, "abcdefghij", l1);
		UnitAssert.True(b[0] # 0, "после подтверждения — ссылки");
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, l1, 4, f), "второй блок");
		FieldIs(1, "x-custom", "abcdefghij", "поле")
	END TestNoBlockingWhenPeerForbids;

	PROCEDURE TestEvictionGuard*;
		(* ёмкость 100: запись ~60 байт; вторая вытеснила бы первую, на которую ссылается неподтверждённый блок *)
		VAR l1, ins, n: INTEGER;
	BEGIN
		enc.Init; dec.Init(100, 16); f.Init(4096);
		enc.SetPeer(100, 16);
		enc.Begin; UnitAssert.True(enc.Field("x-a", "aaaaaaaaaaaaaaaaaaaa"), "a"); pos := 0; UnitAssert.True(enc.End(0, b, pos), "блок a");
		ins := enc.Inserted();
		UnitAssert.EqualInt(1, ins, "одна вставка");
		enc.Begin; UnitAssert.True(enc.Field("x-b", "bbbbbbbbbbbbbbbbbbbb"), "b"); pos := 0; UnitAssert.True(enc.End(4, b, pos), "блок b");
		UnitAssert.EqualInt(1, enc.Inserted(), "вытеснить нельзя: вставки нет, литерал");
		Pump;
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, pos, 4, f), "блок b литералом");
		Pump;
		(* блок a ещё не подтверждён (его не декодировали): запись a держится *)
		enc.Begin; UnitAssert.True(enc.Field("x-b", "bbbbbbbbbbbbbbbbbbbb"), "b2"); pos := 0; UnitAssert.True(enc.End(8, b, pos), "блок b2");
		UnitAssert.EqualInt(1, enc.Inserted(), "всё ещё нельзя");
		n := Hex("40", x);
		UnitAssert.EqualInt(WebQpack.ok, enc.Feed(x, 0, n), "отмена потока 0");
		enc.Begin; UnitAssert.True(enc.Field("x-b", "bbbbbbbbbbbbbbbbbbbb"), "b3"); pos := 0; UnitAssert.True(enc.End(12, b, pos), "блок b3");
		UnitAssert.EqualInt(2, enc.Inserted(), "поток a отменён: запись вытеснена, b вставлена")
	END TestEvictionGuard;

	PROCEDURE TestDecoderStreamErrors*;
		VAR n: INTEGER;
	BEGIN
		enc.Init; enc.SetPeer(4096, 16);
		n := Hex("00", x);
		UnitAssert.EqualInt(WebQpack.malformed, enc.Feed(x, 0, n), "приращение 0");
		enc.Init; enc.SetPeer(4096, 16);
		n := Hex("01", x);
		UnitAssert.EqualInt(WebQpack.malformed, enc.Feed(x, 0, n), "приращение больше числа вставок");
		enc.Init; enc.SetPeer(4096, 16);
		n := Hex("84", x);
		UnitAssert.EqualInt(WebQpack.malformed, enc.Feed(x, 0, n), "подтверждение блока, которого не было");
		enc.Init; enc.SetPeer(4096, 16);
		n := Hex("44", x);
		UnitAssert.EqualInt(WebQpack.ok, enc.Feed(x, 0, n), "отмена неизвестного потока — не ошибка")
	END TestDecoderStreamErrors;

	(* --- кодировщик: Huffman, после базы, имя из динамической таблицы (ADR 0182) --- *)

	PROCEDURE Pair (cap, blocked: INTEGER);
	BEGIN
		enc.Init; dec.Init(cap, blocked); f.Init(4096); enc.SetPeer(cap, blocked)
	END Pair;

	PROCEDURE One (sid: INTEGER; IN n, v: ARRAY OF SHORTCHAR): INTEGER;
		(* блок из одного поля в b *)
	BEGIN
		enc.Begin; UnitAssert.True(enc.Field(n, v), "поле");
		pos := 0; UnitAssert.True(enc.End(sid, b, pos), "конец блока");
		RETURN pos
	END One;

	PROCEDURE DecodeOk (sid, l: INTEGER; IN n, v: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
	BEGIN
		f.Clear;
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, l, sid, f), what);
		FieldIs(f.n - 1, n, v, what)
	END DecodeOk;

	PROCEDURE HuffScenario;
		(* имя и значение — Huffman: в строке блока (без таблицы) и во вставке *)
		VAR l: INTEGER;
	BEGIN
		Pair(0, 0);
		l := One(0, "x-custom", "abcdefghij");
		UnitAssert.EqualInt(1, b[2] DIV 8 MOD 2, "строка блока: имя Huffman (H = 1)");
		UnitAssert.True(l < 2 + 1 + 8 + 1 + 10, "короче литерала");
		DecodeOk(0, l, "x-custom", "abcdefghij", "блок без таблицы");
		Pair(4096, 16);
		l := One(0, "x-custom", "abcdefghij");
		(* поток кодировщика: ёмкость 4096 — 3 байта, затем вставка 01 H длина(5) *)
		UnitAssert.EqualInt(1, enc.out[3] DIV 32 MOD 2, "вставка: имя Huffman");
		UnitAssert.True(enc.outLen < 3 + 1 + 8 + 1 + 10, "вставка короче литерала");
		Pump;
		DecodeOk(0, l, "x-custom", "abcdefghij", "блок с таблицей")
	END HuffScenario;

	PROCEDURE TestEncHuffman*;
	BEGIN HuffScenario
	END TestEncHuffman;

	PROCEDURE PostBaseScenario;
		(* запись, вставленная этим же блоком, — индексом после базы: Base = вставок до блока *)
		VAR l: INTEGER;
	BEGIN
		Pair(4096, 16);
		l := One(0, "x-custom", "abcdefghij");
		UnitAssert.EqualInt(2, b[0] MOD 256, "RIC 1 в кодировке");
		UnitAssert.EqualInt(80H, b[1] MOD 256, "Delta Base со знаком: база 0 < RIC 1");
		UnitAssert.EqualInt(10H, b[2] MOD 256, "поле после базы, индекс 0");
		Pump;
		DecodeOk(0, l, "x-custom", "abcdefghij", "блок после базы")
	END PostBaseScenario;

	PROCEDURE TestEncPostBase*;
	BEGIN PostBaseScenario
	END TestEncPostBase;

	PROCEDURE DynNameScenario;
		(* имя из динамической таблицы: во вставке нового значения, в строке блока до базы и после базы *)
		VAR l: INTEGER;
	BEGIN
		Pair(4096, 16);
		l := One(0, "x-custom", "aaa"); Pump; DecodeOk(0, l, "x-custom", "aaa", "первый блок"); Pump;
		l := One(4, "x-custom", "bbb");
		UnitAssert.EqualInt(80H, enc.out[0] MOD 256, "вставка: имя по динамической записи 0 (1 T=0 индекс)");
		Pump; DecodeOk(4, l, "x-custom", "bbb", "второй блок");
		(* ёмкость 200: значение 170 байт не вставить — литерал с именем из таблицы *)
		Pair(200, 16);
		l := One(0, "x-custom", "aaa"); Pump; DecodeOk(0, l, "x-custom", "aaa", "блок aaa"); Pump;
		l := One(4, "x-custom", long);
		UnitAssert.EqualInt(40H, b[2] MOD 256, "строка: имя до базы, 01 N T=0 индекс 0");
		UnitAssert.True(l < 170, "имя не литералом, значение Huffman");
		DecodeOk(4, l, "x-custom", long, "длинное значение");
		Pump;
		(* после базы: имя вставлено этим же блоком *)
		Pair(200, 16);
		enc.Begin; UnitAssert.True(enc.Field("x-a", "aaa") & enc.Field("x-a", long), "два поля");
		pos := 0; UnitAssert.True(enc.End(0, b, pos), "конец блока");
		UnitAssert.EqualInt(10H, b[2] MOD 256, "x-a: aaa после базы");
		UnitAssert.EqualInt(0, b[3] MOD 256, "x-a: длинное — имя после базы, 0000 N индекс 0");
		Pump; f.Clear;
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, pos, 0, f), "блок с именем после базы");
		FieldIs(0, "x-a", "aaa", "первое поле"); FieldIs(1, "x-a", long, "второе поле")
	END DynNameScenario;

	PROCEDURE TestEncDynName*;
	BEGIN DynNameScenario
	END TestEncDynName;

	PROCEDURE AckedScenario;
		(* для имени есть подтверждённая и неподтверждённая записи: ссылка на подтверждённую, поток не блокируется *)
		VAR l: INTEGER;
	BEGIN
		Pair(200, 16);
		l := One(0, "x-custom", "aaa"); Pump; DecodeOk(0, l, "x-custom", "aaa", "блок aaa"); Pump;
		l := One(4, "x-custom", "bbb");		(* вставка bbb не дошла до декодера *)
		UnitAssert.EqualInt(2, enc.Inserted(), "bbb вставлена");
		l := One(8, "x-custom", long);
		f.Clear;
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, l, 8, f), "блок не ждёт вставки bbb");
		FieldIs(0, "x-custom", long, "длинное значение")
	END AckedScenario;

	PROCEDURE TestEncPrefersAcked*;
	BEGIN AckedScenario
	END TestEncPrefersAcked;

	PROCEDURE NameBlockedScenario;
		(* предел блокированных у собеседника 0: имя неподтверждённой записи не берётся *)
		VAR l: INTEGER;
	BEGIN
		Pair(200, 0);
		l := One(0, "x-custom", "aaa");
		UnitAssert.EqualInt(1, enc.Inserted(), "aaa вставлена");
		UnitAssert.EqualInt(0, b[0] MOD 256, "блок aaa без ссылок");
		l := One(4, "x-custom", long);
		UnitAssert.EqualInt(0, b[0] MOD 256, "блок с длинным значением без ссылок: RIC 0");
		DecodeOk(4, l, "x-custom", long, "блок без ожидания")
	END NameBlockedScenario;

	PROCEDURE TestEncNameNoBlock*;
	BEGIN NameBlockedScenario
	END TestEncNameNoBlock;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebQpack.mutations := {m};
		sc;
		WebQpack.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	PROCEDURE TestMutations*;
		(* порчи кодировщика ловятся сценариями выше *)
	BEGIN
		UnitAssert.True(Red(WebQpack.mutNoHuff, HuffScenario), "без Huffman — ловится");
		UnitAssert.True(Red(WebQpack.mutNoPostBase, PostBaseScenario), "база после вставок — ловится");
		UnitAssert.True(Red(WebQpack.mutNoDynName, DynNameScenario), "без имени из таблицы — ловится");
		UnitAssert.True(Red(WebQpack.mutNewestRef, AckedScenario), "ссылка на новейшую запись — ловится");
		UnitAssert.True(Red(WebQpack.mutNameBlocks, NameBlockedScenario), "имя без предела блокированных — ловится")
	END TestMutations;

	(* --- замер --- *)

	PROCEDURE Req (sid: INTEGER): INTEGER;
		(* запрос curl --http3 *)
	BEGIN
		enc.Begin;
		UnitAssert.True(enc.Field(":method", "GET") & enc.Field(":scheme", "https") & enc.Field(":authority", "localhost:4433")
			& enc.Field(":path", "/hello") & enc.Field("user-agent", "curl/8.23.0") & enc.Field("accept", "*/*"), "запрос");
		pos := 0; UnitAssert.True(enc.End(sid, b, pos), "блок запроса");
		f.Clear; PumpX(enc, dec);
		UnitAssert.EqualInt(WebQpack.ok, dec.Decode(b, 0, pos, sid, f), "запрос декодирован");
		UnitAssert.EqualInt(6, f.n, "полей запроса");
		PumpX(enc, dec);
		RETURN pos
	END Req;

	PROCEDURE Resp (sid: INTEGER): INTEGER;
		(* ответ нашего сервера (WebServer.PutHead через WebH3) *)
	BEGIN
		enc2.Begin;
		UnitAssert.True(enc2.Field(":status", "200") & enc2.Field("server", "abb")
			& enc2.Field("date", "Wed, 09 Dec 2026 12:00:00 GMT") & enc2.Field("content-type", "text/plain; charset=utf-8")
			& enc2.Field("content-length", "8"), "ответ");
		pos := 0; UnitAssert.True(enc2.End(sid, b, pos), "блок ответа");
		f.Clear; PumpX(enc2, dec2);
		UnitAssert.EqualInt(WebQpack.ok, dec2.Decode(b, 0, pos, sid, f), "ответ декодирован");
		UnitAssert.EqualInt(5, f.n, "полей ответа");
		PumpX(enc2, dec2);
		RETURN pos
	END Resp;

	PROCEDURE Run100 (cap: INTEGER; m: SET; OUT req, resp, stream: INTEGER);
		VAR i: INTEGER;
	BEGIN
		WebQpack.mutations := m;
		enc.Init; dec.Init(cap, 16); enc.SetPeer(cap, 16);
		enc2.Init; dec2.Init(cap, 16); enc2.SetPeer(cap, 16);
		f.Init(4096); streamBytes := 0; req := 0; resp := 0;
		FOR i := 0 TO 99 DO INC(req, Req(4 * i)); INC(resp, Resp(4 * i)) END;
		stream := streamBytes;
		WebQpack.mutations := {}
	END Run100;

	PROCEDURE Line (IN what: ARRAY OF CHAR; req, resp, stream: INTEGER);
		VAR s: ARRAY 16 OF CHAR;
	BEGIN
		Console.WriteStr("Web_devQpack 100x "); Console.WriteStr(what);
		Strings.IntToString(req, s); Console.WriteStr(": запросы "); Console.WriteStr(s);
		Strings.IntToString(resp, s); Console.WriteStr(", ответы "); Console.WriteStr(s);
		Strings.IntToString(stream, s); Console.WriteStr(", поток кодировщика "); Console.WriteStr(s);
		Strings.IntToString(req + resp + stream, s); Console.WriteStr(", всего "); Console.WriteStr(s);
		Console.WriteLn
	END Line;

	PROCEDURE TestHeaderBytes*;
		(* 100 одинаковых запросов и ответов: байты блоков и потоков кодировщика; «до» — порчами, выключающими новое *)
		VAR q0, r0, s0, q1, r1, s1, q2, r2, s2, q3, r3, s3: INTEGER;
	BEGIN
		Run100(0, {WebQpack.mutNoHuff}, q0, r0, s0); Line("без таблицы, до", q0, r0, s0);
		Run100(0, {}, q1, r1, s1); Line("без таблицы, после", q1, r1, s1);
		Run100(4096, {WebQpack.mutNoHuff, WebQpack.mutNoPostBase, WebQpack.mutNoDynName}, q2, r2, s2);
		Line("таблица 4096, до", q2, r2, s2);
		Run100(4096, {}, q3, r3, s3); Line("таблица 4096, после", q3, r3, s3);
		UnitAssert.True(q1 + r1 < q0 + r0, "без таблицы Huffman короче");
		UnitAssert.True(q3 + r3 + s3 < q2 + r2 + s2, "с таблицей короче")
	END TestHeaderBytes;

	(* --- предусловия FieldB и Feed: диапазоны без переноса через MAX(INTEGER) ----------------------------- *)

	PROCEDURE FieldPastName;
	BEGIN fieldOk := ex.FieldB(small, 0, 200, small, 0, 1)	(* имя за концом small *)
	END FieldPastName;

	PROCEDURE FieldWrap;
	BEGIN fieldOk := ex.FieldB(small, 0, MAX(INTEGER) - 5, small, 0, 10)	(* fbLen + nl + vl переносится *)
	END FieldWrap;

	PROCEDURE FieldNegValue;
	BEGIN fieldOk := ex.FieldB(small, 0, 4, small, 0, -2)
	END FieldNegValue;

	PROCEDURE FieldPastValue;
	BEGIN fieldOk := ex.FieldB(small, 0, 4, small, 6, 4)
	END FieldPastValue;

	PROCEDURE FeedPast;
		VAR r: INTEGER;
	BEGIN r := ex.Feed(small, 4, 100)
	END FeedPast;

	PROCEDURE FeedWrap;
		VAR r: INTEGER;
	BEGIN r := dec.Feed(small, 4, MAX(INTEGER) - 2)
	END FeedWrap;

	PROCEDURE TestFieldBRanges*;
		VAR i: INTEGER;
	BEGIN
		ex.Init; ex.Begin;
		UnitAssert.Traps(FieldPastName, "FieldB: nl > LEN(n) - nb — трап, а не чтение за концом имени");
		UnitAssert.Traps(FieldWrap, "FieldB: fbLen + nl + vl через MAX(INTEGER) — трап, а не MOVE 2 ГиБ");
		UnitAssert.Traps(FieldNegValue, "FieldB: vl < 0 — трап");
		UnitAssert.Traps(FieldPastValue, "FieldB: vb + vl > LEN(v) — трап");
		ex.Init; ex.Begin;
		UnitAssert.True(ex.FieldB(small, 0, 8, small, 0, 8), "FieldB: имя и значение во весь массив");
		UnitAssert.True(ex.FieldB(small, 8, 0, small, 8, 0), "FieldB: пустые на границе массива");
		i := 0; WHILE (i < 10000) & ex.FieldB(small, 0, 8, small, 0, 8) DO INC(i) END;
		UnitAssert.True(i < 10000, "FieldB: переполнение блока — FALSE, без трапа")
	END TestFieldBRanges;

	PROCEDURE TestFeedRanges*;
	BEGIN
		ex.Init; dec.Init(0, 0);
		UnitAssert.Traps(FeedPast, "Enc.Feed: beg + len > LEN(b) — трап, а не чтение за концом");
		UnitAssert.Traps(FeedWrap, "Dec.Feed: beg + len через MAX(INTEGER) — трап");
		UnitAssert.EqualInt(WebQpack.ok, ex.Feed(small, 8, 0), "Enc.Feed: пустой кусок на границе")
	END TestFeedRanges;

BEGIN
	FOR pos := 0 TO 169 DO long[pos] := SHORT(CHR(ORD("a") + pos MOD 26)) END; long[170] := 0X;
	f.Init(4096)
END Web_devQpack.

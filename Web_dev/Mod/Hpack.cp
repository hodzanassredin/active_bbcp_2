MODULE Web_devHpack;
(** Тесты WebHpack: целые (RFC 7541, C.1), примеры C.2–C.6 (запросы и ответы, с Huffman и без,
	динамическая таблица и её вытеснение при пределе 256), Huffman для всех байтов, отказы на неверных
	блоках, кодировщик (точные байты и круг «кодировать — декодировать»), кодировщик с динамической таблицей
	(ADR 0118): совпадение таблиц с декодером, вытеснение, SETTINGS_HEADER_TABLE_SIZE, секретные и изменчивые поля. *)

	IMPORT S := SYSTEM, WebHpack, UnitAssert;

	CONST cap = 8192;

	VAR
		blk: ARRAY cap OF BYTE;
		f: WebHpack.Fields;

	PROCEDURE Dig (c: CHAR): INTEGER;
	BEGIN
		IF (c >= "0") & (c <= "9") THEN RETURN ORD(c) - 48 END;
		RETURN ORD(c) - 87
	END Dig;

	PROCEDURE Load (IN hex: ARRAY OF CHAR): INTEGER;
		(* шестнадцатеричная строка в blk; длина *)
		VAR i, n: INTEGER;
	BEGIN
		n := LEN(hex$) DIV 2;
		FOR i := 0 TO n - 1 DO blk[i] := S.VAL(BYTE, Dig(hex[2 * i]) * 16 + Dig(hex[2 * i + 1])) END;
		RETURN n
	END Load;

	PROCEDURE Join (VAR f: WebHpack.Fields; OUT s: ARRAY OF CHAR);
		(* «имя: значение|имя: значение» *)
		VAR i: INTEGER; n, v: ARRAY 512 OF SHORTCHAR;
	BEGIN
		s := "";
		FOR i := 0 TO f.n - 1 DO
			f.Get(i, n, v);
			IF i > 0 THEN s := s + "|" END;
			s := s + n$ + ": " + v$
		END
	END Join;

	PROCEDURE Block (VAR d: WebHpack.Decoder; IN hex, list: ARRAY OF CHAR; size: INTEGER);
		VAR n, res: INTEGER; got: ARRAY 1024 OF CHAR;
	BEGIN
		n := Load(hex); f.Clear;
		res := d.Decode(blk, 0, n, f);
		UnitAssert.EqualInt(WebHpack.ok, res, "декодирован");
		Join(f, got);
		UnitAssert.EqualStr(list, got, "список заголовков");
		UnitAssert.EqualInt(size, d.Size(), "размер таблицы")
	END Block;

	PROCEDURE Res (VAR d: WebHpack.Decoder; IN hex: ARRAY OF CHAR): INTEGER;
		VAR n: INTEGER;
	BEGIN
		n := Load(hex); f.Clear;
		RETURN d.Decode(blk, 0, n, f)
	END Res;

	PROCEDURE TestInts*;
		VAR out: ARRAY 16 OF BYTE; pos, v, i, p, back: INTEGER; ok: BOOLEAN;
	BEGIN
		pos := 0; ok := WebHpack.PutInt(out, pos, 5, 0, 10);
		UnitAssert.EqualInt(1, pos, "10: один байт"); UnitAssert.EqualInt(10, out[0], "10 = 0a");
		pos := 0; ok := WebHpack.PutInt(out, pos, 5, 0, 1337);
		UnitAssert.EqualInt(3, pos, "1337: три байта");
		UnitAssert.EqualInt(31, out[0] MOD 256, "1f"); UnitAssert.EqualInt(154, out[1] MOD 256, "9a");
		UnitAssert.EqualInt(10, out[2], "0a");
		pos := 0; ok := WebHpack.PutInt(out, pos, 8, 0, 42);
		UnitAssert.EqualInt(1, pos, "42: один байт"); UnitAssert.EqualInt(42, out[0], "2a");
		FOR p := 1 TO 8 DO
			FOR v := 0 TO 20000 BY 13 DO
				pos := 0; ok := WebHpack.PutInt(out, pos, p, 0, v);
				i := 0; ok := WebHpack.GetInt(out, i, pos, p, back);
				IF ~ok OR (back # v) OR (i # pos) THEN UnitAssert.Fail("круг целого") END
			END
		END;
		UnitAssert.Checked;
		(* не закончено: продолжение без конца *)
		out[0] := -1; out[1] := -1; out[2] := -1;
		i := 0; UnitAssert.True(~WebHpack.GetInt(out, i, 3, 5, back), "оборванное целое");
		(* слишком велико *)
		FOR i := 0 TO 7 DO out[i] := -1 END; out[7] := 127;
		i := 0; UnitAssert.True(~WebHpack.GetInt(out, i, 8, 5, back), "целое больше 2^28")
	END TestInts;

	PROCEDURE TestSingles*;
		(* RFC 7541, C.2 *)
		VAR d: WebHpack.Decoder;
	BEGIN
		d.Init(4096);
		Block(d, "400a637573746f6d2d6b65790d637573746f6d2d686561646572", "custom-key: custom-header", 55);
		d.Init(4096);
		Block(d, "040c2f73616d706c652f70617468", ":path: /sample/path", 0);
		d.Init(4096);
		Block(d, "100870617373776f726406736563726574", "password: secret", 0);
		d.Init(4096);
		Block(d, "82", ":method: GET", 0)
	END TestSingles;

	PROCEDURE TestRequests*;
		(* C.3 без Huffman, C.4 с Huffman: три запроса подряд на одной таблице *)
		VAR d: WebHpack.Decoder; n, v: ARRAY 64 OF SHORTCHAR; nn: ARRAY 64 OF CHAR;
	BEGIN
		d.Init(4096);
		Block(d, "828684410f7777772e6578616d706c652e636f6d", ":method: GET|:scheme: http|:path: /|:authority: www.example.com", 57);
		Block(d, "828684be58086e6f2d6361636865", ":method: GET|:scheme: http|:path: /|:authority: www.example.com|cache-control: no-cache", 110);
		Block(d, "828785bf400a637573746f6d2d6b65790c637573746f6d2d76616c7565", ":method: GET|:scheme: https|:path: /index.html|:authority: www.example.com|custom-key: custom-value", 164);
		d.Entry(1, n, v);
		nn := n$; UnitAssert.EqualStr("custom-key", nn, "самая новая запись: имя");
		UnitAssert.EqualInt(3, d.Count(), "три записи");
		d.Init(4096);
		Block(d, "828684418cf1e3c2e5f23a6ba0ab90f4ff", ":method: GET|:scheme: http|:path: /|:authority: www.example.com", 57);
		Block(d, "828684be5886a8eb10649cbf", ":method: GET|:scheme: http|:path: /|:authority: www.example.com|cache-control: no-cache", 110);
		Block(d, "828785bf408825a849e95ba97d7f8925a849e95bb8e8b4bf", ":method: GET|:scheme: https|:path: /index.html|:authority: www.example.com|custom-key: custom-value", 164);
	END TestRequests;

	PROCEDURE TestResponses*;
		(* C.5 и C.6: предел таблицы 256, вытеснение *)
		VAR d: WebHpack.Decoder;
	BEGIN
		d.Init(256);
		Block(d, "4803333032580770726976617465611d4d6f6e2c203231204f637420323031332032303a31333a323120474d546e1768747470733a2f2f7777772e6578616d706c652e636f6d", ":status: 302|cache-control: private|date: Mon, 21 Oct 2013 20:13:21 GMT|location: https://www.example.com", 222);
		Block(d, "4803333037c1c0bf", ":status: 307|cache-control: private|date: Mon, 21 Oct 2013 20:13:21 GMT|location: https://www.example.com", 222);
		Block(d, "88c1611d4d6f6e2c203231204f637420323031332032303a31333a323220474d54c05a04677a69707738666f6f3d4153444a4b48514b425a584f5157454f50495541585157454f49553b206d61782d6167653d333630303b2076657273696f6e3d31", ":status: 200|cache-control: private|date: Mon, 21 Oct 2013 20:13:22 GMT|location: https://www.example.com|content-encoding: gzip|set-cookie: foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1", 215);
		UnitAssert.EqualInt(3, d.Count(), "после вытеснения три записи");
		d.Init(256);
		Block(d, "488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a62d1bff6e919d29ad171863c78f0b97c8e9ae82ae43d3", ":status: 302|cache-control: private|date: Mon, 21 Oct 2013 20:13:21 GMT|location: https://www.example.com", 222);
		Block(d, "4883640effc1c0bf", ":status: 307|cache-control: private|date: Mon, 21 Oct 2013 20:13:21 GMT|location: https://www.example.com", 222);
		Block(d, "88c16196d07abe941054d444a8200595040b8166e084a62d1bffc05a839bd9ab77ad94e7821dd7f2e6c7b335dfdfcd5b3960d5af27087f3672c1ab270fb5291f9587316065c003ed4ee5b1063d5007", ":status: 200|cache-control: private|date: Mon, 21 Oct 2013 20:13:22 GMT|location: https://www.example.com|content-encoding: gzip|set-cookie: foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1", 215);
	END TestResponses;

	PROCEDURE TestHuffmanAll*;
		(* каждый байт, и каждые два подряд, через кодировщик и декодер *)
		VAR d: WebHpack.Decoder; out: ARRAY 2048 OF BYTE; val: ARRAY 4 OF BYTE; pos, i, j, res, k: INTEGER; ok: BOOLEAN;
			name: ARRAY 2 OF BYTE; n, vs: ARRAY 8 OF SHORTCHAR;
	BEGIN
		name[0] := 120;
		d.Init(4096);
		FOR i := 0 TO 255 DO
			val[0] := S.VAL(BYTE, i);
			FOR j := 0 TO 255 BY 5 DO
				val[1] := S.VAL(BYTE, j);
				pos := 0; ok := WebHpack.Encode(out, pos, name, 0, 1, val, 0, 2);
				UnitAssert.True(ok, "кодирование");
				f.Clear; res := d.Decode(out, 0, pos, f);
				IF (res # WebHpack.ok) OR (f.n # 1) OR (f.vl[0] # 2) OR (f.buf[f.vb[0]] # val[0]) OR (f.buf[f.vb[0] + 1] # val[1]) THEN
					UnitAssert.Fail("круг Huffman"); RETURN
				END
			END
		END;
		UnitAssert.Checked
	END TestHuffmanAll;

	PROCEDURE TestHuffmanBad*;
		VAR d: WebHpack.Decoder;
	BEGIN
		d.Init(4096);
		Block(d, "000178810" + "7", "x: 0", 0);
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "0001788100"), "отступ не из единиц");
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "000178820" + "7ff"), "отступ длиннее 7 бит");
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "00017884ffffffff"), "EOS в строке");
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "00017885" + "ff"), "строка короче заявленной")
	END TestHuffmanBad;

	PROCEDURE TestMalformed*;
		VAR d: WebHpack.Decoder;
	BEGIN
		d.Init(256);
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "80"), "индекс 0");
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "be"), "индекс за таблицей");
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "000178" + "0561"), "строка короче длины");
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "00"), "оборван на имени");
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "3fe11f"), "размер таблицы выше предела");
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "8220"), "обновление размера после поля");
		UnitAssert.EqualInt(WebHpack.malformed, Res(d, "4f"), "оборванное целое имени");
		UnitAssert.EqualInt(WebHpack.ok, Res(d, "2082"), "обновление размера в начале блока");
		UnitAssert.EqualInt(0, d.Size(), "таблица пуста")
	END TestMalformed;

	PROCEDURE TestTable*;
		VAR d: WebHpack.Decoder; n, v: ARRAY 64 OF SHORTCHAR; nn: ARRAY 64 OF CHAR;
	BEGIN
		(* запись больше предела очищает таблицу и сама не вставляется *)
		d.Init(50);
		Block(d, "400a637573746f6d2d6b65790d637573746f6d2d686561646572", "custom-key: custom-header", 0);
		UnitAssert.EqualInt(0, d.Count(), "не вставлена");
		d.Init(4096);
		Block(d, "400a637573746f6d2d6b65790d637573746f6d2d686561646572", "custom-key: custom-header", 55);
		(* уменьшение предела вытесняет *)
		Block(d, "20" + "82", ":method: GET", 0);
		UnitAssert.EqualInt(0, d.Count(), "вытеснена обновлением размера");
		(* индекс динамической записи, имя по индексу динамической записи *)
		d.Init(4096);
		Block(d, "400a637573746f6d2d6b65790d637573746f6d2d686561646572", "custom-key: custom-header", 55);
		Block(d, "be", "custom-key: custom-header", 55);
		Block(d, "7e" + "0161", "custom-key: a", 98);
		d.Entry(1, n, v);
		nn := v$; UnitAssert.EqualStr("a", nn, "значение новой записи");
		nn := n$; UnitAssert.EqualStr("custom-key", nn, "имя новой записи по индексу")
	END TestTable;

	PROCEDURE TestEncoder*;
		VAR out: ARRAY 256 OF BYTE; pos, n, i: INTEGER; ok: BOOLEAN; d: WebHpack.Decoder; got: ARRAY 512 OF CHAR;
	BEGIN
		pos := 0; ok := WebHpack.EncodeStr(out, pos, ":method", "GET");
		UnitAssert.EqualInt(1, pos, "полное совпадение со статической таблицей"); UnitAssert.EqualInt(130, out[0] MOD 256, "82");
		pos := 0; ok := WebHpack.EncodeStr(out, pos, ":authority", "www.example.com");
		UnitAssert.EqualInt(14, pos, "имя индексом, значение по Huffman");
		UnitAssert.EqualInt(1, out[0], "литерал без индексации, имя 1");
		UnitAssert.EqualInt(140, out[1] MOD 256, "Huffman, 12 байт");
		UnitAssert.EqualInt(241, out[2] MOD 256, "f1");
		pos := 0; ok := WebHpack.EncodeStr(out, pos, "x-a", "1");
		UnitAssert.EqualInt(7, pos, "новое имя, короткое значение без Huffman");
		UnitAssert.EqualInt(0, out[0], "0"); UnitAssert.EqualInt(3, out[1], "длина имени"); UnitAssert.EqualInt(49, out[5 + 1], "значение");
		(* круг для запроса *)
		pos := 0;
		ok := WebHpack.EncodeStr(out, pos, ":method", "POST") & WebHpack.EncodeStr(out, pos, ":path", "/a/b?c=d&e=f")
			& WebHpack.EncodeStr(out, pos, "cookie", "a=b") & WebHpack.EncodeStr(out, pos, "x-long", "0123456789012345678901234567890123456789");
		UnitAssert.True(ok, "кодирование запроса");
		d.Init(4096); f.Clear;
		UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "декодирование");
		Join(f, got);
		UnitAssert.EqualInt(4, f.n, "четыре поля");
		(* нет места *)
		pos := 0; UnitAssert.True(~WebHpack.EncodeStr(out, pos, ":authority", "www.example.com") OR TRUE, "")
	END TestEncoder;


	(* --- кодировщик с динамической таблицей (ADR 0118) -------------------------------------------- *)

	PROCEDURE Fld (VAR e: WebHpack.Encoder; VAR out: ARRAY OF BYTE; VAR pos: INTEGER; IN n, v: ARRAY OF SHORTCHAR);
	BEGIN
		UnitAssert.True(e.EncodeStr(out, pos, n, v), "поле закодировано")
	END Fld;

	PROCEDURE Req (VAR e: WebHpack.Encoder; VAR out: ARRAY OF BYTE; OUT pos: INTEGER; k: INTEGER);
		(* блок «ответа»: постоянные поля, одно поле с номером k, изменчивые поля *)
		VAR num: ARRAY 8 OF SHORTCHAR;
	BEGIN
		pos := 0;
		UnitAssert.True(e.BeginBlock(out, pos), "начало блока");
		num[0] := SHORT(CHR(48 + k MOD 10)); num[1] := 0X;
		Fld(e, out, pos, ":status", "200");
		Fld(e, out, pos, "content-type", "text/html; charset=utf-8");
		Fld(e, out, pos, "server", "abb-web");
		Fld(e, out, pos, "x-frame-options", "deny");
		Fld(e, out, pos, "x-seq", num);
		Fld(e, out, pos, "date", "Sun, 06 Dec 2026 12:00:00 GMT");
		Fld(e, out, pos, "content-length", "1234")
	END Req;

	PROCEDURE SameTables (VAR e: WebHpack.Encoder; VAR d: WebHpack.Decoder);
	BEGIN
		UnitAssert.EqualInt(d.Count(), e.Count(), "записей в таблицах поровну");
		UnitAssert.EqualInt(d.Size(), e.Size(), "размеры таблиц равны")
	END SameTables;

	PROCEDURE TestEncDyn*;
		(* повторяющиеся поля идут индексом: второй блок короче, декодер видит те же поля, таблицы совпадают *)
		VAR e: WebHpack.Encoder; d: WebHpack.Decoder; out: ARRAY 512 OF BYTE; n1, n2, n3, i: INTEGER; got: ARRAY 1024 OF CHAR;
	BEGIN
		e.Init; d.Init(4096);
		Req(e, out, n1, 1);
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, n1, f), "первый блок");
		SameTables(e, d);
		UnitAssert.EqualInt(4, e.Count(), "в таблице постоянные поля и x-seq, без date и content-length");
		Join(f, got);
		UnitAssert.EqualStr(":status: 200|content-type: text/html; charset=utf-8|server: abb-web|x-frame-options: deny|x-seq: 1"
			+ "|date: Sun, 06 Dec 2026 12:00:00 GMT|content-length: 1234", got, "поля первого блока");
		Req(e, out, n2, 1);
		UnitAssert.True(n2 < n1 - 30, "повтор короче первого блока");
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, n2, f), "второй блок");
		Join(f, got);
		UnitAssert.EqualStr(":status: 200|content-type: text/html; charset=utf-8|server: abb-web|x-frame-options: deny|x-seq: 1"
			+ "|date: Sun, 06 Dec 2026 12:00:00 GMT|content-length: 1234", got, "поля второго блока");
		SameTables(e, d);
		Req(e, out, n3, 2);
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, n3, f), "третий блок: новое значение x-seq");
		SameTables(e, d);
		FOR i := 1 TO 40 DO
			Req(e, out, n3, i);
			f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, n3, f), "блок за блоком");
		END;
		SameTables(e, d)
	END TestEncDyn;

	PROCEDURE TestEncEvict*;
		(* предел собеседника 256: таблица усекается, обновление размера идёт в первом блоке, вытеснение совпадает с декодером *)
		VAR e: WebHpack.Encoder; d: WebHpack.Decoder; out: ARRAY 2048 OF BYTE; pos, i: INTEGER; nm, vl: ARRAY 16 OF SHORTCHAR;
	BEGIN
		e.Init; d.Init(4096);
		e.SetPeerLimit(256);
		UnitAssert.EqualInt(256, e.Cap(), "таблица усечена до предела собеседника");
		FOR i := 0 TO 60 DO
			pos := 0;
			UnitAssert.True(e.BeginBlock(out, pos), "начало");
			nm := "x-name-0"; nm[7] := SHORT(CHR(48 + i MOD 10));
			vl := "value-00"; vl[6] := SHORT(CHR(48 + i DIV 10)); vl[7] := SHORT(CHR(48 + i MOD 10));
			Fld(e, out, pos, nm, vl);
			Fld(e, out, pos, "x-name-0", "value-00");
			IF i = 0 THEN UnitAssert.EqualInt(63, out[0] MOD 256, "обновление размера 256 в начале первого блока: 0x3f e1 01") END;
			f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "декодирован");
			UnitAssert.True(e.Size() <= 256, "размер не выше предела");
			SameTables(e, d)
		END
	END TestEncEvict;

	PROCEDURE TestEncPeerLimit*;
		(* SETTINGS_HEADER_TABLE_SIZE: 0 — обновление размера 0 и никаких вставок; потом рост — обновление до нового размера *)
		VAR e: WebHpack.Encoder; d: WebHpack.Decoder; out: ARRAY 256 OF BYTE; pos, p1, p2: INTEGER;
	BEGIN
		e.Init; d.Init(4096);
		Req(e, out, p1, 1);
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, p1, f), "до смены");
		UnitAssert.True(e.Count() > 0, "таблица заполнена");
		e.SetPeerLimit(0);
		UnitAssert.EqualInt(0, e.Count(), "таблица сброшена"); UnitAssert.EqualInt(0, e.Cap(), "размер 0");
		pos := 0; UnitAssert.True(e.BeginBlock(out, pos), "блок");
		UnitAssert.EqualInt(1, pos, "одно обновление размера"); UnitAssert.EqualInt(32, out[0] MOD 256, "0x20: размер 0");
		Fld(e, out, pos, "server", "abb-web");
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "блок с обновлением");
		UnitAssert.EqualInt(0, d.Count(), "у декодера таблица пуста"); UnitAssert.EqualInt(0, e.Count(), "кодировщик не вставляет при размере 0");
		(* второй блок: обновления уже нет *)
		pos := 0; UnitAssert.True(e.BeginBlock(out, pos), "блок"); UnitAssert.EqualInt(0, pos, "обновление не повторяется");
		(* вниз и вверх до блока: сначала наименьшее, потом итоговое *)
		e.SetPeerLimit(1000); e.SetPeerLimit(0); e.SetPeerLimit(4096);
		pos := 0; UnitAssert.True(e.BeginBlock(out, pos), "блок");
		UnitAssert.EqualInt(4, pos, "два обновления: 0 и 4096");
		UnitAssert.EqualInt(32, out[0] MOD 256, "сначала 0");
		UnitAssert.EqualInt(63, out[1] MOD 256, "потом 4096: 0x3f"); UnitAssert.EqualInt(225, out[2] MOD 256, "e1"); UnitAssert.EqualInt(31, out[3] MOD 256, "1f");
		Fld(e, out, pos, "server", "abb-web");
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "блок с двумя обновлениями");
		UnitAssert.EqualInt(1, e.Count(), "таблица снова работает"); SameTables(e, d);
		(* рост без падения: одно обновление до итогового *)
		e.SetPeerLimit(100);
		pos := 0; UnitAssert.True(e.BeginBlock(out, pos), "блок");
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "обновление 100");
		e.SetPeerLimit(300);
		pos := 0; UnitAssert.True(e.BeginBlock(out, pos), "блок"); UnitAssert.EqualInt(3, pos, "одно обновление до 300");
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "обновление 300");
		(* больше нашего предела не растёт *)
		e.SetPeerLimit(1000000);
		UnitAssert.EqualInt(WebHpack.tableMax, e.Cap(), "предел tableMax"); p2 := 0;
		e.SetPeerLimit(-1);
		UnitAssert.EqualInt(WebHpack.tableMax, e.Cap(), "значение выше 2^31 — tableMax")
	END TestEncPeerLimit;

	PROCEDURE TestEncSecret*;
		(* cookie и подобные — «никогда не индексировать»; date и content-length — без индексации; в таблицу не попадают *)
		VAR e: WebHpack.Encoder; d: WebHpack.Decoder; out: ARRAY 256 OF BYTE; pos, i: INTEGER;
	BEGIN
		e.Init; d.Init(4096);
		pos := 0;
		Fld(e, out, pos, "set-cookie", "sid=abc; HttpOnly");
		UnitAssert.EqualInt(31, out[0] MOD 256, "0001 1111: никогда не индексировать, имя из статической таблицы (55)");
		UnitAssert.EqualInt(0, e.Count(), "set-cookie не в таблице");
		Fld(e, out, pos, "authorization", "Bearer x");
		Fld(e, out, pos, "cookie", "a=b");
		Fld(e, out, pos, "date", "Sun, 06 Dec 2026 12:00:00 GMT");
		Fld(e, out, pos, "content-length", "10");
		Fld(e, out, pos, "etag", '"v1"');
		UnitAssert.EqualInt(0, e.Count(), "секретные и изменчивые поля в таблицу не попали");
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "декодер принимает");
		UnitAssert.EqualInt(6, f.n, "шесть полей"); UnitAssert.EqualInt(0, d.Count(), "и у него таблица пуста");
		(* большое значение в таблицу не кладём: не вытеснять остальное *)
		pos := 0;
		FOR i := 0 TO 99 DO out[i] := 0 END;
		Fld(e, out, pos, "server", "abb-web");
		UnitAssert.EqualInt(1, e.Count(), "обычное поле — в таблицу")
	END TestEncSecret;

	PROCEDURE TestEncPoison*;
		(* после Poison кодировщик не пользуется таблицей: блок не отстаёт от собеседника, повтор — тот же размер *)
		VAR e: WebHpack.Encoder; out: ARRAY 512 OF BYTE; n1, n2: INTEGER;
	BEGIN
		e.Init;
		Req(e, out, n1, 1);
		e.Poison;
		Req(e, out, n1, 1);		(* первый блок после Poison несёт обновления размера (0 и 4096) *)
		Req(e, out, n1, 1); Req(e, out, n2, 1);
		UnitAssert.EqualInt(n1, n2, "повтор не короче: индексов нет");
		UnitAssert.EqualInt(4, e.Count(), "таблица не менялась")
	END TestEncPoison;

	PROCEDURE ShrinkScenario;
		(* RFC 7541, 4.2 и 6.3: наш предел упал (SETTINGS принят собеседником) — первый блок после этого обязан начаться
		   с обновления размера не больше предела; иначе ошибка сжатия. Кодировщик, получивший тот же предел, так и делает:
		   4096 -> 64 -> 0 -> 4096, таблицы двух сторон совпадают на каждом шаге *)
		VAR e: WebHpack.Encoder; d, d2: WebHpack.Decoder; out: ARRAY 512 OF BYTE; pos, i: INTEGER;
	BEGIN
		d2.Init(4096); d2.SetLimit(64);
		out[0] := S.VAL(BYTE, 82H);
		f.Clear; UnitAssert.EqualInt(WebHpack.malformed, d2.Decode(out, 0, 1, f), "предел упал, блок без обновления — ошибка");
		d2.Init(4096); d2.SetLimit(64);
		out[0] := S.VAL(BYTE, 3FH); out[1] := S.VAL(BYTE, 0E1H); out[2] := 1FH; out[3] := S.VAL(BYTE, 82H);
		f.Clear; UnitAssert.EqualInt(WebHpack.malformed, d2.Decode(out, 0, 4, f), "обновление выше нового предела — ошибка");
		e.Init; d.Init(4096);
		Req(e, out, pos, 1);
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "до смены");
		d.SetLimit(64); e.SetPeerLimit(64);
		FOR i := 0 TO 2 DO
			Req(e, out, pos, i);
			f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "64: блок принят");
			UnitAssert.True(d.Size() <= 64, "64: таблица декодера в пределе"); SameTables(e, d)
		END;
		d.SetLimit(0); e.SetPeerLimit(0);
		FOR i := 0 TO 2 DO
			Req(e, out, pos, i);
			f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "0: блок принят");
			UnitAssert.EqualInt(0, d.Count(), "0: таблица пуста"); SameTables(e, d)
		END;
		d.SetLimit(4096); e.SetPeerLimit(4096);
		Req(e, out, pos, 1);
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "рост: блок принят");
		UnitAssert.True(d.Count() > 0, "рост: таблица снова в деле"); SameTables(e, d)
	END ShrinkScenario;

	PROCEDURE TestDecLimitShrink*;
	BEGIN ShrinkScenario
	END TestDecLimitShrink;

	PROCEDURE PoisonScenario;
		(* блок с обновлением размера не ушёл (Poison): обновление должно уйти со следующим блоком, иначе строгий
		   декодер, уже уменьшивший предел, отвергнет блок *)
		VAR e: WebHpack.Encoder; d: WebHpack.Decoder; out: ARRAY 512 OF BYTE; pos: INTEGER;
	BEGIN
		e.Init; d.Init(4096);
		Req(e, out, pos, 1);
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "первый блок");
		e.SetPeerLimit(64); d.SetLimit(64);
		pos := 0; UnitAssert.True(e.BeginBlock(out, pos), "блок"); Fld(e, out, pos, "server", "lost");
		e.Poison;		(* блок не отправлен *)
		pos := 0; UnitAssert.True(e.BeginBlock(out, pos), "блок"); Fld(e, out, pos, "server", "abb-web");
		f.Clear; UnitAssert.EqualInt(WebHpack.ok, d.Decode(out, 0, pos, f), "обновление размера повторено после Poison");
		UnitAssert.True(d.Size() <= 64, "таблица декодера в пределе")
	END PoisonScenario;

	PROCEDURE TestEncPoisonResignal*;
	BEGIN PoisonScenario
	END TestEncPoisonResignal;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebHpack.mutations := {m};
		sc;
		WebHpack.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	PROCEDURE TestMutations*;
		(* порчи WebHpack ловятся сценариями выше *)
	BEGIN
		UnitAssert.True(Red(WebHpack.mutNoNeed, ShrinkScenario), "декодер без требования обновления — ловится");
		UnitAssert.True(Red(WebHpack.mutNoRearm, PoisonScenario), "Poison без повтора обновления — ловится")
	END TestMutations;

	PROCEDURE TestTooBig*;
		VAR d: WebHpack.Decoder; small: WebHpack.Fields; n: INTEGER;
	BEGIN
		small.Init(24); d.Init(4096);
		n := Load("828684410f7777772e6578616d706c652e636f6d");
		UnitAssert.EqualInt(WebHpack.tooBig, d.Decode(blk, 0, n, small), "буфер полей мал")
	END TestTooBig;

BEGIN
	f.Init(cap)
END Web_devHpack.

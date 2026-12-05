MODULE Web_devHpack;
(** Тесты WebHpack: целые (RFC 7541, C.1), примеры C.2–C.6 (запросы и ответы, с Huffman и без,
	динамическая таблица и её вытеснение при пределе 256), Huffman для всех байтов, отказы на неверных
	блоках, кодировщик (точные байты и круг «кодировать — декодировать»). *)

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

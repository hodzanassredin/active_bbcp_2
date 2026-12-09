MODULE WebHpack;
(** HPACK (RFC 7541): сжатие заголовков HTTP/2. Декодер — полный (статическая и динамическая таблицы,
	Huffman, обновление размера таблицы). Кодировщиков два: процедуры Encode/EncodeStr — без состояния (индекс
	статической таблицы, литерал без индексации, Huffman, если короче), и Encoder — с динамической таблицей
	(ADR 0118): повторяющиеся поля идут индексом, размер таблицы не больше SETTINGS_HEADER_TABLE_SIZE собеседника,
	при его изменении первый блок начинается с обновления размера (RFC 7541, 4.2). Секретные поля (cookie,
	authorization и т. п.) идут литералом «никогда не индексировать» (7.1.3), изменчивые (date, content-length,
	etag...) — литералом без индексации: таблицу они только засоряют.

	Заголовки декодируются в Fields: имена и значения лежат подряд в одном буфере, поля — смещения и
	длины. Выделений при декодировании нет (буфер Fields создаёт Init, таблица — запись Decoder).
	Байты — BYTE со знаком: читать через MOD 256. *)

	IMPORT S := SYSTEM;

	CONST
		ok* = 0; malformed* = 1; tooBig* = 2;	(* результат Decode *)
		maxFields* = 128;
		tableMax* = 4096;	(* предел динамической таблицы (значение SETTINGS_HEADER_TABLE_SIZE по умолчанию) *)
		ringCap = tableMax;
		maxEnt = tableMax DIV 32 + 2;
		eos = 256;
		mutNoNeed* = 0;		(** порча (для тестов): декодер не требует обновления размера после уменьшения предела *)
		mutNoRearm* = 1;	(** порча (для тестов): Poison не повторяет обновление размера со следующим блоком *)

	TYPE
		(** Результат декодирования блока: поля подряд в buf. *)
		Fields* = RECORD
			n-: INTEGER;
			len-: INTEGER;		(* занято в buf *)
			buf-: POINTER TO ARRAY OF BYTE;
			nb-, nl-, vb-, vl-: ARRAY maxFields OF INTEGER
		END;

		(** Кодировщик с динамической таблицей одного направления соединения. Блоки кодируются и отправляются строго по
			порядку; блок, не дошедший до собеседника, обязан закончиться вызовом Poison (иначе таблицы разойдутся). *)
		Encoder* = RECORD
			peer: INTEGER;		(* SETTINGS_HEADER_TABLE_SIZE собеседника *)
			cap: INTEGER;		(* размер таблицы, объявленный собеседнику: не больше peer и tableMax *)
			pend: BOOLEAN;		(* размер менялся: следующий блок начнётся с обновления *)
			pendMin: INTEGER;	(* наименьший размер за время ожидания (-1 — размер только рос) *)
			dead: BOOLEAN;		(* состояние потеряно (Poison): динамическая таблица больше не используется *)
			size, count, head, wpos: INTEGER;
			data: ARRAY ringCap OF BYTE;
			eoff, enl, evl: ARRAY maxEnt OF INTEGER
		END;

		Decoder* = RECORD
			limit: INTEGER;		(* наибольший размер таблицы, который разрешил декодер (наши SETTINGS) *)
			need: BOOLEAN;		(* предел упал ниже текущего размера: следующий блок обязан начаться с обновления *)
			cap: INTEGER;		(* текущий предел размера *)
			size: INTEGER;		(* размер таблицы по RFC 7541, 4.1: 32 + имя + значение на запись *)
			count: INTEGER;
			head: INTEGER;		(* индекс самой новой записи в кольце *)
			wpos: INTEGER;		(* куда писать байты следующей записи *)
			data: ARRAY ringCap OF BYTE;
			eoff, enl, evl: ARRAY maxEnt OF INTEGER
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)
		sName, sVal: ARRAY 62 OF ARRAY 32 OF SHORTCHAR;
		sNL, sVL: ARRAY 62 OF INTEGER;
		hCode, hLen: ARRAY 257 OF INTEGER;
		t0, t1: ARRAY 520 OF INTEGER;	(* дерево декодирования: >= 0 — узел, < 0 — лист -(символ+1) *)
		nodes: INTEGER;

	(* --- таблицы --------------------------------------------------------------------- *)

	PROCEDURE S1 (i: INTEGER; IN n, v: ARRAY OF SHORTCHAR);
	BEGIN
		sName[i] := n$; sVal[i] := v$; sNL[i] := LEN(n$); sVL[i] := LEN(v$)
	END S1;

	PROCEDURE H (sym, code, len: INTEGER);
		VAR i, node, bit, c: INTEGER;
	BEGIN
		hCode[sym] := code; hLen[sym] := len;
		node := 0;
		FOR i := len - 1 TO 0 BY -1 DO
			bit := ASH(code, -i) MOD 2;
			IF i = 0 THEN
				IF bit = 0 THEN t0[node] := -(sym + 1) ELSE t1[node] := -(sym + 1) END
			ELSE
				IF bit = 0 THEN c := t0[node] ELSE c := t1[node] END;
				IF c = 0 THEN
					c := nodes; INC(nodes);
					IF bit = 0 THEN t0[node] := c ELSE t1[node] := c END
				END;
				node := c
			END
		END
	END H;

	PROCEDURE InitTables;
	BEGIN
		nodes := 1;
		S1(1, ":authority", "");
		S1(2, ":method", "GET");
		S1(3, ":method", "POST");
		S1(4, ":path", "/");
		S1(5, ":path", "/index.html");
		S1(6, ":scheme", "http");
		S1(7, ":scheme", "https");
		S1(8, ":status", "200");
		S1(9, ":status", "204");
		S1(10, ":status", "206");
		S1(11, ":status", "304");
		S1(12, ":status", "400");
		S1(13, ":status", "404");
		S1(14, ":status", "500");
		S1(15, "accept-charset", "");
		S1(16, "accept-encoding", "gzip, deflate");
		S1(17, "accept-language", "");
		S1(18, "accept-ranges", "");
		S1(19, "accept", "");
		S1(20, "access-control-allow-origin", "");
		S1(21, "age", "");
		S1(22, "allow", "");
		S1(23, "authorization", "");
		S1(24, "cache-control", "");
		S1(25, "content-disposition", "");
		S1(26, "content-encoding", "");
		S1(27, "content-language", "");
		S1(28, "content-length", "");
		S1(29, "content-location", "");
		S1(30, "content-range", "");
		S1(31, "content-type", "");
		S1(32, "cookie", "");
		S1(33, "date", "");
		S1(34, "etag", "");
		S1(35, "expect", "");
		S1(36, "expires", "");
		S1(37, "from", "");
		S1(38, "host", "");
		S1(39, "if-match", "");
		S1(40, "if-modified-since", "");
		S1(41, "if-none-match", "");
		S1(42, "if-range", "");
		S1(43, "if-unmodified-since", "");
		S1(44, "last-modified", "");
		S1(45, "link", "");
		S1(46, "location", "");
		S1(47, "max-forwards", "");
		S1(48, "proxy-authenticate", "");
		S1(49, "proxy-authorization", "");
		S1(50, "range", "");
		S1(51, "referer", "");
		S1(52, "refresh", "");
		S1(53, "retry-after", "");
		S1(54, "server", "");
		S1(55, "set-cookie", "");
		S1(56, "strict-transport-security", "");
		S1(57, "transfer-encoding", "");
		S1(58, "user-agent", "");
		S1(59, "vary", "");
		S1(60, "via", "");
		S1(61, "www-authenticate", "");
		H(0, 01FF8H, 13);
		H(1, 07FFFD8H, 23);
		H(2, 0FFFFFE2H, 28);
		H(3, 0FFFFFE3H, 28);
		H(4, 0FFFFFE4H, 28);
		H(5, 0FFFFFE5H, 28);
		H(6, 0FFFFFE6H, 28);
		H(7, 0FFFFFE7H, 28);
		H(8, 0FFFFFE8H, 28);
		H(9, 0FFFFEAH, 24);
		H(10, 03FFFFFFCH, 30);
		H(11, 0FFFFFE9H, 28);
		H(12, 0FFFFFEAH, 28);
		H(13, 03FFFFFFDH, 30);
		H(14, 0FFFFFEBH, 28);
		H(15, 0FFFFFECH, 28);
		H(16, 0FFFFFEDH, 28);
		H(17, 0FFFFFEEH, 28);
		H(18, 0FFFFFEFH, 28);
		H(19, 0FFFFFF0H, 28);
		H(20, 0FFFFFF1H, 28);
		H(21, 0FFFFFF2H, 28);
		H(22, 03FFFFFFEH, 30);
		H(23, 0FFFFFF3H, 28);
		H(24, 0FFFFFF4H, 28);
		H(25, 0FFFFFF5H, 28);
		H(26, 0FFFFFF6H, 28);
		H(27, 0FFFFFF7H, 28);
		H(28, 0FFFFFF8H, 28);
		H(29, 0FFFFFF9H, 28);
		H(30, 0FFFFFFAH, 28);
		H(31, 0FFFFFFBH, 28);
		H(32, 014H, 6);
		H(33, 03F8H, 10);
		H(34, 03F9H, 10);
		H(35, 0FFAH, 12);
		H(36, 01FF9H, 13);
		H(37, 015H, 6);
		H(38, 0F8H, 8);
		H(39, 07FAH, 11);
		H(40, 03FAH, 10);
		H(41, 03FBH, 10);
		H(42, 0F9H, 8);
		H(43, 07FBH, 11);
		H(44, 0FAH, 8);
		H(45, 016H, 6);
		H(46, 017H, 6);
		H(47, 018H, 6);
		H(48, 00H, 5);
		H(49, 01H, 5);
		H(50, 02H, 5);
		H(51, 019H, 6);
		H(52, 01AH, 6);
		H(53, 01BH, 6);
		H(54, 01CH, 6);
		H(55, 01DH, 6);
		H(56, 01EH, 6);
		H(57, 01FH, 6);
		H(58, 05CH, 7);
		H(59, 0FBH, 8);
		H(60, 07FFCH, 15);
		H(61, 020H, 6);
		H(62, 0FFBH, 12);
		H(63, 03FCH, 10);
		H(64, 01FFAH, 13);
		H(65, 021H, 6);
		H(66, 05DH, 7);
		H(67, 05EH, 7);
		H(68, 05FH, 7);
		H(69, 060H, 7);
		H(70, 061H, 7);
		H(71, 062H, 7);
		H(72, 063H, 7);
		H(73, 064H, 7);
		H(74, 065H, 7);
		H(75, 066H, 7);
		H(76, 067H, 7);
		H(77, 068H, 7);
		H(78, 069H, 7);
		H(79, 06AH, 7);
		H(80, 06BH, 7);
		H(81, 06CH, 7);
		H(82, 06DH, 7);
		H(83, 06EH, 7);
		H(84, 06FH, 7);
		H(85, 070H, 7);
		H(86, 071H, 7);
		H(87, 072H, 7);
		H(88, 0FCH, 8);
		H(89, 073H, 7);
		H(90, 0FDH, 8);
		H(91, 01FFBH, 13);
		H(92, 07FFF0H, 19);
		H(93, 01FFCH, 13);
		H(94, 03FFCH, 14);
		H(95, 022H, 6);
		H(96, 07FFDH, 15);
		H(97, 03H, 5);
		H(98, 023H, 6);
		H(99, 04H, 5);
		H(100, 024H, 6);
		H(101, 05H, 5);
		H(102, 025H, 6);
		H(103, 026H, 6);
		H(104, 027H, 6);
		H(105, 06H, 5);
		H(106, 074H, 7);
		H(107, 075H, 7);
		H(108, 028H, 6);
		H(109, 029H, 6);
		H(110, 02AH, 6);
		H(111, 07H, 5);
		H(112, 02BH, 6);
		H(113, 076H, 7);
		H(114, 02CH, 6);
		H(115, 08H, 5);
		H(116, 09H, 5);
		H(117, 02DH, 6);
		H(118, 077H, 7);
		H(119, 078H, 7);
		H(120, 079H, 7);
		H(121, 07AH, 7);
		H(122, 07BH, 7);
		H(123, 07FFEH, 15);
		H(124, 07FCH, 11);
		H(125, 03FFDH, 14);
		H(126, 01FFDH, 13);
		H(127, 0FFFFFFCH, 28);
		H(128, 0FFFE6H, 20);
		H(129, 03FFFD2H, 22);
		H(130, 0FFFE7H, 20);
		H(131, 0FFFE8H, 20);
		H(132, 03FFFD3H, 22);
		H(133, 03FFFD4H, 22);
		H(134, 03FFFD5H, 22);
		H(135, 07FFFD9H, 23);
		H(136, 03FFFD6H, 22);
		H(137, 07FFFDAH, 23);
		H(138, 07FFFDBH, 23);
		H(139, 07FFFDCH, 23);
		H(140, 07FFFDDH, 23);
		H(141, 07FFFDEH, 23);
		H(142, 0FFFFEBH, 24);
		H(143, 07FFFDFH, 23);
		H(144, 0FFFFECH, 24);
		H(145, 0FFFFEDH, 24);
		H(146, 03FFFD7H, 22);
		H(147, 07FFFE0H, 23);
		H(148, 0FFFFEEH, 24);
		H(149, 07FFFE1H, 23);
		H(150, 07FFFE2H, 23);
		H(151, 07FFFE3H, 23);
		H(152, 07FFFE4H, 23);
		H(153, 01FFFDCH, 21);
		H(154, 03FFFD8H, 22);
		H(155, 07FFFE5H, 23);
		H(156, 03FFFD9H, 22);
		H(157, 07FFFE6H, 23);
		H(158, 07FFFE7H, 23);
		H(159, 0FFFFEFH, 24);
		H(160, 03FFFDAH, 22);
		H(161, 01FFFDDH, 21);
		H(162, 0FFFE9H, 20);
		H(163, 03FFFDBH, 22);
		H(164, 03FFFDCH, 22);
		H(165, 07FFFE8H, 23);
		H(166, 07FFFE9H, 23);
		H(167, 01FFFDEH, 21);
		H(168, 07FFFEAH, 23);
		H(169, 03FFFDDH, 22);
		H(170, 03FFFDEH, 22);
		H(171, 0FFFFF0H, 24);
		H(172, 01FFFDFH, 21);
		H(173, 03FFFDFH, 22);
		H(174, 07FFFEBH, 23);
		H(175, 07FFFECH, 23);
		H(176, 01FFFE0H, 21);
		H(177, 01FFFE1H, 21);
		H(178, 03FFFE0H, 22);
		H(179, 01FFFE2H, 21);
		H(180, 07FFFEDH, 23);
		H(181, 03FFFE1H, 22);
		H(182, 07FFFEEH, 23);
		H(183, 07FFFEFH, 23);
		H(184, 0FFFEAH, 20);
		H(185, 03FFFE2H, 22);
		H(186, 03FFFE3H, 22);
		H(187, 03FFFE4H, 22);
		H(188, 07FFFF0H, 23);
		H(189, 03FFFE5H, 22);
		H(190, 03FFFE6H, 22);
		H(191, 07FFFF1H, 23);
		H(192, 03FFFFE0H, 26);
		H(193, 03FFFFE1H, 26);
		H(194, 0FFFEBH, 20);
		H(195, 07FFF1H, 19);
		H(196, 03FFFE7H, 22);
		H(197, 07FFFF2H, 23);
		H(198, 03FFFE8H, 22);
		H(199, 01FFFFECH, 25);
		H(200, 03FFFFE2H, 26);
		H(201, 03FFFFE3H, 26);
		H(202, 03FFFFE4H, 26);
		H(203, 07FFFFDEH, 27);
		H(204, 07FFFFDFH, 27);
		H(205, 03FFFFE5H, 26);
		H(206, 0FFFFF1H, 24);
		H(207, 01FFFFEDH, 25);
		H(208, 07FFF2H, 19);
		H(209, 01FFFE3H, 21);
		H(210, 03FFFFE6H, 26);
		H(211, 07FFFFE0H, 27);
		H(212, 07FFFFE1H, 27);
		H(213, 03FFFFE7H, 26);
		H(214, 07FFFFE2H, 27);
		H(215, 0FFFFF2H, 24);
		H(216, 01FFFE4H, 21);
		H(217, 01FFFE5H, 21);
		H(218, 03FFFFE8H, 26);
		H(219, 03FFFFE9H, 26);
		H(220, 0FFFFFFDH, 28);
		H(221, 07FFFFE3H, 27);
		H(222, 07FFFFE4H, 27);
		H(223, 07FFFFE5H, 27);
		H(224, 0FFFECH, 20);
		H(225, 0FFFFF3H, 24);
		H(226, 0FFFEDH, 20);
		H(227, 01FFFE6H, 21);
		H(228, 03FFFE9H, 22);
		H(229, 01FFFE7H, 21);
		H(230, 01FFFE8H, 21);
		H(231, 07FFFF3H, 23);
		H(232, 03FFFEAH, 22);
		H(233, 03FFFEBH, 22);
		H(234, 01FFFFEEH, 25);
		H(235, 01FFFFEFH, 25);
		H(236, 0FFFFF4H, 24);
		H(237, 0FFFFF5H, 24);
		H(238, 03FFFFEAH, 26);
		H(239, 07FFFF4H, 23);
		H(240, 03FFFFEBH, 26);
		H(241, 07FFFFE6H, 27);
		H(242, 03FFFFECH, 26);
		H(243, 03FFFFEDH, 26);
		H(244, 07FFFFE7H, 27);
		H(245, 07FFFFE8H, 27);
		H(246, 07FFFFE9H, 27);
		H(247, 07FFFFEAH, 27);
		H(248, 07FFFFEBH, 27);
		H(249, 0FFFFFFEH, 28);
		H(250, 07FFFFECH, 27);
		H(251, 07FFFFEDH, 27);
		H(252, 07FFFFEEH, 27);
		H(253, 07FFFFEFH, 27);
		H(254, 07FFFFF0H, 27);
		H(255, 03FFFFEEH, 26);
		H(256, 03FFFFFFFH, 30);
	END InitTables;

	(* --- Huffman --------------------------------------------------------------------- *)

	PROCEDURE HuffLen* (IN x: ARRAY OF BYTE; beg, len: INTEGER): INTEGER;
		(** Длина в байтах закодированной по Huffman строки x[beg, beg+len). *)
		VAR i: INTEGER; bits: LONGINT;
	BEGIN
		bits := 0;
		FOR i := beg TO beg + len - 1 DO INC(bits, hLen[x[i] MOD 256]) END;
		RETURN SHORT((bits + 7) DIV 8)
	END HuffLen;

	PROCEDURE HuffPut (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; IN x: ARRAY OF BYTE; beg, len: INTEGER);
		(* Huffman-кодирование; место проверено вызывающим *)
		VAR i, s: INTEGER; acc: LONGINT; nbits: INTEGER;
	BEGIN
		acc := 0; nbits := 0;
		FOR i := beg TO beg + len - 1 DO
			s := x[i] MOD 256;
			acc := ASH(acc, hLen[s]) + hCode[s]; INC(nbits, hLen[s]);
			WHILE nbits >= 8 DO
				DEC(nbits, 8);
				out[pos] := S.VAL(BYTE, SHORT(ASH(acc, -nbits) MOD 256)); INC(pos)
			END;
			acc := acc MOD ASH(1, nbits)
		END;
		IF nbits > 0 THEN
			out[pos] := S.VAL(BYTE, SHORT((ASH(acc, 8 - nbits) + ASH(1, 8 - nbits) - 1) MOD 256)); INC(pos)
		END
	END HuffPut;

	PROCEDURE HuffGet* (IN b: ARRAY OF BYTE; beg, end: INTEGER; VAR f: Fields): BOOLEAN;
		(* Huffman-декодирование b[beg, end) в конец f.buf; FALSE — ошибка (EOS, лишние биты, не из единиц) *)
		VAR i, bit, node, c, k, pad: INTEGER; ones: BOOLEAN;
	BEGIN
		node := 0; pad := 0; ones := TRUE;
		FOR i := beg TO end - 1 DO
			FOR k := 7 TO 0 BY -1 DO
				bit := ASH(b[i] MOD 256, -k) MOD 2;
				IF bit = 0 THEN c := t0[node] ELSE c := t1[node] END;
				INC(pad); IF bit = 0 THEN ones := FALSE END;
				IF c < 0 THEN
					c := -c - 1;
					IF c = eos THEN RETURN FALSE END;
					IF f.len >= LEN(f.buf^) THEN RETURN FALSE END;
					f.buf[f.len] := S.VAL(BYTE, c); INC(f.len);
					node := 0; pad := 0; ones := TRUE
				ELSIF c = 0 THEN RETURN FALSE
				ELSE node := c END
			END
		END;
		RETURN (pad <= 7) & ones
	END HuffGet;

	(* --- целые и строки ------------------------------------------------------------------- *)

	PROCEDURE PutInt* (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; prefix, flags, v: INTEGER): BOOLEAN;
		(** Целое с префиксом prefix бит (RFC 7541, 5.1); flags — старшие биты первого байта. *)
		VAR mask: INTEGER;
	BEGIN
		mask := ASH(1, prefix) - 1;
		IF pos >= LEN(out) THEN RETURN FALSE END;
		IF v < mask THEN out[pos] := S.VAL(BYTE, SHORT((flags + v) MOD 256)); INC(pos); RETURN TRUE END;
		out[pos] := S.VAL(BYTE, SHORT((flags + mask) MOD 256)); INC(pos);
		DEC(v, mask);
		WHILE v >= 128 DO
			IF pos >= LEN(out) THEN RETURN FALSE END;
			out[pos] := S.VAL(BYTE, SHORT(v MOD 128 + 128)); INC(pos); v := v DIV 128
		END;
		IF pos >= LEN(out) THEN RETURN FALSE END;
		out[pos] := S.VAL(BYTE, v); INC(pos);
		RETURN TRUE
	END PutInt;

	PROCEDURE GetInt* (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end, prefix: INTEGER; OUT v: INTEGER): BOOLEAN;
		(** Целое с префиксом prefix бит; значение больше 2^28 — отказ. *)
		VAR mask, m, x: INTEGER;
	BEGIN
		v := 0;
		IF pos >= end THEN RETURN FALSE END;
		mask := ASH(1, prefix) - 1;
		v := b[pos] MOD 256 MOD (mask + 1); INC(pos);
		IF v < mask THEN RETURN TRUE END;
		m := 0;
		LOOP
			IF pos >= end THEN RETURN FALSE END;
			x := b[pos] MOD 256; INC(pos);
			IF m > 21 THEN RETURN FALSE END;
			INC(v, ASH(x MOD 128, m)); INC(m, 7);
			IF v > 268435456 THEN RETURN FALSE END;
			IF x < 128 THEN RETURN TRUE END
		END
	END GetInt;

	PROCEDURE PutStr* (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; prefix, flags: INTEGER; IN x: ARRAY OF BYTE;
			beg, len: INTEGER): BOOLEAN;
		(** Строка x[beg, beg+len): длина — целое с префиксом prefix бит, флаг Huffman — бит над ним, flags — биты выше
			(HPACK: 7, 0; QPACK — ещё 5 и 3, ADR 0139). Huffman, если короче. FALSE — нет места. *)
		VAR hl, i: INTEGER;
	BEGIN
		hl := HuffLen(x, beg, len);
		IF hl < len THEN
			IF ~PutInt(out, pos, prefix, flags + ASH(1, prefix), hl) OR (pos + hl > LEN(out)) THEN RETURN FALSE END;
			HuffPut(out, pos, x, beg, len)
		ELSE
			IF ~PutInt(out, pos, prefix, flags, len) OR (pos + len > LEN(out)) THEN RETURN FALSE END;
			FOR i := 0 TO len - 1 DO out[pos + i] := x[beg + i] END;
			INC(pos, len)
		END;
		RETURN TRUE
	END PutStr;

	PROCEDURE PutString (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; IN x: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN;
	BEGIN
		RETURN PutStr(out, pos, 7, 0, x, beg, len)
	END PutString;

	(* --- кодировщик ------------------------------------------------------------------------ *)

	PROCEDURE Same (IN a: ARRAY OF BYTE; ab, al: INTEGER; IN s: ARRAY OF SHORTCHAR; sl: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF al # sl THEN RETURN FALSE END;
		FOR i := 0 TO al - 1 DO IF a[ab + i] MOD 256 # ORD(s[i]) THEN RETURN FALSE END END;
		RETURN TRUE
	END Same;

	PROCEDURE Encode* (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; IN name: ARRAY OF BYTE; nb, nl: INTEGER;
			IN val: ARRAY OF BYTE; vb, vl: INTEGER): BOOLEAN;
		(** Одно поле: индекс статической таблицы при полном совпадении, иначе литерал без индексации
			(имя — индексом статической таблицы или строкой). FALSE — нет места в out (pos не определён). *)
		VAR i, nameIdx, found: INTEGER;
	BEGIN
		nameIdx := 0; found := 0;
		FOR i := 1 TO 61 DO
			IF Same(name, nb, nl, sName[i], sNL[i]) THEN
				IF nameIdx = 0 THEN nameIdx := i END;
				IF Same(val, vb, vl, sVal[i], sVL[i]) THEN found := i; i := 61 END
			END
		END;
		IF found > 0 THEN RETURN PutInt(out, pos, 7, 128, found) END;
		IF ~PutInt(out, pos, 4, 0, nameIdx) THEN RETURN FALSE END;
		IF nameIdx = 0 THEN IF ~PutString(out, pos, name, nb, nl) THEN RETURN FALSE END END;
		RETURN PutString(out, pos, val, vb, vl)
	END Encode;

	PROCEDURE EncodeStr* (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; IN name, val: ARRAY OF SHORTCHAR): BOOLEAN;
		(** То же для строк (имя — строчными буквами). *)
		VAR nb, vb: ARRAY 256 OF BYTE; i, nl, vl: INTEGER;
	BEGIN
		nl := LEN(name$); vl := LEN(val$);
		IF (nl > 256) OR (vl > 256) THEN RETURN FALSE END;
		FOR i := 0 TO nl - 1 DO nb[i] := S.VAL(BYTE, ORD(name[i])) END;
		FOR i := 0 TO vl - 1 DO vb[i] := S.VAL(BYTE, ORD(val[i])) END;
		RETURN Encode(out, pos, nb, 0, nl, vb, 0, vl)
	END EncodeStr;

	(* --- кодировщик с динамической таблицей (ADR 0118) ------------------------------------------ *)

	PROCEDURE NameLike (IN a: ARRAY OF BYTE; ab, al: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		RETURN Same(a, ab, al, s, LEN(s$))
	END NameLike;

	PROCEDURE IsNever (IN n: ARRAY OF BYTE; nb, nl: INTEGER): BOOLEAN;
		(* поле с секретом: литерал «никогда не индексировать» (RFC 7541, 7.1.3) *)
	BEGIN
		RETURN NameLike(n, nb, nl, "cookie") OR NameLike(n, nb, nl, "set-cookie") OR NameLike(n, nb, nl, "authorization")
			OR NameLike(n, nb, nl, "proxy-authorization")
	END IsNever;

	PROCEDURE IsVolatile (IN n: ARRAY OF BYTE; nb, nl: INTEGER): BOOLEAN;
		(* значение почти каждый раз новое: в таблицу не кладём, литерал без индексации *)
	BEGIN
		RETURN NameLike(n, nb, nl, "content-length") OR NameLike(n, nb, nl, "date") OR NameLike(n, nb, nl, "etag")
			OR NameLike(n, nb, nl, "last-modified") OR NameLike(n, nb, nl, "expires") OR NameLike(n, nb, nl, "age")
			OR NameLike(n, nb, nl, "location") OR NameLike(n, nb, nl, "content-range") OR NameLike(n, nb, nl, "retry-after")
			OR NameLike(n, nb, nl, "if-modified-since") OR NameLike(n, nb, nl, "if-none-match") OR NameLike(n, nb, nl, "range")
	END IsVolatile;

	PROCEDURE (VAR e: Encoder) Init*, NEW;
		(** Таблица пуста, размер — tableMax (значение SETTINGS_HEADER_TABLE_SIZE по умолчанию). *)
	BEGIN
		e.peer := tableMax; e.cap := tableMax; e.pend := FALSE; e.pendMin := -1; e.dead := FALSE;
		e.size := 0; e.count := 0; e.head := 0; e.wpos := 0
	END Init;

	PROCEDURE (VAR e: Encoder) Size* (): INTEGER, NEW;
	BEGIN RETURN e.size
	END Size;

	PROCEDURE (VAR e: Encoder) Count* (): INTEGER, NEW;
	BEGIN RETURN e.count
	END Count;

	PROCEDURE (VAR e: Encoder) Cap* (): INTEGER, NEW;
		(** Размер таблицы, объявленный собеседнику. *)
	BEGIN RETURN e.cap
	END Cap;

	PROCEDURE (VAR e: Encoder) Evict, NEW;
		VAR old: INTEGER;
	BEGIN
		old := (e.head - e.count + 1 + maxEnt) MOD maxEnt;
		DEC(e.size, 32 + e.enl[old] + e.evl[old]); DEC(e.count)
	END Evict;

	PROCEDURE (VAR e: Encoder) SetPeerLimit* (n: INTEGER), NEW;
		(** SETTINGS_HEADER_TABLE_SIZE собеседника. Таблица не больше n и tableMax; при смене размера следующий блок
			(BeginBlock) начнётся с обновления размера, при уменьшении таблица усекается сразу. *)
		VAR c: INTEGER;
	BEGIN
		IF (n < 0) OR (n > tableMax) THEN c := tableMax ELSE c := n END;
		e.peer := n;
		IF c = e.cap THEN RETURN END;
		IF c < e.cap THEN
			IF (e.pendMin < 0) OR (c < e.pendMin) THEN e.pendMin := c END
		END;
		e.pend := TRUE; e.cap := c;
		WHILE (e.count > 0) & (e.size > e.cap) DO e.Evict END
	END SetPeerLimit;

	PROCEDURE (VAR e: Encoder) BeginBlock* (VAR out: ARRAY OF BYTE; VAR pos: INTEGER): BOOLEAN, NEW;
		(** Начало блока заголовков: если размер таблицы менялся — обновление размера (RFC 7541, 4.2): сначала наименьшее
			значение за время ожидания, потом итоговое. Звать перед первым полем каждого блока. *)
	BEGIN
		IF e.pend THEN
			IF (e.pendMin >= 0) & (e.pendMin < e.cap) THEN
				IF ~PutInt(out, pos, 5, 32, e.pendMin) THEN RETURN FALSE END
			END;
			IF ~PutInt(out, pos, 5, 32, e.cap) THEN RETURN FALSE END;
			e.pend := FALSE; e.pendMin := -1
		END;
		RETURN TRUE
	END BeginBlock;

	PROCEDURE (VAR e: Encoder) Poison*, NEW;
		(** Блок, в который уже попали поля, не будет отправлен: таблица собеседника отстала от нашей. Динамическая таблица
			больше не используется (поля идут литералами), остаток соединения живёт. Обновление размера из потерянного
			блока тоже не дошло: следующий блок начнётся с обновлений 0 и текущего размера (RFC 7541, 4.2: после
			уменьшения SETTINGS_HEADER_TABLE_SIZE строгий декодер ждёт обновления; 0 лишь очищает таблицу, которой мы
			больше не пользуемся). *)
	BEGIN
		e.dead := TRUE;
		IF ~(mutNoRearm IN mutations) THEN e.pend := TRUE; e.pendMin := 0 END
	END Poison;

	PROCEDURE (VAR e: Encoder) Match (ent, from: INTEGER; IN x: ARRAY OF BYTE; xb, xl: INTEGER): BOOLEAN, NEW;
		VAR k, p: INTEGER;
	BEGIN
		p := e.eoff[ent] + from;
		FOR k := 0 TO xl - 1 DO
			IF e.data[(p + k) MOD ringCap] # x[xb + k] THEN RETURN FALSE END
		END;
		RETURN TRUE
	END Match;

	PROCEDURE (VAR e: Encoder) Find (IN name: ARRAY OF BYTE; nb, nl: INTEGER; IN val: ARRAY OF BYTE; vb, vl: INTEGER;
			OUT nameIdx: INTEGER): INTEGER, NEW;
		(* индекс HPACK (от 62) записи с тем же именем и значением, иначе 0; nameIdx — запись с тем же именем или 0 *)
		VAR i, ent: INTEGER;
	BEGIN
		nameIdx := 0;
		FOR i := 1 TO e.count DO
			ent := (e.head - (i - 1) + maxEnt) MOD maxEnt;
			IF (e.enl[ent] = nl) & e.Match(ent, 0, name, nb, nl) THEN
				IF nameIdx = 0 THEN nameIdx := 61 + i END;
				IF (e.evl[ent] = vl) & e.Match(ent, nl, val, vb, vl) THEN RETURN 61 + i END
			END
		END;
		RETURN 0
	END Find;

	PROCEDURE (VAR e: Encoder) Add (IN name: ARRAY OF BYTE; nb, nl: INTEGER; IN val: ARRAY OF BYTE; vb, vl: INTEGER), NEW;
		(* та же вытесняющая вставка, что у Decoder.Add: таблицы двух сторон обязаны совпасть *)
		VAR sz, i, ent: INTEGER;
	BEGIN
		sz := 32 + nl + vl;
		WHILE (e.count > 0) & (e.size + sz > e.cap) DO e.Evict END;
		IF sz > e.cap THEN RETURN END;
		e.head := (e.head + 1) MOD maxEnt; ent := e.head;
		e.eoff[ent] := e.wpos; e.enl[ent] := nl; e.evl[ent] := vl;
		FOR i := 0 TO nl - 1 DO e.data[(e.wpos + i) MOD ringCap] := name[nb + i] END;
		FOR i := 0 TO vl - 1 DO e.data[(e.wpos + nl + i) MOD ringCap] := val[vb + i] END;
		e.wpos := (e.wpos + nl + vl) MOD ringCap;
		INC(e.size, sz); INC(e.count)
	END Add;

	PROCEDURE (VAR e: Encoder) Encode* (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; IN name: ARRAY OF BYTE; nb, nl: INTEGER;
			IN val: ARRAY OF BYTE; vb, vl: INTEGER): BOOLEAN, NEW;
		(** Одно поле: индекс статической или динамической таблицы при полном совпадении; иначе литерал — с индексацией
			(поле попадает в таблицу, если не секретное и не изменчивое и невелико), без индексации или «никогда не
			индексировать». Таблица меняется только после того, как поле целиком записано. FALSE — нет места в out. *)
		VAR i, nameIdx, found, dyn, dynName, first: INTEGER; use, never: BOOLEAN;
	BEGIN
		nameIdx := 0; found := 0;
		FOR i := 1 TO 61 DO
			IF Same(name, nb, nl, sName[i], sNL[i]) THEN
				IF nameIdx = 0 THEN nameIdx := i END;
				IF Same(val, vb, vl, sVal[i], sVL[i]) THEN found := i; i := 61 END
			END
		END;
		IF found > 0 THEN RETURN PutInt(out, pos, 7, 128, found) END;
		never := IsNever(name, nb, nl);
		use := ~never & ~e.dead & (e.cap > 0) & ~IsVolatile(name, nb, nl);
		IF use THEN
			dyn := e.Find(name, nb, nl, val, vb, vl, dynName);
			IF dyn > 0 THEN RETURN PutInt(out, pos, 7, 128, dyn) END;
			IF nameIdx = 0 THEN nameIdx := dynName END;
			IF 32 + nl + vl <= e.cap DIV 4 THEN
				IF ~PutInt(out, pos, 6, 64, nameIdx) THEN RETURN FALSE END;
				IF nameIdx = 0 THEN IF ~PutString(out, pos, name, nb, nl) THEN RETURN FALSE END END;
				IF ~PutString(out, pos, val, vb, vl) THEN RETURN FALSE END;
				e.Add(name, nb, nl, val, vb, vl);
				RETURN TRUE
			END
		END;
		IF never THEN first := 16 ELSE first := 0 END;
		IF ~PutInt(out, pos, 4, first, nameIdx) THEN RETURN FALSE END;
		IF nameIdx = 0 THEN IF ~PutString(out, pos, name, nb, nl) THEN RETURN FALSE END END;
		RETURN PutString(out, pos, val, vb, vl)
	END Encode;

	PROCEDURE (VAR e: Encoder) EncodeStr* (VAR out: ARRAY OF BYTE; VAR pos: INTEGER; IN name, val: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		(** То же для строк (имя — строчными буквами). *)
		VAR nb, vb: ARRAY 256 OF BYTE; i, nl, vl: INTEGER;
	BEGIN
		nl := LEN(name$); vl := LEN(val$);
		IF (nl > 256) OR (vl > 256) THEN RETURN FALSE END;
		FOR i := 0 TO nl - 1 DO nb[i] := S.VAL(BYTE, ORD(name[i])) END;
		FOR i := 0 TO vl - 1 DO vb[i] := S.VAL(BYTE, ORD(val[i])) END;
		RETURN e.Encode(out, pos, nb, 0, nl, vb, 0, vl)
	END EncodeStr;

	(* --- поля ------------------------------------------------------------------------------ *)

	PROCEDURE (VAR f: Fields) Init* (cap: INTEGER), NEW;
		(** Буфер на cap байт имён и значений. *)
	BEGIN
		NEW(f.buf, cap); f.n := 0; f.len := 0
	END Init;

	PROCEDURE (VAR f: Fields) Mark* (nstart, vstart: INTEGER): BOOLEAN, NEW;
		(** Дописать поле: имя — buf[nstart, vstart), значение — buf[vstart, len) (для QPACK: байты положены через HuffGet,
			GetString или PutBytes). FALSE — больше maxFields. *)
	BEGIN
		IF f.n >= maxFields THEN RETURN FALSE END;
		f.nb[f.n] := nstart; f.nl[f.n] := vstart - nstart; f.vb[f.n] := vstart; f.vl[f.n] := f.len - vstart;
		INC(f.n);
		RETURN TRUE
	END Mark;

	PROCEDURE (VAR f: Fields) PutBytes* (IN b: ARRAY OF BYTE; beg, n: INTEGER): BOOLEAN, NEW;
		(** Дописать n байт в конец buf; FALSE — не помещаются. *)
		VAR i: INTEGER;
	BEGIN
		IF f.len + n > LEN(f.buf^) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO f.buf[f.len + i] := b[beg + i] END;
		INC(f.len, n);
		RETURN TRUE
	END PutBytes;

	PROCEDURE (VAR f: Fields) Clear*, NEW;
	BEGIN
		f.n := 0; f.len := 0
	END Clear;

	PROCEDURE (VAR f: Fields) Is* (i: INTEGER; IN name: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		(** Имя поля i равно name (точно). *)
	BEGIN
		RETURN Same(f.buf^, f.nb[i], f.nl[i], name, LEN(name$))
	END Is;

	PROCEDURE (VAR f: Fields) ValueIs* (i: INTEGER; IN v: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
	BEGIN
		RETURN Same(f.buf^, f.vb[i], f.vl[i], v, LEN(v$))
	END ValueIs;

	PROCEDURE (VAR f: Fields) Get* (i: INTEGER; OUT name, val: ARRAY OF SHORTCHAR), NEW;
		(** Поле i строками (для тестов; байты ≥ 128 как есть). *)
		VAR k: INTEGER;
	BEGIN
		k := 0;
		WHILE (k < f.nl[i]) & (k < LEN(name) - 1) DO name[k] := SHORT(CHR(f.buf[f.nb[i] + k] MOD 256)); INC(k) END;
		name[k] := 0X; k := 0;
		WHILE (k < f.vl[i]) & (k < LEN(val) - 1) DO val[k] := SHORT(CHR(f.buf[f.vb[i] + k] MOD 256)); INC(k) END;
		val[k] := 0X
	END Get;

	(* --- декодер --------------------------------------------------------------------------- *)

	PROCEDURE (VAR d: Decoder) Init* (limit: INTEGER), NEW;
		(** Декодер; limit — наибольший размер таблицы (не больше tableMax), он же начальный. *)
	BEGIN
		IF limit > tableMax THEN limit := tableMax END;
		d.limit := limit; d.cap := limit; d.need := FALSE; d.size := 0; d.count := 0; d.head := 0; d.wpos := 0
	END Init;

	PROCEDURE (VAR d: Decoder) Size* (): INTEGER, NEW;
		(** Размер динамической таблицы по RFC 7541, 4.1. *)
	BEGIN RETURN d.size
	END Size;

	PROCEDURE (VAR d: Decoder) Count* (): INTEGER, NEW;
	BEGIN RETURN d.count
	END Count;

	PROCEDURE (VAR d: Decoder) Evict, NEW;
		VAR old: INTEGER;
	BEGIN
		old := (d.head - d.count + 1 + maxEnt) MOD maxEnt;
		DEC(d.size, 32 + d.enl[old] + d.evl[old]); DEC(d.count)
	END Evict;

	PROCEDURE (VAR d: Decoder) SetCap (c: INTEGER), NEW;
	BEGIN
		d.cap := c;
		WHILE (d.count > 0) & (d.size > d.cap) DO d.Evict END
	END SetCap;

	PROCEDURE (VAR d: Decoder) Add (IN x: ARRAY OF BYTE; nb, nl, vb, vl: INTEGER), NEW;
		VAR sz, i, e: INTEGER;
	BEGIN
		sz := 32 + nl + vl;
		WHILE (d.count > 0) & (d.size + sz > d.cap) DO d.Evict END;
		IF sz > d.cap THEN RETURN END;
		d.head := (d.head + 1) MOD maxEnt; e := d.head;
		d.eoff[e] := d.wpos; d.enl[e] := nl; d.evl[e] := vl;
		FOR i := 0 TO nl - 1 DO d.data[(d.wpos + i) MOD ringCap] := x[nb + i] END;
		FOR i := 0 TO vl - 1 DO d.data[(d.wpos + nl + i) MOD ringCap] := x[vb + i] END;
		d.wpos := (d.wpos + nl + vl) MOD ringCap;
		INC(d.size, sz); INC(d.count)
	END Add;

	PROCEDURE (VAR d: Decoder) SetLimit* (n: INTEGER), NEW;
		(** Новый предел таблицы (наш SETTINGS_HEADER_TABLE_SIZE), звать, когда собеседник подтвердил SETTINGS (ACK).
			Предел ниже текущего размера: первый следующий блок обязан начаться с обновления размера не больше предела
			(RFC 7541, 4.2), иначе Decode вернёт malformed. Больше tableMax — tableMax. *)
	BEGIN
		IF (n < 0) OR (n > tableMax) THEN n := tableMax END;
		d.limit := n;
		IF (n < d.cap) & ~(mutNoNeed IN mutations) THEN d.need := TRUE END
	END SetLimit;

	PROCEDURE (VAR d: Decoder) Entry* (i: INTEGER; OUT name, val: ARRAY OF SHORTCHAR), NEW;
		(** Запись динамической таблицы i (1 — самая новая) строками, для тестов. *)
		VAR e, k: INTEGER;
	BEGIN
		e := (d.head - (i - 1) + maxEnt) MOD maxEnt;
		FOR k := 0 TO d.enl[e] - 1 DO name[k] := SHORT(CHR(d.data[(d.eoff[e] + k) MOD ringCap] MOD 256)) END;
		name[d.enl[e]] := 0X;
		FOR k := 0 TO d.evl[e] - 1 DO val[k] := SHORT(CHR(d.data[(d.eoff[e] + d.enl[e] + k) MOD ringCap] MOD 256)) END;
		val[d.evl[e]] := 0X
	END Entry;

	PROCEDURE (VAR f: Fields) Room (n: INTEGER): BOOLEAN, NEW;
	BEGIN
		RETURN f.len + n <= LEN(f.buf^)
	END Room;

	PROCEDURE (VAR d: Decoder) CopyName (idx: INTEGER; VAR f: Fields): BOOLEAN, NEW;
		(* имя записи idx в конец f.buf *)
		VAR i, e, n: INTEGER;
	BEGIN
		IF idx <= 61 THEN
			n := sNL[idx];
			IF ~f.Room(n) THEN RETURN FALSE END;
			FOR i := 0 TO n - 1 DO f.buf[f.len + i] := S.VAL(BYTE, ORD(sName[idx][i])) END
		ELSE
			e := (d.head - (idx - 62) + maxEnt) MOD maxEnt; n := d.enl[e];
			IF ~f.Room(n) THEN RETURN FALSE END;
			FOR i := 0 TO n - 1 DO f.buf[f.len + i] := d.data[(d.eoff[e] + i) MOD ringCap] END
		END;
		INC(f.len, n);
		RETURN TRUE
	END CopyName;

	PROCEDURE (VAR d: Decoder) CopyValue (idx: INTEGER; VAR f: Fields): BOOLEAN, NEW;
		VAR i, e, n: INTEGER;
	BEGIN
		IF idx <= 61 THEN
			n := sVL[idx];
			IF ~f.Room(n) THEN RETURN FALSE END;
			FOR i := 0 TO n - 1 DO f.buf[f.len + i] := S.VAL(BYTE, ORD(sVal[idx][i])) END
		ELSE
			e := (d.head - (idx - 62) + maxEnt) MOD maxEnt; n := d.evl[e];
			IF ~f.Room(n) THEN RETURN FALSE END;
			FOR i := 0 TO n - 1 DO f.buf[f.len + i] := d.data[(d.eoff[e] + d.enl[e] + i) MOD ringCap] END
		END;
		INC(f.len, n);
		RETURN TRUE
	END CopyValue;

	PROCEDURE GetString* (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end: INTEGER; VAR f: Fields; OUT res: INTEGER);
		(* строка (флаг Huffman, длина, байты) в конец f.buf *)
		VAR huff: BOOLEAN; n, i: INTEGER;
	BEGIN
		res := malformed;
		IF pos >= end THEN RETURN END;
		huff := b[pos] MOD 256 >= 128;
		IF ~GetInt(b, pos, end, 7, n) OR (n > end - pos) THEN RETURN END;
		IF huff THEN
			IF ~HuffGet(b, pos, pos + n, f) THEN
				IF f.len >= LEN(f.buf^) THEN res := tooBig END;
				RETURN
			END
		ELSE
			IF ~f.Room(n) THEN res := tooBig; RETURN END;
			FOR i := 0 TO n - 1 DO f.buf[f.len + i] := b[pos + i] END;
			INC(f.len, n)
		END;
		INC(pos, n);
		res := ok
	END GetString;

	PROCEDURE (VAR d: Decoder) Decode* (IN b: ARRAY OF BYTE; beg, len: INTEGER; VAR f: Fields): INTEGER, NEW;
		(** Блок заголовков b[beg, beg+len) в f (поля дописываются). Результат: ok, malformed (ошибка
			сжатия — соединение нельзя продолжать), tooBig (не поместилось в f.buf или maxFields — то же). *)
		VAR pos, end, idx, first, nstart, vstart, res, v, prefix: INTEGER; started, index: BOOLEAN;
	BEGIN
		pos := beg; end := beg + len; started := FALSE;
		WHILE pos < end DO
			first := b[pos] MOD 256;
			IF d.need & ((first < 32) OR (first >= 64)) THEN RETURN malformed END;
			IF first >= 128 THEN
				started := TRUE;
				IF ~GetInt(b, pos, end, 7, idx) OR (idx = 0) OR (idx > 61 + d.count) THEN RETURN malformed END;
				IF f.n >= maxFields THEN RETURN tooBig END;
				nstart := f.len;
				IF ~d.CopyName(idx, f) THEN RETURN tooBig END;
				vstart := f.len;
				IF ~d.CopyValue(idx, f) THEN RETURN tooBig END;
				f.nb[f.n] := nstart; f.nl[f.n] := vstart - nstart; f.vb[f.n] := vstart; f.vl[f.n] := f.len - vstart;
				INC(f.n)
			ELSIF (first >= 32) & (first < 64) THEN
				(* обновление размера таблицы: только в начале блока *)
				IF started THEN RETURN malformed END;
				IF ~GetInt(b, pos, end, 5, v) OR (v > d.limit) THEN RETURN malformed END;
				d.SetCap(v); d.need := FALSE
			ELSE
				started := TRUE;
				index := first >= 64;
				IF index THEN prefix := 6 ELSE prefix := 4 END;
				IF ~GetInt(b, pos, end, prefix, idx) OR (idx > 61 + d.count) THEN RETURN malformed END;
				IF f.n >= maxFields THEN RETURN tooBig END;
				nstart := f.len;
				IF idx > 0 THEN
					IF ~d.CopyName(idx, f) THEN RETURN tooBig END
				ELSE
					GetString(b, pos, end, f, res);
					IF res # ok THEN RETURN res END
				END;
				vstart := f.len;
				GetString(b, pos, end, f, res);
				IF res # ok THEN RETURN res END;
				f.nb[f.n] := nstart; f.nl[f.n] := vstart - nstart; f.vb[f.n] := vstart; f.vl[f.n] := f.len - vstart;
				IF index THEN d.Add(f.buf^, nstart, vstart - nstart, vstart, f.len - vstart) END;
				INC(f.n)
			END
		END;
		RETURN ok
	END Decode;

BEGIN
	InitTables
END WebHpack.

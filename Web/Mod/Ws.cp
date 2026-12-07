MODULE WebWs;
(** WebSocket (RFC 6455): кадры, маска, ключ рукопожатия, проверка UTF-8 и кодов закрытия.
	Чистый код над массивами байт, без соединений: им пользуются сервер (WebWsServer) и
	клиент (WebWsClient). Биты RSV обязаны быть 0, кроме RSV1 первого кадра текстового или двоичного сообщения при
	согласованном permessage-deflate (RFC 7692; кодек — WebWsDeflate): ParseHeaderX и op + rsv1 в PutHeader. *)

	IMPORT S := SYSTEM, CryptoHashes, CryptoSHA1, CryptoBase64;

	CONST
		rsv1* = 64;		(* добавляется к op в PutHeader: бит RSV1 (сообщение сжато) *)
		opCont* = 0; opText* = 1; opBin* = 2; opClose* = 8; opPing* = 9; opPong* = 10;

		(* результат ParseHeader *)
		need* = 0;		(* заголовок неполон *)
		ok* = 1;		(* заголовок разобран *)
		bad* = 2;		(* нарушение протокола — закрыть с 1002 *)
		tooBig* = 3;	(* полезная нагрузка больше предела — закрыть с 1009 *)

		(* коды закрытия *)
		cNormal* = 1000; cGoingAway* = 1001; cProtocol* = 1002; cUnsupported* = 1003;
		cNoStatus* = 1005; cBadData* = 1007; cPolicy* = 1008; cTooBig* = 1009; cInternal* = 1011;

	VAR
		guid: ARRAY 40 OF SHORTCHAR;

	PROCEDURE B (x: INTEGER): BYTE;
	BEGIN RETURN S.VAL(BYTE, x)
	END B;

	PROCEDURE AcceptKey* (IN key: ARRAY OF SHORTCHAR; OUT acc: ARRAY OF SHORTCHAR);
		(** Sec-WebSocket-Accept = base64(SHA-1(key + GUID)). acc — не короче 29. *)
		VAR h: CryptoHashes.Hash; d: ARRAY 20 OF SHORTCHAR; n, m: INTEGER;
	BEGIN
		h := CryptoSHA1.NewHash(); h.Initialize;
		n := 0; WHILE key[n] # 0X DO INC(n) END;
		h.Update(key, 0, n);
		m := 0; WHILE guid[m] # 0X DO INC(m) END;
		h.Update(guid, 0, m);
		h.GetHash(d, 0);
		CryptoBase64.Encode(d, 20, acc)
	END AcceptKey;

	PROCEDURE NewKey* (VAR seed: INTEGER; OUT key: ARRAY OF SHORTCHAR);
		(** Sec-WebSocket-Key: 16 байт из xorshift по seed (seed меняется), в base64. *)
		VAR raw: ARRAY 16 OF SHORTCHAR; i, x: INTEGER;
	BEGIN
		x := seed; IF x = 0 THEN x := 2463534 END;
		FOR i := 0 TO 15 DO
			x := S.VAL(INTEGER, S.VAL(SET, x) / S.VAL(SET, x * 8192));
			x := S.VAL(INTEGER, S.VAL(SET, x) / S.VAL(SET, x DIV 131072));
			x := S.VAL(INTEGER, S.VAL(SET, x) / S.VAL(SET, x * 32));
			raw[i] := SHORT(CHR(x DIV 256 MOD 256))
		END;
		seed := x;
		CryptoBase64.Encode(raw, 16, key)
	END NewKey;

	PROCEDURE ParseHeaderX* (IN b: ARRAY OF BYTE; beg, end: INTEGER; maxPayload: LONGINT; wantMask, allowRsv1: BOOLEAN;
			OUT fin: BOOLEAN; OUT op, hdrLen: INTEGER; OUT plen: LONGINT; OUT maskAt: INTEGER; OUT comp: BOOLEAN): INTEGER;
		(** Разбор заголовка кадра в b[beg, end). wantMask: от клиента кадры маскированы (сервер),
			от сервера — нет (клиент). maskAt — индекс 4 байт маски или -1. allowRsv1: расширение сжатия согласовано —
			RSV1 допустим в кадре Text и Binary (comp = сообщение сжато); в Continuation и управляющих кадрах он, как RSV2 и
			RSV3, нарушение. *)
		VAR b0, b1, l7, i, have, rsv: INTEGER; masked: BOOLEAN; v: LONGINT;
	BEGIN
		have := end - beg; fin := FALSE; op := 0; hdrLen := 0; plen := 0; maskAt := -1; comp := FALSE;
		IF have < 2 THEN RETURN need END;
		b0 := b[beg] MOD 256; b1 := b[beg + 1] MOD 256;
		fin := b0 >= 128; op := b0 MOD 16;
		rsv := (b0 DIV 16) MOD 8;
		IF rsv # 0 THEN
			IF ~allowRsv1 OR (rsv # 4) OR (op < 1) OR (op > 2) THEN RETURN bad END;
			comp := TRUE
		END;
		IF ((op > 2) & (op < 8)) OR (op > 10) THEN RETURN bad END;
		masked := b1 >= 128; l7 := b1 MOD 128;
		IF masked # wantMask THEN RETURN bad END;
		IF op >= 8 THEN
			IF ~fin OR (l7 > 125) THEN RETURN bad END
		END;
		hdrLen := 2;
		IF l7 < 126 THEN plen := l7
		ELSIF l7 = 126 THEN
			IF have < 4 THEN RETURN need END;
			plen := (b[beg + 2] MOD 256) * 256 + b[beg + 3] MOD 256; hdrLen := 4
		ELSE
			IF have < 10 THEN RETURN need END;
			IF b[beg + 2] MOD 256 >= 128 THEN RETURN bad END;
			v := 0;
			FOR i := 2 TO 9 DO
				IF v > (MAX(LONGINT) - 255) DIV 256 THEN RETURN tooBig END;
				v := v * 256 + b[beg + i] MOD 256
			END;
			plen := v; hdrLen := 10
		END;
		IF masked THEN
			IF have < hdrLen + 4 THEN RETURN need END;
			maskAt := beg + hdrLen; INC(hdrLen, 4)
		END;
		IF plen > maxPayload THEN RETURN tooBig END;
		RETURN ok
	END ParseHeaderX;

	PROCEDURE ParseHeader* (IN b: ARRAY OF BYTE; beg, end: INTEGER; maxPayload: LONGINT; wantMask: BOOLEAN;
			OUT fin: BOOLEAN; OUT op, hdrLen: INTEGER; OUT plen: LONGINT; OUT maskAt: INTEGER): INTEGER;
		(** ParseHeaderX без расширений: биты RSV обязаны быть 0. *)
		VAR comp: BOOLEAN;
	BEGIN
		RETURN ParseHeaderX(b, beg, end, maxPayload, wantMask, FALSE, fin, op, hdrLen, plen, maskAt, comp)
	END ParseHeader;

	PROCEDURE Unmask* (VAR b: ARRAY OF BYTE; maskAt, beg, len: INTEGER);
		(** XOR полезной нагрузки b[beg, beg+len) с маской из b[maskAt..maskAt+3]. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO len - 1 DO
			b[beg + i] := B(S.VAL(INTEGER, S.VAL(SET, b[beg + i] MOD 256) / S.VAL(SET, b[maskAt + i MOD 4] MOD 256)))
		END
	END Unmask;

	PROCEDURE PutHeader* (VAR b: ARRAY OF BYTE; VAR pos: INTEGER; fin: BOOLEAN; op: INTEGER; plen: LONGINT;
			masked: BOOLEAN; key: INTEGER): INTEGER;
		(** Заголовок кадра в b[pos...]; при masked в конце 4 байта маски key. Возвращает длину заголовка.
			op + rsv1 — кадр со взведённым RSV1. *)
		VAR p0, i, m: INTEGER;
	BEGIN
		p0 := pos;
		IF fin THEN b[pos] := B(128 + op) ELSE b[pos] := B(op) END;
		INC(pos);
		m := 0; IF masked THEN m := 128 END;
		IF plen < 126 THEN b[pos] := B(m + SHORT(plen)); INC(pos)
		ELSIF plen < 65536 THEN
			b[pos] := B(m + 126); b[pos + 1] := B(SHORT(plen DIV 256)); b[pos + 2] := B(SHORT(plen MOD 256));
			INC(pos, 3)
		ELSE
			b[pos] := B(m + 127); INC(pos);
			FOR i := 7 TO 0 BY -1 DO
				b[pos + i] := B(SHORT(plen MOD 256)); plen := plen DIV 256
			END;
			INC(pos, 8)
		END;
		IF masked THEN
			b[pos] := B(key DIV 1000000H MOD 256); b[pos + 1] := B(key DIV 10000H MOD 256);
			b[pos + 2] := B(key DIV 100H MOD 256); b[pos + 3] := B(key MOD 256);
			INC(pos, 4)
		END;
		RETURN pos - p0
	END PutHeader;

	PROCEDURE Utf8Check (IN b: ARRAY OF BYTE; beg, len: INTEGER; partial: BOOLEAN): BOOLEAN;
		VAR i, e, c, c1, n, k: INTEGER;
	BEGIN
		i := beg; e := beg + len;
		WHILE i < e DO
			c := b[i] MOD 256;
			IF c < 128 THEN INC(i)
			ELSE
				IF (c >= 0C2H) & (c <= 0DFH) THEN n := 1
				ELSIF (c >= 0E0H) & (c <= 0EFH) THEN n := 2
				ELSIF (c >= 0F0H) & (c <= 0F4H) THEN n := 3
				ELSE RETURN FALSE END;
				IF i + n >= e THEN
					IF ~partial THEN RETURN FALSE END
				END;
				(* имеющиеся продолжающие байты проверяются и у оборванной в конце последовательности *)
				IF i + 1 < e THEN
					c1 := b[i + 1] MOD 256;
					IF (c1 < 80H) OR (c1 > 0BFH) THEN RETURN FALSE END;
					IF (c = 0E0H) & (c1 < 0A0H) THEN RETURN FALSE END;
					IF (c = 0EDH) & (c1 > 9FH) THEN RETURN FALSE END;
					IF (c = 0F0H) & (c1 < 90H) THEN RETURN FALSE END;
					IF (c = 0F4H) & (c1 > 8FH) THEN RETURN FALSE END
				END;
				k := 2;
				WHILE (k <= n) & (i + k < e) DO
					IF (b[i + k] MOD 256 < 80H) OR (b[i + k] MOD 256 > 0BFH) THEN RETURN FALSE END;
					INC(k)
				END;
				INC(i, n + 1)
			END
		END;
		RETURN TRUE
	END Utf8Check;

	PROCEDURE ValidUtf8* (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN;
		(** Строгий UTF-8: без «длинных» форм, суррогатов и значений выше U+10FFFF. *)
	BEGIN
		RETURN Utf8Check(b, beg, len, FALSE)
	END ValidUtf8;

	PROCEDURE ValidUtf8Prefix* (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN;
		(** Начало допустимого UTF-8: не оборванная последовательность в конце допускается
			(для быстрого отказа на фрагментах текстового сообщения). *)
	BEGIN
		RETURN Utf8Check(b, beg, len, TRUE)
	END ValidUtf8Prefix;

	PROCEDURE Utf8Tail* (IN b: ARRAY OF BYTE; beg, len: INTEGER): INTEGER;
		(** Сколько байтов в конце оборванной последовательности (0, если текст оканчивается на границе знака;
			границу ищем не дальше трёх байтов назад). *)
		VAR k, c, n: INTEGER;
	BEGIN
		k := 1;
		WHILE (k <= 3) & (k <= len) DO
			c := b[beg + len - k] MOD 256;
			IF c >= 0C0H THEN
				IF c >= 0F0H THEN n := 4 ELSIF c >= 0E0H THEN n := 3 ELSE n := 2 END;
				IF n > k THEN RETURN k ELSE RETURN 0 END
			ELSIF c < 80H THEN RETURN 0
			END;
			INC(k)
		END;
		RETURN 0
	END Utf8Tail;

	PROCEDURE ValidCloseCode* (code: INTEGER): BOOLEAN;
		(** Код, который можно получить в кадре Close. *)
	BEGIN
		RETURN ((code >= 1000) & (code <= 1003)) OR ((code >= 1007) & (code <= 1011)) OR ((code >= 3000) & (code <= 4999))
	END ValidCloseCode;

BEGIN
	guid := "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
END WebWs.

MODULE WebWsDeflate;
(** permessage-deflate для WebSocket (RFC 7692) над WebDeflate: согласование Sec-WebSocket-Extensions для сервера
	(Accept) и клиента (Offer, ParseResponse) и кодек сообщений (Codec).

	Параметры — Params: server_no_context_takeover, client_no_context_takeover, server_max_window_bits,
	client_max_window_bits (0 — не задано, то есть 15). Предложение с неизвестным параметром, повтором параметра
	или недопустимым значением (не 8..15, ведущий нуль, значение у параметра без значения) сервер отклоняет —
	берёт следующее предложение или остаётся без сжатия; неверный ответ сервера клиент считает ошибкой.

	Codec: сообщение сжимается Pack (raw deflate, sync flush, хвост 00 00 FF FF снят: RFC 7692, 7.2.1) и
	распаковывается Unpack (хвост достраивается внутри WebDeflate.Inflater.InflateMsg, массив не меняется).
	Без выделений в горячем пути: упаковщик и распаковщик создаются при согласовании (или общий упаковщик сервера
	при server_no_context_takeover), дальше растёт только выходной буфер до наибольшего сообщения. *)

	IMPORT WebDeflate;

	CONST
		defLevel* = 6;

	TYPE
		Params* = RECORD
			on*: BOOLEAN;				(** расширение принято / предлагается *)
			sNoCtx*, cNoCtx*: BOOLEAN;	(** server_/client_no_context_takeover *)
			sBits*, cBits*: INTEGER		(** server_/client_max_window_bits; 0 — не задано *)
		END;

		Offer = RECORD
			pmd, bad: BOOLEAN;			(* расширение — permessage-deflate; предложение недопустимо *)
			sNoCtx, cNoCtx, seenS, seenC, seenSB, seenCB: BOOLEAN;
			sBits, cBits: INTEGER		(* 0 — нет; у cBits -1 — параметр без значения *)
		END;

		Codec* = POINTER TO RECORD
			enc-: WebDeflate.Deflater;		(** упаковщик; сжатые байты последнего Pack — enc.out[0, outLen) *)
			dec-: WebDeflate.Inflater;		(** распаковщик; результат Unpack — dec.out[dec.outBeg, dec.outEnd) *)
			outLen-: INTEGER;
			txNoCtx, rxNoCtx, started: BOOLEAN;
			txBits: INTEGER
		END;

	(* --- разбор Sec-WebSocket-Extensions --------------------------------------------------------------------- *)

	PROCEDURE SkipSp (IN s: ARRAY OF SHORTCHAR; VAR i: INTEGER);
	BEGIN
		WHILE (s[i] = " ") OR (s[i] = 9X) DO INC(i) END
	END SkipSp;

	PROCEDURE Word (IN s: ARRAY OF SHORTCHAR; VAR i: INTEGER; OUT w: ARRAY OF SHORTCHAR): BOOLEAN;
		(* токен в нижнем регистре; FALSE — токена нет или он длиннее w *)
		VAR n: INTEGER; c: SHORTCHAR;
	BEGIN
		n := 0; w[0] := 0X;
		LOOP
			c := s[i];
			IF (c <= " ") OR (c = ";") OR (c = ",") OR (c = "=") OR (c = 22X) OR (c >= 7FX) THEN EXIT END;
			IF n >= LEN(w) - 1 THEN RETURN FALSE END;
			IF (c >= "A") & (c <= "Z") THEN c := SHORT(CHR(ORD(c) + 32)) END;
			w[n] := c; INC(n); INC(i)
		END;
		w[n] := 0X;
		RETURN n > 0
	END Word;

	PROCEDURE Val (IN s: ARRAY OF SHORTCHAR; VAR i: INTEGER; OUT w: ARRAY OF SHORTCHAR): BOOLEAN;
		(* значение параметра: токен или строка в кавычках *)
		VAR n: INTEGER;
	BEGIN
		IF s[i] = 22X THEN
			INC(i); n := 0;
			WHILE (s[i] # 22X) & (s[i] # 0X) DO
				IF n >= LEN(w) - 1 THEN RETURN FALSE END;
				w[n] := s[i]; INC(n); INC(i)
			END;
			IF s[i] # 22X THEN RETURN FALSE END;
			INC(i); w[n] := 0X;
			RETURN TRUE
		END;
		RETURN Word(s, i, w)
	END Val;

	PROCEDURE Bits (IN v: ARRAY OF SHORTCHAR): INTEGER;
		(* 8..15 без ведущих нулей, иначе 0 *)
		VAR n: INTEGER;
	BEGIN
		IF (v[0] < "1") OR (v[0] > "9") THEN RETURN 0 END;
		IF v[1] = 0X THEN n := ORD(v[0]) - 48
		ELSIF (v[2] = 0X) & (v[1] >= "0") & (v[1] <= "9") THEN n := (ORD(v[0]) - 48) * 10 + ORD(v[1]) - 48
		ELSE RETURN 0 END;
		IF (n < 8) OR (n > 15) THEN RETURN 0 END;
		RETURN n
	END Bits;

	PROCEDURE Param (IN w: ARRAY OF SHORTCHAR; hasV: BOOLEAN; IN v: ARRAY OF SHORTCHAR; VAR o: Offer);
		VAR n: INTEGER;
	BEGIN
		IF w = "server_no_context_takeover" THEN
			IF hasV OR o.seenS THEN o.bad := TRUE ELSE o.sNoCtx := TRUE; o.seenS := TRUE END
		ELSIF w = "client_no_context_takeover" THEN
			IF hasV OR o.seenC THEN o.bad := TRUE ELSE o.cNoCtx := TRUE; o.seenC := TRUE END
		ELSIF w = "server_max_window_bits" THEN
			IF ~hasV OR o.seenSB THEN o.bad := TRUE
			ELSE
				n := Bits(v);
				IF n = 0 THEN o.bad := TRUE ELSE o.sBits := n; o.seenSB := TRUE END
			END
		ELSIF w = "client_max_window_bits" THEN
			IF o.seenCB THEN o.bad := TRUE
			ELSIF ~hasV THEN o.cBits := -1; o.seenCB := TRUE
			ELSE
				n := Bits(v);
				IF n = 0 THEN o.bad := TRUE ELSE o.cBits := n; o.seenCB := TRUE END
			END
		ELSE o.bad := TRUE END
	END Param;

	PROCEDURE SkipRest (IN s: ARRAY OF SHORTCHAR; VAR i: INTEGER);
		(* до «,» (она остаётся) или конца строки *)
	BEGIN
		WHILE (s[i] # ",") & (s[i] # 0X) DO INC(i) END
	END SkipRest;

	PROCEDURE Ext (IN s: ARRAY OF SHORTCHAR; VAR i: INTEGER; VAR o: Offer): BOOLEAN;
		(* одно расширение списка; FALSE — список кончился *)
		VAR w, v: ARRAY 40 OF SHORTCHAR; hasV: BOOLEAN;
	BEGIN
		SkipSp(s, i);
		IF s[i] = 0X THEN RETURN FALSE END;
		o.pmd := FALSE; o.bad := FALSE; o.sNoCtx := FALSE; o.cNoCtx := FALSE; o.seenS := FALSE; o.seenC := FALSE;
		o.seenSB := FALSE; o.seenCB := FALSE; o.sBits := 0; o.cBits := 0;
		IF ~Word(s, i, w) THEN o.bad := TRUE; SkipRest(s, i)
		ELSE o.pmd := w = "permessage-deflate" END;
		LOOP
			SkipSp(s, i);
			IF s[i] = ";" THEN
				INC(i); SkipSp(s, i);
				IF ~Word(s, i, w) THEN o.bad := TRUE; SkipRest(s, i)
				ELSE
					hasV := FALSE; SkipSp(s, i);
					IF s[i] = "=" THEN
						INC(i); SkipSp(s, i);
						IF Val(s, i, v) THEN hasV := TRUE ELSE o.bad := TRUE; SkipRest(s, i) END
					END;
					IF ~o.bad & o.pmd THEN Param(w, hasV, v, o) END
				END
			ELSIF s[i] = "," THEN INC(i); EXIT
			ELSIF s[i] = 0X THEN EXIT
			ELSE o.bad := TRUE; SkipRest(s, i) END
		END;
		RETURN TRUE
	END Ext;

	PROCEDURE PutNum (VAR s: ARRAY OF SHORTCHAR; n: INTEGER);
		VAR t: ARRAY 3 OF SHORTCHAR;
	BEGIN
		IF n >= 10 THEN t[0] := SHORT(CHR(48 + n DIV 10)); t[1] := SHORT(CHR(48 + n MOD 10)); t[2] := 0X
		ELSE t[0] := SHORT(CHR(48 + n)); t[1] := 0X END;
		s := s + t
	END PutNum;

	PROCEDURE Accept* (IN hdr: ARRAY OF SHORTCHAR; srvNoCtx: BOOLEAN; srvBits: INTEGER; OUT p: Params;
			OUT resp: ARRAY OF SHORTCHAR): BOOLEAN;
		(** Сервер: первое допустимое предложение permessage-deflate в значении заголовка запроса hdr. srvNoCtx —
			потребовать server_no_context_takeover и без предложения клиента; srvBits (8..15) — предел окна нашего
			упаковщика. TRUE: p — принятые параметры, resp — значение заголовка ответа (не короче 160). *)
		VAR i: INTEGER; o: Offer;
	BEGIN
		i := 0; p.on := FALSE; p.sNoCtx := FALSE; p.cNoCtx := FALSE; p.sBits := 0; p.cBits := 0; resp[0] := 0X;
		IF srvBits < 8 THEN srvBits := 8 ELSIF srvBits > 15 THEN srvBits := 15 END;
		WHILE Ext(hdr, i, o) DO
			IF o.pmd & ~o.bad THEN
				p.on := TRUE; p.sNoCtx := o.sNoCtx OR srvNoCtx; p.cNoCtx := o.cNoCtx;
				p.sBits := 15; IF o.sBits # 0 THEN p.sBits := o.sBits END;
				IF srvBits < p.sBits THEN p.sBits := srvBits END;
				p.cBits := 15; IF o.cBits > 0 THEN p.cBits := o.cBits END;
				resp := "permessage-deflate";
				IF p.sNoCtx THEN resp := resp + "; server_no_context_takeover" END;
				IF p.cNoCtx THEN resp := resp + "; client_no_context_takeover" END;
				IF (o.sBits # 0) OR (p.sBits < 15) THEN
					resp := resp + "; server_max_window_bits="; PutNum(resp, p.sBits)
				END;
				IF o.cBits > 0 THEN resp := resp + "; client_max_window_bits="; PutNum(resp, o.cBits) END;
				RETURN TRUE
			END
		END;
		RETURN FALSE
	END Accept;

	PROCEDURE MakeOffer* (IN o: Params; OUT hdr: ARRAY OF SHORTCHAR);
		(** Клиент: значение Sec-WebSocket-Extensions запроса (не короче 160). Окно клиента всегда предлагается
			(без значения — «могу ограничить»); значение 8..15 в sBits/cBits — предложение с числом. *)
	BEGIN
		hdr := "permessage-deflate";
		IF o.sNoCtx THEN hdr := hdr + "; server_no_context_takeover" END;
		IF o.cNoCtx THEN hdr := hdr + "; client_no_context_takeover" END;
		IF (o.sBits >= 8) & (o.sBits <= 15) THEN hdr := hdr + "; server_max_window_bits="; PutNum(hdr, o.sBits) END;
		hdr := hdr + "; client_max_window_bits";
		IF (o.cBits >= 8) & (o.cBits <= 15) THEN hdr := hdr + "="; PutNum(hdr, o.cBits) END
	END MakeOffer;

	PROCEDURE ParseResponse* (IN hdr: ARRAY OF SHORTCHAR; IN offered: Params; OUT p: Params): BOOLEAN;
		(** Клиент: значение заголовка ответа. FALSE — ответ недопустим (чужое расширение, неизвестный или повторный
			параметр, client_max_window_bits без значения, окно больше предложенного): соединение
			закрыть. TRUE: p.on — расширение принято, p — параметры с точки зрения обоих направлений. *)
		VAR i, n: INTEGER; o: Offer;
	BEGIN
		p.on := FALSE; p.sNoCtx := FALSE; p.cNoCtx := FALSE; p.sBits := 0; p.cBits := 0;
		i := 0; n := 0;
		WHILE Ext(hdr, i, o) DO
			INC(n);
			IF (n > 1) OR ~o.pmd OR o.bad THEN RETURN FALSE END;
			IF o.cBits = -1 THEN RETURN FALSE END;
			IF (o.cBits > 0) & (offered.cBits >= 8) & (o.cBits > offered.cBits) THEN RETURN FALSE END;
			IF (o.sBits # 0) & (offered.sBits >= 8) & (o.sBits > offered.sBits) THEN RETURN FALSE END;
			p.on := TRUE; p.sNoCtx := o.sNoCtx; p.cNoCtx := o.cNoCtx OR offered.cNoCtx;
			p.sBits := 15; IF o.sBits # 0 THEN p.sBits := o.sBits END;
			p.cBits := 15;
			IF o.cBits > 0 THEN p.cBits := o.cBits
			ELSIF (offered.cBits >= 8) & (offered.cBits <= 15) THEN p.cBits := offered.cBits END
		END;
		RETURN TRUE
	END ParseResponse;

	(* --- кодек сообщений ------------------------------------------------------------------------------------- *)

	PROCEDURE NewCodec* (IN p: Params; server: BOOLEAN; level: INTEGER; shared: WebDeflate.Deflater): Codec;
		(** Кодек по принятым параметрам. server — наша сторона сервер (сжимаем «server_*», читаем «client_*»).
			shared — общий упаковщик (он же при отсутствии context takeover у нашей стороны годится нескольким
			соединениям: между сообщениями состояния нет); NIL — свой. *)
		VAR c: Codec;
	BEGIN
		NEW(c);
		IF server THEN c.txNoCtx := p.sNoCtx; c.rxNoCtx := p.cNoCtx; c.txBits := p.sBits
		ELSE c.txNoCtx := p.cNoCtx; c.rxNoCtx := p.sNoCtx; c.txBits := p.cBits END;
		IF c.txBits = 0 THEN c.txBits := 15 END;
		IF c.txNoCtx & (shared # NIL) THEN c.enc := shared ELSE c.enc := WebDeflate.NewDeflater(level) END;
		c.dec := WebDeflate.NewInflater();
		RETURN c
	END NewCodec;

	PROCEDURE (c: Codec) NoContext* (): BOOLEAN, NEW;
		(** Наши сообщения сжимаются без истории: упаковщик можно делить между соединениями. *)
	BEGIN
		RETURN c.txNoCtx
	END NoContext;

	PROCEDURE (c: Codec) Pack* (IN x: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Сжать сообщение x[beg, beg+len): полезная нагрузка кадра с RSV1 — enc.out[0, outLen). *)
	BEGIN
		c.enc.SetWindowBits(c.txBits);
		c.enc.Begin(WebDeflate.fRaw, c.started & ~c.txNoCtx);
		c.started := TRUE;
		c.enc.Write(x, beg, len);
		c.enc.Flush;
		c.outLen := c.enc.outLen - 4		(* хвост 00 00 FF FF не передаётся *)
	END Pack;

	PROCEDURE (c: Codec) Unpack* (IN x: ARRAY OF BYTE; beg, len, maxOut: INTEGER): INTEGER, NEW;
		(** Распаковать сообщение с RSV1; WebDeflate.ok или код ошибки (errTooBig — больше maxOut). *)
	BEGIN
		IF c.rxNoCtx THEN c.dec.Reset END;
		RETURN c.dec.InflateMsg(x, beg, len, maxOut)
	END Unpack;

END WebWsDeflate.

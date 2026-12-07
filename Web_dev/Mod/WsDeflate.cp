MODULE Web_devWsDeflate;
(** Тесты permessage-deflate (RFC 7692, ADR 0131): согласование (WebWsDeflate.Accept, MakeOffer, ParseResponse), кодек
	сообщений (векторы RFC 7692, 7.2.3; круг с context takeover и без; окно), RSV1 в WebWs.ParseHeaderX и сервер
	WebWsServer по сырому TCP: рукопожатие, эхо сжатых сообщений, фрагменты, отказы (RSV1 без согласования, на
	управляющем и продолжающем кадре, мусор вместо deflate, бомба, плохой UTF-8 после распаковки). *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, WebServer, WebDeflate, WebWs, WebWsDeflate,
		WebWsServer, UnitAssert;

	CONST
		rxCap = 300000;
		crlf = 0DX + 0AX;

	TYPE
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;
		Bytes = POINTER TO ARRAY OF BYTE;

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		cli: CommStreams.Stream;
		rx: Bytes;
		rxLen: INTEGER;
		resp: ARRAY 700 OF SHORTCHAR;		(* заголовки ответа рукопожатия *)
		opened, closedN, lastCode: INTEGER;
		wsA, wsB: WebWsServer.Ws;			(* первое и второе открытые соединения *)
		cc: WebWsDeflate.Codec;				(* кодек клиента теста *)
		pr: WebWsDeflate.Params;
		seed: LONGINT;

	PROCEDURE (l: Echo) Open (ws: WebWsServer.Ws);
	BEGIN INC(opened);
		IF opened = 1 THEN wsA := ws ELSIF opened = 2 THEN wsB := ws END
	END Open;

	PROCEDURE (l: Echo) Message (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
	BEGIN ws.SendBytes(data, beg, len, binary)
	END Message;

	PROCEDURE (l: Echo) Closed (ws: WebWsServer.Ws);
	BEGIN INC(closedN); lastCode := ws.closeCode
	END Closed;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			Services.actionHook.Step;
			IF Poller.Wait(1) THEN END;
			srv.Expire
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	(* --- согласование: чистый код ------------------------------------------------------------------------- *)

	PROCEDURE Acc (IN h: ARRAY OF SHORTCHAR; OUT p: WebWsDeflate.Params; OUT r: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		RETURN WebWsDeflate.Accept(h, FALSE, 15, p, r)
	END Acc;

	PROCEDURE TestAcceptPlain*;
		VAR p: WebWsDeflate.Params; r: ARRAY 200 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(Acc("permessage-deflate", p, r), "принято");
		UnitAssert.True(r = "permessage-deflate", "ответ без параметров");
		UnitAssert.True(p.on & ~p.sNoCtx & ~p.cNoCtx & (p.sBits = 15) & (p.cBits = 15), "параметры по умолчанию");
		UnitAssert.True(Acc("Permessage-Deflate", p, r), "регистр имени");
		UnitAssert.True(Acc("  permessage-deflate ;  client_max_window_bits ", p, r), "пробелы");
		UnitAssert.True(r = "permessage-deflate", "client_max_window_bits без значения не повторяется")
	END TestAcceptPlain;

	PROCEDURE TestAcceptParams*;
		VAR p: WebWsDeflate.Params; r: ARRAY 200 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(Acc("permessage-deflate; server_no_context_takeover; client_no_context_takeover", p, r), "оба флага");
		UnitAssert.True(r = "permessage-deflate; server_no_context_takeover; client_no_context_takeover", "ответ с флагами");
		UnitAssert.True(p.sNoCtx & p.cNoCtx, "p");
		UnitAssert.True(Acc("permessage-deflate; server_max_window_bits=10; client_max_window_bits=12", p, r), "окна");
		UnitAssert.True(r = "permessage-deflate; server_max_window_bits=10; client_max_window_bits=12", "ответ с окнами");
		UnitAssert.True((p.sBits = 10) & (p.cBits = 12), "p окна");
		UnitAssert.True(Acc("permessage-deflate; server_max_window_bits=8", p, r), "окно 8");
		UnitAssert.EqualInt(8, p.sBits, "8");
		UnitAssert.True(Acc('permessage-deflate; server_max_window_bits="12"', p, r), "значение в кавычках");
		UnitAssert.EqualInt(12, p.sBits, "12");
		(* предел сервера уменьшает окно *)
		UnitAssert.True(WebWsDeflate.Accept("permessage-deflate; server_max_window_bits=12", FALSE, 9, p, r), "предел 9");
		UnitAssert.EqualInt(9, p.sBits, "окно сервера не больше предела");
		UnitAssert.True(r = "permessage-deflate; server_max_window_bits=9", "ответ с пределом");
		UnitAssert.True(WebWsDeflate.Accept("permessage-deflate", FALSE, 10, p, r), "предел без предложения");
		UnitAssert.True(r = "permessage-deflate; server_max_window_bits=10", "сервер сам называет окно");
		(* сервер требует свою сторону без контекста *)
		UnitAssert.True(WebWsDeflate.Accept("permessage-deflate", TRUE, 15, p, r), "требование сервера");
		UnitAssert.True(p.sNoCtx & ~p.cNoCtx, "только server_no_context_takeover");
		UnitAssert.True(r = "permessage-deflate; server_no_context_takeover", "ответ")
	END TestAcceptParams;

	PROCEDURE TestAcceptDeclines*;
		VAR p: WebWsDeflate.Params; r: ARRAY 200 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(~Acc("", p, r), "пусто");
		UnitAssert.True(~Acc("x-webkit-deflate-frame", p, r), "другое расширение");
		UnitAssert.True(~Acc("permessage-deflate; foo", p, r), "неизвестный параметр");
		UnitAssert.True(~Acc("permessage-deflate; server_max_window_bits=7", p, r), "окно 7");
		UnitAssert.True(~Acc("permessage-deflate; server_max_window_bits=16", p, r), "окно 16");
		UnitAssert.True(~Acc("permessage-deflate; server_max_window_bits=015", p, r), "ведущий нуль");
		UnitAssert.True(~Acc("permessage-deflate; server_max_window_bits", p, r), "окно без значения");
		UnitAssert.True(~Acc("permessage-deflate; client_max_window_bits=abc", p, r), "не число");
		UnitAssert.True(~Acc("permessage-deflate; server_no_context_takeover=1", p, r), "значение у флага");
		UnitAssert.True(~Acc("permessage-deflate; server_no_context_takeover; server_no_context_takeover", p, r), "повтор флага");
		UnitAssert.True(~Acc("permessage-deflate; client_max_window_bits=9; client_max_window_bits=9", p, r), "повтор окна");
		UnitAssert.True(~Acc("permessage-deflate; client_max_window_bits=", p, r), "пустое значение");
		UnitAssert.True(~Acc("permessage-deflate;", p, r), "пустой параметр");
		UnitAssert.True(~Acc('permessage-deflate; server_max_window_bits="12', p, r), "кавычка не закрыта")
	END TestAcceptDeclines;

	PROCEDURE TestAcceptSecondOffer*;
		(* недопустимое предложение пропускается, берётся следующее *)
		VAR p: WebWsDeflate.Params; r: ARRAY 200 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(Acc("x-foo, permessage-deflate; bad, permessage-deflate; client_max_window_bits=12", p, r), "третье");
		UnitAssert.True(r = "permessage-deflate; client_max_window_bits=12", "ответ по третьему");
		UnitAssert.True(Acc("permessage-deflate; client_no_context_takeover, permessage-deflate", p, r), "первое допустимо");
		UnitAssert.True(p.cNoCtx, "берётся первое")
	END TestAcceptSecondOffer;

	PROCEDURE TestOfferAndResponse*;
		VAR o, p: WebWsDeflate.Params; h: ARRAY 200 OF SHORTCHAR;
	BEGIN
		o.on := TRUE; o.sNoCtx := FALSE; o.cNoCtx := FALSE; o.sBits := 0; o.cBits := 0;
		WebWsDeflate.MakeOffer(o, h);
		UnitAssert.True(h = "permessage-deflate; client_max_window_bits", "предложение по умолчанию");
		o.sNoCtx := TRUE; o.cNoCtx := TRUE; o.sBits := 10; o.cBits := 11;
		WebWsDeflate.MakeOffer(o, h);
		UnitAssert.True(h = "permessage-deflate; server_no_context_takeover; client_no_context_takeover; server_max_window_bits=10; client_max_window_bits=11", "предложение полное");
		(* ответ: параметры обоих направлений *)
		o.sNoCtx := FALSE; o.cNoCtx := FALSE; o.sBits := 0; o.cBits := 0;
		UnitAssert.True(WebWsDeflate.ParseResponse("permessage-deflate", o, p), "простой ответ");
		UnitAssert.True(p.on & ~p.sNoCtx & ~p.cNoCtx & (p.sBits = 15) & (p.cBits = 15), "p по умолчанию");
		UnitAssert.True(WebWsDeflate.ParseResponse("permessage-deflate; server_no_context_takeover; client_no_context_takeover; client_max_window_bits=9", o, p), "ответ с параметрами");
		UnitAssert.True(p.sNoCtx & p.cNoCtx & (p.cBits = 9), "параметры ответа");
		UnitAssert.True(WebWsDeflate.ParseResponse("", o, p) & ~p.on, "пустой ответ — без сжатия");
		(* недопустимые ответы *)
		UnitAssert.True(~WebWsDeflate.ParseResponse("x-foo", o, p), "чужое расширение");
		UnitAssert.True(~WebWsDeflate.ParseResponse("permessage-deflate, permessage-deflate", o, p), "два расширения");
		UnitAssert.True(~WebWsDeflate.ParseResponse("permessage-deflate; foo=1", o, p), "неизвестный параметр");
		UnitAssert.True(~WebWsDeflate.ParseResponse("permessage-deflate; client_max_window_bits", o, p), "окно клиента без значения");
		UnitAssert.True(~WebWsDeflate.ParseResponse("permessage-deflate; server_max_window_bits=20", o, p), "окно 20");
		o.sBits := 10; o.cBits := 10;
		UnitAssert.True(~WebWsDeflate.ParseResponse("permessage-deflate; server_max_window_bits=12", o, p), "окно сервера больше предложенного");
		UnitAssert.True(~WebWsDeflate.ParseResponse("permessage-deflate; client_max_window_bits=12", o, p), "окно клиента больше предложенного");
		UnitAssert.True(WebWsDeflate.ParseResponse("permessage-deflate; client_max_window_bits=9", o, p), "меньше предложенного можно");
		UnitAssert.EqualInt(9, p.cBits, "9")
	END TestOfferAndResponse;

	(* --- кодек ------------------------------------------------------------------------------------------ *)

	PROCEDURE Hex (IN s: ARRAY OF CHAR; VAR b: ARRAY OF BYTE): INTEGER;
		VAR i, n, v, d: INTEGER;
	BEGIN
		n := LEN(s$) DIV 2;
		FOR i := 0 TO n - 1 DO
			v := 0;
			FOR d := 0 TO 1 DO
				v := v * 16;
				IF (s[2 * i + d] >= "0") & (s[2 * i + d] <= "9") THEN v := v + ORD(s[2 * i + d]) - 48
				ELSE v := v + ORD(s[2 * i + d]) - 55 END
			END;
			b[i] := S.VAL(BYTE, v)
		END;
		RETURN n
	END Hex;

	PROCEDURE IsHello (c: WebWsDeflate.Codec): BOOLEAN;
		VAR d: WebDeflate.Inflater;
	BEGIN
		d := c.dec;
		RETURN (d.outEnd - d.outBeg = 5) & (d.out[d.outBeg] = 72) & (d.out[d.outBeg + 1] = 101) & (d.out[d.outBeg + 4] = 111)
	END IsHello;

	PROCEDURE NewCodec (server: BOOLEAN; sNo, cNo: BOOLEAN; sBits, cBits: INTEGER): WebWsDeflate.Codec;
		VAR p: WebWsDeflate.Params;
	BEGIN
		p.on := TRUE; p.sNoCtx := sNo; p.cNoCtx := cNo; p.sBits := sBits; p.cBits := cBits;
		RETURN WebWsDeflate.NewCodec(p, server, 6, NIL)
	END NewCodec;

	PROCEDURE TestRfcVectors*;
		(* RFC 7692, 7.2.3: «Hello» — сжатый блок, блок с BFINAL=1, несжатый (stored) блок; хвост 00 00 FF FF снят *)
		VAR c: WebWsDeflate.Codec; b: ARRAY 40 OF BYTE; n: INTEGER;
	BEGIN
		c := NewCodec(FALSE, FALSE, FALSE, 15, 15);
		n := Hex("F248CDC9C90700", b);
		UnitAssert.EqualInt(WebDeflate.ok, c.Unpack(b, 0, n, 100), "сжатый блок");
		UnitAssert.True(IsHello(c), "Hello");
		n := Hex("F348CDC9C9070000", b);
		UnitAssert.EqualInt(WebDeflate.ok, c.Unpack(b, 0, n, 100), "блок с BFINAL=1");
		UnitAssert.True(IsHello(c), "Hello (BFINAL)")
	END TestRfcVectors;

	PROCEDURE TestRfcVectorStored*;
		VAR c: WebWsDeflate.Codec; b: ARRAY 40 OF BYTE; n: INTEGER;
	BEGIN
		c := NewCodec(FALSE, FALSE, FALSE, 15, 15);
		n := Hex("000500FAFF48656C6C6F00", b);
		UnitAssert.EqualInt(WebDeflate.ok, c.Unpack(b, 0, n, 100), "stored-блок");
		UnitAssert.True(IsHello(c), "Hello (stored)");
		(* пустое сообщение: один байт 00 *)
		b[0] := 0;
		UnitAssert.EqualInt(WebDeflate.ok, c.Unpack(b, 0, 1, 100), "пустое сообщение");
		UnitAssert.EqualInt(0, c.dec.outEnd - c.dec.outBeg, "длина 0")
	END TestRfcVectorStored;

	PROCEDURE TestPackTail*;
		(* хвост 00 00 FF FF не передаётся; пустое сообщение — один байт 00 *)
		VAR c: WebWsDeflate.Codec; b: ARRAY 8 OF BYTE; n: INTEGER;
	BEGIN
		c := NewCodec(TRUE, FALSE, FALSE, 15, 15);
		b[0] := 72; b[1] := 101; b[2] := 108; b[3] := 108; b[4] := 111;
		c.Pack(b, 0, 5);
		UnitAssert.True(c.outLen > 0, "байты есть");
		n := c.outLen;
		UnitAssert.True(~((n >= 4) & (c.enc.out[n - 4] = 0) & (c.enc.out[n - 3] = 0) & (c.enc.out[n - 2] = -1) & (c.enc.out[n - 1] = -1)), "хвост снят");
		c.Pack(b, 0, 0);
		UnitAssert.EqualInt(1, c.outLen, "пустое сообщение");
		UnitAssert.EqualInt(0, c.enc.out[0], "байт 00")
	END TestPackTail;

	PROCEDURE Rnd (): INTEGER;
	BEGIN
		seed := (seed * 1103515245 + 12345) MOD 2147483648;
		RETURN SHORT(seed DIV 65536 MOD 256)
	END Rnd;

	PROCEDURE Fill (VAR b: ARRAY OF BYTE; n, kind: INTEGER);
		(* kind 0 — текст с повторами, 1 — случайные байты, 2 — нули *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO
			IF kind = 0 THEN b[i] := S.VAL(BYTE, 97 + (i * i DIV 7) MOD 13)
			ELSIF kind = 1 THEN b[i] := S.VAL(BYTE, Rnd())
			ELSE b[i] := 0 END
		END
	END Fill;

	PROCEDURE Same (IN a: ARRAY OF BYTE; d: WebDeflate.Inflater; n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF d.outEnd - d.outBeg # n THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO IF a[i] # d.out[d.outBeg + i] THEN RETURN FALSE END END;
		RETURN TRUE
	END Same;

	PROCEDURE RoundTrip (tx, rx: WebWsDeflate.Codec; count: INTEGER);
		VAR msg: POINTER TO ARRAY OF BYTE; i, n, res: INTEGER; keep: Bytes;
	BEGIN
		NEW(msg, 70001); NEW(keep, 70001);
		FOR i := 0 TO count - 1 DO
			n := (i * 7919) MOD 70001; IF i < 4 THEN n := i * 3 END;
			Fill(msg^, n, i MOD 3);
			tx.Pack(msg^, 0, n);
			res := rx.Unpack(tx.enc.out^, 0, tx.outLen, 1000000);
			UnitAssert.EqualInt(WebDeflate.ok, res, "распаковка");
			UnitAssert.True(Same(msg^, rx.dec, n), "данные совпадают")
		END
	END RoundTrip;

	PROCEDURE TestRoundTripTakeover*;
		VAR a, b: WebWsDeflate.Codec; m: ARRAY 5000 OF BYTE; res, n1, n2: INTEGER;
	BEGIN
		seed := 12345;
		a := NewCodec(TRUE, FALSE, FALSE, 15, 15); b := NewCodec(FALSE, FALSE, FALSE, 15, 15);
		RoundTrip(a, b, 40);
		(* повторное сообщение с историей мало, без истории — как первое *)
		Fill(m, 4000, 1);
		a := NewCodec(TRUE, FALSE, FALSE, 15, 15); b := NewCodec(FALSE, FALSE, FALSE, 15, 15);
		a.Pack(m, 0, 4000); n1 := a.outLen;
		res := b.Unpack(a.enc.out^, 0, a.outLen, 100000);
		a.Pack(m, 0, 4000); n2 := a.outLen;
		UnitAssert.True(n2 < n1 DIV 8, "второе такое же сообщение сжато историей");
		UnitAssert.EqualInt(WebDeflate.ok, b.Unpack(a.enc.out^, 0, a.outLen, 100000), "распаковка с историей");
		UnitAssert.True(Same(m, b.dec, 4000), "данные")
	END TestRoundTripTakeover;

	PROCEDURE TestRoundTripNoTakeover*;
		VAR a, b, fresh: WebWsDeflate.Codec; m: ARRAY 5000 OF BYTE; n1, n2, i: INTEGER; p: WebWsDeflate.Params;
	BEGIN
		seed := 777;
		a := NewCodec(TRUE, TRUE, FALSE, 15, 15); b := NewCodec(FALSE, TRUE, FALSE, 15, 15);
		UnitAssert.True(a.NoContext(), "без контекста");
		RoundTrip(a, b, 40);
		Fill(m, 4000, 1);
		a.Pack(m, 0, 4000); n1 := a.outLen;
		a.Pack(m, 0, 4000); n2 := a.outLen;
		UnitAssert.EqualInt(n1, n2, "каждое сообщение как первое");
		(* любое сообщение читается свежим распаковщиком *)
		fresh := NewCodec(FALSE, TRUE, FALSE, 15, 15);
		UnitAssert.EqualInt(WebDeflate.ok, fresh.Unpack(a.enc.out^, 0, a.outLen, 100000), "свежий распаковщик");
		UnitAssert.True(Same(m, fresh.dec, 4000), "данные");
		(* общий упаковщик нескольких соединений *)
		p.on := TRUE; p.sNoCtx := TRUE; p.cNoCtx := FALSE; p.sBits := 15; p.cBits := 15;
		FOR i := 1 TO 3 DO
			a := WebWsDeflate.NewCodec(p, TRUE, 6, a.enc);
			a.Pack(m, 0, 4000);
			UnitAssert.EqualInt(WebDeflate.ok, fresh.Unpack(a.enc.out^, 0, a.outLen, 100000), "общий упаковщик");
			UnitAssert.True(Same(m, fresh.dec, 4000), "данные общего")
		END
	END TestRoundTripNoTakeover;

	PROCEDURE TestWindowBits*;
		(* окно 2^9: повтор на расстоянии 1000 не ссылка (сообщение больше); читается любым распаковщиком *)
		VAR a, b: WebWsDeflate.Codec; m: ARRAY 1400 OF BYTE; i, big, small: INTEGER;
	BEGIN
		seed := 99;
		Fill(m, 300, 1);
		FOR i := 300 TO 999 DO m[i] := 120 END;
		FOR i := 0 TO 299 DO m[1000 + i] := m[i] END;
		a := NewCodec(TRUE, FALSE, FALSE, 15, 15); b := NewCodec(FALSE, FALSE, FALSE, 15, 15);
		a.Pack(m, 0, 1300); big := a.outLen;
		UnitAssert.EqualInt(WebDeflate.ok, b.Unpack(a.enc.out^, 0, a.outLen, 10000), "окно 15");
		UnitAssert.True(Same(m, b.dec, 1300), "данные 15");
		UnitAssert.True(big < 450, "повтор через 1000 байт — ссылка");
		a := NewCodec(TRUE, FALSE, FALSE, 9, 15); b := NewCodec(FALSE, FALSE, FALSE, 9, 15);
		a.Pack(m, 0, 1300); small := a.outLen;
		UnitAssert.EqualInt(WebDeflate.ok, b.Unpack(a.enc.out^, 0, a.outLen, 10000), "окно 9");
		UnitAssert.True(Same(m, b.dec, 1300), "данные 9");
		UnitAssert.True(small > 550, "при окне 512 повтор через 1000 байт — не ссылка")
	END TestWindowBits;

	PROCEDURE TestUnpackErrors*;
		VAR c, c2: WebWsDeflate.Codec; b: ARRAY 8 OF BYTE; z: POINTER TO ARRAY OF BYTE; res: INTEGER;
	BEGIN
		c := NewCodec(FALSE, FALSE, FALSE, 15, 15);
		b[0] := -1; b[1] := -1; b[2] := -1;
		UnitAssert.True(c.Unpack(b, 0, 3, 100) # WebDeflate.ok, "мусор");
		b[0] := 6; b[1] := 0;	(* блок типа 3 *)
		UnitAssert.True(c.Unpack(b, 0, 2, 100) # WebDeflate.ok, "тип блока 3");
		(* бомба: 100000 нулей — малый вход, предел вывода *)
		NEW(z, 100000);
		c := NewCodec(TRUE, FALSE, FALSE, 15, 15);
		c.Pack(z^, 0, 100000);
		UnitAssert.True(c.outLen < 1000, "нули сжаты");
		res := c.dec.Inflate(c.enc.out^, 0, c.outLen, WebDeflate.fRaw, 1000);
		UnitAssert.EqualInt(WebDeflate.errTooBig, res, "предел вывода");
		c2 := NewCodec(FALSE, FALSE, FALSE, 15, 15);
		UnitAssert.EqualInt(WebDeflate.errTooBig, c2.Unpack(c.enc.out^, 0, c.outLen, 1000), "Unpack: предел")
	END TestUnpackErrors;

	PROCEDURE TestRsv1Header*;
		VAR b: ARRAY 16 OF BYTE; fin, comp: BOOLEAN; op, hl, ma: INTEGER; pl: LONGINT;
	BEGIN
		b[0] := S.VAL(BYTE, 0C1H); b[1] := 3;	(* fin, RSV1, text, длина 3, без маски *)
		UnitAssert.EqualInt(WebWs.ok, WebWs.ParseHeaderX(b, 0, 2, 100, FALSE, TRUE, fin, op, hl, pl, ma, comp), "RSV1 разрешён");
		UnitAssert.True(comp & fin & (op = 1) & (pl = 3), "поля");
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeaderX(b, 0, 2, 100, FALSE, FALSE, fin, op, hl, pl, ma, comp), "RSV1 не согласован");
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeader(b, 0, 2, 100, FALSE, fin, op, hl, pl, ma), "ParseHeader без расширений");
		b[0] := S.VAL(BYTE, 0C0H);	(* RSV1 на продолжающем кадре *)
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeaderX(b, 0, 2, 100, FALSE, TRUE, fin, op, hl, pl, ma, comp), "RSV1 на Continuation");
		b[0] := S.VAL(BYTE, 0C9H);	(* ping с RSV1 *)
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeaderX(b, 0, 2, 100, FALSE, TRUE, fin, op, hl, pl, ma, comp), "RSV1 на ping");
		b[0] := S.VAL(BYTE, 0A1H);	(* RSV2 *)
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeaderX(b, 0, 2, 100, FALSE, TRUE, fin, op, hl, pl, ma, comp), "RSV2");
		b[0] := S.VAL(BYTE, 0D1H);	(* RSV1 и RSV3 *)
		UnitAssert.EqualInt(WebWs.bad, WebWs.ParseHeaderX(b, 0, 2, 100, FALSE, TRUE, fin, op, hl, pl, ma, comp), "RSV1+RSV3");
		b[0] := S.VAL(BYTE, 081H);
		UnitAssert.EqualInt(WebWs.ok, WebWs.ParseHeaderX(b, 0, 2, 100, FALSE, TRUE, fin, op, hl, pl, ma, comp), "без RSV");
		UnitAssert.True(~comp, "не сжато")
	END TestRsv1Header;

	(* --- сервер по сырому TCP ---------------------------------------------------------------------------- *)

	PROCEDURE Setup*;
		VAR l: Echo;
	BEGIN
		srv := WebServer.NewServer(); NEW(l);
		ep := WebWsServer.NewEndpoint(l);
		srv.Handle("/ws", {1}, TRUE, ep);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		IF rx = NIL THEN NEW(rx, rxCap) END;
		rxLen := 0; opened := 0; wsA := NIL; wsB := NIL; closedN := 0; lastCode := 0; cli := NIL; cc := NIL; resp := "";
		pr.on := TRUE; pr.sNoCtx := FALSE; pr.cNoCtx := FALSE; pr.sBits := 15; pr.cBits := 15
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL; ep := NIL
	END Teardown;

	PROCEDURE Connect (): BOOLEAN;
		VAR res, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, cli, res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli # NIL)
	END Connect;

	PROCEDURE SendRaw (IN b: ARRAY OF BYTE; n: INTEGER);
		VAR w, k: INTEGER; t0: LONGINT;
	BEGIN
		k := 0; t0 := Kernel.Time();
		WHILE (k < n) & (Kernel.Time() - t0 < 3000) DO	(* сервер закрыл соединение: запись не идёт, тест падает, а не висит *)
			cli.WriteBytes(b, k, n - k, w); INC(k, w); IF w = 0 THEN Pump(1) END
		END;
		UnitAssert.True(k >= n, "запись в соединение идёт")
	END SendRaw;

	PROCEDURE SendStr (IN s: ARRAY OF SHORTCHAR);
		VAR b: ARRAY 1024 OF BYTE; n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		SendRaw(b, n)
	END SendStr;

	PROCEDURE Recv;
		VAR n: INTEGER;
	BEGIN
		cli.ReadBytes(rx^, rxLen, rxCap - rxLen, n);
		IF n > 0 THEN INC(rxLen, n) END
	END Recv;

	PROCEDURE WaitLen (n: INTEGER; ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (rxLen < n) & (Kernel.Time() - t0 < ms) DO Pump(2); Recv END;
		RETURN rxLen >= n
	END WaitLen;

	PROCEDURE Handshake (IN ext: ARRAY OF SHORTCHAR): BOOLEAN;
		(* рукопожатие с заголовком расширений (пусто — без него); заголовки ответа — в resp, rx очищен *)
		VAR t0: LONGINT; i, e: INTEGER;
	BEGIN
		IF ~Connect() THEN RETURN FALSE END;
		SendStr("GET /ws HTTP/1.1" + crlf + "Host: t" + crlf + "Upgrade: websocket" + crlf + "Connection: Upgrade" + crlf
			+ "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + crlf + "Sec-WebSocket-Version: 13" + crlf);
		IF ext # "" THEN SendStr("Sec-WebSocket-Extensions: "); SendStr(ext); SendStr(crlf) END;
		SendStr(crlf);
		t0 := Kernel.Time(); e := -1;
		WHILE (e < 0) & (Kernel.Time() - t0 < 2000) DO
			Pump(2); Recv;
			i := 0; WHILE (e < 0) & (i + 3 < rxLen) DO
				IF (rx[i] = 13) & (rx[i + 1] = 10) & (rx[i + 2] = 13) & (rx[i + 3] = 10) THEN e := i + 4 END;
				INC(i)
			END
		END;
		IF (e < 0) OR (e >= LEN(resp)) THEN RETURN FALSE END;
		FOR i := 0 TO e - 1 DO resp[i] := SHORT(CHR(rx[i] MOD 256)) END;
		resp[e] := 0X;
		FOR i := e TO rxLen - 1 DO rx[i - e] := rx[i] END;
		DEC(rxLen, e);
		RETURN TRUE
	END Handshake;

	PROCEDURE Find (IN sub: ARRAY OF SHORTCHAR): INTEGER;
		VAR i, j, n, m: INTEGER;
	BEGIN
		n := LEN(resp$); m := LEN(sub$);
		FOR i := 0 TO n - m DO
			j := 0; WHILE (j < m) & (resp[i + j] = sub[j]) DO INC(j) END;
			IF j = m THEN RETURN i END
		END;
		RETURN -1
	END Find;

	PROCEDURE Has (IN sub: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		RETURN Find(sub) >= 0
	END Has;

	PROCEDURE Frame (VAR f: ARRAY OF BYTE; fin: BOOLEAN; op: INTEGER; IN pl: ARRAY OF BYTE; beg, n: INTEGER): INTEGER;
		(* маскированный кадр клиента, маска 1,2,3,4; op может нести WebWs.rsv1 *)
		VAR pos, i, h: INTEGER;
	BEGIN
		pos := 0;
		h := WebWs.PutHeader(f, pos, fin, op, n, TRUE, 01020304H);
		FOR i := 0 TO n - 1 DO f[pos + i] := pl[beg + i] END;
		WebWs.Unmask(f, pos - 4, pos, n);
		RETURN pos + n
	END Frame;

	PROCEDURE SendMsgC (IN m: ARRAY OF BYTE; n, op: INTEGER);
		(* сообщение сжимается кодеком клиента и уходит одним кадром с RSV1 *)
		VAR f: Bytes; k: INTEGER;
	BEGIN
		cc.Pack(m, 0, n);
		NEW(f, cc.outLen + 16);
		k := Frame(f^, TRUE, op + WebWs.rsv1, cc.enc.out^, 0, cc.outLen);
		SendRaw(f^, k)
	END SendMsgC;

	PROCEDURE RecvMsg (OUT op: INTEGER; OUT comp: BOOLEAN; OUT beg, len: INTEGER): BOOLEAN;
		(* первый кадр rx целиком: op, RSV1, начало и длина полезной нагрузки; кадр остаётся в rx до Eat *)
		VAR t0: LONGINT; r, hl, ma: INTEGER; fin: BOOLEAN; pl: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		LOOP
			r := WebWs.ParseHeaderX(rx^, 0, rxLen, 10000000, FALSE, TRUE, fin, op, hl, pl, ma, comp);
			IF r = WebWs.ok THEN
				IF rxLen >= hl + SHORT(pl) THEN beg := hl; len := SHORT(pl); RETURN TRUE END
			ELSIF r # WebWs.need THEN RETURN FALSE END;
			IF Kernel.Time() - t0 > 3000 THEN RETURN FALSE END;
			Pump(2); Recv
		END
	END RecvMsg;

	PROCEDURE Eat (n: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := n TO rxLen - 1 DO rx[i - n] := rx[i] END;
		DEC(rxLen, n)
	END Eat;

	PROCEDURE ExpectClose (code: INTEGER): BOOLEAN;
		VAR op, beg, len: INTEGER; comp: BOOLEAN;
	BEGIN
		IF ~RecvMsg(op, comp, beg, len) THEN RETURN FALSE END;
		RETURN (op = WebWs.opClose) & (len >= 2) & ((rx[beg] MOD 256) * 256 + rx[beg + 1] MOD 256 = code)
	END ExpectClose;

	PROCEDURE StartDeflate (IN offer: ARRAY OF SHORTCHAR; level, minLen: INTEGER; takeover: BOOLEAN): BOOLEAN;
		(* сервер со сжатием, рукопожатие с предложением, кодек клиента по ответу *)
		VAR i, e: INTEGER; v: ARRAY 200 OF SHORTCHAR; o: WebWsDeflate.Params;
	BEGIN
		ep.SetDeflate(level, minLen, takeover);
		IF ~Handshake(offer) THEN RETURN FALSE END;
		i := Find("Sec-WebSocket-Extensions: ");
		IF i < 0 THEN RETURN FALSE END;
		(* значение заголовка ответа *)
		INC(i, 26); e := 0;
		WHILE (resp[i] # 0DX) & (resp[i] # 0X) DO v[e] := resp[i]; INC(e); INC(i) END;
		v[e] := 0X;
		o.on := TRUE; o.sNoCtx := FALSE; o.cNoCtx := FALSE; o.sBits := 0; o.cBits := 0;
		IF ~WebWsDeflate.ParseResponse(v, o, pr) OR ~pr.on THEN RETURN FALSE END;
		cc := WebWsDeflate.NewCodec(pr, FALSE, 6, NIL);
		RETURN TRUE
	END StartDeflate;

	PROCEDURE Text (n: INTEGER; VAR m: ARRAY OF BYTE);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO m[i] := S.VAL(BYTE, 97 + (i * i DIV 5) MOD 11) END
	END Text;

	PROCEDURE TestNegotiate*;
	BEGIN
		ep.SetDeflate(6, 64, TRUE);
		UnitAssert.True(Handshake("permessage-deflate; client_max_window_bits"), "рукопожатие");
		UnitAssert.True(Has("HTTP/1.1 101"), "101");
		UnitAssert.True(Has("Sec-WebSocket-Extensions: permessage-deflate" + 0DX + 0AX), "расширение принято без параметров");
		UnitAssert.EqualInt(1, ep.n, "в списке")
	END TestNegotiate;

	PROCEDURE TestOffByDefault*;
		(* без SetDeflate предложение не принимается; RSV1 — нарушение *)
		VAR f: ARRAY 32 OF BYTE; p: ARRAY 8 OF BYTE; k: INTEGER;
	BEGIN
		UnitAssert.True(Handshake("permessage-deflate"), "рукопожатие");
		UnitAssert.True(~Has("Sec-WebSocket-Extensions"), "расширения в ответе нет");
		p[0] := 1; p[1] := 2;
		k := Frame(f, TRUE, WebWs.opText + WebWs.rsv1, p, 0, 2); SendRaw(f, k);
		UnitAssert.True(ExpectClose(1002), "RSV1 без согласования — 1002")
	END TestOffByDefault;

	PROCEDURE TestDeclinedOffer*;
		(* недопустимое предложение: рукопожатие проходит без сжатия, RSV1 — нарушение, обычный обмен работает *)
		VAR f: ARRAY 64 OF BYTE; p: ARRAY 8 OF BYTE; k, op, beg, len: INTEGER; comp: BOOLEAN;
	BEGIN
		ep.SetDeflate(6, 0, TRUE);
		UnitAssert.True(Handshake("permessage-deflate; server_max_window_bits=99"), "рукопожатие");
		UnitAssert.True(Has("HTTP/1.1 101"), "101");
		UnitAssert.True(~Has("Sec-WebSocket-Extensions"), "предложение отклонено");
		p[0] := 104; p[1] := 105;
		k := Frame(f, TRUE, WebWs.opText, p, 0, 2); SendRaw(f, k);
		UnitAssert.True(RecvMsg(op, comp, beg, len), "эхо");
		UnitAssert.True((op = WebWs.opText) & ~comp & (len = 2), "несжатое эхо")
	END TestDeclinedOffer;

	PROCEDURE TestEchoCompressed*;
		VAR m: ARRAY 600 OF BYTE; op, beg, len, res: INTEGER; comp: BOOLEAN;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 64, TRUE), "согласование");
		Text(500, m);
		SendMsgC(m, 500, WebWs.opText);
		UnitAssert.True(RecvMsg(op, comp, beg, len), "ответ");
		UnitAssert.True((op = WebWs.opText) & comp, "текст, RSV1");
		UnitAssert.True(len < 200, "ответ сжат");
		res := cc.Unpack(rx^, beg, len, 100000);
		UnitAssert.EqualInt(WebDeflate.ok, res, "распаковка ответа");
		UnitAssert.True(Same(m, cc.dec, 500), "эхо совпало");
		UnitAssert.EqualInt(1, ep.compressed, "принято сжатым")
	END TestEchoCompressed;

	PROCEDURE TestShortUncompressed*;
		(* короче deflateMin — без сжатия в обе стороны; несжатое сообщение при согласованном расширении допустимо *)
		VAR f: ARRAY 64 OF BYTE; p: ARRAY 8 OF BYTE; k, op, beg, len: INTEGER; comp: BOOLEAN;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 64, TRUE), "согласование");
		p[0] := 104; p[1] := 105;
		k := Frame(f, TRUE, WebWs.opText, p, 0, 2); SendRaw(f, k);
		UnitAssert.True(RecvMsg(op, comp, beg, len), "эхо");
		UnitAssert.True((op = WebWs.opText) & ~comp & (len = 2), "короткое — без сжатия");
		(* RFC 7692 «Hello» с RSV1: короткий ответ без сжатия *)
		Eat(beg + len);
		k := Hex("F248CDC9C90700", p);
		k := Frame(f, TRUE, WebWs.opText + WebWs.rsv1, p, 0, k); SendRaw(f, k);
		UnitAssert.True(RecvMsg(op, comp, beg, len), "ответ на «Hello»");
		UnitAssert.True((op = WebWs.opText) & ~comp & (len = 5) & (rx[beg] = 72), "Hello")
	END TestShortUncompressed;

	PROCEDURE TestManyTakeover*;
		VAR m: ARRAY 3000 OF BYTE; i, op, beg, len, res, first, last: INTEGER; comp: BOOLEAN;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 0, TRUE), "согласование");
		seed := 5; Fill(m, 2000, 1);
		FOR i := 1 TO 30 DO
			m[0] := S.VAL(BYTE, 65 + i MOD 20);
			SendMsgC(m, 2000, WebWs.opBin);
			UnitAssert.True(RecvMsg(op, comp, beg, len), "ответ");
			UnitAssert.True((op = WebWs.opBin) & comp, "двоичное, RSV1");
			res := cc.Unpack(rx^, beg, len, 100000);
			UnitAssert.EqualInt(WebDeflate.ok, res, "распаковка");
			UnitAssert.True(Same(m, cc.dec, 2000), "данные");
			IF i = 1 THEN first := len END;
			last := len;
			Eat(beg + len)
		END;
		UnitAssert.True(last < first DIV 3, "с историей повторные ответы короче");
		UnitAssert.EqualInt(30, ep.compressed, "30 сообщений")
	END TestManyTakeover;

	PROCEDURE TestNoTakeover*;
		(* сервер без контекста: server_no_context_takeover в ответе, одинаковые сообщения — одинаковые ответы *)
		VAR m: ARRAY 3000 OF BYTE; op, beg, len, len1: INTEGER; comp: BOOLEAN;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 0, FALSE), "согласование");
		UnitAssert.True(Has("server_no_context_takeover"), "ответ требует server_no_context_takeover");
		UnitAssert.True(pr.sNoCtx, "параметры клиента");
		Text(2000, m);
		SendMsgC(m, 2000, WebWs.opText);
		UnitAssert.True(RecvMsg(op, comp, beg, len1), "ответ 1");
		UnitAssert.EqualInt(WebDeflate.ok, cc.Unpack(rx^, beg, len1, 100000), "распаковка 1");
		Eat(beg + len1);
		SendMsgC(m, 2000, WebWs.opText);
		UnitAssert.True(RecvMsg(op, comp, beg, len), "ответ 2");
		UnitAssert.EqualInt(len1, len, "тот же размер: окно не переносится");
		UnitAssert.EqualInt(WebDeflate.ok, cc.Unpack(rx^, beg, len, 100000), "распаковка 2");
		UnitAssert.True(Same(m, cc.dec, 2000), "данные")
	END TestNoTakeover;

	PROCEDURE TestClientNoTakeover*;
		(* client_no_context_takeover: сервер читает сообщения, сжатые без истории; ответ принят в ответе заголовком *)
		VAR m: ARRAY 3000 OF BYTE; op, beg, len, i: INTEGER; comp: BOOLEAN;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate; client_no_context_takeover", 6, 0, TRUE), "согласование");
		UnitAssert.True(Has("client_no_context_takeover"), "в ответе");
		Text(1500, m);
		FOR i := 1 TO 5 DO
			SendMsgC(m, 1500, WebWs.opText);
			UnitAssert.True(RecvMsg(op, comp, beg, len), "ответ");
			UnitAssert.EqualInt(WebDeflate.ok, cc.Unpack(rx^, beg, len, 100000), "распаковка");
			UnitAssert.True(Same(m, cc.dec, 1500), "данные");
			Eat(beg + len)
		END
	END TestClientNoTakeover;

	PROCEDURE TestNoTakeoverReadsNoHistory*;
		(* сторона, которой peer обещал no_context_takeover, читает каждое сообщение с пустым окном: ссылка в историю прежнего
		   сообщения — ошибка, а не данные (не держим окно, которого не обещали) *)
		VAR tx, rx: WebWsDeflate.Codec; m: ARRAY 3000 OF BYTE;
	BEGIN
		seed := 31; Fill(m, 2000, 1);
		tx := NewCodec(TRUE, FALSE, FALSE, 15, 15); rx := NewCodec(FALSE, TRUE, FALSE, 15, 15);
		tx.Pack(m, 0, 2000);
		UnitAssert.EqualInt(WebDeflate.ok, rx.Unpack(tx.enc.out^, 0, tx.outLen, 100000), "первое сообщение");
		tx.Pack(m, 0, 2000);
		UnitAssert.True(tx.outLen < 400, "второе сообщение — ссылка на первое");
		UnitAssert.True(rx.Unpack(tx.enc.out^, 0, tx.outLen, 100000) # WebDeflate.ok, "ссылка в историю без окна — ошибка")
	END TestNoTakeoverReadsNoHistory;

	PROCEDURE TestSharedPacker*;
		(* сервер без context takeover: у двух соединений один упаковщик; с takeover — у каждого свой *)
		VAR pa: WebDeflate.Deflater;
	BEGIN
		ep.SetDeflate(6, 0, FALSE);
		UnitAssert.True(Handshake("permessage-deflate"), "первое соединение");
		UnitAssert.True(Handshake("permessage-deflate"), "второе соединение");
		UnitAssert.True((wsA # NIL) & (wsB # NIL), "оба открыты");
		pa := wsA.Packer();
		UnitAssert.True(pa # NIL, "упаковщик есть");
		UnitAssert.True(pa = wsB.Packer(), "упаковщик общий")
	END TestSharedPacker;

	PROCEDURE TestOwnPackerWithTakeover*;
	BEGIN
		ep.SetDeflate(6, 0, TRUE);
		UnitAssert.True(Handshake("permessage-deflate"), "первое соединение");
		UnitAssert.True(Handshake("permessage-deflate"), "второе соединение");
		UnitAssert.True((wsA # NIL) & (wsB # NIL), "оба открыты");
		UnitAssert.True(wsA.Packer() # NIL, "упаковщик есть");
		UnitAssert.True(wsA.Packer() # wsB.Packer(), "у каждого свой: окно между сообщениями у каждого своё")
	END TestOwnPackerWithTakeover;

	PROCEDURE TestServerWindow*;
		(* server_max_window_bits=9: ответ не использует ссылки дальше 512 байт, читается клиентом *)
		VAR m: ARRAY 1400 OF BYTE; i, op, beg, len: INTEGER; comp: BOOLEAN;
	BEGIN
		seed := 4242;
		Fill(m, 300, 1);
		FOR i := 300 TO 999 DO m[i] := 120 END;
		FOR i := 0 TO 299 DO m[1000 + i] := m[i] END;
		ep.SetDeflateWindow(15);
		UnitAssert.True(StartDeflate("permessage-deflate; server_max_window_bits=9", 6, 0, TRUE), "согласование");
		UnitAssert.True(Has("server_max_window_bits=9"), "окно 9 в ответе");
		SendMsgC(m, 1300, WebWs.opBin);
		UnitAssert.True(RecvMsg(op, comp, beg, len), "ответ");
		UnitAssert.True(len > 550, "ответ при окне 512: повтор через 1000 байт — не ссылка");
		UnitAssert.EqualInt(WebDeflate.ok, cc.Unpack(rx^, beg, len, 100000), "распаковка");
		UnitAssert.True(Same(m, cc.dec, 1300), "данные")
	END TestServerWindow;

	PROCEDURE TestFragmentedCompressed*;
		(* сжатое сообщение в двух кадрах: RSV1 только на первом *)
		VAR m: ARRAY 800 OF BYTE; f: Bytes; half, k, op, beg, len: INTEGER; comp: BOOLEAN;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 0, TRUE), "согласование");
		Text(700, m);
		cc.Pack(m, 0, 700);
		half := cc.outLen DIV 2;
		NEW(f, cc.outLen + 32);
		k := Frame(f^, FALSE, WebWs.opText + WebWs.rsv1, cc.enc.out^, 0, half); SendRaw(f^, k);
		k := Frame(f^, TRUE, WebWs.opCont, cc.enc.out^, half, cc.outLen - half); SendRaw(f^, k);
		UnitAssert.True(RecvMsg(op, comp, beg, len), "ответ");
		UnitAssert.True((op = WebWs.opText) & comp, "сжатое эхо");
		UnitAssert.EqualInt(WebDeflate.ok, cc.Unpack(rx^, beg, len, 100000), "распаковка");
		UnitAssert.True(Same(m, cc.dec, 700), "данные")
	END TestFragmentedCompressed;

	PROCEDURE TestRsv1OnControl*;
		VAR f: ARRAY 32 OF BYTE; p: ARRAY 4 OF BYTE; k: INTEGER;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 0, TRUE), "согласование");
		p[0] := 1;
		k := Frame(f, TRUE, WebWs.opPing + WebWs.rsv1, p, 0, 1); SendRaw(f, k);
		UnitAssert.True(ExpectClose(1002), "RSV1 на ping — 1002")
	END TestRsv1OnControl;

	PROCEDURE TestRsv1OnContinuation*;
		VAR f: ARRAY 32 OF BYTE; p: ARRAY 4 OF BYTE; k: INTEGER;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 0, TRUE), "согласование");
		p[0] := 97;
		k := Frame(f, FALSE, WebWs.opText, p, 0, 1); SendRaw(f, k);
		k := Frame(f, TRUE, WebWs.opCont + WebWs.rsv1, p, 0, 1); SendRaw(f, k);
		UnitAssert.True(ExpectClose(1002), "RSV1 на Continuation — 1002")
	END TestRsv1OnContinuation;

	PROCEDURE TestGarbageCompressed*;
		VAR f: ARRAY 32 OF BYTE; p: ARRAY 4 OF BYTE; k: INTEGER;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 0, TRUE), "согласование");
		p[0] := -1; p[1] := -1; p[2] := -1;
		k := Frame(f, TRUE, WebWs.opBin + WebWs.rsv1, p, 0, 3); SendRaw(f, k);
		UnitAssert.True(ExpectClose(1007), "не deflate — 1007")
	END TestGarbageCompressed;

	PROCEDURE TestBombCompressed*;
		(* 100000 нулей сжимаются в малый кадр; предел сообщения 1000 — 1009 *)
		VAR z: POINTER TO ARRAY OF BYTE;
	BEGIN
		ep.maxMsg := 1000;
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 0, TRUE), "согласование");
		NEW(z, 100000);
		SendMsgC(z^, 100000, WebWs.opBin);
		UnitAssert.True(ExpectClose(1009), "распакованное больше предела — 1009")
	END TestBombCompressed;

	PROCEDURE TestBadUtf8Compressed*;
		VAR m: ARRAY 8 OF BYTE;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 0, TRUE), "согласование");
		m[0] := -1; m[1] := -2;
		SendMsgC(m, 2, WebWs.opText);
		UnitAssert.True(ExpectClose(1007), "плохой UTF-8 после распаковки — 1007")
	END TestBadUtf8Compressed;

	PROCEDURE TestPing*;
		(* управляющие кадры при сжатии работают как обычно *)
		VAR f: ARRAY 32 OF BYTE; p: ARRAY 4 OF BYTE; k, op, beg, len: INTEGER; comp: BOOLEAN;
	BEGIN
		UnitAssert.True(StartDeflate("permessage-deflate", 6, 0, TRUE), "согласование");
		p[0] := 112;
		k := Frame(f, TRUE, WebWs.opPing, p, 0, 1); SendRaw(f, k);
		UnitAssert.True(RecvMsg(op, comp, beg, len), "pong");
		UnitAssert.True((op = WebWs.opPong) & ~comp & (len = 1), "pong без RSV1")
	END TestPing;

BEGIN
	seed := 1
END Web_devWsDeflate.

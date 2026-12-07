MODULE WebH3;
(** HTTP/3 (RFC 9114) поверх WebQuic: сервер и небольшой клиент. QPACK — WebQpack (только статическая таблица:
	SETTINGS_QPACK_MAX_TABLE_CAPACITY = 0, поэтому потоки кодировщика и декодировщика не нужны). Запрос потока
	переписывается в HTTP/1.1 с «connection: close» и идёт через виртуальное соединение WebServer.Server.NewVirtual,
	как у HTTP/2 (WebH2): те же маршруты и обработчики. Ответ накапливается до закрытия виртуального соединения и уходит
	кадрами HEADERS и DATA; потоковый ответ (SSE) и серверные push не поддержаны. Тело запроса — до maxBody байт.
	Расширение (Ext, ADR 0137): модуль-надстройка (WebH3Transport) получает SETTINGS, расширенный CONNECT, потоки неизвестных
	типов, потоки с признаком 0x41, датаграммы QUIC; без Ext поведение прежнее.
	Одна нить: все вызовы идут из цикла событий соединения QUIC. *)

	IMPORT S := SYSTEM, Q := WebQuic, W := WebQuicWire, QP := WebQpack, WebHpack, WebHttp, WebServer, CommStreams;

	CONST
		(* типы кадров *)
		tData = 0; tHeaders = 1; tCancelPush = 3; tSettings = 4; tPushPromise = 5; tGoaway = 7; tMaxPush = 0DH;

		(* коды ошибок (RFC 9114, 8.1; RFC 9204, 6) *)
		eNoError* = 100H; eProto* = 101H; eInternal* = 102H; eStreamCreation* = 103H; eCritical* = 104H;
		eFrameUnexpected* = 105H; eFrameError* = 106H; eLoad* = 107H; eIdError* = 108H; eSettings* = 109H;
		eMissingSettings* = 10AH; eRejected* = 10BH; eCancelled* = 10CH; eMessage* = 10EH; eQpack* = 200H;

		maxBody* = 8388608;
		maxHeaderBlock = 65536;
		frameChunk = 16384;

	TYPE
		Buf = POINTER TO ARRAY OF BYTE;

		Pipe = POINTER TO RECORD (CommStreams.Stream)
			r: Req;
			dead: BOOLEAN
		END;

		Req = POINTER TO RECORD
			id: LONGINT;
			claimed: BOOLEAN;				(* поток запроса занят расширением (расширенный CONNECT): кадры DATA — капсулы *)
			inb: Buf; inLen, inPos: INTEGER;
			gotHead, gotFin, over, gone: BOOLEAN;
			body: Buf; bodyLen: INTEGER;
			clWant: INTEGER;
			isHead, needCl: BOOLEAN;
			(* запрос для виртуального соединения: заголовок, строка Content-Length, тело *)
			hd: Buf; hdLen, hdPos: INTEGER;
			cl: ARRAY 48 OF BYTE; clLen, clPos: INTEGER;
			bodyPos: INTEGER; dataLeft: INTEGER;
			vc: WebServer.Conn; pipe: Pipe;
			resp: Buf; respLen: INTEGER; respDone: BOOLEAN;
			out: Buf; outLen, outPos: INTEGER;
			(* клиент: что пришло *)
			status: INTEGER;
			hdrs: Buf; hdrsLen: INTEGER;
			done: BOOLEAN
		END;

		Uni = POINTER TO RECORD
			id: LONGINT;
			kind: INTEGER;						(* -1 — тип ещё не прочитан; 0 управляющий; 1 push; 2, 3 QPACK; 9 прочий *)
			inb: Buf; inLen: INTEGER;
			settings: BOOLEAN
		END;

		(** Расширение сессии HTTP/3 (ADR 0137): состояние одного соединения; Fork даёт каждой сессии свой экземпляр. *)
		Ext* = POINTER TO ABSTRACT RECORD END;

		(** Сессия HTTP/3 на одном соединении QUIC. *)
		Session* = POINTER TO RECORD (Q.App)
			c-: Q.Conn;
			server-: BOOLEAN;
			ext*: Ext;
			srv: WebServer.Server;
			reqs: POINTER TO ARRAY OF Req; nreq: INTEGER;
			us: POINTER TO ARRAY OF Uni; nus: INTEGER;
			ctl: LONGINT;
			peerCtl, peerEnc, peerDec: BOOLEAN;
			ready-: BOOLEAN;
			requests-: INTEGER
		END;

		(** Приёмщик соединений QUIC для сервера HTTP/3. *)
		Acceptor* = POINTER TO RECORD (Q.Acceptor)
			srv: WebServer.Server;
			proto: Ext;
			sess: POINTER TO ARRAY OF Session; n: INTEGER
		END;

	VAR
		fld: WebHpack.Fields;				(* поля декодированного блока: один блок за раз *)
		rd: ARRAY 65536 OF BYTE;				(* чтение потока *)
		blk: ARRAY maxHeaderBlock OF BYTE;		(* блок заголовков ответа на кодирование *)
		nm: ARRAY 256 OF SHORTCHAR;
		vl: ARRAY 8192 OF SHORTCHAR;

	(* --- расширение --- *)

	PROCEDURE (e: Ext) Fork* (s: Session): Ext, NEW, ABSTRACT;
		(** Экземпляр на новую сессию. *)

	PROCEDURE (e: Ext) Settings* (s: Session; VAR b: ARRAY OF BYTE; VAR p: INTEGER), NEW, EMPTY;
		(** Дописать пары «идентификатор, значение» в наш SETTINGS (целые переменной длины с позиции p). *)

	PROCEDURE (e: Ext) PeerSetting* (s: Session; id, v: LONGINT), NEW, EMPTY;
		(** Параметр из SETTINGS второй стороны. *)

	PROCEDURE (e: Ext) Connect* (s: Session; id: LONGINT): BOOLEAN, NEW, EXTENSIBLE;
		(** Запрос расширенного CONNECT (с :protocol) на потоке id; поля — Field. TRUE — расширение приняло поток: дальше DATA идут
			в Capsules, конец — в RequestEnd, ответ даёт расширение. FALSE — поток отвергнут (H3_MESSAGE_ERROR). *)
	BEGIN
		RETURN FALSE
	END Connect;

	PROCEDURE (e: Ext) Response* (s: Session; id: LONGINT; status: INTEGER), NEW, EMPTY;
		(** Клиент: заголовки ответа на занятый поток id; поля — Field. *)

	PROCEDURE (e: Ext) Capsules* (s: Session; id: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW, EMPTY;
		(** Тела кадров DATA занятого потока (капсулы, куски в любых границах). *)

	PROCEDURE (e: Ext) RequestEnd* (s: Session; id: LONGINT; reset: BOOLEAN), NEW, EMPTY;
		(** Занятый поток закончился: конец (reset = FALSE) или сброс второй стороной. *)

	PROCEDURE (e: Ext) UniStream* (s: Session; id, typ: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN): BOOLEAN, NEW, EXTENSIBLE;
		(** Однонаправленный поток неизвестного ядру типа typ; b[beg, beg + len) — прочитанное после типа. TRUE — поток занят
			(дальше Readable). *)
	BEGIN
		RETURN FALSE
	END UniStream;

	PROCEDURE (e: Ext) BidiStream* (s: Session; id: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN): BOOLEAN, NEW, EXTENSIBLE;
		(** Двунаправленный поток, начатый признаком 0x41 (WT_STREAM): b[beg, beg + len) — прочитанное после признака. TRUE — занят. *)
	BEGIN
		RETURN FALSE
	END BidiStream;

	PROCEDURE (e: Ext) Readable* (s: Session; id: LONGINT): BOOLEAN, NEW, EXTENSIBLE;
		(** В потоке id что-то изменилось. TRUE — поток принадлежит расширению и разобран им. *)
	BEGIN
		RETURN FALSE
	END Readable;

	PROCEDURE (e: Ext) Datagram* (s: Session; IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW, EMPTY;
	PROCEDURE (e: Ext) Writable* (s: Session), NEW, EMPTY;
	PROCEDURE (e: Ext) Closed* (s: Session), NEW, EMPTY;
		(** Соединение закрыто. *)


	(* --- байты --- *)

	PROCEDURE Is (IN b: ARRAY OF BYTE; beg, len: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < len) & (s[i] # 0X) DO
			IF b[beg + i] MOD 256 # ORD(s[i]) THEN RETURN FALSE END;
			INC(i)
		END;
		RETURN (i = len) & (s[i] = 0X)
	END Is;

	PROCEDURE Field* (IN name: ARRAY OF SHORTCHAR; OUT value: ARRAY OF SHORTCHAR): BOOLEAN;
		(** Поле разбираемого сейчас блока заголовков (только внутри Connect и Response); имя строчными. FALSE — нет или не помещается. *)
		VAR i, k, l: INTEGER;
	BEGIN
		value[0] := 0X;
		FOR i := 0 TO fld.n - 1 DO
			IF Is(fld.buf^, fld.nb[i], fld.nl[i], name) THEN
				l := fld.vl[i];
				IF l >= LEN(value) THEN RETURN FALSE END;
				FOR k := 0 TO l - 1 DO value[k] := SHORT(CHR(fld.buf[fld.vb[i] + k] MOD 256)) END;
				value[l] := 0X;
				RETURN TRUE
			END
		END;
		RETURN FALSE
	END Field;

	PROCEDURE IsTchar (b: INTEGER): BOOLEAN;
	BEGIN
		IF ((b >= 48) & (b <= 57)) OR ((b >= 97) & (b <= 122)) OR ((b >= 65) & (b <= 90)) THEN RETURN TRUE END;
		CASE b OF
			33, 35, 36, 37, 38, 39, 42, 43, 45, 46, 94, 95, 96, 124, 126: RETURN TRUE
		ELSE RETURN FALSE END
	END IsTchar;

	PROCEDURE Grow (VAR b: Buf; used, need: INTEGER);
		(* в b поместится ещё need байт сверх used *)
		VAR nb: Buf; k, i: INTEGER;
	BEGIN
		IF b = NIL THEN
			k := 1024; WHILE k < need DO k := k * 2 END;
			NEW(b, k)
		ELSIF used + need > LEN(b^) THEN
			k := LEN(b^) * 2; WHILE k < used + need DO k := k * 2 END;
			NEW(nb, k);
			FOR i := 0 TO used - 1 DO nb[i] := b[i] END;
			b := nb
		END
	END Grow;

	PROCEDURE PutFrameHead (VAR b: ARRAY OF BYTE; VAR pos: INTEGER; typ, len: LONGINT);
	BEGIN
		W.PutVar(b, pos, typ); W.PutVar(b, pos, len)
	END PutFrameHead;

	PROCEDURE Lower (c: INTEGER): INTEGER;
	BEGIN
		IF (c >= 65) & (c <= 90) THEN RETURN c + 32 END;
		RETURN c
	END Lower;

	(* --- сессия --- *)

	PROCEDURE NewSession (c: Q.Conn; srv: WebServer.Server): Session;
		VAR s: Session;
	BEGIN
		NEW(s); s.c := c; s.srv := srv; s.server := srv # NIL; s.ctl := -1;
		NEW(s.reqs, 8); NEW(s.us, 4);
		c.app := s;
		RETURN s
	END NewSession;

	PROCEDURE (s: Session) Find (id: LONGINT): Req, NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO s.nreq - 1 DO IF s.reqs[i].id = id THEN RETURN s.reqs[i] END END;
		RETURN NIL
	END Find;

	PROCEDURE (s: Session) Add (r: Req), NEW;
		VAR nr: POINTER TO ARRAY OF Req; i: INTEGER;
	BEGIN
		IF s.nreq = LEN(s.reqs^) THEN
			NEW(nr, 2 * s.nreq);
			FOR i := 0 TO s.nreq - 1 DO nr[i] := s.reqs[i] END;
			s.reqs := nr
		END;
		s.reqs[s.nreq] := r; INC(s.nreq)
	END Add;

	PROCEDURE (s: Session) Release (r: Req), NEW;
		(* запрос закончен или отброшен: убрать из таблицы, закрыть виртуальное соединение *)
		VAR i: INTEGER; vc: WebServer.Conn;
	BEGIN
		IF r.gone THEN RETURN END;
		r.gone := TRUE;
		IF r.pipe # NIL THEN r.pipe.dead := TRUE END;
		vc := r.vc; r.vc := NIL;
		FOR i := 0 TO s.nreq - 1 DO
			IF s.reqs[i] = r THEN
				s.reqs[i] := s.reqs[s.nreq - 1]; s.reqs[s.nreq - 1] := NIL; DEC(s.nreq);
				i := s.nreq
			END
		END;
		IF vc # NIL THEN vc.Close END
	END Release;

	PROCEDURE (s: Session) ConnError (code: LONGINT; IN why: ARRAY OF SHORTCHAR), NEW;
		VAR i: INTEGER;
	BEGIN
		s.c.Close(code, why);
		WHILE s.nreq > 0 DO s.Release(s.reqs[s.nreq - 1]) END
	END ConnError;

	PROCEDURE (s: Session) StreamError (r: Req; code: LONGINT), NEW;
		(* ошибка запроса: сбросить обе половины потока *)
	BEGIN
		s.c.ResetStream(r.id, code);
		s.c.StopSending(r.id, code);
		s.Release(r)
	END StreamError;

	(* --- управляющий поток --- *)

	PROCEDURE (s: Session) Start (), NEW;
		(* управляющий поток: тип 0 и SETTINGS (RFC 9114, 6.2.1, 7.2.4) *)
		VAR b: ARRAY 256 OF BYTE; pl: ARRAY 192 OF BYTE; p, n, q: INTEGER;
	BEGIN
		s.ctl := s.c.OpenStream(FALSE);
		IF s.ctl < 0 THEN s.ConnError(eStreamCreation, "no control stream"); RETURN END;
		q := 0;
		W.PutVar(pl, q, 1); W.PutVar(pl, q, 0);			(* SETTINGS_QPACK_MAX_TABLE_CAPACITY = 0 *)
		W.PutVar(pl, q, 6); W.PutVar(pl, q, maxHeaderBlock);	(* SETTINGS_MAX_FIELD_SECTION_SIZE *)
		W.PutVar(pl, q, 7); W.PutVar(pl, q, 0);			(* SETTINGS_QPACK_BLOCKED_STREAMS = 0 *)
		IF s.ext # NIL THEN s.ext.Settings(s, pl, q) END;
		p := 0;
		b[p] := 0; INC(p);						(* тип потока: управляющий *)
		b[p] := tSettings; INC(p);
		W.PutVar(b, p, q);
		S.MOVE(S.ADR(pl[0]), S.ADR(b[p]), q); INC(p, q);
		n := s.c.Write(s.ctl, b, 0, p, FALSE);
		IF n # p THEN s.ConnError(eInternal, "settings write") END
	END Start;

	PROCEDURE (s: Session) ControlFrames (u: Uni), NEW;
		(* кадры управляющего потока из u.inb *)
		VAR pos, end, p, q, e: INTEGER; typ, len, id, v: LONGINT;
	BEGIN
		pos := 0; end := u.inLen;
		LOOP
			p := pos;
			IF ~W.GetVar(u.inb^, p, end, typ) THEN EXIT END;
			IF ~W.GetVar(u.inb^, p, end, len) THEN EXIT END;
			IF len > 65536 THEN s.ConnError(eFrameError, "control frame too big"); RETURN END;
			IF p + len > end THEN EXIT END;
			IF ~u.settings THEN
				IF typ # tSettings THEN s.ConnError(eMissingSettings, "first frame is not SETTINGS"); RETURN END;
				u.settings := TRUE;
				q := p; e := p + SHORT(len);
				WHILE q < e DO
					IF ~W.GetVar(u.inb^, q, e, id) OR ~W.GetVar(u.inb^, q, e, v) THEN
						s.ConnError(eFrameError, "bad SETTINGS"); RETURN
					END;
					IF (id = 0) OR (id = 2) OR (id = 3) OR (id = 4) OR (id = 5) THEN
						s.ConnError(eSettings, "reserved setting"); RETURN		(* HTTP/2-параметры (RFC 9114, 7.2.4.1) *)
					END;
					IF s.ext # NIL THEN s.ext.PeerSetting(s, id, v) END
				END
			ELSIF (typ = tData) OR (typ = tHeaders) OR (typ = tPushPromise) THEN
				s.ConnError(eFrameUnexpected, "frame on control stream"); RETURN
			ELSIF typ = tSettings THEN
				s.ConnError(eFrameUnexpected, "second SETTINGS"); RETURN
			END;
			pos := p + SHORT(len)
		END;
		IF pos > 0 THEN
			S.MOVE(S.ADR(u.inb[pos]), S.ADR(u.inb[0]), u.inLen - pos); DEC(u.inLen, pos)
		END
	END ControlFrames;

	PROCEDURE (s: Session) FindUni (id: LONGINT): Uni, NEW;
		VAR i: INTEGER; u: Uni; nu: POINTER TO ARRAY OF Uni;
	BEGIN
		FOR i := 0 TO s.nus - 1 DO IF s.us[i].id = id THEN RETURN s.us[i] END END;
		IF s.nus = LEN(s.us^) THEN
			NEW(nu, 2 * s.nus);
			FOR i := 0 TO s.nus - 1 DO nu[i] := s.us[i] END;
			s.us := nu
		END;
		NEW(u); u.id := id; u.kind := -1;
		s.us[s.nus] := u; INC(s.nus);
		RETURN u
	END FindUni;

	PROCEDURE (s: Session) DropUni (u: Uni), NEW;
		(* поток занят расширением: из таблицы ядра убран *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO s.nus - 1 DO
			IF s.us[i] = u THEN s.us[i] := s.us[s.nus - 1]; s.us[s.nus - 1] := NIL; DEC(s.nus); RETURN END
		END
	END DropUni;

	PROCEDURE (s: Session) ReadUni (id: LONGINT), NEW;
		VAR u: Uni; n, p, k: INTEGER; fin: BOOLEAN; t: LONGINT;
	BEGIN
		u := s.FindUni(id);
		REPEAT
			s.c.Read(id, rd, 0, LEN(rd), n, fin);
			p := 0;
			IF (n > 0) & (u.kind < 0) THEN
				IF ~W.GetVar(rd, p, n, t) THEN s.ConnError(eStreamCreation, "bad stream type"); RETURN END;
				IF (s.ext # NIL) & (t # 0) & (t # 2) & (t # 3) & ~((t = 1) & ~s.server) THEN
					(* тип, не известный ядру: расширение (WebTransport, 0x54) решает, занять ли поток *)
					IF s.ext.UniStream(s, id, t, rd, p, n - p, fin) THEN s.DropUni(u); RETURN END
				END;
				IF t > 100 THEN t := 100 END;
				CASE SHORT(t) OF
					0: IF s.peerCtl THEN s.ConnError(eStreamCreation, "second control stream"); RETURN END;
						s.peerCtl := TRUE; u.kind := 0
				| 1: IF s.server THEN s.ConnError(eStreamCreation, "push stream from client"); RETURN END;
						u.kind := 1
				| 2: IF s.peerEnc THEN s.ConnError(eStreamCreation, "second encoder stream"); RETURN END;
						s.peerEnc := TRUE; u.kind := 2
				| 3: IF s.peerDec THEN s.ConnError(eStreamCreation, "second decoder stream"); RETURN END;
						s.peerDec := TRUE; u.kind := 3
				ELSE u.kind := 9; s.c.StopSending(id, eStreamCreation)
				END
			END;
			IF (n > p) & (u.kind = 0) THEN
				IF u.inLen + n - p > 65536 + 16 THEN s.ConnError(eLoad, "control stream overflow"); RETURN END;
				Grow(u.inb, u.inLen, n - p);
				S.MOVE(S.ADR(rd[p]), S.ADR(u.inb[u.inLen]), n - p); INC(u.inLen, n - p);
				s.ControlFrames(u)
			ELSIF (n > p) & (u.kind = 2) THEN
				(* поток кодировщика: таблица нулевая, вставок быть не может; допустимо лишь «ёмкость 0» (байт 20H: Chromium
				   шлёт её в начале соединения), всё прочее — ошибка потока кодировщика *)
				k := p;
				WHILE (k < n) & (rd[k] = 20H) DO INC(k) END;
				IF k < n THEN s.ConnError(eQpack + 1, "encoder instruction with zero capacity"); RETURN END
			END;
			IF fin & ((u.kind = 0) OR (u.kind = 2) OR (u.kind = 3)) THEN
				s.ConnError(eCritical, "critical stream closed"); RETURN
			END
		UNTIL n = 0
	END ReadUni;

	(* --- запрос сервера --- *)

	PROCEDURE Hd (r: Req; IN x: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		RETURN WebHttp.Put(r.hd^, r.hdLen, x)
	END Hd;

	PROCEDURE (s: Session) Synth (r: Req): BOOLEAN, NEW;
		(* заголовки в fld → запрос HTTP/1.1 в r.hd; FALSE — запрос неверен (H3_MESSAGE_ERROR) *)
		VAR i, k, im, isch, ip, ia, ih, nb, nl, vb, vl2, ncookie: INTEGER; seenRegular, ok: BOOLEAN; cl: LONGINT;
	BEGIN
		im := -1; isch := -1; ip := -1; ia := -1; ih := -1; ncookie := 0; seenRegular := FALSE; r.clWant := -1;
		FOR i := 0 TO fld.n - 1 DO
			nb := fld.nb[i]; nl := fld.nl[i]; vb := fld.vb[i]; vl2 := fld.vl[i];
			IF nl = 0 THEN RETURN FALSE END;
			IF fld.buf[nb] = 58 THEN
				IF seenRegular THEN RETURN FALSE END;
				IF Is(fld.buf^, nb, nl, ":method") THEN IF im >= 0 THEN RETURN FALSE END; im := i
				ELSIF Is(fld.buf^, nb, nl, ":scheme") THEN IF isch >= 0 THEN RETURN FALSE END; isch := i
				ELSIF Is(fld.buf^, nb, nl, ":path") THEN IF ip >= 0 THEN RETURN FALSE END; ip := i
				ELSIF Is(fld.buf^, nb, nl, ":authority") THEN IF ia >= 0 THEN RETURN FALSE END; ia := i
				ELSE RETURN FALSE END
			ELSE
				seenRegular := TRUE;
				FOR k := 0 TO nl - 1 DO
					IF ~IsTchar(fld.buf[nb + k] MOD 256) OR ((fld.buf[nb + k] >= 65) & (fld.buf[nb + k] <= 90)) THEN RETURN FALSE END
				END;
				IF Is(fld.buf^, nb, nl, "connection") OR Is(fld.buf^, nb, nl, "keep-alive")
						OR Is(fld.buf^, nb, nl, "proxy-connection") OR Is(fld.buf^, nb, nl, "transfer-encoding")
						OR Is(fld.buf^, nb, nl, "upgrade") THEN RETURN FALSE END;
				IF Is(fld.buf^, nb, nl, "te") & ~Is(fld.buf^, vb, vl2, "trailers") THEN RETURN FALSE END;
				IF Is(fld.buf^, nb, nl, "content-length") THEN
					IF (vl2 = 0) OR (vl2 > 10) THEN RETURN FALSE END;
					cl := 0;
					FOR k := 0 TO vl2 - 1 DO
						IF (fld.buf[vb + k] < 48) OR (fld.buf[vb + k] > 57) THEN RETURN FALSE END;
						cl := cl * 10 + fld.buf[vb + k] - 48
					END;
					IF cl > maxBody THEN RETURN FALSE END;
					IF (r.clWant >= 0) & (r.clWant # cl) THEN RETURN FALSE END;
					r.clWant := SHORT(cl)
				ELSIF Is(fld.buf^, nb, nl, "host") THEN IF ih < 0 THEN ih := i END
				ELSIF Is(fld.buf^, nb, nl, "cookie") THEN INC(ncookie) END
			END
		END;
		IF (im < 0) OR (isch < 0) OR (ip < 0) THEN RETURN FALSE END;
		IF (fld.nl[im] = 0) OR (fld.vl[ip] = 0) OR (fld.vl[isch] = 0) THEN RETURN FALSE END;
		IF Is(fld.buf^, fld.vb[im], fld.vl[im], "CONNECT") THEN RETURN FALSE END;
		FOR k := 0 TO fld.vl[im] - 1 DO IF ~IsTchar(fld.buf[fld.vb[im] + k] MOD 256) THEN RETURN FALSE END END;
		IF (fld.buf[fld.vb[ip]] # 47) & ~Is(fld.buf^, fld.vb[ip], fld.vl[ip], "*") THEN RETURN FALSE END;
		FOR k := 0 TO fld.vl[ip] - 1 DO
			IF (fld.buf[fld.vb[ip] + k] MOD 256 <= 32) OR (fld.buf[fld.vb[ip] + k] = 127) THEN RETURN FALSE END
		END;
		IF ia >= 0 THEN
			FOR k := 0 TO fld.vl[ia] - 1 DO
				IF (fld.buf[fld.vb[ia] + k] MOD 256 <= 32) OR (fld.buf[fld.vb[ia] + k] = 127) THEN RETURN FALSE END
			END
		END;
		r.isHead := Is(fld.buf^, fld.vb[im], fld.vl[im], "HEAD");
		r.needCl := Is(fld.buf^, fld.vb[im], fld.vl[im], "POST") OR Is(fld.buf^, fld.vb[im], fld.vl[im], "PUT")
			OR Is(fld.buf^, fld.vb[im], fld.vl[im], "PATCH");
		NEW(r.hd, fld.len + fld.vl[im] + fld.vl[ip] + 256); r.hdLen := 0;
		ok := WebHttp.PutBytes(r.hd^, r.hdLen, fld.buf^, fld.vb[im], fld.vl[im]) & Hd(r, " ")
			& WebHttp.PutBytes(r.hd^, r.hdLen, fld.buf^, fld.vb[ip], fld.vl[ip]) & Hd(r, " HTTP/1.1")
			& WebHttp.PutCrlf(r.hd^, r.hdLen) & Hd(r, "host: ");
		IF ia >= 0 THEN ok := ok & WebHttp.PutBytes(r.hd^, r.hdLen, fld.buf^, fld.vb[ia], fld.vl[ia])
		ELSIF ih >= 0 THEN ok := ok & WebHttp.PutBytes(r.hd^, r.hdLen, fld.buf^, fld.vb[ih], fld.vl[ih])
		ELSE ok := ok & Hd(r, "-") END;
		ok := ok & WebHttp.PutCrlf(r.hd^, r.hdLen);
		FOR i := 0 TO fld.n - 1 DO
			nb := fld.nb[i]; nl := fld.nl[i];
			IF (fld.buf[nb] # 58) & ~Is(fld.buf^, nb, nl, "host") & ~Is(fld.buf^, nb, nl, "cookie")
					& ~Is(fld.buf^, nb, nl, "content-length") & ~Is(fld.buf^, nb, nl, "expect") THEN
				ok := ok & WebHttp.PutBytes(r.hd^, r.hdLen, fld.buf^, nb, nl) & Hd(r, ": ")
					& WebHttp.PutBytes(r.hd^, r.hdLen, fld.buf^, fld.vb[i], fld.vl[i]) & WebHttp.PutCrlf(r.hd^, r.hdLen)
			END
		END;
		IF ncookie > 0 THEN
			(* крошки cookie склеиваются через «; » (RFC 9114, 4.2.1) *)
			ok := ok & Hd(r, "cookie: ");
			k := 0;
			FOR i := 0 TO fld.n - 1 DO
				IF Is(fld.buf^, fld.nb[i], fld.nl[i], "cookie") THEN
					IF k > 0 THEN ok := ok & Hd(r, "; ") END;
					ok := ok & WebHttp.PutBytes(r.hd^, r.hdLen, fld.buf^, fld.vb[i], fld.vl[i]);
					INC(k)
				END
			END;
			ok := ok & WebHttp.PutCrlf(r.hd^, r.hdLen)
		END;
		ok := ok & Hd(r, "connection: close") & WebHttp.PutCrlf(r.hd^, r.hdLen);
		RETURN ok
	END Synth;

	(* --- виртуальное соединение: Pipe --- *)

	PROCEDURE (p: Pipe) RemoteAdr* (): CommStreams.Adr;
		VAR a: CommStreams.Adr;
	BEGIN
		NEW(a, 8); a[0] := "q"; a[1] := "u"; a[2] := "i"; a[3] := "c"; a[4] := 0X;
		RETURN a
	END RemoteAdr;

	PROCEDURE (p: Pipe) IsConnected* (): BOOLEAN;
	BEGIN
		RETURN ~p.dead
	END IsConnected;

	PROCEDURE (p: Pipe) ReadBytes* (VAR x: ARRAY OF BYTE; beg, len: INTEGER; OUT read: INTEGER);
		VAR r: Req; k: INTEGER;
	BEGIN
		read := 0; r := p.r;
		WHILE (read < len) & (r.hdPos < r.hdLen) DO
			x[beg + read] := r.hd[r.hdPos]; INC(r.hdPos); INC(read)
		END;
		WHILE (read < len) & (r.clPos < r.clLen) DO
			x[beg + read] := r.cl[r.clPos]; INC(r.clPos); INC(read)
		END;
		k := r.bodyLen - r.bodyPos;
		IF k > len - read THEN k := len - read END;
		IF k > 0 THEN
			S.MOVE(S.ADR(r.body[r.bodyPos]), S.ADR(x[beg + read]), k);
			INC(r.bodyPos, k); INC(read, k)
		END
	END ReadBytes;

	PROCEDURE (p: Pipe) WriteBytes* (IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT written: INTEGER);
		VAR r: Req;
	BEGIN
		written := len;
		IF p.dead THEN RETURN END;
		r := p.r;
		IF r.respLen + len > 4 * maxBody THEN p.dead := TRUE; RETURN END;
		Grow(r.resp, r.respLen, len);
		S.MOVE(S.ADR(x[beg]), S.ADR(r.resp[r.respLen]), len); INC(r.respLen, len)
	END WriteBytes;

	PROCEDURE^ (s: Session) Respond (r: Req), NEW;

	PROCEDURE (p: Pipe) Close*;
		VAR r: Req;
	BEGIN
		IF p.dead THEN RETURN END;
		r := p.r;
		r.vc := NIL;
		r.respDone := TRUE
	END Close;

	(* --- ответ: HTTP/1.1 из виртуального соединения в кадры --- *)

	PROCEDURE Find4 (IN b: ARRAY OF BYTE; from, end: INTEGER): INTEGER;
		(* позиция «CRLF CRLF» или -1 *)
		VAR i: INTEGER;
	BEGIN
		i := from;
		WHILE i + 3 < end DO
			IF (b[i] = 13) & (b[i + 1] = 10) & (b[i + 2] = 13) & (b[i + 3] = 10) THEN RETURN i END;
			INC(i)
		END;
		RETURN -1
	END Find4;

	PROCEDURE HexVal (c: INTEGER): INTEGER;
	BEGIN
		IF (c >= 48) & (c <= 57) THEN RETURN c - 48
		ELSIF (c >= 97) & (c <= 102) THEN RETURN c - 87
		ELSIF (c >= 65) & (c <= 70) THEN RETURN c - 55
		ELSE RETURN -1 END
	END HexVal;

	PROCEDURE Unchunk (IN b: ARRAY OF BYTE; from, end: INTEGER; VAR out: Buf; OUT n: INTEGER): BOOLEAN;
		(* тело chunked b[from, end) → out[0, n) *)
		VAR p, sz, d: INTEGER;
	BEGIN
		n := 0; p := from;
		NEW(out, end - from + 1);
		LOOP
			sz := 0; d := 0;
			WHILE (p < end) & (HexVal(b[p] MOD 256) >= 0) DO sz := sz * 16 + HexVal(b[p] MOD 256); INC(p); INC(d); IF sz > end THEN RETURN FALSE END END;
			IF d = 0 THEN RETURN FALSE END;
			WHILE (p < end) & (b[p] # 10) DO INC(p) END;			(* расширения куска и CR *)
			IF p >= end THEN RETURN FALSE END;
			INC(p);
			IF sz = 0 THEN RETURN TRUE END;
			IF p + sz > end THEN RETURN FALSE END;
			S.MOVE(S.ADR(b[p]), S.ADR(out[n]), sz); INC(n, sz); INC(p, sz);
			IF (p + 1 < end) & (b[p] = 13) & (b[p + 1] = 10) THEN INC(p, 2) ELSE RETURN FALSE END
		END
	END Unchunk;

	PROCEDURE (s: Session) Flush (r: Req), NEW;
		(* дописать накопленный ответ в поток; всё записано — запрос закончен *)
		VAR n: INTEGER;
	BEGIN
		IF (r.out = NIL) OR r.gone THEN RETURN END;
		n := s.c.Write(r.id, r.out^, r.outPos, r.outLen - r.outPos, TRUE);
		IF n < 0 THEN s.Release(r); RETURN END;
		INC(r.outPos, n);
		IF r.outPos = r.outLen THEN
			r.out := NIL; r.outLen := 0; r.outPos := 0;
			IF s.server THEN s.Release(r) END
		END
	END Flush;

	PROCEDURE (s: Session) Respond (r: Req), NEW;
		(* виртуальное соединение закрыто: ответ → HEADERS и DATA *)
		VAR p, e, hdEnd, st, nStart, colon, k, bl, pos, total, outN, take: INTEGER;
			chunked, haveCl, ok: BOOLEAN; cl: LONGINT; body: Buf; tmp: Buf; c: INTEGER; hpos: INTEGER;
	BEGIN
		hdEnd := Find4(r.resp^, 0, r.respLen);
		IF (hdEnd < 12) OR (r.respLen < 12) THEN s.StreamError(r, eInternal); RETURN END;
		st := 0;
		FOR k := 9 TO 11 DO st := st * 10 + (r.resp[k] - 48) END;
		pos := 0;
		(* временное «100 Continue» и подобные: ответ окончательный следует за ними *)
		WHILE (st DIV 100 = 1) & (hdEnd + 4 < r.respLen) DO
			pos := hdEnd + 4;
			e := Find4(r.resp^, pos, r.respLen);
			IF (e < 0) OR (r.respLen - pos < 12) THEN s.StreamError(r, eInternal); RETURN END;
			hdEnd := e; st := 0;
			FOR k := 9 TO 11 DO st := st * 10 + (r.resp[pos + k] - 48) END
		END;
		hpos := 0;
		ok := QP.Prefix(blk, hpos);
		(* :status *)
		nm := ":status"; vl[0] := SHORT(CHR(48 + st DIV 100)); vl[1] := SHORT(CHR(48 + (st DIV 10) MOD 10));
		vl[2] := SHORT(CHR(48 + st MOD 10)); vl[3] := 0X;
		ok := ok & QP.Encode(blk, hpos, nm, vl);
		chunked := FALSE; haveCl := FALSE; cl := 0;
		(* строки заголовка: от конца строки статуса *)
		p := pos;
		WHILE (p < hdEnd) & (r.resp[p] # 10) DO INC(p) END;
		INC(p);
		WHILE p < hdEnd + 2 DO
			e := p; WHILE (e < hdEnd + 2) & (r.resp[e] # 13) DO INC(e) END;		(* e — конец строки *)
			colon := p; WHILE (colon < e) & (r.resp[colon] # 58) DO INC(colon) END;
			IF (colon < e) & (colon - p < 255) THEN
				FOR k := 0 TO colon - p - 1 DO nm[k] := SHORT(CHR(Lower(r.resp[p + k] MOD 256))) END;
				nm[colon - p] := 0X;
				k := colon + 1; WHILE (k < e) & ((r.resp[k] = 32) OR (r.resp[k] = 9)) DO INC(k) END;
				nStart := k;
				IF e - nStart < LEN(vl) - 1 THEN
					FOR k := nStart TO e - 1 DO vl[k - nStart] := SHORT(CHR(r.resp[k] MOD 256)) END;
					vl[e - nStart] := 0X;
					IF nm = "transfer-encoding" THEN
						chunked := TRUE
					ELSIF nm = "content-length" THEN
						haveCl := TRUE; cl := 0;
						FOR k := 0 TO e - nStart - 1 DO IF (vl[k] >= "0") & (vl[k] <= "9") THEN cl := cl * 10 + ORD(vl[k]) - 48 END END;
						ok := ok & QP.Encode(blk, hpos, nm, vl)
					ELSIF (nm # "connection") & (nm # "keep-alive") & (nm # "proxy-connection") & (nm # "upgrade") THEN
						ok := ok & QP.Encode(blk, hpos, nm, vl)
					END
				END
			END;
			p := e + 2
		END;
		IF ~ok THEN s.StreamError(r, eInternal); RETURN END;
		(* тело *)
		p := hdEnd + 4; bl := 0; body := NIL;
		IF r.isHead OR (st = 204) OR (st = 304) THEN bl := 0
		ELSIF chunked THEN
			IF ~Unchunk(r.resp^, p, r.respLen, tmp, bl) THEN s.StreamError(r, eInternal); RETURN END;
			body := tmp
		ELSE
			bl := r.respLen - p;
			IF haveCl & (cl < bl) THEN bl := SHORT(cl) END;
			body := r.resp
		END;
		(* кадры *)
		total := 8 + hpos + bl + 8 * (bl DIV frameChunk + 1);
		NEW(r.out, total); outN := 0;
		PutFrameHead(r.out^, outN, tHeaders, hpos);
		S.MOVE(S.ADR(blk[0]), S.ADR(r.out[outN]), hpos); INC(outN, hpos);
		k := 0;
		WHILE k < bl DO
			take := bl - k; IF take > frameChunk THEN take := frameChunk END;
			PutFrameHead(r.out^, outN, tData, take);
			IF chunked THEN S.MOVE(S.ADR(body[k]), S.ADR(r.out[outN]), take)
			ELSE S.MOVE(S.ADR(body[p + k]), S.ADR(r.out[outN]), take) END;
			INC(outN, take); INC(k, take)
		END;
		r.outLen := outN; r.outPos := 0;
		r.resp := NIL; r.respLen := 0;
		s.Flush(r)
	END Respond;

	(* --- выполнение запроса --- *)

	PROCEDURE (s: Session) PumpReq (r: Req), NEW;
		(* продвинуть виртуальное соединение, пока оно двигается; закрылось — отправить ответ *)
		VAR before, bres, k: INTEGER; stall: INTEGER;
	BEGIN
		k := 0; stall := 0;
		WHILE (r.vc # NIL) & ~r.respDone & ~r.gone & (stall < 2) & (k < 100000) DO
			before := (r.hdLen - r.hdPos) + (r.bodyLen - r.bodyPos) + (r.clLen - r.clPos); bres := r.respLen;
			r.vc.Pump;
			INC(k);
			IF (before = (r.hdLen - r.hdPos) + (r.bodyLen - r.bodyPos) + (r.clLen - r.clPos)) & (bres = r.respLen) THEN INC(stall) ELSE stall := 0 END
		END;
		IF r.respDone & ~r.gone & (r.out = NIL) THEN s.Respond(r) END
	END PumpReq;

	PROCEDURE (s: Session) Run (r: Req), NEW;
		VAR pos: INTEGER; ok: BOOLEAN;
	BEGIN
		IF (r.clWant >= 0) & (r.clWant # r.bodyLen) THEN s.StreamError(r, eMessage); RETURN END;
		pos := 0;
		IF (r.bodyLen > 0) OR r.needCl THEN
			ok := WebHttp.Put(r.cl, pos, "content-length: ") & WebHttp.PutInt(r.cl, pos, r.bodyLen) & WebHttp.PutCrlf(r.cl, pos)
		END;
		ok := WebHttp.PutCrlf(r.cl, pos);
		r.clLen := pos; r.clPos := 0; r.hdPos := 0; r.bodyPos := 0;
		NEW(r.pipe); r.pipe.r := r;
		r.vc := s.srv.NewVirtual(r.pipe);
		INC(s.requests);
		s.PumpReq(r)
	END Run;

	(* --- кадры потока запроса и ответа --- *)

	PROCEDURE (s: Session) IsConnect (): BOOLEAN, NEW;
		(* разбираемый блок — расширенный CONNECT: «:method CONNECT» и «:protocol» *)
		VAR i: INTEGER; m, pr: BOOLEAN;
	BEGIN
		m := FALSE; pr := FALSE;
		FOR i := 0 TO fld.n - 1 DO
			IF Is(fld.buf^, fld.nb[i], fld.nl[i], ":method") & Is(fld.buf^, fld.vb[i], fld.vl[i], "CONNECT") THEN m := TRUE
			ELSIF Is(fld.buf^, fld.nb[i], fld.nl[i], ":protocol") THEN pr := TRUE END
		END;
		RETURN m & pr
	END IsConnect;

	PROCEDURE (s: Session) HeadersFrame (r: Req; beg, len: INTEGER), NEW;
		(* блок заголовков кадра HEADERS *)
		VAR res, i, k: INTEGER;
	BEGIN
		fld.Clear;		(* заключительные поля (второй HEADERS) декодируются для проверки, дальше не используются *)
		res := QP.Decode(r.inb^, beg, len, fld);
		IF res # QP.ok THEN
			IF res = QP.tooBig THEN
				IF s.server THEN s.StreamError(r, eLoad) ELSE s.ConnError(eLoad, "headers too big") END
			ELSE s.ConnError(eQpack, "QPACK decompression failed") END;
			RETURN
		END;
		IF r.gotHead THEN RETURN END;
		r.gotHead := TRUE;
		IF s.server THEN
			IF (s.ext # NIL) & s.IsConnect() THEN
				r.claimed := TRUE;
				IF ~s.ext.Connect(s, r.id) THEN r.claimed := FALSE; s.StreamError(r, eMessage) END
			ELSIF ~s.Synth(r) THEN s.StreamError(r, eMessage) END
		ELSE
			(* ответ: :status и остальные поля — строками «имя: значение» *)
			r.status := 0;
			FOR i := 0 TO fld.n - 1 DO
				IF Is(fld.buf^, fld.nb[i], fld.nl[i], ":status") THEN
					FOR k := 0 TO fld.vl[i] - 1 DO
						IF (fld.buf[fld.vb[i] + k] >= 48) & (fld.buf[fld.vb[i] + k] <= 57) THEN
							r.status := r.status * 10 + fld.buf[fld.vb[i] + k] - 48
						END
					END
				ELSIF fld.buf[fld.nb[i]] # 58 THEN
					Grow(r.hdrs, r.hdrsLen, fld.nl[i] + fld.vl[i] + 3);
					S.MOVE(S.ADR(fld.buf[fld.nb[i]]), S.ADR(r.hdrs[r.hdrsLen]), fld.nl[i]); INC(r.hdrsLen, fld.nl[i]);
					r.hdrs[r.hdrsLen] := 58; r.hdrs[r.hdrsLen + 1] := 32; INC(r.hdrsLen, 2);
					S.MOVE(S.ADR(fld.buf[fld.vb[i]]), S.ADR(r.hdrs[r.hdrsLen]), fld.vl[i]); INC(r.hdrsLen, fld.vl[i]);
					r.hdrs[r.hdrsLen] := 10; INC(r.hdrsLen)
				END
			END;
			IF r.claimed THEN s.ext.Response(s, r.id, r.status) END
		END
	END HeadersFrame;

	PROCEDURE (s: Session) Frames (r: Req), NEW;
		(* разобрать полные кадры из r.inb; тело DATA берётся по мере прихода *)
		VAR p, q: INTEGER; typ, len: LONGINT;
	BEGIN
		LOOP
			IF r.gone THEN RETURN END;
			IF r.dataLeft > 0 THEN
				q := r.inLen - r.inPos; IF q > r.dataLeft THEN q := r.dataLeft END;
				IF q = 0 THEN EXIT END;
				IF r.claimed THEN
					INC(r.inPos, q); DEC(r.dataLeft, q);
					s.ext.Capsules(s, r.id, r.inb^, r.inPos - q, q);
					IF r.gone THEN RETURN END
				ELSE
					Grow(r.body, r.bodyLen, q);
					S.MOVE(S.ADR(r.inb[r.inPos]), S.ADR(r.body[r.bodyLen]), q);
					INC(r.bodyLen, q); INC(r.inPos, q); DEC(r.dataLeft, q)
				END
			ELSE
				p := r.inPos;
				IF ~W.GetVar(r.inb^, p, r.inLen, typ) THEN EXIT END;
				IF ~W.GetVar(r.inb^, p, r.inLen, len) THEN EXIT END;
				IF typ = tData THEN
					IF ~r.gotHead THEN s.ConnError(eFrameUnexpected, "DATA before HEADERS"); RETURN END;
					IF ~r.claimed & (r.bodyLen + len > maxBody) THEN
						IF s.server THEN s.StreamError(r, eLoad) ELSE s.ConnError(eLoad, "body too big") END;
						RETURN
					END;
					r.inPos := p; r.dataLeft := SHORT(len)
				ELSE
					IF len > maxHeaderBlock THEN
						IF s.server THEN s.StreamError(r, eLoad) ELSE s.ConnError(eLoad, "frame too big") END;
						RETURN
					END;
					IF p + len > r.inLen THEN EXIT END;
					IF typ = tHeaders THEN
						s.HeadersFrame(r, p, SHORT(len));
						IF r.gone THEN RETURN END
					ELSIF (typ = tSettings) OR (typ = tCancelPush) OR (typ = tGoaway) OR (typ = tMaxPush) OR (typ = tPushPromise) THEN
						s.ConnError(eFrameUnexpected, "control frame on request stream"); RETURN
					END;
					r.inPos := p + SHORT(len)
				END
			END
		END;
		IF r.inPos > 0 THEN
			S.MOVE(S.ADR(r.inb[r.inPos]), S.ADR(r.inb[0]), r.inLen - r.inPos); DEC(r.inLen, r.inPos); r.inPos := 0
		END
	END Frames;

	PROCEDURE (s: Session) ReadReq (id: LONGINT), NEW;
		VAR r: Req; n: INTEGER; fin, pre: BOOLEAN; f: Q.Stream;
	BEGIN
		r := s.Find(id); pre := FALSE;
		IF r = NIL THEN
			f := s.c.Get(id);
			IF (f = NIL) OR (s.server & (s.nreq >= 100)) THEN RETURN END;
			IF s.server & (s.ext # NIL) THEN
				(* поток WebTransport начинается признаком 0x41 (целое переменной длины: байты 40 41) вместо кадра (draft-ietf-webtrans-http3, 4.3);
				признак, разорванный между пакетами, не распознаётся — первый приём отдаёт все лежащие байты *)
				s.c.Read(id, rd, 0, LEN(rd), n, fin);
				IF (n >= 2) & (rd[0] = 40H) & (rd[1] = 41H) & s.ext.BidiStream(s, id, rd, 2, n - 2, fin) THEN RETURN END;
				pre := TRUE
			END;
			NEW(r); r.id := id; r.status := 0; s.Add(r)
		END;
		REPEAT
			IF pre THEN pre := FALSE ELSE s.c.Read(id, rd, 0, LEN(rd), n, fin) END;
			IF n > 0 THEN
				Grow(r.inb, r.inLen, n);
				S.MOVE(S.ADR(rd[0]), S.ADR(r.inb[r.inLen]), n); INC(r.inLen, n);
				s.Frames(r);
				IF r.gone THEN RETURN END
			END;
			IF fin THEN r.gotFin := TRUE END
		UNTIL n = 0;
		f := s.c.Get(id);
		IF (f # NIL) & f.Reset() THEN
			IF r.claimed THEN s.ext.RequestEnd(s, id, TRUE) END;
			s.Release(r); RETURN
		END;
		IF r.claimed THEN
			IF r.gotFin & ~r.done THEN r.done := TRUE; s.ext.RequestEnd(s, id, FALSE) END;
			RETURN
		END;
		IF r.gotFin & ~r.done THEN
			IF (r.inLen > 0) OR (r.dataLeft > 0) THEN
				(* конец потока посреди кадра *)
				IF s.server THEN s.StreamError(r, eFrameError) ELSE s.ConnError(eFrameError, "truncated frame") END;
				RETURN
			END;
			IF ~r.gotHead THEN
				IF s.server THEN s.StreamError(r, eMessage) ELSE s.ConnError(eFrameError, "no response headers") END;
				RETURN
			END;
			r.done := TRUE;
			IF s.server THEN s.Run(r) END
		END
	END ReadReq;

	(* --- приложение QUIC --- *)

	PROCEDURE (s: Session) Opened* (c: Q.Conn);
	BEGIN
		s.ready := TRUE;
		s.Start
	END Opened;

	PROCEDURE (s: Session) ServerBidi (id: LONGINT), NEW;
		(* поток, открытый сервером: только расширение (WT_STREAM, 0x41) знает, что с ним делать *)
		VAR n: INTEGER; fin: BOOLEAN;
	BEGIN
		IF s.ext = NIL THEN s.ConnError(eStreamCreation, "stream not allowed"); RETURN END;
		s.c.Read(id, rd, 0, LEN(rd), n, fin);
		IF (n = 0) & ~fin THEN RETURN END;
		IF (n >= 2) & (rd[0] = 40H) & (rd[1] = 41H) & s.ext.BidiStream(s, id, rd, 2, n - 2, fin) THEN RETURN END;
		s.ConnError(eFrameUnexpected, "server bidirectional stream")
	END ServerBidi;

	PROCEDURE (s: Session) Readable* (c: Q.Conn; id: LONGINT);
		VAR k: INTEGER;
	BEGIN
		IF (s.ext # NIL) & s.ext.Readable(s, id) THEN RETURN END;
		k := SHORT(id MOD 4);
		IF s.server THEN
			IF k = 0 THEN s.ReadReq(id)
			ELSIF k = 2 THEN s.ReadUni(id)
			END		(* k = 1, 3 — наши потоки: событие STOP_SENDING или сброса, читать нечего *)
		ELSE
			IF k = 0 THEN s.ReadReq(id)
			ELSIF k = 3 THEN s.ReadUni(id)
			ELSIF k = 1 THEN s.ServerBidi(id)
			END		(* k = 2 — наш односторонний поток: событие STOP_SENDING, читать нечего *)
		END
	END Readable;

	PROCEDURE (s: Session) Datagram* (c: Q.Conn; IN b: ARRAY OF BYTE; beg, len: INTEGER);
	BEGIN
		IF s.ext # NIL THEN s.ext.Datagram(s, b, beg, len) END
	END Datagram;

	PROCEDURE (s: Session) Writable* (c: Q.Conn);
		VAR i: INTEGER; r: Req;
	BEGIN
		IF s.ext # NIL THEN s.ext.Writable(s) END;
		i := 0;
		WHILE i < s.nreq DO
			r := s.reqs[i];
			IF r.out # NIL THEN s.Flush(r) END;
			IF (i < s.nreq) & (s.reqs[i] = r) THEN INC(i) END
		END
	END Writable;

	PROCEDURE (s: Session) Closed* (c: Q.Conn; code: LONGINT; remote, byApp: BOOLEAN);
	BEGIN
		IF s.ext # NIL THEN s.ext.Closed(s) END;
		WHILE s.nreq > 0 DO s.Release(s.reqs[s.nreq - 1]) END
	END Closed;

	(** Продвинуть запросы, ждущие обработчик или место для вывода (звать из таймера). *)
	PROCEDURE (s: Session) Tick* (), NEW;
		VAR i: INTEGER; r: Req;
	BEGIN
		i := 0;
		WHILE i < s.nreq DO
			r := s.reqs[i];
			IF r.vc # NIL THEN s.PumpReq(r)
			ELSIF r.respDone & ~r.gone & (r.out = NIL) THEN s.Respond(r) END;
			IF r.out # NIL THEN s.Flush(r) END;
			IF (i < s.nreq) & (s.reqs[i] = r) THEN INC(i) END
		END
	END Tick;

	(* --- сервер --- *)

	PROCEDURE (a: Acceptor) Accept* (c: Q.Conn);
		VAR s: Session; ns: POINTER TO ARRAY OF Session; i: INTEGER;
	BEGIN
		s := NewSession(c, a.srv);
		IF a.proto # NIL THEN s.ext := a.proto.Fork(s) END;
		IF a.n = LEN(a.sess^) THEN
			NEW(ns, 2 * a.n);
			FOR i := 0 TO a.n - 1 DO ns[i] := a.sess[i] END;
			a.sess := ns
		END;
		a.sess[a.n] := s; INC(a.n)
	END Accept;

	(** Приёмщик: каждое новое соединение QUIC обслуживает srv по HTTP/3. *)
	PROCEDURE NewAcceptor* (srv: WebServer.Server): Acceptor;
		VAR a: Acceptor;
	BEGIN
		NEW(a); a.srv := srv; NEW(a.sess, 8);
		RETURN a
	END NewAcceptor;

	(** Расширение для всех новых сессий приёмщика (каждая получает свой экземпляр от proto.Fork). *)
	PROCEDURE (a: Acceptor) SetExt* (proto: Ext), NEW;
	BEGIN
		a.proto := proto
	END SetExt;

	(** Звать периодически: продвигает запросы и убирает закрытые сессии. *)
	PROCEDURE (a: Acceptor) Tick* (), NEW;
		VAR i, j: INTEGER;
	BEGIN
		FOR i := 0 TO a.n - 1 DO a.sess[i].Tick END;
		j := 0;
		FOR i := 0 TO a.n - 1 DO
			IF ~a.sess[i].c.IsClosed() THEN a.sess[j] := a.sess[i]; INC(j) END
		END;
		FOR i := j TO a.n - 1 DO a.sess[i] := NIL END;
		a.n := j
	END Tick;

	(** Число открытых сессий. *)
	PROCEDURE (a: Acceptor) Count* (): INTEGER, NEW;
	BEGIN
		RETURN a.n
	END Count;

	(* --- клиент --- *)

	(** Клиентская сессия HTTP/3 на соединении c (c.app занимает она). *)
	PROCEDURE NewClient* (c: Q.Conn): Session;
	BEGIN
		RETURN NewSession(c, NIL)
	END NewClient;

	(** Клиент: занять поток id (уже открытый, запрос послан расширением): ответ разбирается ядром, дальше расширение. *)
	PROCEDURE (s: Session) Claim* (id: LONGINT), NEW;
		VAR r: Req;
	BEGIN
		NEW(r); r.id := id; r.claimed := TRUE; s.Add(r)
	END Claim;

	(** Забыть занятый поток id (сессия расширения кончилась). *)
	PROCEDURE (s: Session) Drop* (id: LONGINT), NEW;
		VAR r: Req;
	BEGIN
		r := s.Find(id);
		IF r # NIL THEN s.Release(r) END
	END Drop;

	(** Запрос: заголовки и тело (blen байт, может быть 0); id — номер потока ответа. FALSE — потоков нет. *)
	PROCEDURE (s: Session) Request* (IN method, path, authority: ARRAY OF SHORTCHAR; IN body: ARRAY OF BYTE; blen: INTEGER;
			OUT id: LONGINT): BOOLEAN, NEW;
		VAR b: Buf; p, n: INTEGER; ok: BOOLEAN; r: Req; v: ARRAY 16 OF SHORTCHAR; t: ARRAY 16 OF BYTE; q: INTEGER;
	BEGIN
		id := s.c.OpenStream(TRUE);
		IF id < 0 THEN RETURN FALSE END;
		p := 0;
		ok := QP.Prefix(blk, p);
		nm := ":method"; ok := ok & QP.Encode(blk, p, nm, method);
		nm := ":scheme"; vl := "https"; ok := ok & QP.Encode(blk, p, nm, vl);
		nm := ":authority"; ok := ok & QP.Encode(blk, p, nm, authority);
		nm := ":path"; ok := ok & QP.Encode(blk, p, nm, path);
		IF blen > 0 THEN
			q := 0; ok := ok & WebHttp.PutInt(t, q, blen);
			FOR n := 0 TO q - 1 DO v[n] := SHORT(CHR(t[n] MOD 256)) END; v[q] := 0X;
			nm := "content-length"; ok := ok & QP.Encode(blk, p, nm, v)
		END;
		IF ~ok THEN RETURN FALSE END;
		NEW(b, p + blen + 32); n := 0;
		PutFrameHead(b^, n, tHeaders, p);
		S.MOVE(S.ADR(blk[0]), S.ADR(b[n]), p); INC(n, p);
		IF blen > 0 THEN
			PutFrameHead(b^, n, tData, blen);
			S.MOVE(S.ADR(body[0]), S.ADR(b[n]), blen); INC(n, blen)
		END;
		NEW(r); r.id := id; s.Add(r);
		r.out := b; r.outLen := n; r.outPos := 0;
		s.Flush(r);
		RETURN TRUE
	END Request;

	(** Ответ на запрос id: готов ли, код, тело (копия в b). *)
	PROCEDURE (s: Session) Response* (id: LONGINT; OUT status: INTEGER; VAR b: ARRAY OF BYTE; OUT n: INTEGER): BOOLEAN, NEW;
		VAR r: Req;
	BEGIN
		status := 0; n := 0;
		r := s.Find(id);
		IF r = NIL THEN RETURN FALSE END;
		IF ~r.done THEN RETURN FALSE END;
		status := r.status;
		n := r.bodyLen; IF n > LEN(b) THEN n := LEN(b) END;
		IF n > 0 THEN S.MOVE(S.ADR(r.body[0]), S.ADR(b[0]), n) END;
		RETURN TRUE
	END Response;

BEGIN
	fld.Init(maxHeaderBlock)
END WebH3.

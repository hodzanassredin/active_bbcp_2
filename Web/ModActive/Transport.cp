MODULE WebTransport;
(** WebTransport (draft-ietf-webtrans-http3, draft-ietf-webtrans-http2): API приложения, общая для двух проводов, и общие
	куски (ADR 0137). Провод — потомок Session и Stream в своём модуле: WebH3Transport (потоки и датаграммы QUIC, RFC 9297)
	и WebTransportH2 (капсулы на потоке HTTP/2, RFC 9297, 3.2). Приложение видит одно и то же.

	Приложение. Listener — слушатель, как у WebWsServer: Accept решает, принять ли сессию (путь, Origin, подпротоколы),
	Open — сессия принята, Incoming — вторая сторона открыла поток, Readable — в потоке данные, конец или сброс, Writable —
	в потоке освободилось место, Datagram — пришла датаграмма, Drained — вторая сторона просит закрыться, Closed — сессия
	закончилась (код и сообщение второй стороны; своё Close тоже кончается Closed). Stream читают Read и пишут Write
	(принимает не больше места, остальное — после Writable; fin ставится вместе с последним куском).

	Endpoint — точка входа сервера: один на путь, держит слушателя и пределы (сессий на соединение, сессий всего).
	Без выделений в горячем пути: данные потоков читаются прямо из буферов провода, датаграммы копируются в кольца QUIC;
	разбор капсул (CapParser) копит один капсулу в буфере, который растёт при необходимости и остаётся.

	Не сделано (ADR 0137): объединение сессий разных источников на одном соединении (pooling) сверх предела, приоритеты
	сессий, экспортёры ключей TLS (RFC 8446, 7.5), GOAWAY. *)

	IMPORT S := SYSTEM, W := WebQuicWire;

	CONST
		(* состояния сессии *)
		stOpening* = 0; stOpen* = 1; stClosed* = 2;

		(* коды ошибок HTTP/3 (draft-ietf-webtrans-http3, 9.5) *)
		errBufferedRejected* = 966049156;		(* 0x3994bd84: поток отвергнут, пока сессия неизвестна *)
		errSessionGone* = 386759528;			(* 0x170d7b68: сессия закончилась *)
		errFlowControl* = 73221255;				(* 0x045d4487 *)
		errAlpn* = 135771101;					(* 0x0817b3dd *)
		errRequirements* = 556535112;			(* 0x212c0d48 *)
		appFirst = 91141958510811;				(* 0x52e4a40fa8db: код приложения 0 в пространстве HTTP/3 *)
		appLast = 91146396643682;				(* 0x52e5ac983162: код приложения 0xffffffff *)

		(* капсулы (RFC 9297, draft-ietf-webtrans-http2) *)
		cDatagram* = 0; cClose* = 10307; cDrain* = 30894;				(* 0x2843, 0x78ae *)
		cPadding* = 420171064; cReset* = 420171065; cStop* = 420171066;	(* 0x190B4D38..3A *)
		cStream* = 420171067; cStreamFin* = 420171068;
		cMaxData* = 420171069; cMaxStreamData* = 420171070;
		cMaxStreamsBidi* = 420171071; cMaxStreamsUni* = 420171072;
		cDataBlocked* = 420171073; cStreamDataBlocked* = 420171074;
		cStreamsBlockedBidi* = 420171075; cStreamsBlockedUni* = 420171076;

		maxCapsule* = 65600;					(* больше — ошибка сессии *)
		maxCloseMsg* = 1024;

		(* результаты CapParser.Next *)
		capNeed* = 0; capReady* = 1; capBad* = 2;

	TYPE
		Bytes* = POINTER TO ARRAY OF BYTE;

		(** Слушатель сессий. Вызовы идут с нити провода. *)
		Listener* = POINTER TO ABSTRACT RECORD END;

		(** Поток сессии. Данные приёма читает Read; записывает Write. *)
		Stream* = POINTER TO ABSTRACT RECORD
			s-: Session;
			id-: LONGINT;						(* QUIC — номер потока QUIC; HTTP/2 — номер потока WebTransport *)
			bidi-, local-: BOOLEAN;				(* local — открыт нами *)
			user*: INTEGER;
			rx: Bytes; rxPos, rxLen: INTEGER;		(* принятое и ещё не прочитанное (HTTP/2; у QUIC — только хвост заголовка) *)
			rxFin-: BOOLEAN;					(* вторая сторона закончила поток *)
			reset-: BOOLEAN; resetCode-: LONGINT;		(* вторая сторона оборвала отправку *)
			stopped-: BOOLEAN; stopCode-: LONGINT		(* вторая сторона просит перестать писать *)
		END;

		(** Сессия WebTransport. Создаёт провод; приложение получает её в Accept и Open. *)
		Session* = POINTER TO ABSTRACT RECORD
			ep-: Endpoint;
			server-: BOOLEAN;
			state-: INTEGER;
			user*: INTEGER;
			path-: ARRAY 256 OF SHORTCHAR;
			origin-: ARRAY 128 OF SHORTCHAR;
			available-: ARRAY 256 OF SHORTCHAR;	(* WT-Available-Protocols запроса, как есть *)
			chosen*: ARRAY 64 OF SHORTCHAR;			(* выбор слушателя в Accept; уходит в WT-Protocol ответа *)
			draining-: BOOLEAN;
			closeCode-: LONGINT;					(* код закрытия второй стороны; 0 — закрыла без капсулы или сама *)
			closeMsg-: ARRAY 256 OF SHORTCHAR;
			closedByUs-: BOOLEAN;
			datagramsIn-: LONGINT;
			opened, admitted: BOOLEAN
		END;

		(** Точка входа сервера: слушатель и пределы. *)
		Endpoint* = POINTER TO RECORD
			l-: Listener;
			maxPerConn*: INTEGER;				(* сессий на соединение; 1 — без объединения *)
			maxTotal*: INTEGER;					(* сессий всего *)
			n-: INTEGER;						(* открытых сейчас *)
			opened-, rejected-: LONGINT
		END;

		(** Разбор капсул из потока байт (RFC 9297, 3.2): один капсул копится в буфере, пока не придёт целиком. *)
		CapParser* = RECORD
			buf: Bytes; len, pos: INTEGER;
			curType: LONGINT; curBeg, curLen: INTEGER
		END;

	(* --- слушатель --- *)

	PROCEDURE (l: Listener) Accept* (s: Session): BOOLEAN, NEW, EXTENSIBLE;
		(** Принять ли сессию: s.path, s.origin, s.available. Слушатель может выбрать s.chosen из s.available. По умолчанию — да. *)
	BEGIN
		RETURN TRUE
	END Accept;

	PROCEDURE (l: Listener) Open* (s: Session), NEW, EMPTY;
	PROCEDURE (l: Listener) Incoming* (s: Session; st: Stream), NEW, EMPTY;
	PROCEDURE (l: Listener) Readable* (s: Session; st: Stream), NEW, EMPTY;
	PROCEDURE (l: Listener) Writable* (s: Session; st: Stream), NEW, EMPTY;
	PROCEDURE (l: Listener) Datagram* (s: Session; IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW, EMPTY;
	PROCEDURE (l: Listener) Drained* (s: Session), NEW, EMPTY;
	PROCEDURE (l: Listener) Closed* (s: Session), NEW, EMPTY;

	(* --- сессия: что делает провод --- *)

	PROCEDURE (s: Session) OpenStream* (bidi: BOOLEAN): Stream, NEW, ABSTRACT;
		(** Новый поток; NIL — пределы второй стороны исчерпаны или сессия закрыта. *)

	PROCEDURE (s: Session) SendDatagram* (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN, NEW, ABSTRACT;
		(** Датаграмма второй стороне. FALSE — не поддержаны, велика, очередь полна, сессия закрыта. Не повторяется при потере. *)

	PROCEDURE (s: Session) MaxDatagram* (): INTEGER, NEW, ABSTRACT;
		(** Наибольшее тело датаграммы; 0 — датаграмм нет. *)

	PROCEDURE (s: Session) Close* (code: LONGINT; IN msg: ARRAY OF SHORTCHAR), NEW, ABSTRACT;
		(** Закончить сессию: капсула CLOSE_WEBTRANSPORT_SESSION с кодом (0..0xffffffff) и сообщением (до 1024 байт), конец потока
			запроса, потоки сессии сброшены. *)

	PROCEDURE (s: Session) Drain* (), NEW, ABSTRACT;
		(** Попросить вторую сторону закрыть сессию (капсула DRAIN_WEBTRANSPORT_SESSION). *)

	PROCEDURE (s: Session) Export* (IN label: ARRAY OF SHORTCHAR; labelLen: INTEGER; IN ctx: ARRAY OF BYTE; ctxLen: INTEGER;
			VAR out: ARRAY OF BYTE; outLen: INTEGER): BOOLEAN, NEW, EXTENSIBLE;
		(** Экспортёр ключевого материала сессии (draft-ietf-webtrans-http3, «Session-Level Exporter»): outLen байтов по метке
			приложения label[0, labelLen) и контексту ctx[0, ctxLen) (каждый до 255 байт), разные у разных сессий одного соединения.
			FALSE — провод не даёт (HTTP/2 — пока нет) или длины неверны. *)
	BEGIN
		RETURN FALSE
	END Export;

	PROCEDURE (s: Session) Active* (): BOOLEAN, NEW;
	BEGIN
		RETURN s.state = stOpen
	END Active;

	(* --- сессия: вызовы провода --- *)

	PROCEDURE (s: Session) Init* (ep: Endpoint; server: BOOLEAN; IN path, origin, available: ARRAY OF SHORTCHAR), NEW;
		(** Провод: поля сессии после разбора запроса. Длинные значения обрезаются. *)
		PROCEDURE Cp (IN src: ARRAY OF SHORTCHAR; VAR dst: ARRAY OF SHORTCHAR);
			VAR i: INTEGER;
		BEGIN
			i := 0; WHILE (src[i] # 0X) & (i < LEN(dst) - 1) DO dst[i] := src[i]; INC(i) END;
			dst[i] := 0X
		END Cp;
	BEGIN
		s.ep := ep; s.server := server; s.state := stOpening;
		Cp(path, s.path); Cp(origin, s.origin); Cp(available, s.available);
		s.chosen[0] := 0X; s.closeMsg[0] := 0X
	END Init;

	PROCEDURE (s: Session) Admit* (): BOOLEAN, NEW;
		(** Провод: слушатель согласен (Accept) и пределы позволяют; при согласии сессия занимает место в Endpoint. *)
	BEGIN
		IF (s.ep.maxTotal > 0) & (s.ep.n >= s.ep.maxTotal) THEN INC(s.ep.rejected); RETURN FALSE END;
		IF ~s.ep.l.Accept(s) THEN INC(s.ep.rejected); RETURN FALSE END;
		INC(s.ep.n); s.admitted := TRUE;
		RETURN TRUE
	END Admit;

	PROCEDURE (s: Session) Opened* (), NEW;
		(** Провод: ответ 2xx послан (сервер) или получен (клиент). *)
	BEGIN
		IF s.opened THEN RETURN END;
		s.opened := TRUE; s.state := stOpen;
		INC(s.ep.opened);
		s.ep.l.Open(s)
	END Opened;

	PROCEDURE (s: Session) Ended* (code: LONGINT; IN msg: ARRAY OF SHORTCHAR; byUs: BOOLEAN), NEW;
		(** Провод: сессия закончилась (капсула, конец или сброс потока запроса, закрытие соединения, свой Close). Один раз. *)
		VAR i: INTEGER;
	BEGIN
		IF s.state = stClosed THEN RETURN END;
		s.state := stClosed; s.closedByUs := byUs; s.closeCode := code;
		i := 0; WHILE (msg[i] # 0X) & (i < LEN(s.closeMsg) - 1) DO s.closeMsg[i] := msg[i]; INC(i) END;
		s.closeMsg[i] := 0X;
		IF s.admitted THEN s.admitted := FALSE; DEC(s.ep.n) END;
		s.ep.l.Closed(s)
	END Ended;

	PROCEDURE (s: Session) Drained* (), NEW;
		(** Провод: пришла капсула DRAIN. *)
	BEGIN
		IF ~s.draining THEN s.draining := TRUE; s.ep.l.Drained(s) END
	END Drained;

	PROCEDURE (s: Session) GotDatagram* (IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Провод: датаграмма сессии. *)
	BEGIN
		IF s.state # stOpen THEN RETURN END;
		INC(s.datagramsIn);
		s.ep.l.Datagram(s, b, beg, len)
	END GotDatagram;

	(* --- поток --- *)

	PROCEDURE (st: Stream) Bind* (s: Session; id: LONGINT; bidi, local: BOOLEAN), NEW;
		(** Провод: начальные поля потока. *)
	BEGIN
		st.s := s; st.id := id; st.bidi := bidi; st.local := local
	END Bind;

	PROCEDURE (st: Stream) Feed* (IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Провод: принятые байты в буфер приёма потока (растёт, пока приложение не прочитает). *)
		VAR nb: Bytes; k, i: INTEGER;
	BEGIN
		IF len <= 0 THEN RETURN END;
		IF st.rx = NIL THEN
			k := 1024; WHILE k < len DO k := 2 * k END;
			NEW(st.rx, k)
		ELSIF st.rxPos = st.rxLen THEN st.rxPos := 0; st.rxLen := 0 END;
		IF st.rxLen + len > LEN(st.rx^) THEN
			k := st.rxLen - st.rxPos + len;
			IF k <= LEN(st.rx^) THEN
				S.MOVE(S.ADR(st.rx[st.rxPos]), S.ADR(st.rx[0]), st.rxLen - st.rxPos);
				DEC(st.rxLen, st.rxPos); st.rxPos := 0
			ELSE
				i := LEN(st.rx^) * 2; WHILE i < k DO i := 2 * i END;
				NEW(nb, i);
				S.MOVE(S.ADR(st.rx[st.rxPos]), S.ADR(nb[0]), st.rxLen - st.rxPos);
				DEC(st.rxLen, st.rxPos); st.rxPos := 0; st.rx := nb
			END
		END;
		S.MOVE(S.ADR(b[beg]), S.ADR(st.rx[st.rxLen]), len); INC(st.rxLen, len)
	END Feed;

	PROCEDURE (st: Stream) Pending* (): INTEGER, NEW;
		(** Байт в буфере приёма (принято и не прочитано). *)
	BEGIN
		RETURN st.rxLen - st.rxPos
	END Pending;

	PROCEDURE (st: Stream) SetFin* (), NEW;
		(** Провод: вторая сторона закончила поток. *)
	BEGIN
		st.rxFin := TRUE
	END SetFin;

	PROCEDURE (st: Stream) SetReset* (code: LONGINT), NEW;
		(** Провод: вторая сторона оборвала отправку. *)
	BEGIN
		st.reset := TRUE; st.resetCode := code
	END SetReset;

	PROCEDURE (st: Stream) SetStopped* (code: LONGINT), NEW;
		(** Провод: вторая сторона просит перестать писать. *)
	BEGIN
		st.stopped := TRUE; st.stopCode := code
	END SetStopped;

	PROCEDURE (st: Stream) More* (VAR b: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT fin: BOOLEAN), NEW, EXTENSIBLE;
		(** Провод: данные не из буфера приёма (QUIC читает прямо из потока). По умолчанию — нет. *)
	BEGIN
		n := 0; fin := st.rxFin
	END More;

	PROCEDURE (st: Stream) Consumed* (n: INTEGER), NEW, EMPTY;
		(** Провод: приложение прочло n байт из буфера приёма (место для кредита потока данных, HTTP/2). *)

	PROCEDURE (st: Stream) Read* (VAR b: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT fin: BOOLEAN), NEW;
		(** Прочитать, что есть (до max байт). fin — поток прочитан до конца. Сброс второй стороной — st.reset.
			Пред: 0 <= beg, 0 <= max <= LEN(b) - beg — 20. *)
		VAR k: INTEGER;
	BEGIN
		ASSERT((beg >= 0) & (max >= 0) & (max <= LEN(b) - beg), 20);	(* буфер приёма копируется в b S.MOVE без проверки границ *)
		n := 0; fin := FALSE;
		IF st.rxPos < st.rxLen THEN
			k := st.rxLen - st.rxPos; IF k > max THEN k := max END;
			S.MOVE(S.ADR(st.rx[st.rxPos]), S.ADR(b[beg]), k);
			INC(st.rxPos, k); n := k;
			IF st.rxPos = st.rxLen THEN st.rxPos := 0; st.rxLen := 0 END;
			st.Consumed(k)
		END;
		IF n < max THEN
			st.More(b, beg + n, max - n, k, fin);
			INC(n, k)
		ELSE fin := FALSE END
	END Read;

	PROCEDURE (st: Stream) Write* (IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN): INTEGER, NEW, ABSTRACT;
		(** Записать; сколько принято (остальное — после Writable); -1 — запись закрыта (сброс, STOP_SENDING, сессия закончилась).
			fin учитывается, когда принято всё (n = len). *)

	PROCEDURE (st: Stream) Reset* (code: LONGINT), NEW, ABSTRACT;
		(** Оборвать отправку с кодом приложения (0..0xffffffff). *)

	PROCEDURE (st: Stream) StopSending* (code: LONGINT), NEW, ABSTRACT;
		(** Попросить вторую сторону перестать писать. *)

	(* --- Endpoint --- *)

	PROCEDURE NewEndpoint* (l: Listener): Endpoint;
		VAR ep: Endpoint;
	BEGIN
		NEW(ep); ep.l := l; ep.maxPerConn := 1; ep.maxTotal := 64;
		RETURN ep
	END NewEndpoint;

	(* --- коды ошибок приложения (draft-ietf-webtrans-http3, 4.4) --- *)

	PROCEDURE AppToHttp* (code: LONGINT): LONGINT;
		(** Код приложения 0..0xffffffff → код HTTP/3: пропуск зарезервированных 0x1f * N + 0x21. *)
	BEGIN
		IF code < 0 THEN code := 0 ELSIF code > 4294967295 THEN code := 4294967295 END;
		RETURN appFirst + code + code DIV 30
	END AppToHttp;

	PROCEDURE HttpToApp* (h: LONGINT; OUT code: LONGINT): BOOLEAN;
		(** Код HTTP/3 → код приложения. FALSE — вне диапазона или зарезервированный (код не WebTransport). *)
		VAR sh: LONGINT;
	BEGIN
		code := 0;
		IF (h < appFirst) OR (h > appLast) OR ((h - 33) MOD 31 = 0) THEN RETURN FALSE END;
		sh := h - appFirst;
		code := sh - sh DIV 31;
		RETURN TRUE
	END HttpToApp;

	(* --- капсулы --- *)

	PROCEDURE ValidUtf8* (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN;
		(** Строгая проверка UTF-8 (без суррогатов, без избыточных кодировок, до U+10FFFF). *)
		VAR i, e, c, n, k: INTEGER; cp: LONGINT;
	BEGIN
		i := beg; e := beg + len;
		WHILE i < e DO
			c := b[i] MOD 256;
			IF c < 128 THEN INC(i)
			ELSE
				IF (c >= 0C2H) & (c <= 0DFH) THEN n := 1; cp := c - 0C0H
				ELSIF (c >= 0E0H) & (c <= 0EFH) THEN n := 2; cp := c - 0E0H
				ELSIF (c >= 0F0H) & (c <= 0F4H) THEN n := 3; cp := c - 0F0H
				ELSE RETURN FALSE END;
				IF i + n >= e THEN RETURN FALSE END;
				FOR k := 1 TO n DO
					c := b[i + k] MOD 256;
					IF (c < 80H) OR (c > 0BFH) THEN RETURN FALSE END;
					cp := cp * 64 + (c - 80H)
				END;
				IF ((n = 2) & (cp < 800H)) OR ((n = 3) & ((cp < 10000H) OR (cp > 10FFFFH))) OR ((cp >= 0D800H) & (cp <= 0DFFFH)) THEN
					RETURN FALSE
				END;
				INC(i, n + 1)
			END
		END;
		RETURN TRUE
	END ValidUtf8;

	PROCEDURE PutHead* (VAR b: ARRAY OF BYTE; VAR pos: INTEGER; typ, len: LONGINT);
		(** Тип и длина капсулы. *)
	BEGIN
		W.PutVar(b, pos, typ); W.PutVar(b, pos, len)
	END PutHead;

	PROCEDURE PutClose* (VAR b: ARRAY OF BYTE; VAR pos: INTEGER; code: LONGINT; IN msg: ARRAY OF SHORTCHAR);
		(** Капсула CLOSE_WEBTRANSPORT_SESSION: код 32 бита и сообщение (до 1024 байт, обрезка на границе знака UTF-8). Место — не
			меньше maxCloseMsg + 16 байт. *)
		VAR n, i: INTEGER;
	BEGIN
		n := 0; WHILE (msg[n] # 0X) & (n < maxCloseMsg) DO INC(n) END;
		IF (n = maxCloseMsg) & (msg[n] # 0X) THEN
			WHILE (n > 0) & ((ORD(msg[n]) DIV 64) MOD 4 = 2) DO DEC(n) END		(* msg[n] — продолжение знака: отступить к его началу *)
		END;
		IF code < 0 THEN code := 0 ELSIF code > 4294967295 THEN code := 4294967295 END;
		PutHead(b, pos, cClose, 4 + n);
		W.PutU32(b, pos, code); INC(pos, 4);
		FOR i := 0 TO n - 1 DO b[pos + i] := S.VAL(BYTE, ORD(msg[i])) END;
		INC(pos, n)
	END PutClose;

	PROCEDURE ParseClose* (IN b: ARRAY OF BYTE; beg, len: INTEGER; OUT code: LONGINT; OUT msg: ARRAY OF SHORTCHAR): BOOLEAN;
		(** Тело капсулы CLOSE: FALSE — короче 4 байт, сообщение длиннее 1024 или не UTF-8. Сообщение обрезается под msg. *)
		VAR i, n: INTEGER;
	BEGIN
		code := 0; msg[0] := 0X;
		IF (len < 4) OR (len > 4 + maxCloseMsg) THEN RETURN FALSE END;
		IF ~ValidUtf8(b, beg + 4, len - 4) THEN RETURN FALSE END;
		code := 0;
		FOR i := 0 TO 3 DO code := code * 256 + (b[beg + i] MOD 256) END;		(* LONGINT: GetU32 переполняет INTEGER на байте >= 128 *)
		n := len - 4; IF n > LEN(msg) - 1 THEN n := LEN(msg) - 1 END;
		FOR i := 0 TO n - 1 DO msg[i] := SHORT(CHR(b[beg + 4 + i] MOD 256)) END;
		msg[n] := 0X;
		RETURN TRUE
	END ParseClose;

	PROCEDURE (VAR p: CapParser) Add* (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN, NEW;
		(** Принять байты потока капсул. FALSE — накоплено больше предела (maxCapsule + заголовок). *)
		VAR nb: Bytes; k: INTEGER;
	BEGIN
		IF len <= 0 THEN RETURN TRUE END;
		IF p.pos = p.len THEN p.pos := 0; p.len := 0 END;
		IF p.len - p.pos + len > maxCapsule + 16 THEN RETURN FALSE END;
		IF p.buf = NIL THEN
			k := 256; WHILE k < len DO k := 2 * k END;
			NEW(p.buf, k)
		END;
		IF p.len + len > LEN(p.buf^) THEN
			k := p.len - p.pos + len;
			IF k <= LEN(p.buf^) THEN
				S.MOVE(S.ADR(p.buf[p.pos]), S.ADR(p.buf[0]), p.len - p.pos); DEC(p.len, p.pos); p.pos := 0
			ELSE
				p.curBeg := 0;
				k := LEN(p.buf^) * 2; WHILE k < p.len - p.pos + len DO k := 2 * k END;
				NEW(nb, k);
				S.MOVE(S.ADR(p.buf[p.pos]), S.ADR(nb[0]), p.len - p.pos); DEC(p.len, p.pos); p.pos := 0; p.buf := nb
			END
		END;
		S.MOVE(S.ADR(b[beg]), S.ADR(p.buf[p.len]), len); INC(p.len, len);
		RETURN TRUE
	END Add;

	PROCEDURE (VAR p: CapParser) Next* (OUT typ: LONGINT; OUT beg, len: INTEGER): INTEGER, NEW;
		(** Следующий целый капсул: capReady — тип и тело p.Body(beg, len) готовы до следующего вызова Next/Add; capNeed — ждём
			байт; capBad — длина больше предела. После capReady вызвать Done. *)
		VAR q: INTEGER; l: LONGINT;
	BEGIN
		typ := 0; beg := 0; len := 0;
		q := p.pos;
		IF ~W.GetVar(p.buf^, q, p.len, typ) THEN RETURN capNeed END;
		IF ~W.GetVar(p.buf^, q, p.len, l) THEN RETURN capNeed END;
		IF l > maxCapsule THEN RETURN capBad END;
		IF q + l > p.len THEN RETURN capNeed END;
		beg := q; len := SHORT(l);
		p.curBeg := q + SHORT(l);
		RETURN capReady
	END Next;

	PROCEDURE (VAR p: CapParser) Done* (), NEW;
		(** Капсул, выданный Next, разобран: убрать его из буфера. *)
	BEGIN
		p.pos := p.curBeg
	END Done;

	PROCEDURE (VAR p: CapParser) Buf* (): Bytes, NEW;
		(** Буфер, в котором лежит тело капсула, выданного Next. *)
	BEGIN
		RETURN p.buf
	END Buf;

	PROCEDURE (VAR p: CapParser) Pending* (): INTEGER, NEW;
		(** Байт, принятых и не разобранных. *)
	BEGIN
		IF p.buf = NIL THEN RETURN 0 END;
		RETURN p.len - p.pos
	END Pending;

END WebTransport.

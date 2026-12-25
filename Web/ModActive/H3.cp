MODULE WebH3;
(** HTTP/3 (RFC 9114) поверх WebQuic: сервер и небольшой клиент. QPACK — WebQpack с динамической таблицей (ADR 0139): свои
	потоки кодировщика и декодировщика, ёмкость QP.tabMax, блокированных потоков до QP.blockedMax; блок HEADERS, ждущий вставок,
	лежит в потоке, пока они не придут. Запрос потока переписывается в HTTP/1.1 и идёт через виртуальное
	соединение WebServer.Server.NewVirtual, как у HTTP/2 (WebH2): те же маршруты и обработчики. Ответ уходит потоком: заголовок
	HTTP/1.1 — кадром HEADERS, тело (по длине, chunked или до закрытия) — кадрами DATA по мере записи, заключительные поля
	chunked — вторым HEADERS; запись упирается в буфер потока QUIC (один кадр в записи Req), так обработчик ждёт клиента.
	Тело запроса: если маршрут принимает поток (Handler.BodyLimit > 0, спрашивается Server.BodyLimitFor), виртуальное соединение
	заводится сразу после HEADERS и DATA идут в Handler.Chunk по мере прихода (без длины — chunked); чтение потока QUIC
	останавливается, пока обработчик не разобрал принятое (окно потока не возвращается). Иначе тело копится до maxBody.
	Приоритеты (RFC 9218): поле «priority» запроса и кадр PRIORITY_UPDATE на управляющем потоке задают порядок отправки
	потока ответа в WebQuic (Conn.SetPriority): данные шлёт планировщик пакетов, менее срочный поток ждёт, пока более
	срочному есть что слать. Shutdown (сервер) — GOAWAY: новые запросы отвергаются (H3_REQUEST_REJECTED), начатые доживают,
	потом соединение закрывается. Заключительные поля запроса (второй HEADERS) — обработчику через Conn.RequestTrailer, при
	потоковом теле — последним пустым вызовом Chunk (как HTTP/1.1 и HTTP/2, ADR 0168).
	Серверные push не поддержаны (браузеры их убрали).
	Расширение (Ext, ADR 0137): модуль-надстройка (WebH3Transport) получает SETTINGS, расширенный CONNECT, потоки неизвестных
	типов, потоки с признаком 0x41, датаграммы QUIC; без Ext поведение прежнее.
	Одна нить: все вызовы идут из цикла событий соединения QUIC. *)

	IMPORT S := SYSTEM, Kernel, Q := WebQuic, W := WebQuicWire, QP := WebQpack, WebHpack, WebHttp, WebServer, CommStreams;

	CONST
		(* типы кадров *)
		tData = 0; tHeaders = 1; tCancelPush = 3; tSettings = 4; tPushPromise = 5; tGoaway = 7; tMaxPush = 0DH;
		tPrioReq = 0F0700H; tPrioPush = 0F0701H;	(* PRIORITY_UPDATE (RFC 9218, 7.2) *)

		(* коды ошибок (RFC 9114, 8.1; RFC 9204, 6) *)
		eNoError* = 100H; eProto* = 101H; eInternal* = 102H; eStreamCreation* = 103H; eCritical* = 104H;
		eFrameUnexpected* = 105H; eFrameError* = 106H; eLoad* = 107H; eIdError* = 108H; eSettings* = 109H;
		eMissingSettings* = 10AH; eRejected* = 10BH; eCancelled* = 10CH; eMessage* = 10EH; eQpack* = 200H;

		maxBody* = 8388608;

		(** порчи, mutations *)
		mutNoGuard* = 0;	(** сторож выгрузки молчит: слушатель приложения на приёмщике не держит модуль (ADR 0163) *)
		mutNoTrailers* = 1;	(** заключительные поля запроса не доходят до обработчика *)
		mutNoHold* = 2;		(** последний байт тела с Content-Length не придерживается до конца потока: поля приходят после Feed = done *)
		mutNoReject* = 3;	(** после GOAWAY новые запросы принимаются *)
		mutNoPriority* = 4;	(** поле priority не передаётся планировщику WebQuic *)
		mutNoPrioUpdate* = 5;	(** кадр PRIORITY_UPDATE не меняет порядок *)
		maxPend = 8;		(* PRIORITY_UPDATE для ещё не открытых потоков *)
		urgDefault = 3;
		maxHeaderBlock = 65536;
		frameChunk = 16384;
		obMax = 32768 + 64;				(* кадр ответа: HEADERS (заголовок до 16 КБ) или DATA *)
		streamHigh = 65536;				(* непрочитанного тела потокового запроса больше — поток QUIC не читается *)

		(* ответ: фаза *)
		pHead = 0; pLen = 1; pChunk = 2; pClose = 3; pDone = 4;

	TYPE
		Buf = POINTER TO ARRAY OF BYTE;

		Pipe = POINTER TO RECORD (CommStreams.Stream)
			r: Req; s: Session;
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
			qblocked: BOOLEAN;					(* HEADERS ждёт вставок QPACK *)
			(* запрос для виртуального соединения: заголовок, строка Content-Length, тело *)
			hd: Buf; hdLen, hdPos: INTEGER;
			cl: ARRAY 48 OF BYTE; clLen, clPos: INTEGER;
			bodyPos: INTEGER; dataLeft: INTEGER;
			stream, chunkIn, reading: BOOLEAN;	(* тело потоком в обработчик; без длины — chunked; идёт чтение потока QUIC *)
			got: INTEGER;						(* принято байт тела потокового запроса *)
			held: BOOLEAN;						(* чтение остановлено: обработчик не разобрал принятое *)
			pumping, again: BOOLEAN;			(* PumpReq идёт; позван ещё раз изнутри *)
			vc: WebServer.Conn; pipe: Pipe;
			respDone, abort: BOOLEAN;
			urg: INTEGER; incr: BOOLEAN;		(* приоритет ответа (RFC 9218) *)
			gotTr: BOOLEAN;						(* пришли заключительные поля: дальше кадров быть не должно *)
			rtr: Buf; rtrLen: INTEGER;			(* заключительные поля запроса: «имя: значение» CRLF *)
			wrote: INTEGER;						(* байт, принятых от виртуального соединения: признак движения *)
			(* ответ потоком: разбор HTTP/1.1 и один кадр в ob *)
			phase: INTEGER; left: LONGINT; cs, csz: INTEGER;
			hb: ARRAY 16384 OF BYTE; hbLen: INTEGER;
			tr: ARRAY 1024 OF BYTE; trLen: INTEGER;
			ob: ARRAY obMax OF BYTE; obLen, obPos: INTEGER; obFin, finSent: BOOLEAN;
			(* клиент: что слать *)
			out: Buf; outLen, outPos: INTEGER; outFin: BOOLEAN;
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
			requests-: INTEGER;
			enc: QP.Enc; dec: QP.Dec;			(* QPACK: наш кодировщик и декодер *)
			encId-, decId-: LONGINT;			(* наши потоки кодировщика и декодировщика *)
			nblocked: INTEGER;
			goaway-: LONGINT;					(* GOAWAY: сервер — послан с этим номером, клиент — получен; -1 — нет *)
			maxReq: LONGINT;					(* сервер: наибольший номер принятого потока запроса *)
			drainOpen: BOOLEAN;					(* сервер: GOAWAY сразу после открытия (приёмщик гасится) *)
			pp: ARRAY maxPend OF RECORD id: LONGINT; urg: INTEGER; incr: BOOLEAN END; npp: INTEGER;
			xn: ARRAY 4 OF ARRAY 32 OF SHORTCHAR; xv: ARRAY 4 OF ARRAY 128 OF SHORTCHAR; nx: INTEGER	(* клиент: поля следующего запроса *)
		END;

		(** Приёмщик соединений QUIC для сервера HTTP/3. *)
		Acceptor* = POINTER TO RECORD (Q.Acceptor)
			srv: WebServer.Server;
			proto: Ext;
			sess: POINTER TO ARRAY OF Session; n: INTEGER;
			nextAcc: Acceptor; open: BOOLEAN;	(* список открытых приёмщиков для сторожа выгрузки *)
			draining: BOOLEAN					(* Shutdown: новые соединения получают GOAWAY сразу *)
		END;

	VAR
		mutations*: SET;
		accs: Acceptor;	(* открытые приёмщики: сторож выгрузки (ADR 0163) *)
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

	PROCEDURE (e: Ext) Delegates* (mod: Kernel.Module): BOOLEAN, NEW, EXTENSIBLE;
	(** Расширение зовёт код модуля mod через свой объект (слушатель приложения): сторож выгрузки WebH3 держит mod, пока
		расширение стоит на открытом приёмщике или ведёт сессию (ADR 0163). По умолчанию — нет; тип самого расширения
		сторож видит сам. *)
	BEGIN
		RETURN FALSE
	END Delegates;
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
		NEW(s); s.c := c; s.srv := srv; s.server := srv # NIL; s.ctl := -1; s.encId := -1; s.decId := -1;
		s.goaway := -1; s.maxReq := -4;
		s.enc.Init; s.dec.Init(QP.tabMax, QP.blockedMax);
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
		IF r.qblocked THEN r.qblocked := FALSE; DEC(s.nblocked); s.dec.Cancel(r.id) END;
		IF s.server & ~r.claimed & ~r.gotFin & ~s.c.IsClosed() THEN
			s.c.StopSending(r.id, eNoError)		(* ответ целый раньше конца запроса (RFC 9114, 4.1) *)
		END;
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
		W.PutVar(pl, q, 1); W.PutVar(pl, q, QP.tabMax);		(* SETTINGS_QPACK_MAX_TABLE_CAPACITY *)
		W.PutVar(pl, q, 6); W.PutVar(pl, q, maxHeaderBlock);	(* SETTINGS_MAX_FIELD_SECTION_SIZE *)
		W.PutVar(pl, q, 7); W.PutVar(pl, q, QP.blockedMax);	(* SETTINGS_QPACK_BLOCKED_STREAMS *)
		IF s.ext # NIL THEN s.ext.Settings(s, pl, q) END;
		p := 0;
		b[p] := 0; INC(p);						(* тип потока: управляющий *)
		b[p] := tSettings; INC(p);
		W.PutVar(b, p, q);
		S.MOVE(S.ADR(pl[0]), S.ADR(b[p]), q); INC(p, q);
		n := s.c.Write(s.ctl, b, 0, p, FALSE);
		IF n # p THEN s.ConnError(eInternal, "settings write"); RETURN END;
		(* потоки QPACK: тип 2 — кодировщик, 3 — декодировщик (RFC 9204, 4.2) *)
		s.encId := s.c.OpenStream(FALSE); s.decId := s.c.OpenStream(FALSE);
		IF (s.encId < 0) OR (s.decId < 0) THEN s.ConnError(eStreamCreation, "no QPACK streams"); RETURN END;
		b[0] := 2; n := s.c.Write(s.encId, b, 0, 1, FALSE);
		b[0] := 3; n := s.c.Write(s.decId, b, 0, 1, FALSE)
	END Start;

	PROCEDURE (s: Session) QpackFlush (), NEW;
		(* инструкции QPACK — в свои потоки; что не влезло, уйдёт после Writable *)
		VAR n: INTEGER;
	BEGIN
		IF (s.encId >= 0) & (s.enc.outLen > 0) THEN
			n := s.c.Write(s.encId, s.enc.out, 0, s.enc.outLen, FALSE);
			IF n > 0 THEN s.enc.Sent(n) END
		END;
		IF (s.decId >= 0) & (s.dec.outLen > 0) THEN
			n := s.c.Write(s.decId, s.dec.out, 0, s.dec.outLen, FALSE);
			IF n > 0 THEN s.dec.Sent(n) END
		END
	END QpackFlush;

	PROCEDURE (s: Session) Prio (r: Req), NEW;
		(* порядок отправки потока ответа — планировщику WebQuic *)
	BEGIN
		IF ~(mutNoPriority IN mutations) THEN s.c.SetPriority(r.id, r.urg, r.incr) END
	END Prio;

	PROCEDURE (s: Session) PrioUpdate (id: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(* PRIORITY_UPDATE потока запроса id (RFC 9218, 7.2): значение неверное — кадр без действия; поток открыт — порядок
		   меняется сразу; ещё не открыт — запоминается и вступает в силу при открытии (новее поля priority запроса); закрыт —
		   без действия *)
		VAR u, i, k: INTEGER; incr: BOOLEAN; r: Req;
	BEGIN
		IF (mutNoPrioUpdate IN mutations) OR ~WebHttp.ParsePriority(b, beg, len, u, incr) THEN RETURN END;
		r := s.Find(id);
		IF r # NIL THEN
			r.urg := u; r.incr := incr;
			IF r.gotHead THEN s.Prio(r) END
		ELSIF id > s.maxReq THEN
			k := -1;
			FOR i := 0 TO s.npp - 1 DO IF s.pp[i].id = id THEN k := i END END;
			IF k < 0 THEN
				IF s.npp < maxPend THEN k := s.npp; INC(s.npp)
				ELSE		(* мест нет: вытесняется запись с наименьшим номером *)
					k := 0; FOR i := 1 TO maxPend - 1 DO IF s.pp[i].id < s.pp[k].id THEN k := i END END
				END
			END;
			s.pp[k].id := id; s.pp[k].urg := u; s.pp[k].incr := incr
		END
	END PrioUpdate;

	PROCEDURE (s: Session) PendPrio (r: Req), NEW;
		(* PRIORITY_UPDATE, пришедший до открытия потока r, — вместо поля priority *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO s.npp - 1 DO
			IF s.pp[i].id = r.id THEN
				r.urg := s.pp[i].urg; r.incr := s.pp[i].incr;
				s.pp[i] := s.pp[s.npp - 1]; DEC(s.npp);
				RETURN
			END
		END
	END PendPrio;

	PROCEDURE (s: Session) ControlFrames (u: Uni), NEW;
		(* кадры управляющего потока из u.inb *)
		VAR pos, end, p, q, e: INTEGER; typ, len, id, v, qcap, qblk: LONGINT;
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
				q := p; e := p + SHORT(len); qcap := 0; qblk := 0;
				WHILE q < e DO
					IF ~W.GetVar(u.inb^, q, e, id) OR ~W.GetVar(u.inb^, q, e, v) THEN
						s.ConnError(eFrameError, "bad SETTINGS"); RETURN
					END;
					IF (id = 0) OR (id = 2) OR (id = 3) OR (id = 4) OR (id = 5) THEN
						s.ConnError(eSettings, "reserved setting"); RETURN		(* HTTP/2-параметры (RFC 9114, 7.2.4.1) *)
					END;
					IF id = 1 THEN qcap := v ELSIF id = 7 THEN qblk := v END;
					IF s.ext # NIL THEN s.ext.PeerSetting(s, id, v) END
				END;
				s.enc.SetPeer(qcap, qblk)
			ELSIF (typ = tData) OR (typ = tHeaders) OR (typ = tPushPromise) THEN
				s.ConnError(eFrameUnexpected, "frame on control stream"); RETURN
			ELSIF typ = tSettings THEN
				s.ConnError(eFrameUnexpected, "second SETTINGS"); RETURN
			ELSIF typ = tGoaway THEN
				q := p;
				IF ~W.GetVar(u.inb^, q, p + SHORT(len), id) OR (q # p + SHORT(len)) THEN s.ConnError(eFrameError, "bad GOAWAY"); RETURN END;
				IF ~s.server THEN
					(* номер — поток запроса клиента, не больше прежнего (RFC 9114, 5.2) *)
					IF (id MOD 4 # 0) OR (s.goaway >= 0) & (id > s.goaway) THEN s.ConnError(eIdError, "bad GOAWAY id"); RETURN END;
					s.goaway := id
				END		(* GOAWAY клиента несёт номер push: push не делаем, ничего не меняется *)
			ELSIF (typ = tPrioReq) OR (typ = tPrioPush) THEN
				IF ~s.server THEN s.ConnError(eFrameUnexpected, "PRIORITY_UPDATE to client"); RETURN END;
				q := p;
				IF ~W.GetVar(u.inb^, q, p + SHORT(len), id) THEN s.ConnError(eFrameError, "bad PRIORITY_UPDATE"); RETURN END;
				IF typ = tPrioReq THEN
					IF id MOD 4 # 0 THEN s.ConnError(eIdError, "PRIORITY_UPDATE: not a request stream"); RETURN END;
					s.PrioUpdate(id, u.inb^, q, p + SHORT(len) - q)
				END		(* push не делаем: обещанных нет, обновление для push ничего не меняет *)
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

	PROCEDURE^ (s: Session) Unblock (), NEW;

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
				(* поток кодировщика собеседника: вставки в нашу таблицу (Chromium первым шлёт «ёмкость 0», байт 20H) *)
				IF s.dec.Feed(rd, p, n - p) # QP.ok THEN s.ConnError(eQpack + 1, "QPACK encoder stream error"); RETURN END;
				s.QpackFlush; s.Unblock
			ELSIF (n > p) & (u.kind = 3) THEN
				(* поток декодировщика собеседника: подтверждения наших блоков и вставок *)
				IF s.enc.Feed(rd, p, n - p) # QP.ok THEN s.ConnError(eQpack + 2, "QPACK decoder stream error"); RETURN END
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
					IF cl > MAX(INTEGER) THEN RETURN FALSE END;
					IF (r.clWant >= 0) & (r.clWant # cl) THEN RETURN FALSE END;
					r.clWant := SHORT(cl)
				ELSIF Is(fld.buf^, nb, nl, "host") THEN IF ih < 0 THEN ih := i END
				ELSIF Is(fld.buf^, nb, nl, "priority") THEN
					IF ~WebHttp.ParsePriority(fld.buf^, vb, vl2, r.urg, r.incr) THEN r.urg := urgDefault; r.incr := FALSE END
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
		(* без «connection: close»: потоковый ответ (BeginStream) закрыл бы соединение сразу после заголовка; конец ответа
		   находит разбор (pDone), тогда виртуальное соединение закрывается *)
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
		(* Пред: 0 <= beg, 0 <= len <= LEN(x) - beg — 20. *)
		VAR r: Req; k: INTEGER;
	BEGIN
		ASSERT((beg >= 0) & (len >= 0) & (len <= LEN(x) - beg), 20);	(* тело копируется в x S.MOVE без проверки границ *)
		read := 0; r := p.r;
		WHILE (read < len) & (r.hdPos < r.hdLen) DO
			x[beg + read] := r.hd[r.hdPos]; INC(r.hdPos); INC(read)
		END;
		WHILE (read < len) & (r.clPos < r.clLen) DO
			x[beg + read] := r.cl[r.clPos]; INC(r.clPos); INC(read)
		END;
		k := r.bodyLen - r.bodyPos;
		IF r.stream & ~r.chunkIn & ~r.done & (r.got = r.clWant) & (k > 0) & ~(mutNoHold IN mutations) THEN
			DEC(k)		(* последний байт тела — после конца потока: заключительные поля успеют до Feed = done *)
		END;
		IF k > len - read THEN k := len - read END;
		IF k > 0 THEN
			S.MOVE(S.ADR(r.body[r.bodyPos]), S.ADR(x[beg + read]), k);
			INC(r.bodyPos, k); INC(read, k)
		END;
		IF r.stream & (r.bodyPos = r.bodyLen) THEN r.bodyPos := 0; r.bodyLen := 0 END	(* потоковое тело: в буфере только непрочитанное *)
	END ReadBytes;

	PROCEDURE^ (s: Session) Out (r: Req; IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT written: INTEGER), NEW;
	PROCEDURE^ (s: Session) PumpReq (r: Req), NEW;
	PROCEDURE^ (s: Session) ReadReq (id: LONGINT), NEW;

	PROCEDURE (p: Pipe) WriteBytes* (IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT written: INTEGER);
	BEGIN
		ASSERT((beg >= 0) & (len >= 0) & (len <= LEN(x) - beg), 20);	(* Frame копирует x S.MOVE без проверки границ *)
		IF p.dead THEN written := len; RETURN END;
		p.s.Out(p.r, x, beg, len, written);
		INC(p.r.wrote, written)
	END WriteBytes;

	PROCEDURE (p: Pipe) Close*;
		VAR r: Req;
	BEGIN
		IF p.dead THEN RETURN END;
		r := p.r;
		r.vc := NIL;
		r.respDone := TRUE
	END Close;

	(* --- ответ: HTTP/1.1 из виртуального соединения в кадры, потоком --- *)

	PROCEDURE HexVal (c: INTEGER): INTEGER;
	BEGIN
		IF (c >= 48) & (c <= 57) THEN RETURN c - 48
		ELSIF (c >= 97) & (c <= 102) THEN RETURN c - 87
		ELSIF (c >= 65) & (c <= 70) THEN RETURN c - 55
		ELSE RETURN -1 END
	END HexVal;

	PROCEDURE (s: Session) FlushOb (r: Req): BOOLEAN, NEW;
		(* кадр из r.ob — в поток; TRUE — ob пуст (и конец потока, если заказан, принят) *)
		VAR n: INTEGER;
	BEGIN
		IF (r.obPos < r.obLen) OR (r.obFin & ~r.finSent) THEN
			n := s.c.Write(r.id, r.ob, r.obPos, r.obLen - r.obPos, r.obFin);
			IF n < 0 THEN r.abort := TRUE; RETURN FALSE END;
			INC(r.obPos, n);
			IF r.obPos < r.obLen THEN RETURN FALSE END;
			r.obPos := 0; r.obLen := 0;
			IF r.obFin THEN r.finSent := TRUE END
		END;
		RETURN TRUE
	END FlushOb;

	PROCEDURE (s: Session) Frame (r: Req; typ: INTEGER; IN x: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(* кадр в пустой ob; len <= obMax - 16 *)
	BEGIN
		r.obLen := 0; r.obPos := 0;
		PutFrameHead(r.ob, r.obLen, typ, len);
		IF len > 0 THEN S.MOVE(S.ADR(x[beg]), S.ADR(r.ob[r.obLen]), len) END;
		INC(r.obLen, len)
	END Frame;

	PROCEDURE (s: Session) Line (IN h: ARRAY OF BYTE; ls, le: INTEGER; trailer: BOOLEAN; VAR chunked, haveCl: BOOLEAN; VAR cl: LONGINT): BOOLEAN, NEW;
		(* строка «имя: значение» h[ls, le) — поле блока кодировщика; поля соединения отбрасываются *)
		VAR colon, vs, ve, nl, k: INTEGER; nb: ARRAY 256 OF BYTE;
	BEGIN
		colon := ls;
		WHILE (colon < le) & (h[colon] # 58) DO INC(colon) END;
		nl := colon - ls;
		IF (colon >= le) OR (nl = 0) OR (nl > LEN(nb)) OR (h[ls] = 58) THEN RETURN TRUE END;
		FOR k := 0 TO nl - 1 DO nb[k] := S.VAL(BYTE, Lower(h[ls + k] MOD 256)) END;
		vs := colon + 1; ve := le;
		WHILE (vs < ve) & ((h[vs] = 32) OR (h[vs] = 9)) DO INC(vs) END;
		WHILE (ve > vs) & ((h[ve - 1] = 32) OR (h[ve - 1] = 9)) DO DEC(ve) END;
		IF Is(nb, 0, nl, "transfer-encoding") THEN chunked := TRUE; RETURN TRUE END;
		IF Is(nb, 0, nl, "connection") OR Is(nb, 0, nl, "keep-alive") OR Is(nb, 0, nl, "proxy-connection")
				OR Is(nb, 0, nl, "upgrade") THEN RETURN TRUE END;
		IF Is(nb, 0, nl, "content-length") THEN
			IF trailer THEN RETURN TRUE END;
			haveCl := TRUE; cl := 0;
			FOR k := vs TO ve - 1 DO IF (h[k] >= 48) & (h[k] <= 57) THEN cl := cl * 10 + h[k] - 48 END END
		END;
		IF trailer & Is(nb, 0, nl, "te") THEN RETURN TRUE END;
		RETURN s.enc.FieldB(nb, 0, nl, h, vs, ve - vs)
	END Line;

	PROCEDURE (s: Session) Head (r: Req): BOOLEAN, NEW;
		(* заголовок ответа HTTP/1.1 в r.hb: кадр HEADERS в ob и фаза тела; временный ответ (1xx) пропускается; FALSE — не разобран *)
		VAR st, k, p, e, hp: INTEGER; cl: LONGINT; chunked, haveCl, ok: BOOLEAN; num: ARRAY 4 OF SHORTCHAR;
	BEGIN
		IF (r.hbLen < 16) OR ~Is(r.hb, 0, 9, "HTTP/1.1 ") THEN RETURN FALSE END;
		st := 0;
		FOR k := 9 TO 11 DO
			IF (r.hb[k] < 48) OR (r.hb[k] > 57) THEN RETURN FALSE END;
			st := st * 10 + r.hb[k] - 48
		END;
		IF st DIV 100 = 1 THEN r.hbLen := 0; RETURN TRUE END;
		num[0] := SHORT(CHR(48 + st DIV 100)); num[1] := SHORT(CHR(48 + (st DIV 10) MOD 10));
		num[2] := SHORT(CHR(48 + st MOD 10)); num[3] := 0X;
		s.enc.Begin;
		ok := s.enc.Field(":status", num);
		chunked := FALSE; haveCl := FALSE; cl := 0;
		p := 0; WHILE (p < r.hbLen) & (r.hb[p] # 10) DO INC(p) END;
		INC(p);
		WHILE p < r.hbLen - 2 DO
			e := p; WHILE (e < r.hbLen) & (r.hb[e] # 13) DO INC(e) END;
			ok := ok & s.Line(r.hb, p, e, FALSE, chunked, haveCl, cl);
			p := e + 2
		END;
		hp := 0;
		ok := ok & s.enc.End(r.id, blk, hp);
		s.QpackFlush;
		IF ~ok OR (hp + 16 > obMax) THEN RETURN FALSE END;
		s.Frame(r, tHeaders, blk, 0, hp);
		IF r.isHead OR (st = 204) OR (st = 304) OR (haveCl & (cl = 0) & ~chunked) THEN r.phase := pDone; r.obFin := TRUE
		ELSIF chunked THEN r.phase := pChunk; r.cs := 0; r.csz := 0
		ELSIF haveCl THEN r.phase := pLen; r.left := cl
		ELSE r.phase := pClose END;
		r.hbLen := 0;
		RETURN TRUE
	END Head;

	PROCEDURE (s: Session) Trailers (r: Req), NEW;
		(* заключительные поля chunked (строки r.tr через LF) — кадр HEADERS в пустой ob *)
		VAR i, ls, hp: INTEGER; ok, ch, hc: BOOLEAN; cl: LONGINT;
	BEGIN
		s.enc.Begin; ok := TRUE; i := 0;
		WHILE i < r.trLen DO
			ls := i;
			WHILE (i < r.trLen) & (r.tr[i] # 10) DO INC(i) END;
			ok := ok & s.Line(r.tr, ls, i, TRUE, ch, hc, cl);
			INC(i)
		END;
		hp := 0;
		ok := ok & s.enc.End(r.id, blk, hp);
		s.QpackFlush;
		IF ok & (hp + 16 <= obMax) THEN s.Frame(r, tHeaders, blk, 0, hp) ELSE r.obLen := 0; r.obPos := 0 END
	END Trailers;

	PROCEDURE AddTr (r: Req; c: INTEGER);
	BEGIN
		IF r.trLen < LEN(r.tr) THEN r.tr[r.trLen] := S.VAL(BYTE, c); INC(r.trLen) END
	END AddTr;

	PROCEDURE (s: Session) Chunked (r: Req; IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT used: INTEGER), NEW;
		(* тело chunked: куски — кадры DATA, служебные байты съедаются; used — сколько байтов x обработано *)
		VAR i, n, c, d: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < len) & (r.phase = pChunk) DO
			c := x[beg + i] MOD 256;
			CASE r.cs OF
				0: (* размер куска (расширения отбрасываются) *)
					IF c = 13 THEN r.cs := 1
					ELSE
						d := HexVal(c);
						IF (d >= 0) & (r.csz < 100000000) THEN r.csz := r.csz * 16 + d END
					END;
					INC(i)
			| 1: INC(i); IF r.csz = 0 THEN r.cs := 5 ELSE r.cs := 2; r.left := r.csz END
			| 2: (* данные куска *)
					IF ~s.FlushOb(r) THEN used := i; RETURN END;
					n := len - i; IF n > r.left THEN n := SHORT(r.left) END;
					IF n > frameChunk THEN n := frameChunk END;
					s.Frame(r, tData, x, beg + i, n);
					INC(i, n); DEC(r.left, n);
					IF r.left = 0 THEN r.cs := 3 END
			| 3: INC(i); r.cs := 4
			| 4: INC(i); r.cs := 0; r.csz := 0
			| 5: INC(i); IF c = 13 THEN r.cs := 6 ELSE r.cs := 7; AddTr(r, c) END
			| 6: (* конец тела: заключительные поля и конец потока *)
					IF ~s.FlushOb(r) THEN used := i; RETURN END;
					INC(i);
					IF r.trLen > 0 THEN s.Trailers(r) END;
					r.obFin := TRUE; r.phase := pDone
			| 7: INC(i); IF c = 13 THEN r.cs := 8; AddTr(r, 10) ELSE AddTr(r, c) END
			| 8: INC(i); r.cs := 5
			END
		END;
		used := i
	END Chunked;

	PROCEDURE (s: Session) Out (r: Req; IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT written: INTEGER), NEW;
		(* вывод виртуального соединения: принимается, пока в ob помещается кадр и поток QUIC его берёт *)
		VAR n: INTEGER; found: BOOLEAN;
	BEGIN
		written := 0;
		LOOP
			IF r.gone OR r.abort THEN written := len; EXIT END;
			IF ~s.FlushOb(r) THEN
				IF r.abort THEN written := len END;
				EXIT
			END;
			IF written = len THEN EXIT END;
			IF r.phase = pDone THEN written := len; EXIT END;		(* лишнее после тела *)
			CASE r.phase OF
				pHead:
					found := FALSE;
					WHILE (written < len) & ~found DO
						IF r.hbLen = LEN(r.hb) THEN r.abort := TRUE; written := len; RETURN END;
						r.hb[r.hbLen] := x[beg + written]; INC(r.hbLen); INC(written);
						found := (r.hbLen >= 4) & (r.hb[r.hbLen - 4] = 13) & (r.hb[r.hbLen - 3] = 10)
							& (r.hb[r.hbLen - 2] = 13) & (r.hb[r.hbLen - 1] = 10)
					END;
					IF found & ~s.Head(r) THEN r.abort := TRUE; written := len; RETURN END
			| pLen, pClose:
					n := len - written; IF n > frameChunk THEN n := frameChunk END;
					IF (r.phase = pLen) & (n > r.left) THEN n := SHORT(r.left) END;
					s.Frame(r, tData, x, beg + written, n); INC(written, n);
					IF r.phase = pLen THEN
						DEC(r.left, n);
						IF r.left = 0 THEN r.phase := pDone; r.obFin := TRUE END
					END
			| pChunk:
					s.Chunked(r, x, beg + written, len - written, n); INC(written, n);
					IF (n = 0) & (r.phase = pChunk) THEN EXIT END
			ELSE EXIT
			END
		END
	END Out;

	(* --- выполнение запроса --- *)

	PROCEDURE (s: Session) StartVc (r: Req), NEW;
	BEGIN
		r.hdPos := 0; r.clPos := 0; r.bodyPos := 0;
		NEW(r.pipe); r.pipe.r := r; r.pipe.s := s;
		r.vc := s.srv.NewVirtual(r.pipe);
		r.vc.NoAltSvc;		(* клиент уже на h3: Alt-Svc ему не нужен *)
		INC(s.requests)
	END StartVc;

	PROCEDURE (s: Session) PumpReq (r: Req), NEW;
		(* продвинуть виртуальное соединение, пока оно двигается; кадры ответа — в поток; ответ целый — запрос закончен *)
		VAR before, wr, k, stall: INTEGER;
	BEGIN
		IF r.pumping THEN r.again := TRUE; RETURN END;
		r.pumping := TRUE;
		REPEAT
			r.again := FALSE;
			k := 0; stall := 0;
			WHILE (r.vc # NIL) & ~r.respDone & ~r.gone & ~r.abort & (stall < 2) & (k < 100000) DO
				before := (r.hdLen - r.hdPos) + (r.bodyLen - r.bodyPos) + (r.clLen - r.clPos); wr := r.wrote;
				r.vc.Pump;
				INC(k);
				IF (before = (r.hdLen - r.hdPos) + (r.bodyLen - r.bodyPos) + (r.clLen - r.clPos)) & (wr = r.wrote) THEN INC(stall) ELSE stall := 0 END
			END;
			IF r.gone THEN r.pumping := FALSE; RETURN END;
			IF r.respDone & (r.phase = pClose) THEN r.phase := pDone; r.obFin := TRUE END;
			IF r.abort OR (r.respDone & (r.phase # pDone)) THEN
				r.pumping := FALSE; s.StreamError(r, eInternal); RETURN		(* ответ оборван или не разобран *)
			END;
			IF (r.phase = pDone) & s.FlushOb(r) & r.finSent THEN r.pumping := FALSE; s.Release(r); RETURN END;
			IF r.abort THEN r.pumping := FALSE; s.StreamError(r, eInternal); RETURN END;
			IF r.held & ~r.reading & (r.bodyLen - r.bodyPos <= streamHigh DIV 2) THEN
				r.held := FALSE; s.ReadReq(r.id)		(* обработчик разобрал принятое: читать поток QUIC дальше *)
			END
		UNTIL ~r.again OR r.gone;
		r.pumping := FALSE
	END PumpReq;

	PROCEDURE (s: Session) GiveTrailers (r: Req), NEW;
		(* заключительные поля запроса — виртуальному соединению, пока оно не дочитало тело (ADR 0168) *)
	BEGIN
		IF (r.rtr # NIL) & (r.vc # NIL) & ~(mutNoTrailers IN mutations) THEN r.vc.SetRequestTrailers(r.rtr^, r.rtrLen) END
	END GiveTrailers;

	PROCEDURE (s: Session) ReqTrailers (r: Req): BOOLEAN, NEW;
		(* второй HEADERS запроса в fld — заключительные поля (RFC 9114, 4.1): проверка и «имя: значение» CRLF в r.rtr; поля,
		   которым нельзя быть заключительными, отброшены. FALSE — поток сброшен (H3_MESSAGE_ERROR) *)
		VAR i, total, pos, nb, nl, vb, vl: INTEGER;
	BEGIN
		total := 0;
		FOR i := 0 TO fld.n - 1 DO
			nb := fld.nb[i]; nl := fld.nl[i]; vb := fld.vb[i]; vl := fld.vl[i];
			IF ~WebHttp.TrailerOk(fld.buf^, nb, nl, vb, vl) THEN s.StreamError(r, eMessage); RETURN FALSE END;
			IF ~WebHttp.NoTrailer(fld.buf^, nb, nl) THEN INC(total, nl + vl + 4) END
		END;
		IF total = 0 THEN RETURN TRUE END;
		NEW(r.rtr, total); pos := 0;
		FOR i := 0 TO fld.n - 1 DO
			nb := fld.nb[i]; nl := fld.nl[i]; vb := fld.vb[i]; vl := fld.vl[i];
			IF ~WebHttp.NoTrailer(fld.buf^, nb, nl) THEN
				S.MOVE(S.ADR(fld.buf[nb]), S.ADR(r.rtr[pos]), nl); INC(pos, nl);
				r.rtr[pos] := 58; r.rtr[pos + 1] := 32; INC(pos, 2);
				IF vl > 0 THEN S.MOVE(S.ADR(fld.buf[vb]), S.ADR(r.rtr[pos]), vl); INC(pos, vl) END;
				r.rtr[pos] := 13; r.rtr[pos + 1] := 10; INC(pos, 2)
			END
		END;
		r.rtrLen := pos;
		RETURN TRUE
	END ReqTrailers;

	PROCEDURE (s: Session) Run (r: Req), NEW;
		(* тело целиком принято: запрос в виртуальное соединение *)
		VAR pos: INTEGER; ok: BOOLEAN;
	BEGIN
		IF ((r.clWant >= 0) & (r.clWant # r.bodyLen)) OR (r.bodyLen > maxBody) THEN s.StreamError(r, eMessage); RETURN END;
		pos := 0;
		IF (r.bodyLen > 0) OR r.needCl THEN
			ok := WebHttp.Put(r.cl, pos, "content-length: ") & WebHttp.PutInt(r.cl, pos, r.bodyLen) & WebHttp.PutCrlf(r.cl, pos)
		END;
		ok := WebHttp.PutCrlf(r.cl, pos);
		r.clLen := pos;
		s.StartVc(r);
		s.GiveTrailers(r);
		s.PumpReq(r)
	END Run;

	PROCEDURE (s: Session) TryStream (r: Req), NEW;
		(* тело ещё придёт: если маршрут принимает его потоком (Handler.BodyLimit > 0), виртуальное соединение — сразу *)
		VAR pos: INTEGER; ok: BOOLEAN;
	BEGIN
		pos := 0;
		IF r.clWant >= 0 THEN
			ok := WebHttp.Put(r.cl, pos, "content-length: ") & WebHttp.PutInt(r.cl, pos, r.clWant) & WebHttp.PutCrlf(r.cl, pos)
		ELSE ok := WebHttp.Put(r.cl, pos, "transfer-encoding: chunked") & WebHttp.PutCrlf(r.cl, pos) END;
		ok := ok & WebHttp.PutCrlf(r.cl, pos);
		IF ok & (s.srv.BodyLimitFor(r.hd^, r.hdLen, r.cl, pos) > 0) THEN
			r.stream := TRUE; r.chunkIn := r.clWant < 0; r.clLen := pos;
			s.StartVc(r);
			s.PumpReq(r)
		END
	END TryStream;

	PROCEDURE (s: Session) BodyIn (r: Req; q: INTEGER), NEW;
		(* q байт тела из r.inb[inPos] — в буфер потокового запроса (без длины — куском chunked) *)
		VAR ok: BOOLEAN;
	BEGIN
		IF r.bodyPos > 0 THEN
			IF r.bodyLen > r.bodyPos THEN S.MOVE(S.ADR(r.body[r.bodyPos]), S.ADR(r.body[0]), r.bodyLen - r.bodyPos) END;
			DEC(r.bodyLen, r.bodyPos); r.bodyPos := 0
		END;
		Grow(r.body, r.bodyLen, q + 16);
		IF r.chunkIn THEN ok := WebHttp.PutHex(r.body^, r.bodyLen, q) & WebHttp.PutCrlf(r.body^, r.bodyLen) END;
		S.MOVE(S.ADR(r.inb[r.inPos]), S.ADR(r.body[r.bodyLen]), q); INC(r.bodyLen, q);
		IF r.chunkIn THEN ok := WebHttp.PutCrlf(r.body^, r.bodyLen) END;
		INC(r.inPos, q); DEC(r.dataLeft, q); INC(r.got, q)
	END BodyIn;

	PROCEDURE (s: Session) EndBody (r: Req), NEW;
		(* конец потокового тела *)
		VAR ok: BOOLEAN;
	BEGIN
		IF (r.clWant >= 0) & (r.got # r.clWant) THEN s.StreamError(r, eMessage); RETURN END;
		IF r.chunkIn THEN
			Grow(r.body, r.bodyLen, 8);
			ok := WebHttp.Put(r.body^, r.bodyLen, "0") & WebHttp.PutCrlf(r.body^, r.bodyLen) & WebHttp.PutCrlf(r.body^, r.bodyLen)
		END;
		s.GiveTrailers(r);
		s.PumpReq(r)
	END EndBody;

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

	PROCEDURE (s: Session) HeadersFrame (r: Req; beg, len: INTEGER): BOOLEAN, NEW;
		(* блок заголовков кадра HEADERS; FALSE — блок ждёт вставок QPACK, кадр остаётся в r.inb *)
		VAR res, i, k: INTEGER;
	BEGIN
		fld.Clear;
		res := s.dec.Decode(r.inb^, beg, len, r.id, fld);
		IF res = QP.blocked THEN
			IF ~r.qblocked THEN
				IF s.nblocked >= QP.blockedMax THEN s.ConnError(eQpack, "too many blocked streams"); RETURN TRUE END;
				r.qblocked := TRUE; INC(s.nblocked)
			END;
			RETURN FALSE
		END;
		IF r.qblocked THEN r.qblocked := FALSE; DEC(s.nblocked) END;
		s.QpackFlush;
		IF res # QP.ok THEN
			IF res = QP.tooBig THEN
				IF s.server THEN s.StreamError(r, eLoad) ELSE s.ConnError(eLoad, "headers too big") END
			ELSE s.ConnError(eQpack, "QPACK decompression failed") END;
			RETURN TRUE
		END;
		IF r.gotHead THEN
			(* заключительные поля — последний кадр потока (RFC 9114, 4.1); у сервера — обработчику *)
			IF r.gotTr THEN s.ConnError(eFrameUnexpected, "HEADERS after trailers"); RETURN TRUE END;
			r.gotTr := TRUE;
			IF s.server & ~r.claimed & ~s.ReqTrailers(r) THEN RETURN TRUE END;
			RETURN TRUE
		END;
		r.gotHead := TRUE;
		IF s.server THEN
			IF (s.ext # NIL) & s.IsConnect() THEN
				r.claimed := TRUE;
				IF ~s.ext.Connect(s, r.id) THEN r.claimed := FALSE; s.StreamError(r, eMessage) END
			ELSIF ~s.Synth(r) THEN s.StreamError(r, eMessage)
			ELSE
				s.PendPrio(r); s.Prio(r);
				IF (r.clWant > 0) OR ((r.clWant < 0) & r.needCl & ~r.gotFin) THEN s.TryStream(r) END
			END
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
		END;
		RETURN TRUE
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
				ELSIF r.stream THEN
					s.BodyIn(r, q)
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
					IF ~r.gotHead OR r.gotTr THEN s.ConnError(eFrameUnexpected, "DATA before HEADERS or after trailers"); RETURN END;
					IF r.stream THEN
						IF (r.clWant >= 0) & (r.got + len > r.clWant) THEN s.StreamError(r, eMessage); RETURN END
					ELSIF ~r.claimed & (r.bodyLen + len > maxBody) THEN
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
						IF ~s.HeadersFrame(r, p, SHORT(len)) THEN EXIT END;
						IF r.gone THEN RETURN END
					ELSIF (typ = tSettings) OR (typ = tCancelPush) OR (typ = tGoaway) OR (typ = tMaxPush) OR (typ = tPushPromise)
							OR (typ = tPrioReq) OR (typ = tPrioPush) THEN
						s.ConnError(eFrameUnexpected, "control frame on request stream"); RETURN
					END;
					r.inPos := p + SHORT(len)
				END
			END
		END;
		IF r.inPos = r.inLen THEN r.inLen := 0; r.inPos := 0		(* всё разобрано; inPos может равняться LEN(inb) *)
		ELSIF r.inPos > 0 THEN
			S.MOVE(S.ADR(r.inb[r.inPos]), S.ADR(r.inb[0]), r.inLen - r.inPos); DEC(r.inLen, r.inPos); r.inPos := 0
		END
	END Frames;

	PROCEDURE (s: Session) Settle (r: Req), NEW;
		(* после чтения или разблокировки: сброс, конец потока, запуск запроса *)
		VAR f: Q.Stream;
	BEGIN
		IF r.gone THEN RETURN END;
		f := s.c.Get(r.id);
		IF (f # NIL) & f.Reset() THEN
			IF r.claimed THEN s.ext.RequestEnd(s, r.id, TRUE) END;
			s.Release(r); s.QpackFlush; RETURN
		END;
		IF r.claimed THEN
			IF r.gotFin & ~r.done THEN r.done := TRUE; s.ext.RequestEnd(s, r.id, FALSE) END;
			RETURN
		END;
		IF r.gotFin & ~r.done & ~r.qblocked THEN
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
			IF s.server THEN
				IF r.stream THEN s.EndBody(r) ELSE s.Run(r) END
			END
		ELSIF r.stream & (r.vc # NIL) THEN s.PumpReq(r)
		END
	END Settle;

	PROCEDURE (s: Session) Reject (id: LONGINT), NEW;
		(* поток запроса после GOAWAY: обе половины — H3_REQUEST_REJECTED, принятое отбрасывается *)
		VAR n: INTEGER; fin: BOOLEAN;
	BEGIN
		s.c.StopSending(id, eRejected); s.c.ResetStream(id, eRejected);
		REPEAT s.c.Read(id, rd, 0, LEN(rd), n, fin) UNTIL n = 0
	END Reject;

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
			IF s.server & (s.goaway >= 0) & (id >= s.goaway) & ~(mutNoReject IN mutations) THEN
				s.Reject(id); RETURN		(* после GOAWAY: запрос не обработан, клиент повторит его (RFC 9114, 5.2) *)
			END;
			NEW(r); r.id := id; r.status := 0; r.urg := urgDefault; s.Add(r);
			IF s.server & (id > s.maxReq) THEN s.maxReq := id END
		END;
		IF r.reading THEN RETURN END;
		r.reading := TRUE;
		LOOP
			IF ~pre THEN
				IF r.stream & (r.bodyLen - r.bodyPos > streamHigh) THEN r.held := TRUE; EXIT END;	(* обработчик не успевает: окно потока не возвращаем *)
				s.c.Read(id, rd, 0, LEN(rd), n, fin)
			END;
			pre := FALSE;
			IF n > 0 THEN
				Grow(r.inb, r.inLen, n);
				S.MOVE(S.ADR(rd[0]), S.ADR(r.inb[r.inLen]), n); INC(r.inLen, n);
				s.Frames(r);
				IF r.gone THEN RETURN END
			END;
			IF fin THEN r.gotFin := TRUE END;
			IF n = 0 THEN EXIT END
		END;
		r.reading := FALSE;
		s.Settle(r)
	END ReadReq;

	(** Разблокировать потоки, чьи блоки HEADERS ждали вставок QPACK. *)
	PROCEDURE (s: Session) Unblock (), NEW;
		VAR i: INTEGER; r: Req;
	BEGIN
		i := 0;
		WHILE (i < s.nreq) & (s.nblocked > 0) DO
			r := s.reqs[i];
			IF r.qblocked & ~r.reading THEN
				s.Frames(r);
				IF ~r.gone & ~r.qblocked THEN s.Settle(r) END
			END;
			IF (i < s.nreq) & (s.reqs[i] = r) THEN INC(i) END
		END
	END Unblock;

	(* --- приложение QUIC --- *)

	(** Сервер: плавная остановка (RFC 9114, 5.2) — GOAWAY с номером следующего ещё не принятого потока запроса: новые
		запросы отвергаются (H3_REQUEST_REJECTED, клиент может повторить их на другом соединении), начатые доживают; когда их
		не осталось и всё отправленное подтверждено, соединение закрывается (H3_NO_ERROR). Повторный вызов ничего не делает. *)
	PROCEDURE (s: Session) Shutdown*, NEW;
		VAR b: ARRAY 16 OF BYTE; p, n: INTEGER;
	BEGIN
		IF ~s.server OR (s.goaway >= 0) THEN RETURN END;
		IF s.ctl < 0 THEN s.drainOpen := TRUE; RETURN END;		(* управляющего потока ещё нет: GOAWAY после открытия *)
		s.goaway := s.maxReq + 4;
		p := 0; PutFrameHead(b, p, tGoaway, W.VarLen(s.goaway)); W.PutVar(b, p, s.goaway);
		n := s.c.Write(s.ctl, b, 0, p, FALSE)
	END Shutdown;

	PROCEDURE (s: Session) Drained (), NEW;
		(* после GOAWAY: запросов нет, всё отправленное (GOAWAY, концы ответов) подтверждено — закрыть соединение *)
	BEGIN
		IF s.server & (s.goaway >= 0) & (s.nreq = 0) & s.c.IsOpen() & s.c.Settled() THEN s.c.Close(eNoError, "shutdown") END
	END Drained;

	PROCEDURE (s: Session) Opened* (c: Q.Conn);
	BEGIN
		s.ready := TRUE;
		s.Start;
		IF s.drainOpen THEN s.Shutdown END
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

	PROCEDURE (s: Session) CFlush (r: Req), NEW;
		(* клиент: дописать запрос в поток *)
		VAR n: INTEGER;
	BEGIN
		IF r.gone OR r.finSent OR ((r.outPos = r.outLen) & ~r.outFin) THEN RETURN END;
		IF r.out = NIL THEN NEW(r.out, 16) END;
		n := s.c.Write(r.id, r.out^, r.outPos, r.outLen - r.outPos, r.outFin);
		IF n < 0 THEN s.Release(r); RETURN END;
		INC(r.outPos, n);
		IF r.outPos = r.outLen THEN
			r.outPos := 0; r.outLen := 0;
			IF r.outFin THEN r.finSent := TRUE END
		END
	END CFlush;

	PROCEDURE (s: Session) Advance (), NEW;
		(* продвинуть все запросы: вывод клиента, виртуальные соединения и кадры ответа сервера *)
		VAR i: INTEGER; r: Req;
	BEGIN
		s.QpackFlush;
		i := 0;
		WHILE i < s.nreq DO
			r := s.reqs[i];
			IF s.server THEN
				IF ~r.claimed & ~r.gone THEN s.PumpReq(r) END
			ELSE s.CFlush(r) END;
			IF (i < s.nreq) & (s.reqs[i] = r) THEN INC(i) END
		END;
		s.Drained
	END Advance;

	PROCEDURE (s: Session) Writable* (c: Q.Conn);
	BEGIN
		IF s.ext # NIL THEN s.ext.Writable(s) END;
		s.Advance
	END Writable;

	PROCEDURE (s: Session) Closed* (c: Q.Conn; code: LONGINT; remote, byApp: BOOLEAN);
	BEGIN
		IF s.ext # NIL THEN s.ext.Closed(s) END;
		WHILE s.nreq > 0 DO s.Release(s.reqs[s.nreq - 1]) END
	END Closed;

	(** Продвинуть запросы, ждущие обработчик или место для вывода (звать из таймера). *)
	PROCEDURE (s: Session) Tick* (), NEW;
	BEGIN
		s.Advance
	END Tick;

	(* --- сервер --- *)

	PROCEDURE (a: Acceptor) Accept* (c: Q.Conn);
		VAR s: Session; ns: POINTER TO ARRAY OF Session; i: INTEGER;
	BEGIN
		s := NewSession(c, a.srv);
		IF a.proto # NIL THEN s.ext := a.proto.Fork(s) END;
		s.drainOpen := a.draining;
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
		a.open := TRUE; a.nextAcc := accs; accs := a;
		RETURN a
	END NewAcceptor;

	(** Приёмщик больше не принимает соединений (WebQuicServer.Server.Stop): сторож выгрузки его не смотрит. *)
	PROCEDURE (a: Acceptor) Close*, NEW;
		VAR p: Acceptor;
	BEGIN
		IF ~a.open THEN RETURN END;
		a.open := FALSE;
		IF accs = a THEN accs := a.nextAcc
		ELSE
			p := accs; WHILE (p # NIL) & (p.nextAcc # a) DO p := p.nextAcc END;
			IF p # NIL THEN p.nextAcc := a.nextAcc END
		END;
		a.nextAcc := NIL
	END Close;

	PROCEDURE OwnsE (e: Ext; mod: Kernel.Module): BOOLEAN;
	BEGIN
		RETURN (e # NIL) & ((Kernel.TypeOf(e^).mod = mod) OR e.Delegates(mod))
	END OwnsE;

	PROCEDURE Guard (mod: Kernel.Module; desc: BOOLEAN): BOOLEAN;
		(* Kernel.UnloadMod: TRUE — модуль нельзя выгрузить (ADR 0163). Расширение сессии, которое ведёт код модуля, —
		   всегда; прототип на открытом приёмщике — когда CLOSE уже отработал или его нет (mod.term = NIL): до CLOSE
		   его снимет сам CLOSE, после — следующее соединение позвало бы выгруженный код. Как сторож WebServer. *)
		VAR a: Acceptor; i: INTEGER;
	BEGIN
		IF desc OR (mutNoGuard IN mutations) THEN RETURN FALSE END;
		a := accs;
		WHILE a # NIL DO
			FOR i := 0 TO a.n - 1 DO
				IF (a.sess[i] # NIL) & OwnsE(a.sess[i].ext, mod) THEN RETURN TRUE END
			END;
			IF (mod.term = NIL) & OwnsE(a.proto, mod) THEN RETURN TRUE END;
			a := a.nextAcc
		END;
		RETURN FALSE
	END Guard;

	(** Расширение для всех новых сессий приёмщика (каждая получает свой экземпляр от proto.Fork). *)
	PROCEDURE (a: Acceptor) SetExt* (proto: Ext), NEW;
	BEGIN
		a.proto := proto
	END SetExt;

	(** Плавная остановка всех сессий (Session.Shutdown); новые соединения получают GOAWAY сразу после открытия. *)
	PROCEDURE (a: Acceptor) Shutdown*, NEW;
		VAR i: INTEGER;
	BEGIN
		a.draining := TRUE;
		FOR i := 0 TO a.n - 1 DO a.sess[i].Shutdown END
	END Shutdown;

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

	PROCEDURE (s: Session) Begin (IN method, path, authority: ARRAY OF SHORTCHAR; cl: INTEGER; OUT id: LONGINT): Req, NEW;
		(* поток и кадр HEADERS запроса в r.out; cl < 0 — без content-length *)
		VAR b: Buf; p, n, q: INTEGER; ok: BOOLEAN; r: Req; v: ARRAY 16 OF SHORTCHAR; t: ARRAY 16 OF BYTE;
	BEGIN
		IF s.goaway >= 0 THEN id := -1; s.nx := 0; RETURN NIL END;		(* после GOAWAY новых запросов нет (RFC 9114, 5.2) *)
		id := s.c.OpenStream(TRUE);
		IF id < 0 THEN s.nx := 0; RETURN NIL END;
		s.enc.Begin;
		ok := s.enc.Field(":method", method) & s.enc.Field(":scheme", "https") & s.enc.Field(":authority", authority)
			& s.enc.Field(":path", path);
		FOR n := 0 TO s.nx - 1 DO ok := ok & s.enc.Field(s.xn[n], s.xv[n]) END;
		s.nx := 0;
		IF cl >= 0 THEN
			q := 0; ok := ok & WebHttp.PutInt(t, q, cl);
			FOR n := 0 TO q - 1 DO v[n] := SHORT(CHR(t[n] MOD 256)) END; v[q] := 0X;
			ok := ok & s.enc.Field("content-length", v)
		END;
		p := 0;
		ok := ok & s.enc.End(id, blk, p);
		s.QpackFlush;
		IF ~ok THEN RETURN NIL END;
		NEW(b, p + 32); n := 0;
		PutFrameHead(b^, n, tHeaders, p);
		S.MOVE(S.ADR(blk[0]), S.ADR(b[n]), p); INC(n, p);
		NEW(r); r.id := id; s.Add(r);
		r.out := b; r.outLen := n; r.outPos := 0;
		RETURN r
	END Begin;

	(** Запрос: заголовки и тело (blen байт, может быть 0); id — номер потока ответа. FALSE — потоков нет. *)
	PROCEDURE (s: Session) Request* (IN method, path, authority: ARRAY OF SHORTCHAR; IN body: ARRAY OF BYTE; blen: INTEGER;
			OUT id: LONGINT): BOOLEAN, NEW;
		VAR r: Req; cl: INTEGER;
	BEGIN
		ASSERT(blen <= LEN(body), 20);	(* тело body[0, blen): S.MOVE границ не проверяет *)
		IF blen > 0 THEN cl := blen ELSE cl := -1 END;
		r := s.Begin(method, path, authority, cl, id);
		IF r = NIL THEN RETURN FALSE END;
		IF blen > 0 THEN
			Grow(r.out, r.outLen, blen + 16);
			PutFrameHead(r.out^, r.outLen, tData, blen);
			S.MOVE(S.ADR(body[0]), S.ADR(r.out[r.outLen]), blen); INC(r.outLen, blen)
		END;
		r.outFin := TRUE;
		s.CFlush(r);
		RETURN TRUE
	END Request;

	(** Запрос с телом частями: заголовки (cl < 0 — без content-length), тело — Send. *)
	PROCEDURE (s: Session) Open* (IN method, path, authority: ARRAY OF SHORTCHAR; cl: INTEGER; OUT id: LONGINT): BOOLEAN, NEW;
		VAR r: Req;
	BEGIN
		r := s.Begin(method, path, authority, cl, id);
		IF r = NIL THEN RETURN FALSE END;
		s.CFlush(r);
		RETURN TRUE
	END Open;

	(** Часть тела запроса id кадром DATA; fin — последняя.
		Пред: 0 <= beg, 0 <= len <= LEN(b) - beg — 20. *)
	PROCEDURE (s: Session) Send* (id: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN): BOOLEAN, NEW;
		VAR r: Req;
	BEGIN
		ASSERT((beg >= 0) & (len >= 0) & (len <= LEN(b) - beg), 20);	(* без переноса beg + len *)
		r := s.Find(id);
		IF (r = NIL) OR r.outFin THEN RETURN FALSE END;
		IF len > 0 THEN
			Grow(r.out, r.outLen, len + 16);
			PutFrameHead(r.out^, r.outLen, tData, len);
			S.MOVE(S.ADR(b[beg]), S.ADR(r.out[r.outLen]), len); INC(r.outLen, len)
		END;
		r.outFin := fin;
		s.CFlush(r);
		RETURN TRUE
	END Send;

	(** Клиент: поле name: value (имя строчными) в заголовки следующего запроса (Request, Open); до 4. *)
	PROCEDURE (s: Session) Header* (IN name, value: ARRAY OF SHORTCHAR), NEW;
	BEGIN
		IF s.nx < LEN(s.xn) THEN s.xn[s.nx] := name$; s.xv[s.nx] := value$; INC(s.nx) END
	END Header;

	(** Клиент: заключительное поле name: value запроса id (после тела, Open/Send) — последний кадр, конец потока. *)
	PROCEDURE (s: Session) Trailer* (id: LONGINT; IN name, value: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR r: Req; p: INTEGER; ok: BOOLEAN;
	BEGIN
		r := s.Find(id);
		IF (r = NIL) OR r.outFin THEN RETURN FALSE END;
		s.enc.Begin;
		ok := s.enc.Field(name, value);
		p := 0;
		ok := ok & s.enc.End(id, blk, p);
		s.QpackFlush;
		IF ~ok THEN RETURN FALSE END;
		Grow(r.out, r.outLen, p + 16);
		PutFrameHead(r.out^, r.outLen, tHeaders, p);
		S.MOVE(S.ADR(blk[0]), S.ADR(r.out[r.outLen]), p); INC(r.outLen, p);
		r.outFin := TRUE;
		s.CFlush(r);
		RETURN TRUE
	END Trailer;

	(** Клиент: кадр PRIORITY_UPDATE (RFC 9218, 7.2) для потока запроса id со значением поля Priority (например "u=0"). *)
	PROCEDURE (s: Session) PriorityUpdate* (id: LONGINT; IN value: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR b: ARRAY 160 OF BYTE; p, n, k, l: INTEGER;
	BEGIN
		IF (s.ctl < 0) OR s.server THEN RETURN FALSE END;
		l := 0; WHILE (l < 128) & (value[l] # 0X) DO INC(l) END;
		p := 0; PutFrameHead(b, p, tPrioReq, W.VarLen(id) + l); W.PutVar(b, p, id);
		FOR k := 0 TO l - 1 DO b[p] := S.VAL(BYTE, ORD(value[k])); INC(p) END;
		n := s.c.Write(s.ctl, b, 0, p, FALSE);
		RETURN n = p
	END PriorityUpdate;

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

	(** Ответ, пришедший к этому моменту: заголовки есть — код и тело до сих пор (копия в b). *)
	PROCEDURE (s: Session) Partial* (id: LONGINT; OUT status: INTEGER; VAR b: ARRAY OF BYTE; OUT n: INTEGER): BOOLEAN, NEW;
		VAR r: Req;
	BEGIN
		status := 0; n := 0;
		r := s.Find(id);
		IF (r = NIL) OR ~r.gotHead THEN RETURN FALSE END;
		status := r.status;
		n := r.bodyLen; IF n > LEN(b) THEN n := LEN(b) END;
		IF n > 0 THEN S.MOVE(S.ADR(r.body[0]), S.ADR(b[0]), n) END;
		RETURN TRUE
	END Partial;

	(** Вставок собеседника в нашу таблицу QPACK (его кодировщик). *)
	PROCEDURE (s: Session) PeerInserted* (): INTEGER, NEW;
	BEGIN
		RETURN s.dec.Inserted()
	END PeerInserted;

BEGIN
	fld.Init(maxHeaderBlock);
	Kernel.AddUnloadGuard(Guard)
CLOSE
	Kernel.RemoveUnloadGuard(Guard)
END WebH3.

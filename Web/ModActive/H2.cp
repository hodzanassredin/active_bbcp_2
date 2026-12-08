MODULE WebH2;
(** HTTP/2 (RFC 9113) для WebServer: кадры, потоки, управление потоком, HPACK (WebHpack). Переход на h2 — по ALPN
	(WebTls.Wrapper.IsH2) через WebServer.H2Starter; без TLS — h2c по приглашению клиента и по Upgrade (EnableH2c).

	Поток HTTP/2 идёт теми же обработчиками, что и соединение HTTP/1.1. Запрос потока собирается целиком
	(заголовки, тело), переписывается в текст HTTP/1.1 (с «connection: close»), и для него заводится
	виртуальное соединение WebServer (Server.NewVirtual) без сокета: оно читает запрос из потока Pipe и пишет
	ответ HTTP/1.1 тоже в Pipe. Pipe разбирает ответ (строка состояния, заголовки, тело по Content-Length,
	chunked или до закрытия) и кодирует его кадрами HEADERS и DATA с учётом окон. Поэтому Handler, WebChain,
	WebReply, WebStatic, SSE работают без изменений. Запрос обслуживается после целого тела
	(как и в HTTP/1.1 WebServer), если обработчик маршрута не принимает тело потоком (Handler.BodyLimit > 0, ADR 0133): тогда
	виртуальное соединение заводится сразу после заголовков, DATA идут в Handler.Chunk по мере прихода, предел тела — его;
	Server Push не делается. Приоритеты (RFC 9218, ADR 0118): поле «priority» запроса и кадр
	PRIORITY_UPDATE задают срочность (0..7) и инкрементальность потока; когда окна или очередь вывода освободились, ждавшие
	потоки продолжают по возрастанию срочности (в одной срочности — сначала неинкрементальные, по номеру потока, потом
	инкрементальные по кругу кусками в 16 КБ; ответ инкрементального потока, который пишется сразу при разборе кадров, до круга
	берёт тоже не больше куска, ADR 0144); h2c по Upgrade с телом, которое обработчик принимает потоком: сессия берёт соединение
	сразу после головы, тело HTTP/1.1 до приглашения идёт в Handler.Chunk, 101 — с началом ответа потока 1 (ADR 0144); PRIORITY_UPDATE для потока, которого ещё нет, запоминается (до 32 записей);
	приоритеты RFC 7540 игнорируются (SETTINGS_NO_RFC7540_PRIORITIES = 1). Кодировщик HPACK ведёт динамическую таблицу
	(WebHpack.Encoder) в пределах SETTINGS_HEADER_TABLE_SIZE клиента; свой SETTINGS_HEADER_TABLE_SIZE (SetHeaderTable, 0..4096)
	декодер соблюдает строго: после подтверждения уменьшения первый блок клиента обязан начаться с обновления размера (RFC 7541, 4.2;
	ADR 0179), смена на ходу доходит до открытых соединений новым SETTINGS. Заключительные поля запроса доступны обработчику
	через Conn.RequestTrailer. Окно потока туннеля WebSocket возвращается по мере чтения туннеля, а не при приёме.
	Stop сервера — двухфазный GOAWAY.

	Расширенный CONNECT (RFC 8441): сервер объявляет SETTINGS_ENABLE_CONNECT_PROTOCOL; запрос «CONNECT» с «:protocol websocket»
	переписывается в рукопожатие HTTP/1.1 (GET, Upgrade, постоянный Sec-WebSocket-Key), его принимает тот же WebWsServer.Endpoint;
	ответ 101 уходит как «200» без END_STREAM, дальше DATA потока — байты WebSocket в обе стороны (виртуальное соединение
	остаётся в состоянии Upgrade, чтение Pipe отдаёт тело потока). Другой :protocol — 501. Промежуточные ответы 1xx идут
	отдельными HEADERS; заключительные поля ответа (Conn.AddTrailer) — HEADERS с END_STREAM. Stop сервера шлёт GOAWAY
	(NO_ERROR) и ждёт начатые потоки.

	Одна нить: разделяемые буферы модуля (поля заголовков, блок ответа) не защищены. *)

	IMPORT S := SYSTEM, Services, CommStreams, WebHttp, WebHpack, WebServer;

	CONST
		(* типы кадров *)
		tData = 0; tHeaders = 1; tPriority = 2; tRst = 3; tSettings = 4; tPush = 5; tPing = 6; tGoaway = 7;
		tWindow = 8; tCont = 9; tAltSvc = 10;	(* ALTSVC (RFC 7838, 4) *)
		(* флаги *)
		flEnd = 1; flAck = 1; flEndHdr = 4; flPadded = 8; flPrio = 32;
		(* коды ошибок *)
		eNone* = 0; eProto* = 1; eInternal* = 2; eFlow* = 3; eStreamClosed* = 5; eFrameSize* = 6; eRefused* = 7;
		eCancel* = 8; eCompression* = 9; eCalm* = 11;

		maxStreams* = 100;		(* одновременных потоков (SETTINGS_MAX_CONCURRENT_STREAMS) *)
		frameMax = 16384;			(* наибольший кадр, который принимаем (значение по умолчанию) *)
		hbMax = 65536;			(* блок заголовков вместе с CONTINUATION *)
		hdrList* = 16384;			(* SETTINGS_MAX_HEADER_LIST_SIZE: больше — 431 *)
		outHigh = 262144;			(* вывод соединения выше этого — потоки ждут сокет *)
		outLow = 65536;
		maxResets = 1000;			(* RST_STREAM от клиента за соединение: больше — ENHANCE_YOUR_CALM *)
		winMax = 7FFFFFFFH;
		tPrioUpd = 16;				(* PRIORITY_UPDATE (RFC 9218, 7.1) *)
		maxReset = 16;				(* сброшенных нами потоков, чьи кадры ещё игнорируются (RFC 9113, 5.1) *)
		maxPendPrio = 32;			(* запомненных PRIORITY_UPDATE для потоков, которых ещё нет *)
		quantum = 16384;			(* кусок инкрементального потока за круг (RFC 9218, 4.2) *)
		urgDefault = 3;
			drainByte = 65;				(* нагрузка PING фазы 1 закрытия: байты 65..72 *)

		(* состояние потока *)
		stOpen = 0; stRemoteClosed = 1;
		(* разбор ответа HTTP/1.1 *)
		pHead = 0; pLen = 1; pChunk = 2; pClose = 3; pDone = 4;

	TYPE
		Buf = POINTER TO ARRAY OF BYTE;

		PendPrio = RECORD id, urg: INTEGER; incr: BOOLEAN END;

		Kick = POINTER TO RECORD (Services.Action) s: WebServer.Session END;	(* отложенный Wake: один на сессию, без выделений при записи *)

		Session* = POINTER TO RECORD (WebServer.Session)
			conn: WebServer.Conn;
			srv: WebServer.Server;
			fb: ARRAY 9 + frameMax OF BYTE;		(* кадр, собираемый из входящих байтов *)
			fbLen: INTEGER;
			ob: ARRAY 9 + frameMax OF BYTE;		(* кадр на отправку *)
			preface: INTEGER;						(* сколько байтов приглашения клиента ещё ждём *)
			dec: WebHpack.Decoder;
			enc: WebHpack.Encoder;				(* динамическая таблица заголовков ответов (ADR 0118) *)
			htab: INTEGER;						(* наш SETTINGS_HEADER_TABLE_SIZE, последний посланный *)
			htabWait: BOOLEAN;					(* посланный htab ждёт ACK: тогда он становится пределом декодера *)
			draining: BOOLEAN;					(* Stop: послано предупреждение (GOAWAY, PING), ждём PING-ACK *)
			hb: Buf; hbLen: INTEGER;				(* блок заголовков в сборке *)
			hbStream, hbFlags: INTEGER;
			streams: ARRAY maxStreams OF Pipe;
			nstreams: INTEGER;
			lastId: INTEGER;						(* наибольший номер потока клиента *)
			peerInit: LONGINT;					(* SETTINGS_INITIAL_WINDOW_SIZE клиента *)
			peerMax: INTEGER;					(* SETTINGS_MAX_FRAME_SIZE клиента *)
			pwt: ARRAY 8 OF LONGINT;			(* параметры WebTransport клиента (draft-ietf-webtrans-http2, 11.2): pwt[код - 2B60H] *)
			sendWin, recvWin: LONGINT;
			recvPend: INTEGER;
			gone: BOOLEAN;						(* новые потоки не принимаем (GOAWAY) *)
			dying: BOOLEAN;
			waitOut: BOOLEAN;					(* потоки ждут, пока уйдёт вывод *)
			resets: INTEGER;
			pp: ARRAY maxPendPrio OF PendPrio;	(* PRIORITY_UPDATE до открытия потока: кольцо, id = 0 — пусто *)
			ppNext: INTEGER;
			rs: ARRAY maxReset OF INTEGER;		(* номера потоков, которые мы сбросили (кольцо, 0 — пусто) *)
			rsNext: INTEGER;
			up: WebHttp.Body;					(* h2c по Upgrade потоком: разбор тела HTTP/1.1 до приглашения клиента (ADR 0144) *)
			upOn: BOOLEAN;						(* тело ещё идёт: байты до приглашения — его *)
			upSent: BOOLEAN;					(* 101 и SETTINGS уже в выводе (Switched) *)
			inData: BOOLEAN;					(* разбирается пачка кадров клиента (Data): вывод копится до Flushed *)
			altSent: BOOLEAN;					(* кадр ALTSVC уже послан (один на соединение) *)
			waking: BOOLEAN;					(* идёт Wake: потоки пишут своим кругом *)
			yield: BOOLEAN;						(* поток, писавший сразу при разборе кадров, уступил: Flushed зовёт Wake *)
			kick: Kick;							(* круг для потоков, уступивших при записи вне разбора кадров (ADR 0177) *)
			starter: Starter;
			nextS, prevS: Session				(* список сессий starter (для мягкого закрытия) *)
		END;

		Pipe = POINTER TO RECORD (CommStreams.Stream)
			sess: Session;
			id: INTEGER;
			state: INTEGER;
			dead: BOOLEAN;						(* поток закончен или сброшен: записи не нужны *)
			vc: WebServer.Conn;
			(* запрос: строка и заголовки, затем строка Content-Length, затем тело *)
			hd: Buf; hdLen, hdPos: INTEGER;
			cl: ARRAY 48 OF BYTE; clLen, clPos: INTEGER;
			body: Buf; bodyLen, bodyPos: INTEGER;
			clWant: INTEGER;						(* Content-Length запроса; -1 — не было *)
			isHead: BOOLEAN;
			needCl: BOOLEAN;
			recvWin: LONGINT; recvPend: INTEGER;
			tunnel: BOOLEAN;						(* расширенный CONNECT (WebSocket по h2): тело потока — байты туннеля *)
			cut: BOOLEAN;						(* поток закрыт сбросом или ошибкой: хвостовой RST_STREAM не нужен *)
			tr: Buf; trLen: INTEGER;				(* заключительные поля ответа: строки «имя: значение» через LF *)
			(* ответ *)
			sendWin: LONGINT;
			phase: INTEGER;
			left: LONGINT;						(* осталось тела (Content-Length или кусок chunked) *)
			cs, csz: INTEGER;					(* автомат chunked *)
			hbuf: Buf; hbufLen: INTEGER;		(* заголовок ответа, пришедший частями *)
			blocked: BOOLEAN;
			urg: INTEGER; incr: BOOLEAN;			(* приоритет (RFC 9218): срочность 0..7 и инкрементальность *)
			rr: BOOLEAN; slice: INTEGER;			(* круг инкрементальных потоков (Wake): сколько байт ещё можно в этом куске *)
			sliced: BOOLEAN;						(* остановлен кончившимся куском, а не окном: есть что слать в следующем круге *)
			gate: BOOLEAN;						(* пишет сразу, не в круге: уступает ждущему, который обслуживается раньше (Ahead) *)
			held: BOOLEAN;						(* уступил по gate: ждёт круга *)
			rtr: Buf; rtrLen: INTEGER;				(* заключительные поля запроса: «имя: значение» CRLF *)
			stream: BOOLEAN;						(* тело запроса идёт потоком в Handler.Chunk: виртуальное соединение с заголовков (ADR 0133) *)
			chunkIn: BOOLEAN;						(* тело в соединение — chunked (длины в запросе нет), иначе по Content-Length *)
			got: LONGINT;							(* принято байт тела (потоковый запрос) *)
			owed: INTEGER							(* из них ещё не возвращено окну потока: возвращается, когда виртуальное соединение всё прочитало *)
		END;

		Starter* = POINTER TO RECORD (WebServer.H2Starter) srv: WebServer.Server; head: Session END;

	VAR
		fields: WebHpack.Fields;			(* поля декодированного блока: один блок за раз *)
		hout: ARRAY 32768 OF BYTE;			(* блок заголовков ответа на кодирование *)
		fieldsReady: BOOLEAN;
		pref: ARRAY 32 OF CHAR;			(* приглашение клиента, 24 байта *)
		wt: ARRAY 8 OF LONGINT;			(* наши параметры WebTransport (SetWebTransport), wt[код - 2B60H]; 0 — не посылаются *)
		headTable: INTEGER;				(* наш SETTINGS_HEADER_TABLE_SIZE (SetHeaderTable) *)

	PROCEDURE^ (p: Pipe) Unread (): INTEGER, NEW;
	PROCEDURE^ (s: Session) GoAway (code: INTEGER), NEW;
	PROCEDURE^ (s: Session) Complete (p: Pipe), NEW;
	PROCEDURE^ (s: Session) Switched, NEW;
	PROCEDURE^ (s: Session) Ahead (p: Pipe): BOOLEAN, NEW;

	(* --- байты ---------------------------------------------------------------------------- *)

	PROCEDURE Put32 (VAR b: ARRAY OF BYTE; pos, v: INTEGER);
	BEGIN
		b[pos] := S.VAL(BYTE, ASH(v, -24) MOD 256); b[pos + 1] := S.VAL(BYTE, ASH(v, -16) MOD 256);
		b[pos + 2] := S.VAL(BYTE, ASH(v, -8) MOD 256); b[pos + 3] := S.VAL(BYTE, v MOD 256)
	END Put32;

	PROCEDURE Get32 (IN b: ARRAY OF BYTE; pos: INTEGER): INTEGER;
		(* 31 бит: старший бит (R) отбрасывается *)
	BEGIN
		RETURN (((b[pos] MOD 128) * 256 + b[pos + 1] MOD 256) * 256 + b[pos + 2] MOD 256) * 256 + b[pos + 3] MOD 256
	END Get32;

	PROCEDURE IsTchar (b: INTEGER): BOOLEAN;
	BEGIN
		IF ((b >= 48) & (b <= 57)) OR ((b >= 97) & (b <= 122)) OR ((b >= 65) & (b <= 90)) THEN RETURN TRUE END;
		CASE b OF
			33, 35, 36, 37, 38, 39, 42, 43, 45, 46, 94, 95, 96, 124, 126: RETURN TRUE
		ELSE RETURN FALSE END
	END IsTchar;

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

	(* --- приоритеты (RFC 9218) ------------------------------------------------------------------------ *)

	PROCEDURE ParsePriority* (IN b: ARRAY OF BYTE; beg, len: INTEGER; OUT urg: INTEGER; OUT incr: BOOLEAN): BOOLEAN;
		(** Значение поля Priority (словарь Structured Fields, RFC 9218, 4): «u» — срочность 0..7 (по умолчанию 3; вне
			диапазона — член игнорируется), «i» — инкрементальность (без значения или ?1 — да). Чужие ключи и параметры
			пропускаются. FALSE — разбор не удался: urg = 3, incr = FALSE. *)
		VAR i, e, ke, ve, vs, v, c, k: INTEGER; afterComma, neg: BOOLEAN;

		PROCEDURE Skip (stopAtSemi: BOOLEAN);
			(* до «,» (и «;», если stopAtSemi) вне строки в кавычках *)
		BEGIN
			WHILE (i < e) & (b[i] # 44) & ~(stopAtSemi & (b[i] = 59)) DO
				IF b[i] = 34 THEN
					INC(i);
					WHILE (i < e) & (b[i] # 34) DO IF b[i] = 92 THEN INC(i) END; INC(i) END
				END;
				INC(i)
			END;
			IF i > e THEN i := e END
		END Skip;

		PROCEDURE Ows;
		BEGIN
			WHILE (i < e) & ((b[i] = 32) OR (b[i] = 9)) DO INC(i) END
		END Ows;
	BEGIN
		urg := 3; incr := FALSE; i := beg; e := beg + len; afterComma := FALSE;
		LOOP
			Ows;
			IF i >= e THEN
				IF afterComma THEN urg := 3; incr := FALSE; RETURN FALSE END;
				RETURN TRUE
			END;
			c := b[i] MOD 256;
			IF ~(((c >= 97) & (c <= 122)) OR (c = 42)) THEN urg := 3; incr := FALSE; RETURN FALSE END;
			ke := i + 1; c := 0; IF ke < e THEN c := b[ke] MOD 256 END;
			WHILE (ke < e) & (((c >= 97) & (c <= 122)) OR ((c >= 48) & (c <= 57)) OR (c = 95) OR (c = 45) OR (c = 46) OR (c = 42)) DO
				INC(ke); IF ke < e THEN c := b[ke] MOD 256 END
			END;
			k := i; i := ke;
			IF (i < e) & (b[i] = 61) THEN
				INC(i); vs := i; Skip(TRUE); ve := i;
				WHILE (ve > vs) & ((b[ve - 1] = 32) OR (b[ve - 1] = 9)) DO DEC(ve) END;
				IF (ke - k = 1) & (b[k] = 117) THEN
					(* u: целое *)
					neg := (ve > vs) & (b[vs] = 45); v := 0;
					IF neg THEN INC(vs) END;
					IF (ve = vs) OR (ve - vs > 15) THEN urg := 3; incr := FALSE; RETURN FALSE END;
					WHILE vs < ve DO
						c := b[vs] MOD 256 - 48;
						IF (c < 0) OR (c > 9) THEN urg := 3; incr := FALSE; RETURN FALSE END;
						v := v * 10 + c; INC(vs)
					END;
					IF ~neg & (v <= 7) THEN urg := v END
				ELSIF (ke - k = 1) & (b[k] = 105) THEN
					IF (ve - vs = 2) & (b[vs] = 63) & (b[vs + 1] = 49) THEN incr := TRUE
					ELSIF (ve - vs = 2) & (b[vs] = 63) & (b[vs + 1] = 48) THEN incr := FALSE
					ELSE urg := 3; incr := FALSE; RETURN FALSE END
				END
			ELSIF (ke - k = 1) & (b[k] = 105) THEN incr := TRUE
			ELSIF (ke - k = 1) & (b[k] = 117) THEN urg := 3; incr := FALSE; RETURN FALSE
			END;
			Skip(FALSE);	(* параметры *)
			IF i < e THEN INC(i); afterComma := TRUE ELSE afterComma := FALSE END
		END
	END ParsePriority;

	(* --- отправка кадров ------------------------------------------------------------------------ *)

	PROCEDURE (s: Session) Send (typ, flags, sid, n: INTEGER), NEW;
		(* кадр с полезной нагрузкой ob[9, 9+n) уже собран *)
	BEGIN
		s.ob[0] := S.VAL(BYTE, ASH(n, -16) MOD 256); s.ob[1] := S.VAL(BYTE, ASH(n, -8) MOD 256);
		s.ob[2] := S.VAL(BYTE, n MOD 256); s.ob[3] := S.VAL(BYTE, typ); s.ob[4] := S.VAL(BYTE, flags);
		Put32(s.ob, 5, sid);
		s.conn.PutRaw(s.ob, 0, 9 + n)
	END Send;

	PROCEDURE (s: Session) SendRst (sid, code: INTEGER), NEW;
	BEGIN
		Put32(s.ob, 9, code); s.Send(tRst, 0, sid, 4);
		s.rs[s.rsNext] := sid; s.rsNext := (s.rsNext + 1) MOD maxReset
	END SendRst;

	PROCEDURE (s: Session) WasReset (sid: INTEGER): BOOLEAN, NEW;
		(* поток недавно сброшен нами: кадры клиента, посланные до того, как он увидел сброс, игнорируются (RFC 9113, 5.1) *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxReset - 1 DO
			IF s.rs[i] = sid THEN RETURN TRUE END
		END;
		RETURN FALSE
	END WasReset;

	PROCEDURE (s: Session) SendWindow (sid, inc: INTEGER), NEW;
	BEGIN
		Put32(s.ob, 9, inc); s.Send(tWindow, 0, sid, 4)
	END SendWindow;

	PROCEDURE (s: Session) SendSettings, NEW;
		VAR n, i: INTEGER;
		(* наши параметры: число потоков, предел списка заголовков, расширенный CONNECT, приоритеты RFC 7540 не нужны; остальное —
			   по умолчанию *)
	BEGIN
		s.ob[9] := 0; s.ob[10] := 3; Put32(s.ob, 11, maxStreams);
		s.ob[15] := 0; s.ob[16] := 6; Put32(s.ob, 17, hdrList);
		s.ob[21] := 0; s.ob[22] := 8; Put32(s.ob, 23, 1);		(* SETTINGS_ENABLE_CONNECT_PROTOCOL (RFC 8441) *)
		s.ob[27] := 0; s.ob[28] := 9; Put32(s.ob, 29, 1);		(* SETTINGS_NO_RFC7540_PRIORITIES (RFC 9218, 2.1) *)
		n := 24;
		s.htab := headTable;
		IF headTable # WebHpack.tableMax THEN		(* SETTINGS_HEADER_TABLE_SIZE: предел декодера — после ACK *)
			s.ob[9 + n] := 0; s.ob[10 + n] := 1; Put32(s.ob, 11 + n, headTable); INC(n, 6); s.htabWait := TRUE
		END;
		FOR i := 1 TO 6 DO
			IF wt[i] > 0 THEN		(* WebTransport (draft-ietf-webtrans-http2, 11.2): начальные пределы потока данных *)
				s.ob[9 + n] := 2BH; s.ob[10 + n] := S.VAL(BYTE, 60H + i); Put32(s.ob, 11 + n, SHORT(wt[i])); INC(n, 6)
			END
		END;
		s.Send(tSettings, 0, 0, n)
	END SendSettings;

	PROCEDURE (s: Session) Resettle, NEW;
		(* SetHeaderTable на ходу: новый SETTINGS_HEADER_TABLE_SIZE открытому соединению; предел декодера — после ACK *)
	BEGIN
		s.htab := headTable; s.htabWait := TRUE;
		s.ob[9] := 0; s.ob[10] := 1; Put32(s.ob, 11, headTable);
		s.Send(tSettings, 0, 0, 6)
	END Resettle;

	PROCEDURE (s: Session) SendAltSvc (sid: INTEGER), NEW;
		(* кадр ALTSVC на потоке запроса с пустым origin (RFC 7838, 4: относится к origin этого потока), один на соединение;
		   значение — строка сервера, собранная при настройке (WebServer.AdvertiseH3) *)
		VAR i, n: INTEGER;
	BEGIN
		s.altSent := TRUE;
		IF WebServer.mutNoAltFrame IN WebServer.mutations THEN RETURN END;
		n := s.srv.altLen;
		s.ob[9] := 0; s.ob[10] := 0;
		FOR i := 0 TO n - 1 DO s.ob[11 + i] := S.VAL(BYTE, s.srv.altSvc[i]) END;
		s.Send(tAltSvc, 0, sid, 2 + n)
	END SendAltSvc;

	PROCEDURE (s: Session) QuickReply (sid, status: INTEGER), NEW;
		(* ответ без тела одним HEADERS: 413, 431, 501 *)
		VAR pos: INTEGER; num: ARRAY 8 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		pos := 9;
		IF ~s.enc.BeginBlock(s.ob, pos) THEN RETURN END;
		num[0] := SHORT(CHR(48 + status DIV 100)); num[1] := SHORT(CHR(48 + status DIV 10 MOD 10));
		num[2] := SHORT(CHR(48 + status MOD 10)); num[3] := 0X;
		ok := s.enc.EncodeStr(s.ob, pos, ":status", num) & s.enc.EncodeStr(s.ob, pos, "content-length", "0");
		IF ok THEN s.Send(tHeaders, flEndHdr + flEnd, sid, pos - 9) ELSE s.enc.Poison END
	END QuickReply;

	(* --- таблица потоков ------------------------------------------------------------------------- *)

	PROCEDURE (s: Session) Find (id: INTEGER): Pipe, NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO s.nstreams - 1 DO
			IF s.streams[i].id = id THEN RETURN s.streams[i] END
		END;
		RETURN NIL
	END Find;

	PROCEDURE (s: Session) Unlist (p: Pipe), NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO s.nstreams - 1 DO
			IF s.streams[i] = p THEN
				s.streams[i] := s.streams[s.nstreams - 1]; s.streams[s.nstreams - 1] := NIL; DEC(s.nstreams);
				RETURN
			END
		END
	END Unlist;

	PROCEDURE (s: Session) Release (p: Pipe), NEW;
		(* поток закончен нормально: освободить место; виртуальное соединение закроется само (у туннеля — закрываем сами:
		   его запрос не несёт «connection: close») *)
		VAR vc: WebServer.Conn;
	BEGIN
		IF p.dead THEN RETURN END;
		p.dead := TRUE;
		IF (p.tunnel OR p.stream) & (p.state = stOpen) & ~p.cut & ~s.dying THEN
			s.SendRst(p.id, eNone)	(* клиент ещё не закончил свою сторону; у запроса потоком ответ уже целый (413, отказ из Chunk) *)
		END;
		s.Unlist(p);
		IF p.tunnel THEN
			vc := p.vc; p.vc := NIL;
			IF vc # NIL THEN vc.Close END
		END;
		IF (s.nstreams = 0) & ~s.dying THEN
			IF s.gone THEN s.conn.CloseAfterFlush
			ELSIF s.draining THEN s.conn.Await
			ELSE s.conn.Idle(TRUE) END
		END
	END Release;

	PROCEDURE (s: Session) Drop (p: Pipe), NEW;
		(* поток отменён или сброшен: закрыть виртуальное соединение (его ответ больше не нужен) *)
		VAR vc: WebServer.Conn;
	BEGIN
		p.cut := TRUE;
		s.Release(p);
		vc := p.vc; p.vc := NIL;
		IF vc # NIL THEN vc.Close END
	END Drop;

	PROCEDURE (s: Session) ConnError (code: INTEGER), NEW;
		(* ошибка соединения: GOAWAY, потоки закрыть, соединение закрыть после вывода *)
		VAR i: INTEGER;
	BEGIN
		IF s.dying THEN RETURN END;
		Put32(s.ob, 9, s.lastId); Put32(s.ob, 13, code);
		s.Send(tGoaway, 0, 0, 8);
		s.dying := TRUE;
		WHILE s.nstreams > 0 DO s.Drop(s.streams[s.nstreams - 1]) END;
		s.conn.CloseAfterFlush
	END ConnError;

	PROCEDURE (s: Session) StreamError (sid, code: INTEGER), NEW;
		VAR p: Pipe;
	BEGIN
		s.SendRst(sid, code);
		p := s.Find(sid);
		IF p # NIL THEN s.Drop(p) END
	END StreamError;

	(* --- запрос потока: чтение из Pipe -------------------------------------------------------------- *)

	PROCEDURE (p: Pipe) Unread (): INTEGER, NEW;
	BEGIN
		RETURN (p.hdLen - p.hdPos) + (p.clLen - p.clPos) + (p.bodyLen - p.bodyPos)
	END Unread;

	PROCEDURE (s: Session) Credit (p: Pipe; n: INTEGER), NEW;
		(* туннель: n байт окна потока освободились (прочитаны сессией WebSocket или были отступом); возвращаем окно порциями
		   по 16 КБ. Пока туннель не читает (его вывод упёрся в окно клиента), окно не возвращается и клиент останавливается
		   сам, а не копит байты на сервере. *)
	BEGIN
		IF p.dead OR (p.state # stOpen) THEN RETURN END;
		INC(p.recvPend, n);
		IF p.recvPend >= 16384 THEN
			s.SendWindow(p.id, p.recvPend); INC(p.recvWin, p.recvPend); p.recvPend := 0
		END
	END Credit;

	PROCEDURE (p: Pipe) ReadBytes* (VAR x: ARRAY OF BYTE; beg, len: INTEGER; OUT read: INTEGER);
		VAR k: INTEGER;
	BEGIN
		read := 0;
		WHILE (read < len) & (p.hdPos < p.hdLen) DO
			x[beg + read] := p.hd[p.hdPos]; INC(p.hdPos); INC(read)
		END;
		WHILE (read < len) & (p.clPos < p.clLen) DO
			x[beg + read] := p.cl[p.clPos]; INC(p.clPos); INC(read)
		END;
		k := p.bodyLen - p.bodyPos;
		IF k > len - read THEN k := len - read END;
		IF k > 0 THEN
			S.MOVE(S.ADR(p.body[p.bodyPos]), S.ADR(x[beg + read]), k);
			INC(p.bodyPos, k); INC(read, k)
		END;
		IF (p.tunnel OR p.stream) & (p.bodyPos = p.bodyLen) THEN p.bodyPos := 0; p.bodyLen := 0 END;	(* туннель, потоковый запрос: буфер — только непрочитанное *)
		IF p.tunnel & (read > 0) THEN p.sess.Credit(p, read)
		ELSIF p.stream & (p.owed > 0) & (p.bodyLen = 0) THEN
			k := p.owed; p.owed := 0; p.sess.Credit(p, k)	(* всё принятое прочитано: окно потока возвращается *)
		END
	END ReadBytes;

	PROCEDURE (p: Pipe) RemoteAdr* (): CommStreams.Adr;
	BEGIN
		RETURN p.sess.conn.Adr()
	END RemoteAdr;

	PROCEDURE (p: Pipe) IsConnected* (): BOOLEAN;
	BEGIN
		RETURN ~p.dead
	END IsConnected;

	(* --- ответ: HTTP/1.1 из виртуального соединения в кадры ------------------------------------------- *)

	PROCEDURE (s: Session) SendBlock (sid, hl: INTEGER; endStream: BOOLEAN), NEW;
		(* блок заголовков hout[0, hl) кадрами HEADERS (+ CONTINUATION), если не помещается в кадр *)
		VAR pos, n, typ, fl, i: INTEGER;
	BEGIN
		pos := 0; typ := tHeaders;
		REPEAT
			n := hl - pos; IF n > s.peerMax THEN n := s.peerMax END;
			IF n > frameMax THEN n := frameMax END;
			FOR i := 0 TO n - 1 DO s.ob[9 + i] := hout[pos + i] END;
			INC(pos, n);
			fl := 0;
			IF pos = hl THEN fl := flEndHdr END;
			IF (typ = tHeaders) & endStream THEN fl := fl + flEnd END;
			s.Send(typ, fl, sid, n);
			typ := tCont
		UNTIL pos >= hl
	END SendBlock;

	PROCEDURE (s: Session) Finish (p: Pipe; code: INTEGER), NEW;
		(* виртуальное соединение закрылось: дослать конец потока или сбросить поток *)
	BEGIN
		IF p.dead THEN RETURN END;
		IF ~s.dying THEN
			s.Switched;
			IF p.phase = pClose THEN s.Send(tData, flEnd, p.id, 0)
			ELSIF p.phase # pDone THEN s.SendRst(p.id, code) END
		END;
		s.Release(p)
	END Finish;

	PROCEDURE (p: Pipe) Close*;
	BEGIN
		IF ~p.dead THEN p.vc := NIL; p.sess.Finish(p, eInternal) END
	END Close;

	PROCEDURE ParseUInt (IN b: ARRAY OF BYTE; beg, len: INTEGER; OUT v: LONGINT): BOOLEAN;
		VAR i, d: INTEGER;
	BEGIN
		v := 0;
		IF (len = 0) OR (len > 12) THEN RETURN FALSE END;
		FOR i := beg TO beg + len - 1 DO
			d := b[i] MOD 256 - 48;
			IF (d < 0) OR (d > 9) THEN RETURN FALSE END;
			v := v * 10 + d
		END;
		RETURN TRUE
	END ParseUInt;

	PROCEDURE (p: Pipe) EmitHead1 (IN h: ARRAY OF BYTE; b, e: INTEGER): BOOLEAN, NEW;
		(* заголовок ответа HTTP/1.1 h[b, e): HEADERS; FALSE — не разобран, поток сбросить *)
		VAR s: Session; i, ls, le, colon, vs, ve, nl, hl, k, status, outStatus: INTEGER; nb: ARRAY 128 OF BYTE; num: ARRAY 4 OF SHORTCHAR;
			cl: LONGINT; chunked, noBody, ok, upg, interim: BOOLEAN;
	BEGIN
		s := p.sess;
		IF (e - b < 12) OR ~Is(h, b, 9, "HTTP/1.1 ") THEN RETURN FALSE END;
		status := 0;
		FOR i := 9 TO 11 DO
			k := h[b + i] MOD 256 - 48;
			IF (k < 0) OR (k > 9) THEN RETURN FALSE END;
			status := status * 10 + k
		END;
		upg := p.tunnel & (status = 101);		(* рукопожатие WebSocket принято: по h2 это «200» без конца потока *)
		outStatus := status; IF upg THEN outStatus := 200 END;
		num[0] := SHORT(CHR(48 + outStatus DIV 100)); num[1] := SHORT(CHR(48 + outStatus DIV 10 MOD 10));
		num[2] := SHORT(CHR(48 + outStatus MOD 10)); num[3] := 0X;
		hl := 0; cl := -1; chunked := FALSE;
		IF ~s.enc.BeginBlock(hout, hl) THEN RETURN FALSE END;
		IF ~s.enc.EncodeStr(hout, hl, ":status", num) THEN RETURN FALSE END;
		(* пропустить строку состояния *)
		i := b;
		WHILE (i < e) & (h[i] # 10) DO INC(i) END;
		INC(i);
		WHILE i < e - 2 DO
			ls := i;
			WHILE (i < e) & (h[i] # 13) DO INC(i) END;
			le := i; i := i + 2;
			colon := ls;
			WHILE (colon < le) & (h[colon] # 58) DO INC(colon) END;
			IF colon < le THEN
				nl := colon - ls;
				vs := colon + 1; ve := le;
				WHILE (vs < ve) & ((h[vs] = 32) OR (h[vs] = 9)) DO INC(vs) END;
				WHILE (ve > vs) & ((h[ve - 1] = 32) OR (h[ve - 1] = 9)) DO DEC(ve) END;
				IF nl <= LEN(nb) THEN
					FOR k := 0 TO nl - 1 DO nb[k] := S.VAL(BYTE, WebHttp.Low(h[ls + k])) END;
					IF Is(nb, 0, nl, "content-length") THEN
						IF ~ParseUInt(h, vs, ve - vs, cl) THEN RETURN FALSE END;
						ok := s.enc.Encode(hout, hl, nb, 0, nl, h, vs, ve - vs)
					ELSIF Is(nb, 0, nl, "transfer-encoding") THEN
						chunked := WebHttp.HasToken(h, vs, ve - vs, "chunked")
					ELSIF Is(nb, 0, nl, "connection") OR Is(nb, 0, nl, "keep-alive") OR Is(nb, 0, nl, "upgrade")
							OR Is(nb, 0, nl, "proxy-connection") OR (upg & Is(nb, 0, nl, "sec-websocket-accept")) THEN
						(* заголовки соединения в HTTP/2 запрещены; у расширенного CONNECT ключа и принятия нет (RFC 8441, 5) *)
					ELSIF ~s.enc.Encode(hout, hl, nb, 0, nl, h, vs, ve - vs) THEN RETURN FALSE END
				END
			END
		END;
		interim := (status DIV 100 = 1) & ~upg;		(* 100, 102, 103: за ним придёт окончательный ответ *)
		noBody := p.isHead OR (status = 204) OR (status = 304);
		IF upg THEN p.phase := pClose
		ELSIF interim THEN p.phase := pHead
		ELSIF noBody OR (~chunked & (cl = 0)) THEN
			p.phase := pDone
		ELSIF chunked THEN p.phase := pChunk; p.cs := 0; p.csz := 0
		ELSIF cl > 0 THEN p.phase := pLen; p.left := cl
		ELSE p.phase := pClose END;
		IF ~interim & ~s.altSent & (s.srv.altLen > 0) THEN s.SendAltSvc(p.id) END;
		s.SendBlock(p.id, hl, p.phase = pDone);
		IF p.phase = pDone THEN s.Release(p) END;
		RETURN TRUE
	END EmitHead1;

	PROCEDURE (p: Pipe) EmitHead (IN h: ARRAY OF BYTE; b, e: INTEGER): BOOLEAN, NEW;
		(* заголовок ответа HTTP/1.1 h[b, e): HEADERS; FALSE — не разобран, поток сбросить. Блок, оборванный посередине, до
		   собеседника не дойдёт, а его поля уже могли лечь в динамическую таблицу: таблицей больше не пользуемся. *)
		VAR ok: BOOLEAN;
	BEGIN
		ok := p.EmitHead1(h, b, e);
		IF ~ok THEN p.sess.enc.Poison END;
		RETURN ok
	END EmitHead;

	PROCEDURE (p: Pipe) SendData (IN x: ARRAY OF BYTE; beg, len: INTEGER; last: BOOLEAN), NEW;
		(* один кадр DATA, len не больше peerMax *)
		VAR s: Session; i: INTEGER;
	BEGIN
		s := p.sess;
		IF len > 0 THEN S.MOVE(S.ADR(x[beg]), S.ADR(s.ob[9]), len) END;
		IF last THEN s.Send(tData, flEnd, p.id, len) ELSE s.Send(tData, 0, p.id, len) END;
		DEC(p.sendWin, len); DEC(s.sendWin, len);
		IF p.rr THEN DEC(p.slice, len) END
	END SendData;

	PROCEDURE (p: Pipe) Allow (want: INTEGER): INTEGER, NEW;
		(* сколько из want байт тела можно отправить сейчас: окна потока и соединения, кадр, очередь вывода *)
		VAR s: Session; n: LONGINT;
	BEGIN
		s := p.sess;
		IF s.conn.Pending() > outHigh THEN s.waitOut := TRUE; p.blocked := TRUE; RETURN 0 END;
		IF p.rr & (p.slice <= 0) THEN p.blocked := TRUE; p.sliced := TRUE; RETURN 0 END;	(* кусок круга кончился: ждёт следующего круга *)
		IF p.gate & s.Ahead(p) THEN p.blocked := TRUE; p.held := TRUE; RETURN 0 END;	(* ждущий раньше по приоритету: в круг *)
		n := want;
		IF p.rr & (n > p.slice) THEN n := p.slice END;
		IF n > p.sendWin THEN n := p.sendWin END;
		IF n > s.sendWin THEN n := s.sendWin END;
		IF n > s.peerMax THEN n := s.peerMax END;
		IF n > frameMax THEN n := frameMax END;
		IF n <= 0 THEN p.blocked := TRUE; RETURN 0 END;
		RETURN SHORT(n)
	END Allow;

	PROCEDURE (p: Pipe) AddTr (c: INTEGER), NEW;
		(* байт строки заключительного поля; лишнее сверх 1 КБ отбрасывается *)
	BEGIN
		IF p.tr = NIL THEN NEW(p.tr, 1024) END;
		IF p.trLen < LEN(p.tr^) THEN p.tr[p.trLen] := S.VAL(BYTE, c); INC(p.trLen) END
	END AddTr;

	PROCEDURE (s: Session) EmitTrailers (p: Pipe), NEW;
		(* заключительные поля ответа p.tr — HEADERS с END_STREAM; поля соединения и псевдозаголовки отбрасываются *)
		VAR i, ls, le, colon, vs, ve, nl, hl, k: INTEGER; nb: ARRAY 128 OF BYTE; ok: BOOLEAN;
	BEGIN
		hl := 0; i := 0;
		IF ~s.enc.BeginBlock(hout, hl) THEN s.enc.Poison END;
		WHILE i < p.trLen DO
			ls := i;
			WHILE (i < p.trLen) & (p.tr[i] # 10) DO INC(i) END;
			le := i; INC(i);
			colon := ls;
			WHILE (colon < le) & (p.tr[colon] # 58) DO INC(colon) END;
			IF (colon < le) & (colon > ls) & (p.tr[ls] # 58) THEN
				nl := colon - ls; vs := colon + 1; ve := le;
				WHILE (vs < ve) & ((p.tr[vs] = 32) OR (p.tr[vs] = 9)) DO INC(vs) END;
				WHILE (ve > vs) & ((p.tr[ve - 1] = 32) OR (p.tr[ve - 1] = 9)) DO DEC(ve) END;
				IF nl <= LEN(nb) THEN
					FOR k := 0 TO nl - 1 DO nb[k] := S.VAL(BYTE, WebHttp.Low(p.tr[ls + k])) END;
					IF ~(Is(nb, 0, nl, "connection") OR Is(nb, 0, nl, "keep-alive") OR Is(nb, 0, nl, "upgrade")
							OR Is(nb, 0, nl, "proxy-connection") OR Is(nb, 0, nl, "transfer-encoding")
							OR Is(nb, 0, nl, "content-length") OR Is(nb, 0, nl, "te")) THEN
						ok := s.enc.Encode(hout, hl, nb, 0, nl, p.tr^, vs, ve - vs);
						IF ~ok THEN s.enc.Poison END
					END
				END
			END
		END;
		IF hl = 0 THEN s.Send(tData, flEnd, p.id, 0) ELSE s.SendBlock(p.id, hl, TRUE) END
	END EmitTrailers;

	PROCEDURE (p: Pipe) Chunked (IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT used: INTEGER), NEW;
		(* тело chunked: куски в DATA, служебные байты съедаются; used — сколько байтов x обработано *)
		VAR i, n, c, d: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < len) & (p.phase = pChunk) DO
			c := x[beg + i] MOD 256;
			CASE p.cs OF
				0: (* размер куска *)
					IF c = 13 THEN p.cs := 1
					ELSE
						d := -1;
						IF (c >= 48) & (c <= 57) THEN d := c - 48
						ELSIF (c >= 97) & (c <= 102) THEN d := c - 87
						ELSIF (c >= 65) & (c <= 70) THEN d := c - 55 END;
						IF (d >= 0) & (p.csz < 100000000) THEN p.csz := p.csz * 16 + d END
					END;
					INC(i)
			| 1: (* LF после размера *)
					INC(i);
					IF p.csz = 0 THEN p.cs := 5 ELSE p.cs := 2; p.left := p.csz END
			| 2: (* данные куска *)
					n := len - i; IF n > p.left THEN n := SHORT(p.left) END;
					n := p.Allow(n);
					IF n = 0 THEN used := i; RETURN END;
					p.SendData(x, beg + i, n, FALSE);
					INC(i, n); DEC(p.left, n);
					IF p.left = 0 THEN p.cs := 3 END
			| 3: INC(i); p.cs := 4	(* CR после куска *)
			| 4: INC(i); p.cs := 0; p.csz := 0	(* LF после куска *)
			| 5: (* после нулевого куска: CR пустой строки — конец, иначе строка заключительного поля *)
					INC(i);
					IF c = 13 THEN p.cs := 6 ELSE p.cs := 7; p.AddTr(c) END
			| 6: (* LF: конец тела *)
					INC(i);
					IF p.trLen > 0 THEN p.sess.EmitTrailers(p) ELSE p.sess.Send(tData, flEnd, p.id, 0) END;
					p.phase := pDone
			| 7: INC(i); IF c = 13 THEN p.cs := 8; p.AddTr(10) ELSE p.AddTr(c) END	(* строка поля до CR; в tr — до LF *)
			| 8: INC(i); p.cs := 5	(* LF после поля *)
			END
		END;
		used := i
	END Chunked;

	PROCEDURE (p: Pipe) Write (IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT written: INTEGER), NEW;
		VAR s: Session; i, e, n, k, from: INTEGER; hbn: Buf; found: BOOLEAN;
	BEGIN
		s := p.sess; written := 0;
		IF p.dead THEN written := len; RETURN END;
		WHILE (written < len) & ~p.dead DO
			CASE p.phase OF
				pHead:
					from := beg + written; e := beg + len;
					IF p.hbufLen = 0 THEN
						(* заголовок целиком в этом куске? *)
						i := from; found := FALSE;
						WHILE (i + 3 < e) & ~found DO
							IF (x[i] = 13) & (x[i + 1] = 10) & (x[i + 2] = 13) & (x[i + 3] = 10) THEN found := TRUE ELSE INC(i) END
						END;
						IF found THEN
							IF ~p.EmitHead(x, from, i + 4) THEN s.Finish(p, eInternal); written := len; RETURN END;
							INC(written, i + 4 - from)
						ELSE
							(* часть заголовка: копим *)
							IF len - written > 16384 THEN s.Finish(p, eInternal); written := len; RETURN END;
							NEW(p.hbuf, 16384); p.hbufLen := 0;
							S.MOVE(S.ADR(x[from]), S.ADR(p.hbuf[0]), len - written);
							p.hbufLen := len - written; written := len
						END
					ELSE
						(* дописывать по байту, пока не найдём CRLFCRLF *)
						found := FALSE;
						WHILE (written < len) & ~found DO
							IF p.hbufLen >= LEN(p.hbuf^) THEN s.Finish(p, eInternal); written := len; RETURN END;
							p.hbuf[p.hbufLen] := x[beg + written]; INC(p.hbufLen); INC(written);
							IF (p.hbufLen >= 4) & (p.hbuf[p.hbufLen - 4] = 13) & (p.hbuf[p.hbufLen - 3] = 10)
								& (p.hbuf[p.hbufLen - 2] = 13) & (p.hbuf[p.hbufLen - 1] = 10) THEN found := TRUE END
						END;
						IF found THEN
							hbn := p.hbuf; n := p.hbufLen; p.hbuf := NIL; p.hbufLen := 0;
							IF ~p.EmitHead(hbn^, 0, n) THEN s.Finish(p, eInternal); written := len; RETURN END
						END
					END
			| pLen, pClose:
					n := len - written;
					IF (p.phase = pLen) & (n > p.left) THEN n := SHORT(p.left) END;
					k := p.Allow(n);
					IF k = 0 THEN RETURN END;
					IF p.phase = pLen THEN
						DEC(p.left, k);
						p.SendData(x, beg + written, k, p.left = 0);
						IF p.left = 0 THEN p.phase := pDone; s.Release(p) END
					ELSE
						p.SendData(x, beg + written, k, FALSE)
					END;
					INC(written, k)
			| pChunk:
					p.Chunked(x, beg + written, len - written, n);
					INC(written, n);
					IF p.phase = pDone THEN s.Release(p)
					ELSIF n = 0 THEN RETURN END
			| pDone:
					written := len
			END
		END
	END Write;

	PROCEDURE (p: Pipe) WriteBytes* (IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT written: INTEGER);
		(* ответ, который пишется сразу — при разборе кадров (Data) или вне его (таймер, DoLater, Post), — идёт через тот же
		   планировщик, что круг Wake (RFC 9218; ADR 0144, 0177): инкрементальный — не больше куска quantum (p.slice, его же
		   продолжает круг), неинкрементальный и инкрементальный не пишут, пока ждёт поток, который обслуживается раньше
		   (Allow, Ahead). Уступивший ждёт круга: при разборе кадров его начнёт Flushed после пачки, вне разбора — действие
		   kick в главном цикле (Flushed вызывается изнутри записи, вложенный Wake продолжил бы этот же поток). *)
		VAR s: Session;
	BEGIN
		s := p.sess;
		IF ~s.upSent & ~p.dead THEN s.Switched END;	(* h2c потоком: ответ раньше конца тела *)
		IF p.rr OR s.waking OR p.dead THEN p.Write(x, beg, len, written)
		ELSE	(* кусок не обновляется: записанный до круга остаток (Allow) — 0 байт и уступка *)
			p.gate := TRUE; p.held := FALSE;
			IF p.incr THEN p.rr := TRUE; p.Write(x, beg, len, written); p.rr := FALSE
			ELSE p.Write(x, beg, len, written) END;
			p.gate := FALSE;
			IF (p.incr & p.sliced OR p.held) & ~p.dead THEN
				IF s.inData THEN s.yield := TRUE ELSE Services.DoLater(s.kick, Services.now) END
			END
		END
	END WriteBytes;

	(* --- запрос: из заголовков HTTP/2 в текст HTTP/1.1 --------------------------------------------------- *)

	PROCEDURE Synth (p: Pipe; VAR f: WebHpack.Fields; OUT status: INTEGER): BOOLEAN;
		(* Проверка заголовков запроса (RFC 9113, 8.2–8.3) и запись запроса HTTP/1.1 в p.hd.
			FALSE: status = 0 — ошибка протокола (сбросить поток), 431 — список слишком велик. *)
		VAR i, im, isch, ip, ia, ih, ipr, nb, nl, vb, vl, k, total, pos, ncookie: INTEGER; seenRegular, ok, tun, wtp: BOOLEAN;
			b: Buf; cl, lv: LONGINT;
	BEGIN
		status := 0;
		im := -1; isch := -1; ip := -1; ia := -1; ih := -1; ipr := -1; seenRegular := FALSE; total := 0; ncookie := 0; p.clWant := -1;
		FOR i := 0 TO f.n - 1 DO
			nb := f.nb[i]; nl := f.nl[i]; vb := f.vb[i]; vl := f.vl[i];
			INC(total, nl + vl + 32);
			IF nl = 0 THEN RETURN FALSE END;
			FOR k := 0 TO vl - 1 DO
				IF (f.buf[vb + k] = 0) OR (f.buf[vb + k] = 10) OR (f.buf[vb + k] = 13) THEN RETURN FALSE END
			END;
			IF f.buf[nb] = 58 THEN
				IF seenRegular THEN RETURN FALSE END;
				IF Is(f.buf^, nb, nl, ":method") THEN IF im >= 0 THEN RETURN FALSE END; im := i
				ELSIF Is(f.buf^, nb, nl, ":scheme") THEN IF isch >= 0 THEN RETURN FALSE END; isch := i
				ELSIF Is(f.buf^, nb, nl, ":path") THEN IF ip >= 0 THEN RETURN FALSE END; ip := i
				ELSIF Is(f.buf^, nb, nl, ":authority") THEN IF ia >= 0 THEN RETURN FALSE END; ia := i
				ELSIF Is(f.buf^, nb, nl, ":protocol") THEN IF ipr >= 0 THEN RETURN FALSE END; ipr := i
				ELSE RETURN FALSE END
			ELSE
				seenRegular := TRUE;
				FOR k := 0 TO nl - 1 DO
					IF ~IsTchar(f.buf[nb + k] MOD 256) OR ((f.buf[nb + k] >= 65) & (f.buf[nb + k] <= 90)) THEN RETURN FALSE END
				END;
				IF Is(f.buf^, nb, nl, "connection") OR Is(f.buf^, nb, nl, "keep-alive")
						OR Is(f.buf^, nb, nl, "proxy-connection") OR Is(f.buf^, nb, nl, "transfer-encoding")
						OR Is(f.buf^, nb, nl, "upgrade") THEN RETURN FALSE END;
				IF Is(f.buf^, nb, nl, "te") & ~Is(f.buf^, vb, vl, "trailers") THEN RETURN FALSE END;
				IF Is(f.buf^, nb, nl, "content-length") THEN
					IF ~ParseUInt(f.buf^, vb, vl, cl) OR (cl > 1000000000) THEN RETURN FALSE END;
					IF (p.clWant >= 0) & (p.clWant # cl) THEN RETURN FALSE END;
					p.clWant := SHORT(cl)
				ELSIF Is(f.buf^, nb, nl, "priority") THEN
					IF ~ParsePriority(f.buf^, vb, vl, p.urg, p.incr) THEN p.urg := urgDefault; p.incr := FALSE END
				ELSIF Is(f.buf^, nb, nl, "host") THEN IF ih < 0 THEN ih := i END
				ELSIF Is(f.buf^, nb, nl, "cookie") THEN INC(ncookie) END
			END
		END;
		IF (im < 0) OR (isch < 0) OR (ip < 0) THEN RETURN FALSE END;
		IF (f.nl[im] = 0) OR (f.vl[ip] = 0) OR (f.vl[isch] = 0) THEN RETURN FALSE END;
		tun := Is(f.buf^, f.vb[im], f.vl[im], "CONNECT");
		IF tun THEN
			(* расширенный CONNECT (RFC 8441): только с :protocol; обычный CONNECT (туннель TCP) не поддержан *)
			IF (ipr < 0) OR (f.vl[ipr] = 0) OR (p.clWant >= 0) THEN RETURN FALSE END
		ELSIF ipr >= 0 THEN RETURN FALSE END;
		FOR k := 0 TO f.vl[im] - 1 DO IF ~IsTchar(f.buf[f.vb[im] + k] MOD 256) THEN RETURN FALSE END END;
		IF (f.buf[f.vb[ip]] # 47) & ~Is(f.buf^, f.vb[ip], f.vl[ip], "*") THEN RETURN FALSE END;
		FOR k := 0 TO f.vl[ip] - 1 DO
			IF (f.buf[f.vb[ip] + k] MOD 256 <= 32) OR (f.buf[f.vb[ip] + k] = 127) THEN RETURN FALSE END
		END;
		IF ia >= 0 THEN
			FOR k := 0 TO f.vl[ia] - 1 DO
				IF (f.buf[f.vb[ia] + k] MOD 256 <= 32) OR (f.buf[f.vb[ia] + k] = 127) THEN RETURN FALSE END
			END
		END;
		IF total > hdrList THEN status := 431; RETURN FALSE END;
		IF tun & ~Is(f.buf^, f.vb[ipr], f.vl[ipr], "websocket") & ~Is(f.buf^, f.vb[ipr], f.vl[ipr], "webtransport") THEN
			status := 501; RETURN FALSE
		END;
		wtp := tun & Is(f.buf^, f.vb[ipr], f.vl[ipr], "webtransport");
		p.tunnel := tun;
		p.isHead := Is(f.buf^, f.vb[im], f.vl[im], "HEAD");
		p.needCl := Is(f.buf^, f.vb[im], f.vl[im], "POST") OR Is(f.buf^, f.vb[im], f.vl[im], "PUT")
			OR Is(f.buf^, f.vb[im], f.vl[im], "PATCH");
		(* запрос HTTP/1.1 *)
		NEW(b, total + f.vl[im] + f.vl[ip] + 256);
		pos := 0;
		IF tun THEN ok := WebHttp.Put(b^, pos, "GET") ELSE ok := WebHttp.PutBytes(b^, pos, f.buf^, f.vb[im], f.vl[im]) END;
		ok := ok & WebHttp.Put(b^, pos, " ")
			& WebHttp.PutBytes(b^, pos, f.buf^, f.vb[ip], f.vl[ip]) & WebHttp.Put(b^, pos, " HTTP/1.1")
			& WebHttp.PutCrlf(b^, pos) & WebHttp.Put(b^, pos, "host: ");
		IF ia >= 0 THEN ok := ok & WebHttp.PutBytes(b^, pos, f.buf^, f.vb[ia], f.vl[ia])
		ELSIF ih >= 0 THEN ok := ok & WebHttp.PutBytes(b^, pos, f.buf^, f.vb[ih], f.vl[ih])
		ELSE ok := ok & WebHttp.Put(b^, pos, "-") END;
		ok := ok & WebHttp.PutCrlf(b^, pos);
		FOR i := 0 TO f.n - 1 DO
			nb := f.nb[i]; nl := f.nl[i];
			IF (f.buf[nb] # 58) & ~Is(f.buf^, nb, nl, "host") & ~Is(f.buf^, nb, nl, "cookie")
					& ~Is(f.buf^, nb, nl, "content-length") & ~Is(f.buf^, nb, nl, "expect")
					& ~(tun & Is(f.buf^, nb, nl, "sec-websocket-key")) & ~Is(f.buf^, nb, nl, "h2-wt-settings") THEN
				ok := ok & WebHttp.PutBytes(b^, pos, f.buf^, nb, nl) & WebHttp.Put(b^, pos, ": ")
					& WebHttp.PutBytes(b^, pos, f.buf^, f.vb[i], f.vl[i]) & WebHttp.PutCrlf(b^, pos)
			END
		END;
		IF ncookie > 0 THEN
			(* крошки cookie склеиваются через «; » (RFC 9113, 8.2.3) *)
			ok := ok & WebHttp.Put(b^, pos, "cookie: ");
			k := 0;
			FOR i := 0 TO f.n - 1 DO
				IF Is(f.buf^, f.nb[i], f.nl[i], "cookie") THEN
					IF k > 0 THEN ok := ok & WebHttp.Put(b^, pos, "; ") END;
					ok := ok & WebHttp.PutBytes(b^, pos, f.buf^, f.vb[i], f.vl[i]);
					INC(k)
				END
			END;
			ok := ok & WebHttp.PutCrlf(b^, pos)
		END;
		IF wtp THEN
			(* WebTransport (draft-ietf-webtrans-http2): токен Upgrade и параметры SETTINGS клиента для сессии — служебное поле
				h2-wt-settings (одноимённое поле клиента выше отброшено) *)
			ok := ok & WebHttp.Put(b^, pos, "upgrade: webtransport") & WebHttp.PutCrlf(b^, pos)
				& WebHttp.Put(b^, pos, "connection: Upgrade") & WebHttp.PutCrlf(b^, pos)
				& WebHttp.Put(b^, pos, "h2-wt-settings: ");
			FOR i := 1 TO 6 DO
				IF i > 1 THEN ok := ok & WebHttp.Put(b^, pos, ",") END;
				lv := p.sess.pwt[i]; IF lv > 2147483647 THEN lv := 2147483647 END;
				ok := ok & WebHttp.PutInt(b^, pos, SHORT(lv))
			END;
			ok := ok & WebHttp.PutCrlf(b^, pos)
		ELSIF tun THEN
			(* рукопожатие HTTP/1.1 для WebWsServer; ключ постоянный: по h2 он ничего не защищает, принятие в ответ не идёт *)
			ok := ok & WebHttp.Put(b^, pos, "upgrade: websocket") & WebHttp.PutCrlf(b^, pos)
				& WebHttp.Put(b^, pos, "connection: Upgrade") & WebHttp.PutCrlf(b^, pos)
				& WebHttp.Put(b^, pos, "sec-websocket-key: dGhlIHNhbXBsZSBub25jZQ==") & WebHttp.PutCrlf(b^, pos)
		ELSE
			ok := ok & WebHttp.Put(b^, pos, "connection: close") & WebHttp.PutCrlf(b^, pos)
		END;
		IF ~ok THEN status := 431; RETURN FALSE END;
		p.hd := b; p.hdLen := pos; p.hdPos := 0;
		RETURN TRUE
	END Synth;

	PROCEDURE (s: Session) Run (p: Pipe), NEW;
		(* запрос потока собран: виртуальное соединение гонит его через обработчик *)
		VAR vc: WebServer.Conn; before, k: INTEGER;
	BEGIN
		vc := s.srv.NewVirtual(p);
		vc.MarkEarly(s.conn.EarlyData());	(* запрос по ранним данным TLS 1.3 остаётся «ранним» и на потоке h2 *)
		p.vc := vc;
		IF p.rtr # NIL THEN vc.SetRequestTrailers(p.rtr^, p.rtrLen) END;
		k := 0;
		REPEAT
			before := p.Unread();
			vc.Pump;
			INC(k)
		UNTIL p.dead OR (p.Unread() = 0) OR (p.Unread() = before) OR (k > 100000)
	END Run;

	PROCEDURE (s: Session) Feed (p: Pipe), NEW;
		(* потоковый запрос: виртуальное соединение читает всё, что накопилось в Pipe *)
		VAR before, k: INTEGER;
	BEGIN
		k := 0;
		REPEAT
			before := p.Unread();
			IF ~p.dead & (p.vc # NIL) THEN p.vc.Pump END;
			INC(k)
		UNTIL p.dead OR (p.vc = NIL) OR (p.Unread() = 0) OR (p.Unread() = before) OR (k > 100000)
	END Feed;

	PROCEDURE (s: Session) Room (p: Pipe; n: INTEGER), NEW;
		(* в p.body — место для ещё n байт; непрочитанное сдвигается в начало *)
		VAR k: INTEGER; nb: Buf;
	BEGIN
		IF (p.body # NIL) & (p.bodyPos > 0) THEN
			k := p.bodyLen - p.bodyPos;
			IF k > 0 THEN S.MOVE(S.ADR(p.body[p.bodyPos]), S.ADR(p.body[0]), k) END;
			p.bodyLen := k; p.bodyPos := 0
		END;
		IF p.body = NIL THEN NEW(p.body, 4096 + n)
		ELSIF p.bodyLen + n > LEN(p.body^) THEN
			k := LEN(p.body^) * 2; IF k < p.bodyLen + n THEN k := p.bodyLen + n END;
			NEW(nb, k); IF p.bodyLen > 0 THEN S.MOVE(S.ADR(p.body[0]), S.ADR(nb[0]), p.bodyLen) END; p.body := nb
		END
	END Room;

	PROCEDURE (s: Session) StreamData (p: Pipe; flags, p0, dl, len: INTEGER), NEW;
		(* DATA потокового запроса: в соединение — как есть (длина известна) или куском chunked; окно потока вернётся, когда
		   соединение всё прочитает. Кончился поток или нет — решает Complete. *)
		VAR ok: BOOLEAN;
	BEGIN
		IF (p.clWant >= 0) & (p.got + dl > p.clWant) THEN s.StreamError(p.id, eProto); RETURN END;
		IF len > dl THEN s.Credit(p, len - dl) END;		(* отступ не читается — окно возвращается сразу *)
		IF dl > 0 THEN
			s.Room(p, dl + 24);
			IF p.chunkIn THEN ok := WebHttp.PutHex(p.body^, p.bodyLen, dl) & WebHttp.PutCrlf(p.body^, p.bodyLen) END;
			S.MOVE(S.ADR(s.fb[p0]), S.ADR(p.body[p.bodyLen]), dl); INC(p.bodyLen, dl);
			IF p.chunkIn THEN ok := WebHttp.PutCrlf(p.body^, p.bodyLen) END;
			INC(p.got, dl); INC(p.owed, dl)
		END;
		IF flags DIV flEnd MOD 2 = 1 THEN s.Complete(p) ELSE s.Feed(p) END
	END StreamData;

	PROCEDURE (s: Session) CompleteStream (p: Pipe), NEW;
		(* конец потокового запроса: длина сошлась (иначе ошибка потока), у chunked — нулевой кусок; заключительные поля
		   запроса — обработчику; соединение дочитывает и вызывает Serve *)
		VAR ok: BOOLEAN;
	BEGIN
		IF (p.clWant >= 0) & (p.clWant # p.got) THEN s.StreamError(p.id, eProto); RETURN END;
		IF p.chunkIn THEN
			s.Room(p, 8);
			ok := WebHttp.Put(p.body^, p.bodyLen, "0") & WebHttp.PutCrlf(p.body^, p.bodyLen) & WebHttp.PutCrlf(p.body^, p.bodyLen)
		END;
		IF (p.rtr # NIL) & (p.vc # NIL) THEN p.vc.SetRequestTrailers(p.rtr^, p.rtrLen) END;
		s.Feed(p)
	END CompleteStream;

	PROCEDURE (s: Session) Complete (p: Pipe), NEW;
		(* получен END_STREAM запроса *)
		VAR pos: INTEGER; ok: BOOLEAN;
	BEGIN
		p.state := stRemoteClosed;
		IF p.stream THEN s.CompleteStream(p); RETURN END;
		IF (p.clWant >= 0) & (p.clWant # p.bodyLen) THEN s.StreamError(p.id, eProto); RETURN END;
		pos := 0;
		IF (p.bodyLen > 0) OR p.needCl THEN
			ok := WebHttp.Put(p.cl, pos, "content-length: ") & WebHttp.PutInt(p.cl, pos, p.bodyLen)
				& WebHttp.PutCrlf(p.cl, pos)
		END;
		ok := WebHttp.PutCrlf(p.cl, pos);
		p.clLen := pos; p.clPos := 0;
		s.Run(p)
	END Complete;

	(* --- блок заголовков --------------------------------------------------------------------------- *)

	PROCEDURE (s: Session) TryStream (p: Pipe), NEW;
		(* запрос с телом, которое ещё придёт: спросить у маршрута, принимает ли он тело потоком (Handler.BodyLimit > 0, ADR 0133).
		   Да — виртуальное соединение сразу, с длиной тела из запроса или chunked; нет — тело соберётся целиком, как прежде. *)
		VAR pos: INTEGER; ok: BOOLEAN;
	BEGIN
		pos := 0;
		IF p.clWant > 0 THEN
			ok := WebHttp.Put(p.cl, pos, "content-length: ") & WebHttp.PutInt(p.cl, pos, p.clWant) & WebHttp.PutCrlf(p.cl, pos)
		ELSE
			ok := WebHttp.Put(p.cl, pos, "transfer-encoding: chunked") & WebHttp.PutCrlf(p.cl, pos)
		END;
		ok := ok & WebHttp.PutCrlf(p.cl, pos);
		IF ~ok THEN RETURN END;
		IF s.srv.BodyLimitFor(p.hd^, p.hdLen, p.cl, pos) > 0 THEN
			p.stream := TRUE; p.chunkIn := p.clWant < 0; p.clLen := pos; p.clPos := 0;
			s.Run(p)
		END
	END TryStream;

	PROCEDURE (s: Session) TakePrio (p: Pipe), NEW;
		(* PRIORITY_UPDATE, пришедший до открытия потока p, вступает в силу (он новее поля priority запроса); записи для
		   потоков с меньшими номерами уже не понадобятся *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxPendPrio - 1 DO
			IF s.pp[i].id # 0 THEN
				IF s.pp[i].id = p.id THEN p.urg := s.pp[i].urg; p.incr := s.pp[i].incr; s.pp[i].id := 0
				ELSIF s.pp[i].id < p.id THEN s.pp[i].id := 0 END
			END
		END
	END TakePrio;

	PROCEDURE (s: Session) RememberPrio (id, urg: INTEGER; incr: BOOLEAN), NEW;
		(* PRIORITY_UPDATE для потока, которого ещё нет (RFC 9218, 7.1: сервер может запомнить): до maxPendPrio записей, при
		   нехватке места вытесняется самая давняя *)
		VAR i, slot: INTEGER;
	BEGIN
		slot := -1;
		FOR i := 0 TO maxPendPrio - 1 DO
			IF s.pp[i].id = id THEN slot := i; i := maxPendPrio
			ELSIF (s.pp[i].id = 0) & (slot < 0) THEN slot := i END
		END;
		IF slot < 0 THEN slot := s.ppNext; s.ppNext := (s.ppNext + 1) MOD maxPendPrio END;
		s.pp[slot].id := id; s.pp[slot].urg := urg; s.pp[slot].incr := incr
	END RememberPrio;

	PROCEDURE (s: Session) Open (sid: INTEGER; endStream: BOOLEAN), NEW;
		(* новый поток по декодированным заголовкам fields *)
		VAR p: Pipe; status: INTEGER;
	BEGIN
		s.lastId := sid;
		IF s.gone OR (s.nstreams >= maxStreams) THEN s.SendRst(sid, eRefused); RETURN END;
		NEW(p); p.sess := s; p.id := sid; p.state := stOpen; p.phase := pHead; p.slice := quantum;
		p.sendWin := s.peerInit; p.recvWin := 65535; p.urg := urgDefault;
			IF ~Synth(p, fields, status) THEN
			IF status # 0 THEN s.QuickReply(sid, status); s.SendRst(sid, eNone) ELSE s.SendRst(sid, eProto) END;
			RETURN
		END;
		IF p.tunnel & endStream THEN s.SendRst(sid, eProto); RETURN END;	(* туннель открывается без END_STREAM *)
		s.TakePrio(p);
		s.streams[s.nstreams] := p; INC(s.nstreams);
		s.conn.Idle(FALSE);
		IF p.tunnel THEN
			(* рукопожатие без тела: запрос целый сразу, тело потока дальше — байты туннеля *)
			p.cl[0] := 13; p.cl[1] := 10; p.clLen := 2; p.clPos := 0;
			s.Run(p)
		ELSIF endStream THEN s.Complete(p)
		ELSIF p.clWant # 0 THEN s.TryStream(p) END		(* тело ещё придёт: идёт ли оно потоком в обработчик? *)
	END Open;

	PROCEDURE NoTrailer (IN b: ARRAY OF BYTE; nb, nl: INTEGER): BOOLEAN;
		(* поле, которому нельзя быть заключительным (RFC 9110, 6.5.1: длина, адрес, управление запросом, учётные данные,
		   тип и кодирование содержимого): молча отбрасывается *)
	BEGIN
		RETURN Is(b, nb, nl, "content-length") OR Is(b, nb, nl, "content-type") OR Is(b, nb, nl, "content-encoding")
			OR Is(b, nb, nl, "content-range") OR Is(b, nb, nl, "host") OR Is(b, nb, nl, "authorization")
			OR Is(b, nb, nl, "proxy-authorization") OR Is(b, nb, nl, "cookie") OR Is(b, nb, nl, "set-cookie")
			OR Is(b, nb, nl, "cache-control") OR Is(b, nb, nl, "expect") OR Is(b, nb, nl, "range") OR Is(b, nb, nl, "max-forwards")
			OR Is(b, nb, nl, "te") OR Is(b, nb, nl, "trailer") OR Is(b, nb, nl, "if-match") OR Is(b, nb, nl, "if-none-match")
			OR Is(b, nb, nl, "if-modified-since") OR Is(b, nb, nl, "if-unmodified-since") OR Is(b, nb, nl, "if-range")
			OR Is(b, nb, nl, "priority")
	END NoTrailer;

	PROCEDURE (s: Session) Trailers (p: Pipe), NEW;
		(* заключительные поля запроса (HEADERS с END_STREAM после тела) в fields: проверка (RFC 9113, 8.1, 8.2.1) и сохранение
		   «имя: значение» CRLF в p.rtr для обработчика (Conn.RequestTrailer); запрос после этого собран целиком *)
		VAR i, k, nb, nl, vb, vl, total, pos: INTEGER;
	BEGIN
		total := 0;
		FOR i := 0 TO fields.n - 1 DO
			nb := fields.nb[i]; nl := fields.nl[i]; vb := fields.vb[i]; vl := fields.vl[i];
			INC(total, nl + vl + 32);
			IF (nl = 0) OR (fields.buf[nb] = 58) THEN s.StreamError(p.id, eProto); RETURN END;	(* пусто или псевдозаголовок *)
			FOR k := 0 TO nl - 1 DO
				IF ~IsTchar(fields.buf[nb + k] MOD 256) OR ((fields.buf[nb + k] >= 65) & (fields.buf[nb + k] <= 90)) THEN
					s.StreamError(p.id, eProto); RETURN
				END
			END;
			FOR k := 0 TO vl - 1 DO
				IF (fields.buf[vb + k] = 0) OR (fields.buf[vb + k] = 10) OR (fields.buf[vb + k] = 13) THEN
					s.StreamError(p.id, eProto); RETURN
				END
			END;
			IF Is(fields.buf^, nb, nl, "connection") OR Is(fields.buf^, nb, nl, "keep-alive")
					OR Is(fields.buf^, nb, nl, "proxy-connection") OR Is(fields.buf^, nb, nl, "transfer-encoding")
					OR Is(fields.buf^, nb, nl, "upgrade") THEN
				s.StreamError(p.id, eProto); RETURN
			END
		END;
		IF total > hdrList THEN s.QuickReply(p.id, 431); s.SendRst(p.id, eNone); s.Drop(p); RETURN END;
		total := 0;
		FOR i := 0 TO fields.n - 1 DO
			IF ~NoTrailer(fields.buf^, fields.nb[i], fields.nl[i]) THEN INC(total, fields.nl[i] + fields.vl[i] + 4) END
		END;
		IF total > 0 THEN
			NEW(p.rtr, total); pos := 0;
			FOR i := 0 TO fields.n - 1 DO
				nb := fields.nb[i]; nl := fields.nl[i]; vb := fields.vb[i]; vl := fields.vl[i];
				IF ~NoTrailer(fields.buf^, nb, nl) THEN
					S.MOVE(S.ADR(fields.buf[nb]), S.ADR(p.rtr[pos]), nl); INC(pos, nl);
					p.rtr[pos] := 58; p.rtr[pos + 1] := 32; INC(pos, 2);
					IF vl > 0 THEN S.MOVE(S.ADR(fields.buf[vb]), S.ADR(p.rtr[pos]), vl); INC(pos, vl) END;
					p.rtr[pos] := 13; p.rtr[pos + 1] := 10; INC(pos, 2)
				END
			END;
			p.rtrLen := pos
		END;
		s.Complete(p)
	END Trailers;

	PROCEDURE (s: Session) BlockDone, NEW;
		VAR sid, res: INTEGER; p: Pipe; endStream: BOOLEAN;
	BEGIN
		sid := s.hbStream; endStream := ODD(s.hbFlags); s.hbStream := 0;
		fields.Clear;
		res := s.dec.Decode(s.hb^, 0, s.hbLen, fields);
		IF res # WebHpack.ok THEN s.ConnError(eCompression); RETURN END;
		p := s.Find(sid);
		IF p # NIL THEN
			(* заключительные поля (trailers): только с END_STREAM, у туннеля их нет *)
			IF p.tunnel OR (p.state # stOpen) OR ~endStream THEN s.StreamError(sid, eProto) ELSE s.Trailers(p) END
		ELSIF sid <= s.lastId THEN
			s.ConnError(eStreamClosed)
		ELSE
			s.Open(sid, endStream)
		END
	END BlockDone;

	(* --- обработка кадров ----------------------------------------------------------------------------- *)

	PROCEDURE Before (a, b: Pipe): BOOLEAN;
		(* a обслуживается раньше b: ниже срочность, затем неинкрементальный, затем меньший номер потока *)
	BEGIN
		IF a.urg # b.urg THEN RETURN a.urg < b.urg END;
		IF a.incr # b.incr THEN RETURN ~a.incr END;
		RETURN a.id < b.id
	END Before;

	PROCEDURE (s: Session) Ahead (p: Pipe): BOOLEAN, NEW;
		(* ждёт ли поток, который обслуживается раньше p (Before): тогда p, пишущий сразу, уступает до круга (ждущий только
		   своего окна потока в круге не пишет, и p продолжает там же). Инкрементальные одной срочности не уступают друг другу целиком — делят окно кусками. *)
		VAR i: INTEGER; q: Pipe;
	BEGIN
		FOR i := 0 TO s.nstreams - 1 DO
			q := s.streams[i];
			IF (q # p) & q.blocked & ~q.dead & (q.vc # NIL) & Before(q, p)
				& ~(q.incr & p.incr & (q.urg = p.urg)) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Ahead;

	PROCEDURE (s: Session) WakeGroup (IN list: ARRAY OF Pipe; i, j: INTEGER), NEW;
		(* ждавшие потоки одной срочности list[i, j): неинкрементальные по очереди, каждый до упора; инкрементальные по
		   кругу, за круг каждый не больше quantum (RFC 9218, 4.2), пока есть окна и место в очереди вывода *)
		VAR k: INTEGER; p: Pipe; again: BOOLEAN;
	BEGIN
		FOR k := i TO j - 1 DO
			p := list[k];
			IF ~p.incr & ~p.dead & (p.vc # NIL) & ~s.dying THEN p.vc.Pump
			ELSIF p.incr THEN p.sliced := TRUE END
		END;
		REPEAT
			again := FALSE;
			FOR k := i TO j - 1 DO
				p := list[k];
				IF p.incr & p.sliced & ~p.dead & (p.vc # NIL) & ~s.dying & (s.sendWin > 0) & (s.conn.Pending() <= outHigh) THEN
					p.sliced := FALSE; p.rr := TRUE; p.slice := quantum;
					p.vc.Pump;
					p.rr := FALSE;
					IF p.sliced THEN again := TRUE END
				END
			END
		UNTIL ~again
	END WakeGroup;

	PROCEDURE (s: Session) Wake, NEW;
		(* окно или очередь освободились: продвинуть ждавшие потоки по срочности; в одной срочности — по кругу *)
		VAR i, j, n: INTEGER; p: Pipe; list: ARRAY maxStreams OF Pipe;
	BEGIN
		IF s.waking THEN RETURN END;
		s.yield := FALSE;
		n := 0;
		FOR i := 0 TO s.nstreams - 1 DO
			p := s.streams[i];
			IF p.blocked THEN
				p.blocked := FALSE;
				(* вставкой по приоритету (RFC 9218): срочность, неинкрементальные раньше инкрементальных, номер потока *)
				j := n;
				WHILE (j > 0) & Before(p, list[j - 1]) DO list[j] := list[j - 1]; DEC(j) END;
				list[j] := p; INC(n)
			END
		END;
		i := 0;
		WHILE i < n DO
			j := i;
			WHILE (j < n) & (list[j].urg = list[i].urg) DO INC(j) END;
			s.waking := TRUE; s.WakeGroup(list, i, j); s.waking := FALSE;
			i := j
		END
	END Wake;

	PROCEDURE (k: Kick) Do;
		(* круг для уступивших вне разбора кадров *)
		VAR s: Session;
	BEGIN
		s := k.s(Session);
		IF ~s.dying THEN s.Wake END
	END Do;

	PROCEDURE (s: Session) OnData (flags, sid, len: INTEGER), NEW;
		VAR pad, p0, dl, k: INTEGER; p: Pipe; nb: Buf;
	BEGIN
		IF sid = 0 THEN s.ConnError(eProto); RETURN END;
		p0 := 9; dl := len; pad := 0;
		IF flags DIV flPadded MOD 2 = 1 THEN
			IF len < 1 THEN s.ConnError(eFrameSize); RETURN END;
			pad := s.fb[9] MOD 256; p0 := 10; dl := len - 1;
			IF pad > dl THEN s.ConnError(eProto); RETURN END;
			dl := dl - pad
		END;
		(* окно соединения занимает весь кадр, с отступом *)
		DEC(s.recvWin, len);
		IF s.recvWin < 0 THEN s.ConnError(eFlow); RETURN END;
		INC(s.recvPend, len);
		IF s.recvPend >= 16384 THEN
			s.SendWindow(0, s.recvPend); INC(s.recvWin, s.recvPend); s.recvPend := 0
		END;
		p := s.Find(sid);
		IF p = NIL THEN
			IF sid > s.lastId THEN s.ConnError(eProto)
			ELSIF ~s.WasReset(sid) THEN s.SendRst(sid, eStreamClosed) END;	(* после нашего сброса — молча, RST уже у клиента *)
			RETURN
		END;
		IF p.state # stOpen THEN s.StreamError(sid, eStreamClosed); RETURN END;
		DEC(p.recvWin, len);
		IF p.recvWin < 0 THEN s.StreamError(sid, eFlow); RETURN END;
		IF p.stream THEN s.StreamData(p, flags, p0, dl, len); RETURN END;
		IF dl > 0 THEN
			IF ~p.tunnel & (p.bodyLen + dl > s.srv.maxBody) THEN
				s.QuickReply(sid, 413); s.SendRst(sid, eNone); s.Drop(p); RETURN
			END;
			IF p.tunnel & (p.bodyPos > 0) & (p.body # NIL) THEN
				(* туннель: непрочитанное — в начало буфера; число непрочитанных байт ограничено окном потока *)
				k := p.bodyLen - p.bodyPos;
				IF k > 0 THEN S.MOVE(S.ADR(p.body[p.bodyPos]), S.ADR(p.body[0]), k) END;
				p.bodyLen := k; p.bodyPos := 0
			END;
			IF p.body = NIL THEN
				k := 4096; IF (p.clWant > k) & (p.clWant <= s.srv.maxBody) THEN k := p.clWant END;
				IF k < dl THEN k := dl END;
				NEW(p.body, k)
			ELSIF p.bodyLen + dl > LEN(p.body^) THEN
				k := LEN(p.body^) * 2; IF k < p.bodyLen + dl THEN k := p.bodyLen + dl END;
				NEW(nb, k); S.MOVE(S.ADR(p.body[0]), S.ADR(nb[0]), p.bodyLen); p.body := nb
			END;
			S.MOVE(S.ADR(s.fb[p0]), S.ADR(p.body[p.bodyLen]), dl);
			INC(p.bodyLen, dl)
		END;
		IF p.tunnel THEN
			(* байты туннеля сразу сессии WebSocket; конец потока клиента — закрытие туннеля *)
			IF (dl > 0) & ~p.dead & (p.vc # NIL) THEN p.vc.Pump END;
			IF flags DIV flEnd MOD 2 = 1 THEN
				p.state := stRemoteClosed;
				IF ~p.dead & (p.vc # NIL) THEN p.vc.Close END
			ELSIF ~p.dead THEN
							(* окно потока возвращает чтение туннеля (ReadBytes); отступ в кадре не читается — его возвращаем сразу *)
							IF len > dl THEN s.Credit(p, len - dl) END
						END
		ELSIF flags DIV flEnd MOD 2 = 1 THEN
			s.Complete(p)
		ELSE
			INC(p.recvPend, len);
			IF p.recvPend >= 16384 THEN
				s.SendWindow(sid, p.recvPend); INC(p.recvWin, p.recvPend); p.recvPend := 0
			END
		END
	END OnData;

	PROCEDURE (s: Session) OnHeaders (flags, sid, len: INTEGER), NEW;
		VAR pad, p0, e: INTEGER;
	BEGIN
		IF (sid = 0) OR ~ODD(sid) THEN s.ConnError(eProto); RETURN END;
		p0 := 9; e := 9 + len; pad := 0;
		IF flags DIV flPadded MOD 2 = 1 THEN
			IF len < 1 THEN s.ConnError(eFrameSize); RETURN END;
			pad := s.fb[9] MOD 256; INC(p0)
		END;
		IF flags DIV flPrio MOD 2 = 1 THEN INC(p0, 5) END;
		IF p0 + pad > e THEN s.ConnError(eProto); RETURN END;
		s.hbStream := sid; s.hbFlags := flags; s.hbLen := 0;
		IF e - pad - p0 > LEN(s.hb^) THEN s.ConnError(eCalm); RETURN END;
		S.MOVE(S.ADR(s.fb[p0]), S.ADR(s.hb[0]), e - pad - p0);
		s.hbLen := e - pad - p0;
		IF flags DIV flEndHdr MOD 2 = 1 THEN s.BlockDone END
	END OnHeaders;

	PROCEDURE (s: Session) OnCont (flags, sid, len: INTEGER), NEW;
	BEGIN
		IF (s.hbStream = 0) OR (sid # s.hbStream) THEN s.ConnError(eProto); RETURN END;
		IF s.hbLen + len > LEN(s.hb^) THEN s.ConnError(eCalm); RETURN END;
		S.MOVE(S.ADR(s.fb[9]), S.ADR(s.hb[s.hbLen]), len);
		INC(s.hbLen, len);
		IF flags DIV flEndHdr MOD 2 = 1 THEN s.BlockDone END
	END OnCont;

	PROCEDURE (s: Session) Apply (IN b: ARRAY OF BYTE; beg, len: INTEGER): INTEGER, NEW;
		(* параметры клиента b[beg, beg+len), кратно 6; результат — код ошибки соединения (eNone — принято) *)
		VAR i, id, v, k: INTEGER; delta: LONGINT; p: Pipe;
	BEGIN
		FOR i := 0 TO len DIV 6 - 1 DO
			k := beg + 6 * i;
			id := (b[k] MOD 256) * 256 + b[k + 1] MOD 256;
			v := (((b[k + 2] MOD 256) * 256 + b[k + 3] MOD 256) * 256 + b[k + 4] MOD 256) * 256 + b[k + 5] MOD 256;
			IF id = 1 THEN
							s.enc.SetPeerLimit(v)		(* больше 2^31-1 (v < 0) — не больше tableMax *)
						ELSIF id = 9 THEN
							IF (v < 0) OR (v > 1) THEN RETURN eProto END		(* SETTINGS_NO_RFC7540_PRIORITIES: только 0 и 1 (RFC 9218, 2.1) *)
						ELSIF id = 2 THEN
							IF (v < 0) OR (v > 1) THEN RETURN eProto END
			ELSIF id = 4 THEN
				IF v < 0 THEN RETURN eFlow END;	(* больше 2^31-1 *)
				delta := v - s.peerInit; s.peerInit := v;
				FOR k := 0 TO s.nstreams - 1 DO
					p := s.streams[k];
					p.sendWin := p.sendWin + delta;
					IF p.sendWin > winMax THEN RETURN eFlow END
				END;
				s.Wake
			ELSIF id = 5 THEN
				IF (v < 16384) OR (v > 16777215) THEN RETURN eProto END;
				IF v > frameMax THEN v := frameMax END;
				s.peerMax := v
			ELSIF (id >= 2B61H) & (id <= 2B66H) THEN
				IF v < 0 THEN s.pwt[id - 2B60H] := v + 4294967296 ELSE s.pwt[id - 2B60H] := v END
			END
		END;
		RETURN eNone
	END Apply;

	PROCEDURE (s: Session) OnSettings (flags, sid, len: INTEGER), NEW;
		VAR res: INTEGER;
	BEGIN
		IF sid # 0 THEN s.ConnError(eProto); RETURN END;
		IF flags DIV flAck MOD 2 = 1 THEN
			IF len # 0 THEN s.ConnError(eFrameSize); RETURN END;
			IF s.htabWait THEN s.dec.SetLimit(s.htab); s.htabWait := FALSE END;		(* ACK по порядку: Resettle ждёт прежнего *)
			RETURN
		END;
		IF len MOD 6 # 0 THEN s.ConnError(eFrameSize); RETURN END;
		res := s.Apply(s.fb, 9, len);
		IF res # eNone THEN s.ConnError(res); RETURN END;
		s.Send(tSettings, flAck, 0, 0)
	END OnSettings;

	PROCEDURE (s: Session) OnWindow (sid, len: INTEGER), NEW;
		VAR inc: INTEGER; p: Pipe;
	BEGIN
		IF len # 4 THEN s.ConnError(eFrameSize); RETURN END;
		inc := Get32(s.fb, 9);
		IF sid = 0 THEN
			IF inc = 0 THEN s.ConnError(eProto); RETURN END;
			s.sendWin := s.sendWin + inc;
			IF s.sendWin > winMax THEN s.ConnError(eFlow); RETURN END;
			s.Wake
		ELSE
			p := s.Find(sid);
			IF inc = 0 THEN s.StreamError(sid, eProto); RETURN END;
			IF p # NIL THEN
				p.sendWin := p.sendWin + inc;
				IF p.sendWin > winMax THEN s.StreamError(sid, eFlow); RETURN END;
				IF p.blocked & (p.vc # NIL) THEN p.blocked := FALSE; p.vc.Pump END
			ELSIF sid > s.lastId THEN s.ConnError(eProto) END
		END
	END OnWindow;

	PROCEDURE (s: Session) OnPriorityUpdate (sid, len: INTEGER), NEW;
		(* PRIORITY_UPDATE (RFC 9218, 7.1): поток 0; 4 байта — номер потока, дальше значение поля Priority. Поток, которого ещё нет
		   (клиентский номер больше всех открытых), запоминается и вступит в силу при его открытии; закончившийся поток и
		   неразбираемое значение игнорируются. *)
		VAR psid, u: INTEGER; incr: BOOLEAN; p: Pipe;
	BEGIN
		IF sid # 0 THEN s.ConnError(eProto); RETURN END;
		IF len < 4 THEN s.ConnError(eFrameSize); RETURN END;
		psid := Get32(s.fb, 9);
		IF psid = 0 THEN s.ConnError(eProto); RETURN END;
		p := s.Find(psid);
		IF ~ParsePriority(s.fb, 13, len - 4, u, incr) THEN RETURN END;
		IF p # NIL THEN p.urg := u; p.incr := incr
		ELSIF ODD(psid) & (psid > s.lastId) THEN s.RememberPrio(psid, u, incr) END	(* потока ещё нет: вступит в силу при открытии *)
	END OnPriorityUpdate;

	PROCEDURE (s: Session) IsDrainPing (IN b: ARRAY OF BYTE; beg: INTEGER): BOOLEAN, NEW;
		(* PING-ACK на наш PING фазы 1 закрытия *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 7 DO
			IF b[beg + i] # S.VAL(BYTE, drainByte + i) THEN RETURN FALSE END
		END;
		RETURN TRUE
	END IsDrainPing;

	PROCEDURE (s: Session) OnFrame, NEW;
		(* кадр целиком в fb *)
		VAR typ, flags, sid, len: INTEGER; p: Pipe;
	BEGIN
		len := ((s.fb[0] MOD 256) * 256 + s.fb[1] MOD 256) * 256 + s.fb[2] MOD 256;
		typ := s.fb[3] MOD 256; flags := s.fb[4] MOD 256; sid := Get32(s.fb, 5);
		IF (s.hbStream # 0) & (typ # tCont) THEN s.ConnError(eProto); RETURN END;
		IF (s.htab # headTable) & ~s.htabWait THEN s.Resettle END;
		CASE typ OF
			tData: s.OnData(flags, sid, len)
		| tHeaders: s.OnHeaders(flags, sid, len)
		| tPriority:
				IF sid = 0 THEN s.ConnError(eProto) ELSIF len # 5 THEN s.StreamError(sid, eFrameSize) END
		| tRst:
				IF sid = 0 THEN s.ConnError(eProto)
				ELSIF len # 4 THEN s.ConnError(eFrameSize)
				ELSE
					p := s.Find(sid);
					IF p # NIL THEN s.Drop(p)
					ELSIF sid > s.lastId THEN s.ConnError(eProto) END;
					INC(s.resets);
					IF s.resets > maxResets THEN s.ConnError(eCalm) END
				END
		| tSettings: s.OnSettings(flags, sid, len)
		| tPush: s.ConnError(eProto)
		| tPing:
				IF sid # 0 THEN s.ConnError(eProto)
				ELSIF len # 8 THEN s.ConnError(eFrameSize)
				ELSIF flags DIV flAck MOD 2 = 0 THEN
					S.MOVE(S.ADR(s.fb[9]), S.ADR(s.ob[9]), 8); s.Send(tPing, flAck, 0, 8)
				ELSIF s.draining & ~s.gone & s.IsDrainPing(s.fb, 9) THEN
					s.GoAway(eNone)		(* фаза 2: предупреждение дошло, итоговый GOAWAY с настоящим номером *)
				END
		| tGoaway:
				IF sid # 0 THEN s.ConnError(eProto)
				ELSIF len < 8 THEN s.ConnError(eFrameSize)
				ELSE
					s.gone := TRUE;
					IF s.nstreams = 0 THEN s.conn.CloseAfterFlush END
				END
		| tWindow: s.OnWindow(sid, len)
				| tCont: s.OnCont(flags, sid, len)
				| tPrioUpd: s.OnPriorityUpdate(sid, len)
		ELSE (* неизвестный тип: пропускаем *)
		END
	END OnFrame;

	PROCEDURE (s: Session) UpFail, NEW;
		(* неверное тело HTTP/1.1 при h2c потоком: до 101 — ответ 400 по HTTP/1.1, после — GOAWAY; соединение закрывается *)
		VAR pos: INTEGER; resp: ARRAY 100 OF BYTE;
	BEGIN
		IF s.upSent THEN s.ConnError(eProto); RETURN END;
		s.upSent := TRUE; s.dying := TRUE;
		WHILE s.nstreams > 0 DO s.Drop(s.streams[s.nstreams - 1]) END;
		pos := 0;
		IF WebHttp.Put(resp, pos, "HTTP/1.1 400 Bad Request" + 0DX + 0AX + "Connection: close" + 0DX + 0AX
			+ "Content-Length: 0" + 0DX + 0AX) & WebHttp.PutCrlf(resp, pos) THEN END;
		s.conn.PutRaw(resp, 0, pos);
		s.conn.CloseAfterFlush
	END UpFail;

	PROCEDURE (s: Session) UpBody (IN x: ARRAY OF BYTE; beg, len: INTEGER): INTEGER, NEW;
		(* h2c по Upgrade потоком: x[beg, beg + len) — байты тела HTTP/1.1 (RFC 7540, 3.2: тело целиком до кадров HTTP/2).
		   Разбор — тот же WebHttp.Body, что на сокете (длина или chunked); принятое идёт потоку 1, как DATA потокового запроса
		   (StreamData), конец тела — как END_STREAM. Буфер разбора — s.fb: кадров до приглашения нет. Поток 1 уже закончен
		   (ответ раньше конца тела) — тело дочитывается и отбрасывается. Неверное тело — соединение закрывается. Результат — сколько
		   байт x израсходовано. *)
		VAR k, out, used, res: INTEGER; p: Pipe; fl: INTEGER;
	BEGIN
		k := len; IF k > LEN(s.fb) THEN k := LEN(s.fb) END;
		S.MOVE(S.ADR(x[beg]), S.ADR(s.fb[0]), k);
		out := 0;
		s.up.Feed(s.fb, 0, k, out, used, res);
		IF res = WebHttp.error THEN s.upOn := FALSE; s.UpFail; RETURN len END;
		p := s.Find(1);
		fl := 0;
		IF res = WebHttp.done THEN
			s.upOn := FALSE; fl := flEnd;
			IF (p # NIL) & (s.up.trLen > 0) THEN
				NEW(p.rtr, s.up.trLen); S.MOVE(S.ADR(s.up.tr[0]), S.ADR(p.rtr[0]), s.up.trLen); p.rtrLen := s.up.trLen
			END
		END;
		IF (p # NIL) & p.stream THEN s.StreamData(p, fl, 0, out, out) END;
		RETURN used
	END UpBody;

	PROCEDURE (s: Session) Data* (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, len: INTEGER);
		VAR i, e, k, need, flen: INTEGER;
	BEGIN
		s.conn.Batch(TRUE); s.inData := TRUE;
		i := beg; e := beg + len;
		WHILE (i < e) & ~s.dying DO
			IF s.upOn THEN INC(i, s.UpBody(x, i, e - i))
			ELSIF s.preface > 0 THEN
				IF x[i] MOD 256 # ORD(pref[24 - s.preface]) THEN s.ConnError(eProto)
				ELSE DEC(s.preface); INC(i) END
			ELSE
				IF s.fbLen < 9 THEN need := 9 - s.fbLen ELSE
					flen := ((s.fb[0] MOD 256) * 256 + s.fb[1] MOD 256) * 256 + s.fb[2] MOD 256;
					need := 9 + flen - s.fbLen
				END;
				k := e - i; IF k > need THEN k := need END;
				IF k > 0 THEN S.MOVE(S.ADR(x[i]), S.ADR(s.fb[s.fbLen]), k); INC(s.fbLen, k); INC(i, k) END;
				IF s.fbLen >= 9 THEN
					flen := ((s.fb[0] MOD 256) * 256 + s.fb[1] MOD 256) * 256 + s.fb[2] MOD 256;
					IF flen > frameMax THEN s.ConnError(eFrameSize)
					ELSIF s.fbLen = 9 + flen THEN
						s.OnFrame; s.fbLen := 0
					END
				END
			END
		END;
		s.inData := FALSE;
		s.conn.Batch(FALSE)
	END Data;

	PROCEDURE (s: Session) Flushed* (c: WebServer.Conn);
		(* вывод ушёл в сокет: потоки, ждавшие очередь, продолжают *)
	BEGIN
		IF s.waitOut & (c.Pending() < outLow) OR s.yield & ~s.inData THEN s.waitOut := FALSE; s.Wake END
	END Flushed;

	PROCEDURE (s: Session) Closed* (c: WebServer.Conn);
		VAR h: Starter;
	BEGIN
		s.dying := TRUE; Services.RemoveAction(s.kick);
		h := s.starter;
		IF h # NIL THEN
			IF s.prevS # NIL THEN s.prevS.nextS := s.nextS ELSE h.head := s.nextS END;
			IF s.nextS # NIL THEN s.nextS.prevS := s.prevS END;
			s.nextS := NIL; s.prevS := NIL; s.starter := NIL
		END;
		WHILE s.nstreams > 0 DO s.Drop(s.streams[s.nstreams - 1]) END
	END Closed;

	PROCEDURE (s: Session) Warn, NEW;
		(* фаза 1 мягкого закрытия (RFC 9113, 6.8): GOAWAY с наибольшим номером потока (новые запросы ещё принимаются, те, что
		   клиент уже послал, не потеряются) и PING; когда придёт его ACK, предупреждение уже у клиента, и GoAway шлёт итоговый
		   номер. Ждём не дольше срока записи (Conn.Await). *)
		VAR i: INTEGER;
	BEGIN
		IF s.dying OR s.gone OR s.draining THEN RETURN END;
		Put32(s.ob, 9, 7FFFFFFFH); Put32(s.ob, 13, eNone);
		s.Send(tGoaway, 0, 0, 8);
		FOR i := 0 TO 7 DO s.ob[9 + i] := S.VAL(BYTE, drainByte + i) END;
		s.Send(tPing, 0, 0, 8);
		s.draining := TRUE;
		s.conn.Await
	END Warn;

	PROCEDURE (s: Session) GoAway (code: INTEGER), NEW;
		(* мягкое закрытие (RFC 9113, 6.8): новые потоки не принимаем, начатые доделываются, потом соединение закрывается *)
	BEGIN
		IF s.dying OR s.gone THEN RETURN END;
		Put32(s.ob, 9, s.lastId); Put32(s.ob, 13, code);
		s.Send(tGoaway, 0, 0, 8);
		s.gone := TRUE;
			IF s.nstreams = 0 THEN s.conn.CloseAfterFlush
			ELSIF s.draining THEN s.conn.Idle(FALSE) END		(* PING-ACK пришёл: срок ожидания снят, начатые потоки доделываются *)
		END GoAway;

	(* --- переход соединения на h2 -------------------------------------------------------------------------- *)

	PROCEDURE (h: Starter) NewSession (c: WebServer.Conn): Session, NEW;
		VAR s: Session;
	BEGIN
		IF ~fieldsReady THEN fields.Init(hbMax); fieldsReady := TRUE END;
		NEW(s); s.conn := c; s.srv := h.srv;
		s.preface := 24; s.peerInit := 65535; s.peerMax := 16384; s.sendWin := 65535; s.recvWin := 65535;
		NEW(s.hb, hbMax); NEW(s.kick); s.kick.s := s;
		s.dec.Init(WebHpack.tableMax); s.enc.Init; s.htab := headTable; s.upSent := TRUE;
		RETURN s
	END NewSession;

	PROCEDURE (h: Starter) Link (s: Session), NEW;
	BEGIN
		s.starter := h; s.prevS := NIL; s.nextS := h.head;
		IF h.head # NIL THEN h.head.prevS := s END;
		h.head := s
	END Link;

	PROCEDURE (h: Starter) Start* (c: WebServer.Conn);
		VAR s: Session;
	BEGIN
		s := h.NewSession(c);
		h.Link(s);
		s.SendSettings;
		c.Upgrade(s);
		c.Idle(TRUE)
	END Start;

	PROCEDURE (h: Starter) Drain*;
		VAR s, n: Session;
	BEGIN
		s := h.head;
		WHILE s # NIL DO n := s.nextS; s.Warn; s := n END
	END Drain;

	PROCEDURE B64Url (IN b: ARRAY OF BYTE; beg, len: INTEGER; VAR out: ARRAY OF BYTE; OUT m: INTEGER): BOOLEAN;
		(* base64url без заполнения (RFC 7540, 3.2.1; «=» в конце допускается) *)
		VAR i, c, v, bits, acc, e: INTEGER;
	BEGIN
		m := 0; acc := 0; bits := 0; e := beg + len;
		WHILE (e > beg) & (b[e - 1] = 61) DO DEC(e) END;
		FOR i := beg TO e - 1 DO
			c := b[i] MOD 256;
			IF (c >= 65) & (c <= 90) THEN v := c - 65
			ELSIF (c >= 97) & (c <= 122) THEN v := c - 71
			ELSIF (c >= 48) & (c <= 57) THEN v := c + 4
			ELSIF (c = 45) OR (c = 43) THEN v := 62
			ELSIF (c = 95) OR (c = 47) THEN v := 63
			ELSE RETURN FALSE END;
			acc := acc * 64 + v; INC(bits, 6);
			IF bits >= 8 THEN
				DEC(bits, 8);
				IF m >= LEN(out) THEN RETURN FALSE END;
				out[m] := S.VAL(BYTE, acc DIV ASH(1, bits) MOD 256); INC(m);
				acc := acc MOD ASH(1, bits)
			END
		END;
		RETURN TRUE
	END B64Url;

	PROCEDURE MethodName (m: INTEGER; OUT n: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		CASE m OF
			WebHttp.mGet: n := "GET"
		| WebHttp.mHead: n := "HEAD"
		| WebHttp.mPost: n := "POST"
		| WebHttp.mPut: n := "PUT"
		| WebHttp.mDelete: n := "DELETE"
		| WebHttp.mOptions: n := "OPTIONS"
		| WebHttp.mPatch: n := "PATCH"
		ELSE n := ""; RETURN FALSE END;
		RETURN TRUE
	END MethodName;

	PROCEDURE (s: Session) Switched, NEW;
		(* h2c по Upgrade: ответ 101 и SETTINGS сервера в вывод, один раз. При теле потоком — когда поток 1 начинает ответ
		   (WriteBytes) или закрывается (Finish); обычно это после конца тела, при отказе — раньше. Сразу после головы 101 не
		   шлётся: curl 8.5.0, получив 101 посреди тела, перестаёт его слать и ждёт ответа (проверено 08.12.2026,
		   tools/test-web-h2.sh, исполнитель ADR 0144). *)
		VAR pos: INTEGER; resp: ARRAY 100 OF BYTE;
	BEGIN
		IF s.upSent THEN RETURN END;
		s.upSent := TRUE;
		pos := 0;
		IF WebHttp.Put(resp, pos, "HTTP/1.1 101 Switching Protocols" + 0DX + 0AX + "Connection: Upgrade" + 0DX + 0AX
			+ "Upgrade: h2c" + 0DX + 0AX) & WebHttp.PutCrlf(resp, pos) THEN END;
		s.conn.PutRaw(resp, 0, pos);
		s.SendSettings
	END Switched;

	PROCEDURE (h: Starter) Switch (c: WebServer.Conn; stream: BOOLEAN): BOOLEAN, NEW;
		(* h2c по Upgrade (RFC 7540, 3.2): запрос c.w становится потоком 1 (закрыт со стороны клиента); параметры из
		   HTTP2-Settings применяются как SETTINGS клиента, подтверждения им не нужно. stream — тело ещё не принято и идёт
		   обработчику потоком (ADR 0144): виртуальное соединение сразу, с длиной или chunked, байты тела разбирает UpBody. *)
		VAR s: Session; w: WebServer.Work; p: Pipe; b, n, i, m, pos: INTEGER; st: ARRAY 96 OF BYTE; mn: ARRAY 12 OF SHORTCHAR;
			rb: Buf; ok: BOOLEAN;
	BEGIN
		w := c.w;
		IF ~c.HeaderValue("http2-settings", b, n) THEN RETURN FALSE END;
		IF ~B64Url(w.in^, b, n, st, m) OR (m MOD 6 # 0) OR ~MethodName(w.req.method, mn) THEN RETURN FALSE END;
		s := h.NewSession(c);
		IF s.Apply(st, 0, m) # eNone THEN RETURN FALSE END;
		(* запрос потока 1: строка, поля без соединения и размера (их ставит Complete), «connection: close» *)
		NEW(rb, w.req.headEnd + 64 + w.req.uriLen);
		pos := 0;
		ok := WebHttp.Put(rb^, pos, mn) & WebHttp.Put(rb^, pos, " ")
			& WebHttp.PutBytes(rb^, pos, w.in^, w.req.uriBeg, w.req.uriLen) & WebHttp.Put(rb^, pos, " HTTP/1.1")
			& WebHttp.PutCrlf(rb^, pos);
		FOR i := 0 TO w.req.nh - 1 DO
			IF ~(WebHttp.NameIs(w.in^, w.req.hnBeg[i], w.req.hnLen[i], "connection")
					OR WebHttp.NameIs(w.in^, w.req.hnBeg[i], w.req.hnLen[i], "upgrade")
					OR WebHttp.NameIs(w.in^, w.req.hnBeg[i], w.req.hnLen[i], "http2-settings")
					OR WebHttp.NameIs(w.in^, w.req.hnBeg[i], w.req.hnLen[i], "content-length")
					OR WebHttp.NameIs(w.in^, w.req.hnBeg[i], w.req.hnLen[i], "transfer-encoding")
					OR WebHttp.NameIs(w.in^, w.req.hnBeg[i], w.req.hnLen[i], "keep-alive")
					OR WebHttp.NameIs(w.in^, w.req.hnBeg[i], w.req.hnLen[i], "proxy-connection")
					OR WebHttp.NameIs(w.in^, w.req.hnBeg[i], w.req.hnLen[i], "expect")) THEN
				ok := ok & WebHttp.PutBytes(rb^, pos, w.in^, w.req.hnBeg[i], w.req.hnLen[i]) & WebHttp.Put(rb^, pos, ": ")
					& WebHttp.PutBytes(rb^, pos, w.in^, w.req.hvBeg[i], w.req.hvLen[i]) & WebHttp.PutCrlf(rb^, pos)
			END
		END;
		ok := ok & WebHttp.Put(rb^, pos, "connection: close") & WebHttp.PutCrlf(rb^, pos);
		IF ~ok THEN RETURN FALSE END;
		NEW(p); p.sess := s; p.id := 1; p.state := stRemoteClosed; p.phase := pHead; p.clWant := -1;
		p.sendWin := s.peerInit; p.recvWin := 65535; p.urg := urgDefault; p.slice := quantum;
			p.hd := rb; p.hdLen := pos; p.hdPos := 0;
		p.isHead := w.req.method = WebHttp.mHead;
		p.needCl := (w.req.method = WebHttp.mPost) OR (w.req.method = WebHttp.mPut) OR (w.req.method = WebHttp.mPatch);
		IF stream THEN
			pos := 0;
			IF w.req.chunked THEN ok := WebHttp.Put(p.cl, pos, "transfer-encoding: chunked") & WebHttp.PutCrlf(p.cl, pos)
			ELSE
				p.clWant := w.req.contentLength;
				ok := WebHttp.Put(p.cl, pos, "content-length: ") & WebHttp.PutInt(p.cl, pos, w.req.contentLength) & WebHttp.PutCrlf(p.cl, pos)
			END;
			IF ~(ok & WebHttp.PutCrlf(p.cl, pos)) THEN RETURN FALSE END;
			p.stream := TRUE; p.chunkIn := w.req.chunked; p.clLen := pos; p.clPos := 0;
			s.up.Init(w.req, MAX(INTEGER)); s.upOn := TRUE
		ELSIF w.bodyLen > 0 THEN
			NEW(p.body, w.bodyLen);
			S.MOVE(S.ADR(w.in[w.bodyBeg]), S.ADR(p.body[0]), w.bodyLen);
			p.bodyLen := w.bodyLen
		END;
		(* 101, потом приглашение сервера (SETTINGS), потом ответ на поток 1; при теле потоком 101 ждёт конца тела или начала
		   ответа (Switched) *)
		c.Upgrade(s);
		h.Link(s);
		s.upSent := FALSE;
		IF ~stream THEN s.Switched END;
		s.lastId := 1;
		s.streams[0] := p; s.nstreams := 1;
		c.Idle(FALSE);
		IF stream THEN s.Run(p) ELSE s.Complete(p) END;
		RETURN TRUE
	END Switch;

	PROCEDURE (h: Starter) Upgrade* (c: WebServer.Conn): BOOLEAN;
	BEGIN
		RETURN h.Switch(c, FALSE)
	END Upgrade;

	PROCEDURE (h: Starter) UpgradeStream* (c: WebServer.Conn): BOOLEAN;
	BEGIN
		RETURN h.Switch(c, TRUE)
	END UpgradeStream;

	PROCEDURE SetHeaderTable* (n: INTEGER);
		(** SETTINGS_HEADER_TABLE_SIZE сервера — предел таблицы HPACK, которую ведёт кодировщик клиента (0..tableMax, по умолчанию
			tableMax — тогда не посылается). Новые соединения объявляют его сразу, открытые — новым SETTINGS при следующем кадре
			клиента (после ACK прежнего). Уменьшенный предел декодер требует обновлением размера в первом блоке после ACK. *)
	BEGIN
		IF (n < 0) OR (n > WebHpack.tableMax) THEN n := WebHpack.tableMax END;
		headTable := n
	END SetHeaderTable;

	PROCEDURE SetWebTransport* (maxData, maxStreamData, maxStreams: LONGINT);
		(** WebTransport поверх HTTP/2 (draft-ietf-webtrans-http2, 4.3.1): начальные пределы, которые сервер объявляет в SETTINGS
			новых соединений — потока данных на сессию, данных на поток (три параметра с одним значением) и числа потоков (оба
			вида). Ноль — параметр не посылается: клиент тогда ждёт WT_MAX_* капсул. Предел значения — 2^31 - 1. *)
		VAR i: INTEGER;
	BEGIN
		IF maxData > 2147483647 THEN maxData := 2147483647 END;
		IF maxStreamData > 2147483647 THEN maxStreamData := 2147483647 END;
		IF maxStreams > 2147483647 THEN maxStreams := 2147483647 END;
		FOR i := 0 TO 7 DO wt[i] := 0 END;
		wt[1] := maxData; wt[2] := maxStreamData; wt[3] := maxStreamData; wt[6] := maxStreamData;
		wt[4] := maxStreams; wt[5] := maxStreams
	END SetWebTransport;

	PROCEDURE Install* (srv: WebServer.Server);
		(** HTTP/2 на сервере srv: соединения с ALPN h2 (WebTls) идут сюда. Контекст TLS предлагает протоколы
			через CryptoTLS.Context.SetAlpn("h2,http/1.1"). До Listen. *)
		VAR h: Starter;
	BEGIN
		NEW(h); h.srv := srv; srv.SetH2(h)
	END Install;

	PROCEDURE EnableH2c* (srv: WebServer.Server; upgrade, prior: BOOLEAN);
		(** h2c на открытом порту (после Install): upgrade — запрос HTTP/1.1 с «Upgrade: h2c» и «HTTP2-Settings» (RFC 7540,
			3.2); prior — клиент начинает с приглашения HTTP/2 (RFC 9113, 3.3). Выключено по умолчанию: h2c открытый, его
			нельзя оставлять за прокси, пропускающим «Upgrade». До Listen. *)
	BEGIN
		srv.SetH2c(upgrade, prior)
	END EnableH2c;

BEGIN
	headTable := WebHpack.tableMax;
	pref := "PRI * HTTP/2.0" + 0DX + 0AX + 0DX + 0AX + "SM" + 0DX + 0AX + 0DX + 0AX
END WebH2.

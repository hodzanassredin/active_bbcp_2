MODULE WebTransportH2;
(** WebTransport поверх HTTP/2 (ADR 0137, draft-ietf-webtrans-http2): сессия — поток расширенного CONNECT с :protocol
	webtransport (WebH2 даёт запросу виртуальное соединение WebServer, как WebSocket по RFC 8441); на потоке — капсулы RFC 9297.
	Прикладной интерфейс общий с WebH3Transport (WebTransport.Listener, Session, Stream): приложение не знает, каким проводом
	пришла сессия.

	Что есть. Потоки WebTransport (WT_STREAM, двусторонние и односторонние, любой стороной), WT_RESET_STREAM и WT_STOP_SENDING с
	кодами приложения (код HTTP/3 не нужен: пространство кодов — 32 бита), датаграммы (капсула DATAGRAM, не терпящая потерь:
	HTTP/2 доставляет всё; получатель вправе отбросить), CLOSE_WEBTRANSPORT_SESSION, DRAIN_WEBTRANSPORT_SESSION, PADDING. Поток данных
	ограничен как в черновике: пределы потока данных сессии, потока, числа потоков — начальные из SETTINGS клиента (WebH2 кладёт их
	в служебное поле запроса) и заголовка WebTransport-Init (берётся большее), дальше капсулы WT_MAX_DATA, WT_MAX_STREAM_DATA,
	WT_MAX_STREAMS; наши пределы объявлены SETTINGS (WebH2.SetWebTransport, вызывается SetLimits) и пополняются по мере чтения
	приложением. Нарушение предела клиентом — закрытие сессии с кодом WT_FLOW_CONTROL_ERROR.

	Чего нет. Объединения сессий: предел числа сессий на соединение — MAX_CONCURRENT_STREAMS HTTP/2, Endpoint.maxPerConn не
	действует. Капсулы *_BLOCKED принимаются и игнорируются; шлются, когда запись или открытие потока упёрлись в предел второй
	стороны (WT_DATA_BLOCKED, WT_STREAM_DATA_BLOCKED, WT_STREAMS_BLOCKED; draft-ietf-webtrans-http2, 5.6), по одной на значение
	предела. Резерв (WT_RESET_STREAM) шлёт Reliable Size, равный
	отправленному. Ключевой материал TLS (экспортёр) не отдаётся. *)

	IMPORT S := SYSTEM, Kernel, WebServer, WebHttp, W := WebQuicWire, T := WebTransport, WebH2;

	CONST
		chunk = 16000;						(* тело одной капсулы WT_STREAM *)
		hiWater = 262144; loWater = 65536;		(* отставание вывода: выше — запись ждёт Flushed *)
		defData = 1048576; defStreamData = 262144; defStreams = 32;
		maxPend = 65600 + 64;				(* вложенный приём, пока разбирается капсула *)

	TYPE
		Bytes = T.Bytes;
		Sess = POINTER TO SessDesc;
		Strm = POINTER TO RECORD (T.Stream)
			ses: Sess;
			kind: INTEGER;							(* id MOD 4 *)
			idx: LONGINT;							(* id DIV 4 *)
			txDone, rxDone: BOOLEAN;					(* свои половины закончены *)
			sent, peerMax: LONGINT;					(* отправлено; предел второй стороны *)
			got, recvMax, consumed: LONGINT;			(* принято; наш предел; прочитано приложением *)
			blocked: BOOLEAN;						(* запись упёрлась в кредит или в отставание вывода: ждёт Writable *)
			blkAt: LONGINT							(* WT_STREAM_DATA_BLOCKED послана при пределе blkAt - 1; 0 — не слали *)
		END;
		StrArr = POINTER TO ARRAY OF Strm;
		DoneArr = POINTER TO ARRAY OF BOOLEAN;

		Link = POINTER TO RECORD (WebServer.Session) ses: Sess END;

		Endpoint* = POINTER TO RECORD (WebServer.Handler)
			ep: T.Endpoint;
			maxData, maxStreamData, maxStreams: LONGINT;
			sessions-, errors-: LONGINT
		END;

		SessDesc = RECORD (T.Session)
			x: Endpoint; c: WebServer.Conn; link: Link;
			caps: T.CapParser; parsing: BOOLEAN;
			pend: Bytes; npend: INTEGER;				(* байты, пришедшие во время разбора капсулы *)
			tab: ARRAY 4 OF StrArr; dn: ARRAY 4 OF DoneArr;
			next: ARRAY 4 OF LONGINT;					(* следующий свой номер потока вида k: индекс *)
			closedIn: ARRAY 4 OF LONGINT;				(* закончено потоков второй стороны вида k *)
			recvStreams: ARRAY 4 OF LONGINT;			(* наш предел числа потоков вида k второй стороны (индекс < предела) *)
			peerStreams: ARRAY 4 OF LONGINT;			(* предел второй стороны для наших потоков вида k *)
			sentData, peerData: LONGINT;				(* отправлено потоками; предел второй стороны *)
			gotData, recvData, consumedData: LONGINT;	(* принято; наш предел; прочитано *)
			ini: ARRAY 8 OF LONGINT;					(* начальные пределы второй стороны: SETTINGS 0x2b61..0x2b66 клиента (1..6) *)
			iniU, iniBl, iniBr: LONGINT;				(* WebTransport-Init: u, bl, br *)
			ended, blockedAny: BOOLEAN;
			blkData: LONGINT;							(* WT_DATA_BLOCKED послана при пределе blkData - 1; 0 — не слали *)
			blkStreams: ARRAY 4 OF LONGINT				(* WT_STREAMS_BLOCKED вида k послана при пределе blkStreams[k] - 1 *)
		END;

	VAR
		cb: ARRAY 40 OF BYTE;		(* заголовок капсулы: тип, длина, номер потока *)
		eb: ARRAY 1100 OF BYTE;		(* тело короткой капсулы *)
		dummy: ARRAY 1 OF BYTE;

	(* --- таблица потоков --- *)

	PROCEDURE (s: Sess) Lookup (k: INTEGER; i: LONGINT): Strm, NEW;
	BEGIN
		IF (s.tab[k] # NIL) & (i < LEN(s.tab[k]^)) THEN RETURN s.tab[k][SHORT(i)] END;
		RETURN NIL
	END Lookup;

	PROCEDURE (s: Sess) IsDone (k: INTEGER; i: LONGINT): BOOLEAN, NEW;
	BEGIN
		RETURN (s.dn[k] # NIL) & (i < LEN(s.dn[k]^)) & s.dn[k][SHORT(i)]
	END IsDone;

	PROCEDURE (s: Sess) Store (st: Strm), NEW;
		VAR k, n, j: INTEGER; nt: StrArr; nd: DoneArr;
	BEGIN
		k := st.kind;
		IF s.tab[k] = NIL THEN NEW(s.tab[k], 16); NEW(s.dn[k], 16) END;
		IF st.idx >= LEN(s.tab[k]^) THEN
			n := LEN(s.tab[k]^); WHILE n <= st.idx DO n := 2 * n END;
			NEW(nt, n); NEW(nd, n);
			FOR j := 0 TO LEN(s.tab[k]^) - 1 DO nt[j] := s.tab[k][j]; nd[j] := s.dn[k][j] END;
			s.tab[k] := nt; s.dn[k] := nd
		END;
		s.tab[k][SHORT(st.idx)] := st
	END Store;

	(* --- вывод --- *)

	PROCEDURE (s: Sess) Put (typ: LONGINT; id: LONGINT; withId: BOOLEAN; IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(* одна капсула: заголовок, номер потока (если withId) и тело b[beg, beg+len) *)
		VAR p, hl: INTEGER;
	BEGIN
		IF s.c = NIL THEN RETURN END;
		hl := 0;
		IF withId THEN hl := W.VarLen(id) END;
		p := 0; T.PutHead(cb, p, typ, hl + len);
		IF withId THEN W.PutVar(cb, p, id) END;
		s.c.PutRaw(cb, 0, p);
		IF (len > 0) & (s.c # NIL) THEN s.c.PutRaw(b, beg, len) END
	END Put;

	PROCEDURE (s: Sess) PutVars (typ: LONGINT; a, b, c: LONGINT; n: INTEGER), NEW;
		(* капсула из n целых переменной длины (a, b, c) *)
		VAR p: INTEGER;
	BEGIN
		p := 0;
		IF n > 0 THEN W.PutVar(eb, p, a) END;
		IF n > 1 THEN W.PutVar(eb, p, b) END;
		IF n > 2 THEN W.PutVar(eb, p, c) END;
		s.Put(typ, 0, FALSE, eb, 0, p)
	END PutVars;

	(* --- завершение --- *)

	PROCEDURE (s: Sess) KillStreams (), NEW;
		VAR k, i: INTEGER; st: Strm;
	BEGIN
		FOR k := 0 TO 3 DO
			IF s.tab[k] # NIL THEN
				FOR i := 0 TO LEN(s.tab[k]^) - 1 DO
					st := s.tab[k][i];
					IF st # NIL THEN
						s.tab[k][i] := NIL; s.dn[k][i] := TRUE;
						IF ~st.reset THEN st.SetReset(-1) END;
						st.txDone := TRUE; st.rxDone := TRUE
					END
				END
			END
		END
	END KillStreams;

	PROCEDURE (s: Sess) Finish (code: LONGINT; IN msg: ARRAY OF SHORTCHAR; byUs: BOOLEAN), NEW;
		(* сессия закончилась: потоки сброшены, слушатель извещён; конец потока CONNECT — после вывода *)
	BEGIN
		IF s.ended THEN RETURN END;
		s.ended := TRUE;
		s.KillStreams;
		s.Ended(code, msg, byUs);
		IF s.c # NIL THEN s.c.CloseAfterFlush END
	END Finish;

	PROCEDURE (s: Sess) Fail (code: LONGINT), NEW;
		(* ошибка сессии: капсула CLOSE с кодом и конец *)
		VAR p: INTEGER;
	BEGIN
		IF s.ended THEN RETURN END;
		INC(s.x.errors);
		p := 0; T.PutClose(eb, p, code, "");
		IF s.c # NIL THEN s.c.PutRaw(eb, 0, p) END;
		s.Finish(code, "session error", TRUE)
	END Fail;

	(* --- поток --- *)

	PROCEDURE (s: Sess) Release (st: Strm), NEW;
		(* обе половины закончены: запись убрана, номер помечен закрытым *)
	BEGIN
		IF st.txDone & st.rxDone & (s.Lookup(st.kind, st.idx) = st) THEN
			s.tab[st.kind][SHORT(st.idx)] := NIL; s.dn[st.kind][SHORT(st.idx)] := TRUE;
			IF ~st.local THEN
				(* закрытый поток второй стороны возвращает кредит числа потоков *)
				INC(s.closedIn[st.kind]);
				IF s.closedIn[st.kind] * 2 >= s.x.maxStreams THEN
					s.recvStreams[st.kind] := s.recvStreams[st.kind] + s.closedIn[st.kind]; s.closedIn[st.kind] := 0;
					IF st.bidi THEN s.PutVars(T.cMaxStreamsBidi, s.recvStreams[st.kind], 0, 0, 1)
					ELSE s.PutVars(T.cMaxStreamsUni, s.recvStreams[st.kind], 0, 0, 1) END
				END
			END
		END
	END Release;

	PROCEDURE (st: Strm) Consumed* (n: INTEGER);
		(* кредит потока данных: прочитанное возвращается пределам потока и сессии, когда выбрана половина окна *)
		VAR s: Sess;
	BEGIN
		s := st.ses;
		INC(st.consumed, n); INC(s.consumedData, n);
		IF ~s.ended THEN
			IF s.recvData - s.consumedData <= s.x.maxData DIV 2 THEN
				s.recvData := s.consumedData + s.x.maxData; s.PutVars(T.cMaxData, s.recvData, 0, 0, 1)
			END;
			IF ~st.rxDone & (st.recvMax - st.consumed <= s.x.maxStreamData DIV 2) THEN
				st.recvMax := st.consumed + s.x.maxStreamData; s.PutVars(T.cMaxStreamData, st.id, st.recvMax, 0, 2)
			END
		END
	END Consumed;

	PROCEDURE (st: Strm) Write* (IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN): INTEGER;
		VAR s: Sess; n: INTEGER; room: LONGINT; last: BOOLEAN;
	BEGIN
		s := st.ses;
		IF st.txDone OR s.ended OR st.stopped THEN RETURN -1 END;
		n := len; IF n > chunk THEN n := chunk END;
		room := st.peerMax - st.sent;
		IF room < n THEN
			n := SHORT(room);
			IF st.blkAt # st.peerMax + 1 THEN st.blkAt := st.peerMax + 1; s.PutVars(T.cStreamDataBlocked, st.id, st.peerMax, 0, 2) END
		END;
		room := s.peerData - s.sentData;
		IF (room < n) OR (room < len) & (room < chunk) THEN	(* предел сессии мешает записи, даже если поток стеснён сильнее *)
			IF room < n THEN n := SHORT(room) END;
			IF s.blkData # s.peerData + 1 THEN s.blkData := s.peerData + 1; s.PutVars(T.cDataBlocked, s.peerData, 0, 0, 1) END
		END;
		IF n < 0 THEN n := 0 END;
		IF (n < len) OR (s.c.Pending() > hiWater) THEN
			IF len > 0 THEN
				(* без кредита или с отставшим выводом — ждать Writable *)
				IF (n = 0) OR (s.c.Pending() > hiWater) THEN
					st.blocked := TRUE; s.blockedAny := TRUE; RETURN 0
				END
			END
		END;
		last := fin & (n = len);
		IF last THEN s.Put(T.cStreamFin, st.id, TRUE, b, beg, n) ELSE s.Put(T.cStream, st.id, TRUE, b, beg, n) END;
		INC(st.sent, n); INC(s.sentData, n);
		IF n < len THEN st.blocked := TRUE; s.blockedAny := TRUE END;
		IF last THEN st.txDone := TRUE; s.Release(st) END;
		RETURN n
	END Write;

	PROCEDURE (st: Strm) Reset* (code: LONGINT);
		VAR s: Sess;
	BEGIN
		s := st.ses;
		IF st.txDone OR s.ended THEN RETURN END;
		IF code < 0 THEN code := 0 ELSIF code > 4294967295 THEN code := 4294967295 END;
		s.PutVars(T.cReset, st.id, code, st.sent, 3);
		st.txDone := TRUE; s.Release(st)
	END Reset;

	PROCEDURE (st: Strm) StopSending* (code: LONGINT);
		VAR s: Sess;
	BEGIN
		s := st.ses;
		IF st.rxDone OR s.ended THEN RETURN END;
		IF code < 0 THEN code := 0 ELSIF code > 4294967295 THEN code := 4294967295 END;
		s.PutVars(T.cStop, st.id, code, 0, 2);
		st.rxDone := TRUE; s.Release(st)
	END StopSending;

	PROCEDURE (s: Sess) NewStream (k: INTEGER; i: LONGINT; local: BOOLEAN): Strm, NEW;
		(* запись потока вида k, индекса i; пределы — начальные *)
		VAR st: Strm; bidi: BOOLEAN;
	BEGIN
		NEW(st); st.ses := s; st.kind := k; st.idx := i;
		bidi := k < 2;
		st.Bind(s, 4 * i + k, bidi, local);
		IF local THEN
			IF bidi THEN st.peerMax := s.ini[6]; IF s.iniBr > st.peerMax THEN st.peerMax := s.iniBr END
			ELSE st.peerMax := s.ini[2]; IF s.iniU > st.peerMax THEN st.peerMax := s.iniU END; st.rxDone := TRUE END
		ELSE
			IF bidi THEN st.peerMax := s.ini[3]; IF s.iniBl > st.peerMax THEN st.peerMax := s.iniBl END
			ELSE st.txDone := TRUE END
		END;
		IF ~local THEN st.recvMax := s.x.maxStreamData END;
		IF local & bidi THEN st.recvMax := s.x.maxStreamData END;
		s.Store(st);
		RETURN st
	END NewStream;

	(* --- сессия: что видит приложение --- *)

	PROCEDURE (s: Sess) OpenStream* (bidi: BOOLEAN): T.Stream;
		VAR k: INTEGER; i: LONGINT;
	BEGIN
		IF s.ended OR (s.state # T.stOpen) THEN RETURN NIL END;
		IF s.server THEN
			IF bidi THEN k := 1 ELSE k := 3 END
		ELSE
			IF bidi THEN k := 0 ELSE k := 2 END
		END;
		i := s.next[k];
		IF i >= s.peerStreams[k] THEN
			IF s.blkStreams[k] # s.peerStreams[k] + 1 THEN		(* предел числа потоков: сказать второй стороне один раз *)
				s.blkStreams[k] := s.peerStreams[k] + 1;
				IF bidi THEN s.PutVars(T.cStreamsBlockedBidi, s.peerStreams[k], 0, 0, 1)
				ELSE s.PutVars(T.cStreamsBlockedUni, s.peerStreams[k], 0, 0, 1) END
			END;
			RETURN NIL
		END;
		INC(s.next[k]);
		RETURN s.NewStream(k, i, TRUE)
	END OpenStream;

	PROCEDURE (s: Sess) MaxDatagram* (): INTEGER;
	BEGIN
		IF (s.state # T.stOpen) OR s.ended THEN RETURN 0 END;
		RETURN chunk
	END MaxDatagram;

	PROCEDURE (s: Sess) SendDatagram* (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN;
	BEGIN
		IF (s.state # T.stOpen) OR s.ended OR (len < 0) OR (len > chunk) THEN RETURN FALSE END;
		IF s.c.Pending() > hiWater THEN RETURN FALSE END;		(* получатель вправе отбросить, мы — тоже, когда вывод стоит *)
		s.Put(T.cDatagram, 0, FALSE, b, beg, len);
		RETURN TRUE
	END SendDatagram;

	PROCEDURE (s: Sess) Close* (code: LONGINT; IN msg: ARRAY OF SHORTCHAR);
		VAR p: INTEGER;
	BEGIN
		IF s.ended OR (s.state = T.stClosed) THEN RETURN END;
		p := 0; T.PutClose(eb, p, code, msg);
		IF s.c # NIL THEN s.c.PutRaw(eb, 0, p) END;
		s.Finish(code, msg, TRUE)
	END Close;

	PROCEDURE (s: Sess) Drain* ();
	BEGIN
		IF s.ended OR (s.state # T.stOpen) THEN RETURN END;
		s.Put(T.cDrain, 0, FALSE, dummy, 0, 0)
	END Drain;

	(* --- приём капсул --- *)

	PROCEDURE (s: Sess) WakeBlocked (), NEW;
		(* кредит или место вывода появились: ждавшие потоки получают Writable *)
		VAR k, i: INTEGER; st: Strm;
	BEGIN
		IF ~s.blockedAny THEN RETURN END;
		s.blockedAny := FALSE;
		FOR k := 0 TO 3 DO
			IF s.tab[k] # NIL THEN
				FOR i := 0 TO LEN(s.tab[k]^) - 1 DO
					IF s.ended THEN RETURN END;
					st := s.tab[k][i];
					IF (st # NIL) & st.blocked THEN st.blocked := FALSE; s.x.ep.l.Writable(s, st) END
				END
			END
		END
	END WakeBlocked;

	PROCEDURE (s: Sess) Stream (typ: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(* WT_STREAM / WT_STREAM_FIN: номер потока и данные *)
		VAR p, e, n: INTEGER; id: LONGINT; k: INTEGER; i: LONGINT; st: Strm; fin: BOOLEAN; local: BOOLEAN;
	BEGIN
		p := beg; e := beg + len;
		IF ~W.GetVar(b, p, e, id) THEN s.Fail(T.errRequirements); RETURN END;
		k := SHORT(id MOD 4); i := id DIV 4; n := e - p;
		fin := typ = T.cStreamFin;
		local := (k MOD 2 = 1) = s.server;
		st := s.Lookup(k, i);
		IF st = NIL THEN
			IF local THEN s.Fail(T.errRequirements); RETURN END;		(* наш поток: его не открывала вторая сторона *)
			IF s.IsDone(k, i) THEN s.Fail(T.errRequirements); RETURN END;
			IF i >= s.recvStreams[k] THEN s.Fail(T.errFlowControl); RETURN END;
			IF (n = 0) & ~fin THEN s.Fail(T.errRequirements); RETURN END;
			st := s.NewStream(k, i, FALSE);
			s.x.ep.l.Incoming(s, st);
			IF s.ended THEN RETURN END
		END;
		IF st.rxDone OR (~st.bidi & st.local) THEN
			IF st.rxDone & st.stopped THEN RETURN END;
			s.Fail(T.errRequirements); RETURN
		END;
		INC(s.gotData, n); INC(st.got, n);
		IF s.gotData > s.recvData THEN s.Fail(T.errFlowControl); RETURN END;
		IF st.got > st.recvMax THEN s.Fail(T.errFlowControl); RETURN END;
		IF n > 0 THEN st.Feed(b, p, n) END;
		IF fin THEN st.SetFin; st.rxDone := TRUE END;
		s.x.ep.l.Readable(s, st);
		IF ~s.ended THEN s.Release(st) END
	END Stream;

	PROCEDURE (s: Sess) ResetCap (IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		VAR p, e: INTEGER; id, code, rs: LONGINT; st: Strm;
	BEGIN
		p := beg; e := beg + len;
		IF ~W.GetVar(b, p, e, id) OR ~W.GetVar(b, p, e, code) OR ~W.GetVar(b, p, e, rs) OR (code > 4294967295) THEN
			s.Fail(T.errRequirements); RETURN
		END;
		st := s.Lookup(SHORT(id MOD 4), id DIV 4);
		IF (st = NIL) OR st.rxDone OR (~st.bidi & st.local) THEN s.Fail(T.errRequirements); RETURN END;
		IF rs < st.got THEN s.Fail(T.errRequirements); RETURN END;
		st.SetReset(code); st.rxDone := TRUE;
		s.x.ep.l.Readable(s, st);
		IF ~s.ended THEN s.Release(st) END
	END ResetCap;

	PROCEDURE (s: Sess) StopCap (IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		VAR p, e: INTEGER; id, code: LONGINT; st: Strm;
	BEGIN
		p := beg; e := beg + len;
		IF ~W.GetVar(b, p, e, id) OR ~W.GetVar(b, p, e, code) OR (code > 4294967295) THEN s.Fail(T.errRequirements); RETURN END;
		st := s.Lookup(SHORT(id MOD 4), id DIV 4);
		IF (st = NIL) OR st.stopped OR (~st.bidi & ~st.local) THEN s.Fail(T.errRequirements); RETURN END;
		st.SetStopped(code);
		IF ~st.txDone THEN
			(* в ответ — WT_RESET_STREAM с тем же кодом (RFC 9000, 3.5) *)
			s.PutVars(T.cReset, st.id, code, st.sent, 3); st.txDone := TRUE
		END;
		s.x.ep.l.Readable(s, st);
		IF ~s.ended THEN s.Release(st) END
	END StopCap;

	PROCEDURE (s: Sess) MaxCap (typ: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(* WT_MAX_DATA, WT_MAX_STREAM_DATA, WT_MAX_STREAMS: пределы растут, не убывают *)
		VAR p, e: INTEGER; id, v: LONGINT; st: Strm; k: INTEGER;
	BEGIN
		p := beg; e := beg + len;
		IF typ = T.cMaxData THEN
			IF ~W.GetVar(b, p, e, v) OR (v < s.peerData) THEN s.Fail(T.errFlowControl); RETURN END;
			s.peerData := v
		ELSIF typ = T.cMaxStreamData THEN
			IF ~W.GetVar(b, p, e, id) OR ~W.GetVar(b, p, e, v) THEN s.Fail(T.errRequirements); RETURN END;
			st := s.Lookup(SHORT(id MOD 4), id DIV 4);
			IF st = NIL THEN RETURN END;		(* закрытому потоку — поздно *)
			IF v < st.peerMax THEN s.Fail(T.errFlowControl); RETURN END;
			st.peerMax := v
		ELSE
			IF ~W.GetVar(b, p, e, v) THEN s.Fail(T.errRequirements); RETURN END;
			IF typ = T.cMaxStreamsBidi THEN
				IF s.server THEN k := 1 ELSE k := 0 END
			ELSE
				IF s.server THEN k := 3 ELSE k := 2 END
			END;
			IF v < s.peerStreams[k] THEN s.Fail(T.errFlowControl); RETURN END;
			s.peerStreams[k] := v
		END;
		s.blockedAny := TRUE
	END MaxCap;

	PROCEDURE (s: Sess) Capsule (typ: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		VAR code: LONGINT; msg: ARRAY 256 OF SHORTCHAR;
	BEGIN
		IF typ = T.cDatagram THEN s.GotDatagram(b, beg, len)
		ELSIF typ = T.cClose THEN
			IF ~T.ParseClose(b, beg, len, code, msg) THEN s.Fail(T.errRequirements); RETURN END;
			s.Finish(code, msg, FALSE)
		ELSIF typ = T.cDrain THEN s.Drained
		ELSIF (typ = T.cStream) OR (typ = T.cStreamFin) THEN s.Stream(typ, b, beg, len)
		ELSIF typ = T.cReset THEN s.ResetCap(b, beg, len)
		ELSIF typ = T.cStop THEN s.StopCap(b, beg, len)
		ELSIF (typ = T.cMaxData) OR (typ = T.cMaxStreamData) OR (typ = T.cMaxStreamsBidi) OR (typ = T.cMaxStreamsUni) THEN
			s.MaxCap(typ, b, beg, len)
		END		(* PADDING, *_BLOCKED и неизвестные типы пропускаются (RFC 9297, 3.2) *)
	END Capsule;

	PROCEDURE (s: Sess) Parse (), NEW;
		VAR r, beg, len: INTEGER; typ: LONGINT; buf: Bytes;
	BEGIN
		LOOP
			r := s.caps.Next(typ, beg, len);
			IF r = T.capNeed THEN
				IF s.npend > 0 THEN
					IF ~s.caps.Add(s.pend^, 0, s.npend) THEN s.npend := 0; s.Fail(T.errRequirements); RETURN END;
					s.npend := 0
				ELSE EXIT END
			ELSIF r = T.capBad THEN s.Fail(T.errRequirements); RETURN
			ELSE
				buf := s.caps.Buf();
				s.Capsule(typ, buf^, beg, len);
				IF s.ended THEN RETURN END;
				s.caps.Done;
				IF s.blockedAny THEN s.WakeBlocked END
			END
		END
	END Parse;

	PROCEDURE (l: Link) Data* (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, len: INTEGER);
		VAR s: Sess; n: INTEGER;
	BEGIN
		s := l.ses;
		IF s.ended OR (len <= 0) THEN RETURN END;
		IF s.parsing THEN
			(* вложенный приём (вывод слушателя качнул соединение): копится отдельно, разберёт внешний цикл *)
			IF s.npend + len > maxPend THEN s.Fail(T.errFlowControl); RETURN END;
			IF s.pend = NIL THEN NEW(s.pend, maxPend) END;
			S.MOVE(S.ADR(x[beg]), S.ADR(s.pend[s.npend]), len); INC(s.npend, len);
			RETURN
		END;
		s.parsing := TRUE;
		IF ~s.caps.Add(x, beg, len) THEN s.parsing := FALSE; s.Fail(T.errRequirements); RETURN END;
		s.Parse;
		s.parsing := FALSE
	END Data;

	PROCEDURE (l: Link) Flushed* (c: WebServer.Conn);
		VAR s: Sess;
	BEGIN
		s := l.ses;
		IF ~s.ended & s.blockedAny & (c.Pending() < loWater) THEN s.WakeBlocked END
	END Flushed;

	PROCEDURE (l: Link) Closed* (c: WebServer.Conn);
		VAR s: Sess;
	BEGIN
		s := l.ses;
		s.c := NIL;
		IF ~s.ended THEN s.Finish(-1, "connection closed", FALSE) END
	END Closed;

	PROCEDURE (l: Link) Delegates* (mod: Kernel.Module): BOOLEAN;
		(* слушатель — код приложения: сторож выгрузки WebServer держит его модуль *)
	BEGIN
		RETURN (l.ses.x.ep.l # NIL) & (Kernel.TypeOf(l.ses.x.ep.l^).mod = mod)
	END Delegates;

	(* --- рукопожатие --- *)

	PROCEDURE Hdr (c: WebServer.Conn; IN name: ARRAY OF SHORTCHAR; OUT v: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR b, n, i: INTEGER;
	BEGIN
		v[0] := 0X;
		IF ~c.HeaderValue(name, b, n) THEN RETURN FALSE END;
		IF n > LEN(v) - 1 THEN n := LEN(v) - 1 END;
		FOR i := 0 TO n - 1 DO v[i] := SHORT(CHR(c.w.in[b + i] MOD 256)) END;
		v[n] := 0X;
		RETURN TRUE
	END Hdr;

	PROCEDURE Num (IN v: ARRAY OF SHORTCHAR; VAR i: INTEGER; OUT x: LONGINT): BOOLEAN;
		(* неотрицательное целое с позиции i; i — за ним *)
		VAR k: INTEGER;
	BEGIN
		x := 0; k := i;
		WHILE (v[i] >= "0") & (v[i] <= "9") & (i - k < 12) DO x := x * 10 + (ORD(v[i]) - 48); INC(i) END;
		RETURN i > k
	END Num;

	PROCEDURE (s: Sess) ParseSettings (IN v: ARRAY OF SHORTCHAR), NEW;
		(* служебное поле WebH2: шесть чисел через запятую — параметры 0x2b61..0x2b66 клиента *)
		VAR i, j: INTEGER; x: LONGINT;
	BEGIN
		i := 0;
		FOR j := 1 TO 6 DO
			IF Num(v, i, x) THEN s.ini[j] := x END;
			IF v[i] = "," THEN INC(i) END
		END
	END ParseSettings;

	PROCEDURE (s: Sess) ParseInit (IN v: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		(* WebTransport-Init (Dictionary, RFC 8941): u, bl, br — целые; неизвестные ключи пропускаются; FALSE — не разобрано *)
		VAR i: INTEGER; key: ARRAY 8 OF SHORTCHAR; n: INTEGER; x: LONGINT;
	BEGIN
		i := 0;
		LOOP
			WHILE v[i] = " " DO INC(i) END;
			IF v[i] = 0X THEN EXIT END;
			n := 0; WHILE (v[i] # "=") & (v[i] # ",") & (v[i] # 0X) & (n < LEN(key) - 1) DO key[n] := v[i]; INC(n); INC(i) END;
			key[n] := 0X;
			IF v[i] = "=" THEN
				INC(i);
				IF (key = "u") OR (key = "bl") OR (key = "br") THEN
					IF ~Num(v, i, x) OR ~((v[i] = 0X) OR (v[i] = ",") OR (v[i] = " ") OR (v[i] = ";")) THEN RETURN FALSE END;
					IF key = "u" THEN s.iniU := x ELSIF key = "bl" THEN s.iniBl := x ELSE s.iniBr := x END
				ELSE
					WHILE (v[i] # ",") & (v[i] # 0X) DO INC(i) END
				END
			ELSIF (key = "u") OR (key = "bl") OR (key = "br") THEN RETURN FALSE
			END;
			WHILE (v[i] # ",") & (v[i] # 0X) DO INC(i) END;
			IF v[i] = "," THEN INC(i) END
		END;
		RETURN TRUE
	END ParseInit;

	PROCEDURE (ep: Endpoint) Serve* (c: WebServer.Conn);
		VAR path, origin, avail, st, init, tmp: ARRAY 256 OF SHORTCHAR; s: Sess; i: INTEGER; resp: ARRAY 512 OF BYTE; pos: INTEGER; ok: BOOLEAN;
			b, n: INTEGER; w: WebServer.Work; q: ARRAY 66 OF SHORTCHAR; found: BOOLEAN; k: INTEGER;
	BEGIN
		w := c.w;
		IF ~(c.HeaderValue("upgrade", b, n) & WebHttp.HasToken(w.in^, b, n, "webtransport")) THEN
			c.ReplyStr(406, "text/plain", "WebTransport required"); RETURN
		END;
		n := w.req.pathLen; IF n > LEN(path) - 1 THEN n := LEN(path) - 1 END;
		FOR i := 0 TO n - 1 DO path[i] := SHORT(CHR(w.in[w.req.uriBeg + i] MOD 256)) END;
		path[n] := 0X;
		IF ~Hdr(c, "origin", origin) THEN origin := "" END;
		IF ~Hdr(c, "wt-available-protocols", avail) THEN avail := "" END;
		NEW(s); s.Init(ep.ep, TRUE, path, origin, avail);
		s.x := ep; s.c := c;
		IF Hdr(c, "h2-wt-settings", st) THEN s.ParseSettings(st) END;
		IF Hdr(c, "webtransport-init", init) & ~s.ParseInit(init) THEN
			c.ReplyStr(400, "text/plain", "bad WebTransport-Init"); RETURN
		END;
		IF ~s.Admit() THEN c.ReplyStr(403, "text/plain", "WebTransport refused"); RETURN END;
		(* подпротокол, выбранный слушателем, должен быть в списке клиента *)
		IF s.chosen[0] # 0X THEN
			k := 0; q[k] := 22X; INC(k);
			i := 0; WHILE (s.chosen[i] # 0X) & (k < LEN(q) - 2) DO q[k] := s.chosen[i]; INC(k); INC(i) END;
			q[k] := 22X; INC(k); q[k] := 0X;
			found := FALSE; i := 0;
			WHILE ~found & (avail[i] # 0X) DO
				k := 0; WHILE (q[k] # 0X) & (avail[i + k] = q[k]) DO INC(k) END;
				IF q[k] = 0X THEN found := TRUE ELSE INC(i) END
			END;
			IF ~found THEN s.chosen[0] := 0X END
		END;
		(* пределы: наши объявлены SETTINGS; для второй стороны — начальные как у соответствующих видов *)
		FOR k := 0 TO 3 DO s.recvStreams[k] := ep.maxStreams END;
		IF s.server THEN s.peerStreams[1] := s.ini[5]; s.peerStreams[3] := s.ini[4]
		ELSE s.peerStreams[0] := s.ini[5]; s.peerStreams[2] := s.ini[4] END;
		s.peerData := s.ini[1]; s.recvData := ep.maxData;
		NEW(s.link); s.link.ses := s;
		pos := 0;
		ok := WebHttp.Put(resp, pos, "HTTP/1.1 101 Switching Protocols" + 0DX + 0AX + "Upgrade: webtransport" + 0DX + 0AX
			+ "Connection: Upgrade" + 0DX + 0AX);
		IF s.chosen[0] # 0X THEN
			tmp := "wt-protocol: " + 22X; i := 0; WHILE tmp[i] # 0X DO INC(i) END;
			k := 0; WHILE s.chosen[k] # 0X DO tmp[i + k] := s.chosen[k]; INC(k) END;
			tmp[i + k] := 22X; tmp[i + k + 1] := 0X;
			ok := ok & WebHttp.Put(resp, pos, tmp) & WebHttp.PutCrlf(resp, pos)
		END;
		ok := ok & WebHttp.PutCrlf(resp, pos);
		c.Upgrade(s.link);
		c.PutRaw(resp, 0, pos);
		INC(ep.sessions);
		s.Opened;
		s.WakeBlocked
	END Serve;

	(* --- настройка --- *)

	PROCEDURE (ep: Endpoint) SetLimits* (maxData, maxStreamData, maxStreams: LONGINT), NEW;
		(** Наши пределы сессии: потока данных на сессию, данных на поток, число потоков второй стороны каждого вида. Объявляются
			SETTINGS новых соединений HTTP/2 (WebH2.SetWebTransport — общий для процесса) и пополняются по мере чтения. *)
	BEGIN
		IF maxData < 1 THEN maxData := defData END;
		IF maxStreamData < 1 THEN maxStreamData := defStreamData END;
		IF maxStreams < 1 THEN maxStreams := defStreams END;
		ep.maxData := maxData; ep.maxStreamData := maxStreamData; ep.maxStreams := maxStreams;
		WebH2.SetWebTransport(maxData, maxStreamData, maxStreams)
	END SetLimits;

	PROCEDURE NewEndpoint* (l: T.Listener; maxTotal: INTEGER): Endpoint;
		(** Обработчик маршрута WebTransport по HTTP/2: srv.Handle(путь, {1}, TRUE, ep). Пределы по умолчанию — SetLimits. *)
		VAR ep: Endpoint;
	BEGIN
		NEW(ep); ep.ep := T.NewEndpoint(l); ep.ep.maxTotal := maxTotal;
		ep.SetLimits(defData, defStreamData, defStreams);
		RETURN ep
	END NewEndpoint;

	PROCEDURE (ep: Endpoint) Delegates* (mod: Kernel.Module): BOOLEAN;
		(* слушатель маршрута — код приложения: сторож выгрузки WebServer держит его модуль, пока маршрут в таблице
		   (ADR 0163; раньше — только пока шла сессия, Link.Delegates) *)
	BEGIN
		RETURN (ep.ep # NIL) & (ep.ep.l # NIL) & (Kernel.TypeOf(ep.ep.l^).mod = mod)
	END Delegates;

	PROCEDURE (ep: Endpoint) Core* (): T.Endpoint, NEW;
		(** Общая часть (число сессий, пределы Endpoint, счётчики). *)
	BEGIN
		RETURN ep.ep
	END Core;

END WebTransportH2.

MODULE WebH3Transport;
(** WebTransport поверх HTTP/3 (draft-ietf-webtrans-http3; черновик 02 и 17 по одним и тем же проводным признакам, ADR 0137): надстройка
	WebH3.Ext, которая даёт приложению WebTransport.Session и WebTransport.Stream на потоках и датаграммах QUIC.

	Что на проводе. SETTINGS: ENABLE_CONNECT_PROTOCOL (RFC 9220), H3_DATAGRAM (RFC 9297, оба номера: 0x33 и черновой 0xffd277),
	ENABLE_WEBTRANSPORT (0x2b603742, черновик 02), WT_ENABLED (0x20b8933b, черновик 17), WEBTRANSPORT_MAX_SESSIONS (0xc671706a,
	черновики 06–14); параметр транспорта max_datagram_frame_size — Config. Сессия — расширенный CONNECT с :protocol «webtransport»
	или «webtransport-h3»; номер потока CONNECT — номер сессии. Односторонний поток сессии — тип 0x54 и номер сессии, двусторонний
	— признак 0x41 и номер сессии (первые байты потока), дальше данные приложения. Датаграмма — номер потока CONNECT, делённый
	на 4, и тело (RFC 9297). Капсулы на потоке CONNECT (в кадрах DATA): CLOSE_WEBTRANSPORT_SESSION (0x2843), DRAIN (0x78ae),
	DATAGRAM (0); прочие (управление потоком черновика 17, PADDING) пропускаются: мы управление потоком черновика 17 не объявляем.
	Ответ 200 несёт sec-webtransport-http3-draft: draft02, если клиент прислал sec-webtransport-http3-draft02 (черновик 02).

	Поток сессии принимается раньше, чем известна сессия (CONNECT пришёл позже): до maxPending потоков ждут, остальные
	отвергаются кодом WT_BUFFERED_STREAM_REJECTED; ранние датаграммы отбрасываются (draft-ietf-webtrans-http3, 4.6 разрешает).
	Сброс своего потока — RESET_STREAM_AT с надёжным размером, равным заголовку потока (признак и номер сессии; черновик 17, 4.4):
	вторая сторона узнаёт сессию сброшенного потока, даже если данные ещё не дошли. Config объявляет reset_stream_at; если вторая
	сторона его не объявила — простой RESET_STREAM.

	Пределы: сессий на соединение — Endpoint.maxPerConn (по умолчанию 1), всего — maxTotal; сверх — ответ 429 или 403. Одна нить
	соединения QUIC. *)

	IMPORT S := SYSTEM, Kernel, Q := WebQuic, W := WebQuicWire, QP := WebQpack, H3 := WebH3, T := WebTransport;

	CONST
		setEnableCP = 8; setH3Datagram = 51; setH3DatagramDraft = 16765559;
		setEnableWT = 727725890; setWtEnabled = 548967227; setMaxSessions = 3329323114;
		typUni = 84; sigBidi = 65;
		maxPending = 8;
		dgramSize = 1200;

		(* состояние потока сессии *)
		hsHdr = 0; hsPend = 1; hsLive = 2; hsDead = 3;

		tHeaders = 1; tData = 0;

	TYPE
		Strm = POINTER TO RECORD (T.Stream)
			x: Ext; sess: Sess;
			hs: INTEGER;
			hdr: ARRAY 8 OF BYTE; nhdr, need: INTEGER; sid: LONGINT;
			rxDone, txDone, blocked, finSeen: BOOLEAN;
			thdr: INTEGER;						(* свой поток: длина записанного нами заголовка (надёжный размер сброса); 0 — чужой *)
			pos: INTEGER							(* место в sess.strms *)
		END;

		Sess = POINTER TO RECORD (T.Session)
			x: Ext;
			rid: LONGINT;
			caps: T.CapParser;
			ended, closeSeen: BOOLEAN;
			strms: POINTER TO ARRAY OF Strm; n: INTEGER
		END;

		(** Расширение одного соединения HTTP/3 (прототип — у приёмщика). *)
		Ext = POINTER TO RECORD (H3.Ext)
			ep: T.Endpoint;
			h3: H3.Session;
			client: BOOLEAN;
			sess: POINTER TO ARRAY OF Sess; nsess: INTEGER;
			tab: ARRAY 4 OF POINTER TO ARRAY OF Strm;		(* потоки по виду (id MOD 4) и порядковому номеру (id DIV 4) *)
			pend: POINTER TO ARRAY OF Strm; npend: INTEGER;
			nblocked: INTEGER
		END;

	VAR
		ob: ARRAY 2304 OF BYTE;				(* кадр на отправку *)
		blk: ARRAY 1024 OF BYTE;				(* блок заголовков *)
		cb: ARRAY 1100 OF BYTE;				(* капсула *)
		hb: ARRAY 16 OF BYTE;				(* чтение заголовка потока *)
		db: ARRAY dgramSize + 16 OF BYTE;		(* датаграмма с номером потока *)
		dropped, rejectedStreams: LONGINT;		(* датаграмм без сессии, потоков отвергнуто *)

	PROCEDURE Config* (VAR cfg: Q.Config);
		(** Включить в конфигурации QUIC датаграммы (max_datagram_frame_size), нужные WebTransport. *)
	BEGIN
		cfg.dgram := dgramSize; cfg.resetAt := TRUE
	END Config;

	PROCEDURE (x: Ext) ResetOut (st: Strm; code: LONGINT), NEW;
		(* сброс отправки потока: свой — с надёжным заголовком (RESET_STREAM_AT), если вторая сторона умеет *)
	BEGIN
		IF (st.thdr = 0) OR ~x.h3.c.ResetStreamAt(st.id, code, st.thdr) THEN x.h3.c.ResetStream(st.id, code) END
	END ResetOut;

	PROCEDURE Dropped* (): LONGINT;
		(** Принятых датаграмм без сессии. *)
	BEGIN
		RETURN dropped
	END Dropped;

	(* --- таблицы --- *)

	PROCEDURE (x: Ext) Lookup (id: LONGINT): Strm, NEW;
		VAR t: INTEGER; i: LONGINT;
	BEGIN
		t := SHORT(id MOD 4); i := id DIV 4;
		IF (x.tab[t] # NIL) & (i < LEN(x.tab[t]^)) THEN RETURN x.tab[t][SHORT(i)] END;
		RETURN NIL
	END Lookup;

	PROCEDURE (x: Ext) Register (st: Strm), NEW;
		VAR t, k, j: INTEGER; i: LONGINT; nt: POINTER TO ARRAY OF Strm;
	BEGIN
		t := SHORT(st.id MOD 4); i := st.id DIV 4;
		IF i > 16777216 THEN RETURN END;
		IF x.tab[t] = NIL THEN NEW(x.tab[t], 16) END;
		IF i >= LEN(x.tab[t]^) THEN
			k := LEN(x.tab[t]^); WHILE k <= i DO k := 2 * k END;
			NEW(nt, k);
			FOR j := 0 TO LEN(x.tab[t]^) - 1 DO nt[j] := x.tab[t][j] END;
			x.tab[t] := nt
		END;
		x.tab[t][SHORT(i)] := st
	END Register;

	PROCEDURE (x: Ext) Unregister (st: Strm), NEW;
		VAR t: INTEGER; i: LONGINT;
	BEGIN
		t := SHORT(st.id MOD 4); i := st.id DIV 4;
		IF (x.tab[t] # NIL) & (i < LEN(x.tab[t]^)) & (x.tab[t][SHORT(i)] = st) THEN x.tab[t][SHORT(i)] := NIL END
	END Unregister;

	PROCEDURE (x: Ext) FindSess (id: LONGINT): Sess, NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO x.nsess - 1 DO IF x.sess[i].rid = id THEN RETURN x.sess[i] END END;
		RETURN NIL
	END FindSess;

	PROCEDURE (x: Ext) AddSess (s: Sess), NEW;
		VAR n: POINTER TO ARRAY OF Sess; i: INTEGER;
	BEGIN
		IF x.nsess = LEN(x.sess^) THEN
			NEW(n, 2 * x.nsess);
			FOR i := 0 TO x.nsess - 1 DO n[i] := x.sess[i] END;
			x.sess := n
		END;
		x.sess[x.nsess] := s; INC(x.nsess)
	END AddSess;

	PROCEDURE (x: Ext) RemoveSess (s: Sess), NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO x.nsess - 1 DO
			IF x.sess[i] = s THEN
				x.sess[i] := x.sess[x.nsess - 1]; x.sess[x.nsess - 1] := NIL; DEC(x.nsess);
				RETURN
			END
		END
	END RemoveSess;

	PROCEDURE (s: Sess) AddStream (st: Strm), NEW;
		VAR n: POINTER TO ARRAY OF Strm; i: INTEGER;
	BEGIN
		IF s.strms = NIL THEN NEW(s.strms, 8) END;
		IF s.n = LEN(s.strms^) THEN
			NEW(n, 2 * s.n);
			FOR i := 0 TO s.n - 1 DO n[i] := s.strms[i] END;
			s.strms := n
		END;
		st.pos := s.n; s.strms[s.n] := st; INC(s.n)
	END AddStream;

	PROCEDURE (s: Sess) RemoveStream (st: Strm), NEW;
		VAR last: Strm;
	BEGIN
		IF (st.pos >= 0) & (st.pos < s.n) & (s.strms[st.pos] = st) THEN
			last := s.strms[s.n - 1]; s.strms[st.pos] := last; last.pos := st.pos;
			s.strms[s.n - 1] := NIL; DEC(s.n)
		END;
		st.pos := -1
	END RemoveStream;

	(* --- запись на потоки QUIC --- *)

	PROCEDURE (x: Ext) Send (id: LONGINT; n: INTEGER; fin: BOOLEAN): BOOLEAN, NEW;
		(* ob[0, n) — на поток целиком *)
	BEGIN
		RETURN x.h3.c.Write(id, ob, 0, n, fin) = n
	END Send;

	PROCEDURE (x: Ext) Reply (id: LONGINT; status: INTEGER; draft02: BOOLEAN; IN proto: ARRAY OF SHORTCHAR; fin: BOOLEAN): BOOLEAN, NEW;
		(* HEADERS ответа CONNECT; fin — и конец потока *)
		VAR hp, p, i, k: INTEGER; num: ARRAY 4 OF SHORTCHAR; v: ARRAY 80 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		num[0] := SHORT(CHR(48 + status DIV 100)); num[1] := SHORT(CHR(48 + status DIV 10 MOD 10));
		num[2] := SHORT(CHR(48 + status MOD 10)); num[3] := 0X;
		hp := 0;
		ok := QP.Prefix(blk, hp) & QP.Encode(blk, hp, ":status", num);
		IF draft02 THEN ok := ok & QP.Encode(blk, hp, "sec-webtransport-http3-draft", "draft02") END;
		IF proto[0] # 0X THEN
			k := 0; v[k] := 22X; INC(k);
			i := 0; WHILE (proto[i] # 0X) & (k < LEN(v) - 2) DO v[k] := proto[i]; INC(k); INC(i) END;
			v[k] := 22X; INC(k); v[k] := 0X;
			ok := ok & QP.Encode(blk, hp, "wt-protocol", v)
		END;
		IF ~ok THEN RETURN FALSE END;
		p := 0; W.PutVar(ob, p, tHeaders); W.PutVar(ob, p, hp);
		S.MOVE(S.ADR(blk[0]), S.ADR(ob[p]), hp); INC(p, hp);
		RETURN x.Send(id, p, fin)
	END Reply;

	PROCEDURE (x: Ext) Reject (id: LONGINT; status: INTEGER), NEW;
		(* отказ на CONNECT: ответ с концом потока и просьба не слать больше *)
		VAR ok: BOOLEAN;
	BEGIN
		ok := x.Reply(id, status, FALSE, "", TRUE);
		x.h3.c.StopSending(id, H3.eRejected)
	END Reject;

	(* --- завершение --- *)

	PROCEDURE (x: Ext) KillStream (st: Strm), NEW;
		(* сессия закончилась: поток сброшен с WT_SESSION_GONE *)
	BEGIN
		IF st.hs = hsDead THEN RETURN END;
		IF ~st.txDone THEN x.ResetOut(st, T.errSessionGone) END;
		IF ~st.rxDone THEN x.h3.c.StopSending(st.id, T.errSessionGone) END;
		IF ~st.reset THEN st.SetReset(-1) END;
		IF st.blocked THEN st.blocked := FALSE; DEC(x.nblocked) END;
		st.hs := hsDead; st.txDone := TRUE; st.rxDone := TRUE		(* остаётся в таблице: см. Readable *)
	END KillStream;

	PROCEDURE (x: Ext) Finish (s: Sess; code: LONGINT; IN msg: ARRAY OF SHORTCHAR; byUs: BOOLEAN), NEW;
		(* сессия закончилась: потоки сброшены, слушатель извещён, запрос забыт *)
		VAR i: INTEGER;
	BEGIN
		IF s.ended THEN RETURN END;
		s.ended := TRUE;
		x.RemoveSess(s);
		FOR i := s.n - 1 TO 0 BY -1 DO x.KillStream(s.strms[i]); s.strms[i] := NIL END;
		s.n := 0;
		s.Ended(code, msg, byUs);
		x.h3.Drop(s.rid)
	END Finish;

	PROCEDURE (x: Ext) MaybeRelease (st: Strm), NEW;
		(* обе половины потока закончены: из таблиц убран *)
	BEGIN
		IF st.rxDone & st.txDone & (st.hs # hsDead) THEN
			IF st.blocked THEN st.blocked := FALSE; DEC(x.nblocked) END;
			st.hs := hsDead;
			x.Unregister(st);
			IF st.sess # NIL THEN st.sess.RemoveStream(st) END
		END
	END MaybeRelease;

	(* --- поток --- *)

	PROCEDURE (st: Strm) More* (VAR b: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT fin: BOOLEAN);
		VAR c: Q.Conn;
	BEGIN
		n := 0; fin := st.finSeen;
		IF (st.hs # hsLive) OR (max <= 0) THEN RETURN END;
		c := st.x.h3.c;
		c.Read(st.id, b, beg, max, n, fin);
		IF fin & ~st.finSeen THEN st.finSeen := TRUE; st.SetFin; st.rxDone := TRUE; st.x.MaybeRelease(st) END
	END More;

	PROCEDURE (st: Strm) Write* (IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN): INTEGER;
		VAR n: INTEGER;
	BEGIN
		IF (st.hs # hsLive) OR st.txDone THEN RETURN -1 END;
		n := st.x.h3.c.Write(st.id, b, beg, len, fin);
		IF n < 0 THEN RETURN -1 END;
		IF n < len THEN
			IF ~st.blocked THEN st.blocked := TRUE; INC(st.x.nblocked) END
		ELSIF fin THEN st.txDone := TRUE; st.x.MaybeRelease(st) END;
		RETURN n
	END Write;

	PROCEDURE (st: Strm) Reset* (code: LONGINT);
	BEGIN
		IF (st.hs # hsLive) OR st.txDone THEN RETURN END;
		st.x.ResetOut(st, T.AppToHttp(code));
		st.txDone := TRUE; st.x.MaybeRelease(st)
	END Reset;

	PROCEDURE (st: Strm) StopSending* (code: LONGINT);
	BEGIN
		IF (st.hs # hsLive) OR st.rxDone THEN RETURN END;
		st.x.h3.c.StopSending(st.id, T.AppToHttp(code));
		st.rxDone := TRUE; st.x.MaybeRelease(st)
	END StopSending;

	PROCEDURE (x: Ext) Event (st: Strm), NEW;
		(* что-то изменилось на живом потоке: сброс, STOP_SENDING, данные, конец *)
		VAR q: Q.Stream; code: LONGINT; s: Sess;
	BEGIN
		s := st.sess;
		q := x.h3.c.Get(st.id);
		IF q # NIL THEN
			IF q.Reset() & ~st.reset THEN
				IF ~T.HttpToApp(q.ResetCode(), code) THEN code := -1 END;
				st.SetReset(code); st.rxDone := TRUE
			END;
			IF q.Stopped() & ~st.stopped THEN
				IF ~T.HttpToApp(q.StopCode(), code) THEN code := -1 END;
				st.SetStopped(code); st.txDone := TRUE
			END
		END;
		s.ep.l.Readable(s, st);
		x.MaybeRelease(st)
	END Event;

	(* --- привязка потока к сессии --- *)

	PROCEDURE (x: Ext) Attach (st: Strm; s: Sess), NEW;
		VAR bidi: BOOLEAN;
	BEGIN
		bidi := st.id MOD 4 < 2;
		st.sess := s; st.hs := hsLive;
		st.Bind(s, st.id, bidi, FALSE);
		s.AddStream(st);
		s.ep.l.Incoming(s, st);
		IF (st.hs = hsLive) & (s.state # T.stClosed) THEN x.Event(st) END
	END Attach;

	PROCEDURE (x: Ext) AttachPending (s: Sess), NEW;
		VAR i, j: INTEGER; st: Strm;
	BEGIN
		i := 0;
		WHILE i < x.npend DO
			st := x.pend[i];
			IF st.sid = s.rid THEN
				x.pend[i] := x.pend[x.npend - 1]; x.pend[x.npend - 1] := NIL; DEC(x.npend);
				x.Attach(st, s)
			ELSE INC(i) END
		END
	END AttachPending;

	PROCEDURE (x: Ext) Bound (st: Strm), NEW;
		(* номер сессии потока известен *)
		VAR s: Sess;
	BEGIN
		IF st.sid MOD 4 # 0 THEN x.h3.c.Close(H3.eIdError, "WebTransport session id"); RETURN END;
		s := x.FindSess(st.sid);
		IF (s # NIL) & ~s.ended THEN x.Attach(st, s)
		ELSIF x.npend < maxPending THEN
			IF x.pend = NIL THEN NEW(x.pend, maxPending) END;
			st.hs := hsPend; x.pend[x.npend] := st; INC(x.npend)
		ELSE
			INC(rejectedStreams);
			IF st.bidi THEN x.h3.c.ResetStream(st.id, T.errBufferedRejected) END;		(* у чужого одностороннего потока нашей стороны отправки нет *)
			x.h3.c.StopSending(st.id, T.errBufferedRejected);
			st.hs := hsDead		(* остаётся в таблице: ещё идущие данные и конец потока гасит Readable *)
		END
	END Bound;

	PROCEDURE (x: Ext) HdrFeed (st: Strm; IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN), NEW;
		(* байты после типа или признака: номер сессии (целое переменной длины), остальное — данные потока *)
		VAR k, p: INTEGER; v: LONGINT;
	BEGIN
		k := 0;
		WHILE (k < len) & (st.hs = hsHdr) DO
			IF st.nhdr = 0 THEN st.need := SHORT(ASH(1, (b[beg + k] MOD 256) DIV 64)) END;
			st.hdr[st.nhdr] := b[beg + k]; INC(st.nhdr); INC(k);
			IF st.nhdr = st.need THEN
				p := 0; IF W.GetVar(st.hdr, p, st.nhdr, v) THEN st.sid := v END;
				st.hs := hsPend		(* временно: Bound решит *)
			END
		END;
		IF st.hs # hsHdr THEN
			IF k < len THEN st.Feed(b, beg + k, len - k) END;
			IF fin THEN st.finSeen := TRUE; st.SetFin; st.rxDone := TRUE END;
			x.Bound(st)
		ELSIF fin THEN
			(* поток кончился, не дойдя до номера сессии *)
			st.hs := hsDead; x.Unregister(st)
		END
	END HdrFeed;

	PROCEDURE (x: Ext) ReadHdr (st: Strm), NEW;
		VAR n: INTEGER; fin: BOOLEAN;
	BEGIN
		x.h3.c.Read(st.id, hb, 0, LEN(hb), n, fin);
		IF (n > 0) OR fin THEN x.HdrFeed(st, hb, 0, n, fin) END
	END ReadHdr;

	PROCEDURE (x: Ext) NewPeerStream (id: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN), NEW;
		VAR st: Strm;
	BEGIN
		NEW(st); st.x := x; st.pos := -1; st.hs := hsHdr;
		st.Bind(NIL, id, id MOD 4 < 2, FALSE);
		IF id MOD 4 >= 2 THEN st.txDone := TRUE END;
		x.Register(st);
		x.HdrFeed(st, b, beg, len, fin)
	END NewPeerStream;

	(* --- H3.Ext --- *)

	PROCEDURE (e: Ext) Fork* (s: H3.Session): H3.Ext;
		VAR x: Ext;
	BEGIN
		NEW(x); x.ep := e.ep; x.h3 := s; x.client := ~s.server;
		NEW(x.sess, 4);
		RETURN x
	END Fork;

	PROCEDURE (e: Ext) Settings* (s: H3.Session; VAR b: ARRAY OF BYTE; VAR p: INTEGER);
	BEGIN
		IF ~e.client THEN W.PutVar(b, p, setEnableCP); W.PutVar(b, p, 1) END;
		W.PutVar(b, p, setH3Datagram); W.PutVar(b, p, 1);
		W.PutVar(b, p, setH3DatagramDraft); W.PutVar(b, p, 1);
		W.PutVar(b, p, setEnableWT); W.PutVar(b, p, 1);
		W.PutVar(b, p, setWtEnabled); W.PutVar(b, p, 1);
		IF ~e.client THEN W.PutVar(b, p, setMaxSessions); W.PutVar(b, p, e.ep.maxPerConn) END
	END Settings;

	PROCEDURE (e: Ext) Connect* (s: H3.Session; id: LONGINT): BOOLEAN;
		VAR proto, scheme, path, auth, origin, avail, tmp: ARRAY 256 OF SHORTCHAR; ws: Sess; d02: BOOLEAN; i, k: INTEGER;
			q: ARRAY 66 OF SHORTCHAR; found: BOOLEAN;
	BEGIN
		IF e.client THEN RETURN FALSE END;
		IF ~H3.Field(":protocol", proto) OR ~((proto = "webtransport") OR (proto = "webtransport-h3")) THEN
			e.Reject(id, 501); RETURN TRUE
		END;
		IF ~H3.Field(":path", path) OR (path = "") OR ~H3.Field(":scheme", scheme) OR (scheme # "https") THEN
			e.Reject(id, 400); RETURN TRUE
		END;
		IF ~H3.Field(":authority", auth) THEN auth := "" END;
		IF ~H3.Field("origin", origin) THEN origin := "" END;
		IF ~H3.Field("wt-available-protocols", avail) THEN avail := "" END;
		d02 := H3.Field("sec-webtransport-http3-draft02", tmp);
		IF e.nsess >= e.ep.maxPerConn THEN e.Reject(id, 429); RETURN TRUE END;
		NEW(ws); ws.Init(e.ep, TRUE, path, origin, avail); ws.x := e; ws.rid := id;
		IF ~ws.Admit() THEN e.Reject(id, 403); RETURN TRUE END;
		(* подпротокол, выбранный слушателем, должен быть в списке клиента *)
		IF ws.chosen[0] # 0X THEN
			k := 0; q[k] := 22X; INC(k);
			i := 0; WHILE (ws.chosen[i] # 0X) & (k < LEN(q) - 2) DO q[k] := ws.chosen[i]; INC(k); INC(i) END;
			q[k] := 22X; INC(k); q[k] := 0X;
			found := FALSE; i := 0;
			WHILE ~found & (avail[i] # 0X) DO
				k := 0; WHILE (q[k] # 0X) & (avail[i + k] = q[k]) DO INC(k) END;
				IF q[k] = 0X THEN found := TRUE ELSE INC(i) END
			END;
			IF ~found THEN ws.chosen[0] := 0X END
		END;
		IF ~e.Reply(id, 200, d02, ws.chosen, FALSE) THEN
			ws.Ended(-1, "reply failed", TRUE); e.h3.c.ResetStream(id, H3.eInternal); RETURN TRUE
		END;
		e.AddSess(ws);
		ws.Opened();
		e.AttachPending(ws);
		RETURN TRUE
	END Connect;

	PROCEDURE (e: Ext) Response* (s: H3.Session; id: LONGINT; status: INTEGER);
		VAR ws: Sess;
	BEGIN
		ws := e.FindSess(id);
		IF ws = NIL THEN RETURN END;
		IF (status >= 200) & (status < 300) THEN
			ws.Opened(); e.AttachPending(ws)
		ELSE
			e.Finish(ws, -1, "session rejected", FALSE);
			e.h3.c.ResetStream(id, H3.eCancelled)
		END
	END Response;

	PROCEDURE (s: Sess) Fail (code: LONGINT), NEW;
		(* ошибка на потоке CONNECT: поток сброшен, сессия закончена *)
	BEGIN
		s.x.h3.c.ResetStream(s.rid, code);
		s.x.h3.c.StopSending(s.rid, code);
		s.x.Finish(s, -1, "session error", TRUE)
	END Fail;

	PROCEDURE (e: Ext) Capsules* (s: H3.Session; id: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER);
		VAR ws: Sess; typ, code: LONGINT; cb2, cl, r: INTEGER; msg: ARRAY 256 OF SHORTCHAR; buf: T.Bytes; p: INTEGER;
	BEGIN
		ws := e.FindSess(id);
		IF (ws = NIL) OR ws.ended THEN RETURN END;
		IF ws.closeSeen THEN ws.Fail(H3.eMessage); RETURN END;
		IF ~ws.caps.Add(b, beg, len) THEN ws.Fail(H3.eLoad); RETURN END;
		LOOP
			r := ws.caps.Next(typ, cb2, cl);
			IF r = T.capNeed THEN EXIT END;
			IF r = T.capBad THEN ws.Fail(H3.eLoad); RETURN END;
			buf := ws.caps.Buf();
			IF typ = T.cClose THEN
				IF ~T.ParseClose(buf^, cb2, cl, code, msg) THEN ws.Fail(H3.eMessage); RETURN END;
				ws.closeSeen := TRUE;
				ws.caps.Done;
				p := 0;
				IF e.h3.c.Write(id, ob, 0, 0, TRUE) < 0 THEN END;		(* наш конец потока: сессия закрывается вместе *)
				e.Finish(ws, code, msg, FALSE);
				RETURN
			ELSIF typ = T.cDrain THEN ws.Drained
			ELSIF typ = T.cDatagram THEN ws.GotDatagram(buf^, cb2, cl)
			END;
			ws.caps.Done;
			IF ws.ended THEN RETURN END
		END
	END Capsules;

	PROCEDURE (e: Ext) RequestEnd* (s: H3.Session; id: LONGINT; reset: BOOLEAN);
		VAR ws: Sess; code: LONGINT;
	BEGIN
		ws := e.FindSess(id);
		IF ws = NIL THEN e.h3.Drop(id); RETURN END;
		IF ws.ended THEN RETURN END;
		IF reset THEN code := -1 ELSE
			code := 0;
			IF e.h3.c.Write(id, ob, 0, 0, TRUE) < 0 THEN END
		END;
		e.Finish(ws, code, "", FALSE)
	END RequestEnd;

	PROCEDURE (e: Ext) UniStream* (s: H3.Session; id, typ: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN): BOOLEAN;
	BEGIN
		IF typ # typUni THEN RETURN FALSE END;
		e.NewPeerStream(id, b, beg, len, fin);
		RETURN TRUE
	END UniStream;

	PROCEDURE (e: Ext) BidiStream* (s: H3.Session; id: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER; fin: BOOLEAN): BOOLEAN;
	BEGIN
		e.NewPeerStream(id, b, beg, len, fin);
		RETURN TRUE
	END BidiStream;

	PROCEDURE (x: Ext) Discard (st: Strm), NEW;
		(* поток закончен или отвергнут: остаток читается и выбрасывается, чтобы QUIC вернул окно и закрыл поток; когда QUIC его
			забыл — запись убрана *)
		VAR n: INTEGER; fin: BOOLEAN;
	BEGIN
		REPEAT x.h3.c.Read(st.id, hb, 0, LEN(hb), n, fin) UNTIL n = 0;
		IF x.h3.c.Get(st.id) = NIL THEN x.Unregister(st) END
	END Discard;

	PROCEDURE (e: Ext) Readable* (s: H3.Session; id: LONGINT): BOOLEAN;
		VAR st: Strm;
	BEGIN
		st := e.Lookup(id);
		IF st = NIL THEN RETURN FALSE END;
		CASE st.hs OF
			hsHdr: e.ReadHdr(st)
		| hsLive: e.Event(st)
		| hsDead: e.Discard(st)
		ELSE
		END;
		RETURN TRUE
	END Readable;

	PROCEDURE (e: Ext) Datagram* (s: H3.Session; IN b: ARRAY OF BYTE; beg, len: INTEGER);
		VAR q: LONGINT; p: INTEGER; ws: Sess;
	BEGIN
		p := beg;
		IF ~W.GetVar(b, p, beg + len, q) THEN INC(dropped); RETURN END;
		ws := e.FindSess(q * 4);
		IF (ws = NIL) OR ws.ended THEN INC(dropped); RETURN END;
		ws.GotDatagram(b, p, beg + len - p)
	END Datagram;

	PROCEDURE (e: Ext) Writable* (s: H3.Session);
		VAR i, j: INTEGER; ws: Sess; st: Strm;
	BEGIN
		IF e.nblocked = 0 THEN RETURN END;
		FOR i := e.nsess - 1 TO 0 BY -1 DO
			IF i < e.nsess THEN
				ws := e.sess[i];
				j := 0;
				WHILE (e.nblocked > 0) & (j < ws.n) DO
					st := ws.strms[j];
					IF st.blocked THEN
						st.blocked := FALSE; DEC(e.nblocked);
						ws.ep.l.Writable(ws, st)
					END;
					IF (j < ws.n) & (ws.strms[j] = st) THEN INC(j) END
				END
			END
		END
	END Writable;

	PROCEDURE (e: Ext) Closed* (s: H3.Session);
		VAR ws: Sess;
	BEGIN
		WHILE e.nsess > 0 DO
			ws := e.sess[e.nsess - 1];
			e.Finish(ws, -1, "connection closed", FALSE)
		END
	END Closed;

	(* --- сессия: что видит приложение --- *)

	PROCEDURE (s: Sess) OpenStream* (bidi: BOOLEAN): T.Stream;
		VAR qid: LONGINT; st: Strm; p, n: INTEGER; x: Ext;
	BEGIN
		x := s.x;
		IF (s.state # T.stOpen) OR s.ended THEN RETURN NIL END;
		qid := x.h3.c.OpenStream(bidi);
		IF qid < 0 THEN RETURN NIL END;
		NEW(st); st.x := x; st.pos := -1; st.sess := s; st.hs := hsLive;
		st.Bind(s, qid, bidi, TRUE);
		IF ~bidi THEN st.rxDone := TRUE END;
		p := 0;
		IF bidi THEN W.PutVar(ob, p, sigBidi) ELSE W.PutVar(ob, p, typUni) END;
		W.PutVar(ob, p, s.rid);
		n := x.h3.c.Write(qid, ob, 0, p, FALSE);
		IF n # p THEN x.h3.c.ResetStream(qid, T.errBufferedRejected); RETURN NIL END;
		st.thdr := p;
		x.Register(st); s.AddStream(st);
		RETURN st
	END OpenStream;

	PROCEDURE (s: Sess) Export* (IN label: ARRAY OF SHORTCHAR; labelLen: INTEGER; IN ctx: ARRAY OF BYTE; ctxLen: INTEGER;
			VAR out: ARRAY OF BYTE; outLen: INTEGER): BOOLEAN;
		(* экспортёр сессии (draft-ietf-webtrans-http3, «Session-Level Exporter»): экспортёр TLS с меткой «EXPORTER-WebTransport» и
		   контекстом { номер сессии (8 байт), длина метки (1), метка, длина контекста (1), контекст } — на стеке *)
		VAR c, o: ARRAY 530 OF SHORTCHAR; p, i: INTEGER; v: LONGINT;
	BEGIN
		IF (labelLen < 0) OR (labelLen > 255) OR (labelLen > LEN(label)) OR (ctxLen < 0) OR (ctxLen > 255) OR (ctxLen > LEN(ctx))
			OR (outLen <= 0) OR (outLen > LEN(out)) OR (outLen > LEN(o)) THEN RETURN FALSE END;
		v := s.rid;
		FOR i := 7 TO 0 BY -1 DO c[i] := SHORT(CHR(v MOD 256)); v := v DIV 256 END;
		c[8] := SHORT(CHR(labelLen)); p := 9;
		FOR i := 0 TO labelLen - 1 DO c[p] := label[i]; INC(p) END;
		c[p] := SHORT(CHR(ctxLen)); INC(p);
		FOR i := 0 TO ctxLen - 1 DO c[p] := SHORT(CHR(ctx[i] MOD 256)); INC(p) END;
		IF ~s.x.h3.c.Export("EXPORTER-WebTransport", 21, c, p, o, outLen) THEN RETURN FALSE END;
		FOR i := 0 TO outLen - 1 DO out[i] := S.VAL(BYTE, o[i]) END;
		RETURN TRUE
	END Export;

	PROCEDURE (s: Sess) MaxDatagram* (): INTEGER;
		VAR m: INTEGER;
	BEGIN
		IF (s.state # T.stOpen) OR s.ended THEN RETURN 0 END;
		m := s.x.h3.c.MaxDatagram() - W.VarLen(s.rid DIV 4);
		IF m < 0 THEN m := 0 END;
		RETURN m
	END MaxDatagram;

	PROCEDURE (s: Sess) SendDatagram* (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN;
		(* Пред: 0 <= beg, 0 <= len <= LEN(b) - beg — 20 (S.MOVE границ не проверяет) *)
		VAR p: INTEGER;
	BEGIN
		ASSERT((beg >= 0) & (len >= 0) & (len <= LEN(b) - beg), 20);	(* без переноса beg + len *)
		IF (len < 0) OR (len > s.MaxDatagram()) THEN RETURN FALSE END;
		p := 0; W.PutVar(db, p, s.rid DIV 4);
		IF len > 0 THEN S.MOVE(S.ADR(b[beg]), S.ADR(db[p]), len) END;
		RETURN s.x.h3.c.SendDatagram(db, 0, p + len)
	END SendDatagram;

	PROCEDURE (s: Sess) Close* (code: LONGINT; IN msg: ARRAY OF SHORTCHAR);
		VAR p, q, n: INTEGER; x: Ext;
	BEGIN
		x := s.x;
		IF s.ended OR (s.state = T.stClosed) THEN RETURN END;
		q := 0; T.PutClose(cb, q, code, msg);
		p := 0; W.PutVar(ob, p, tData); W.PutVar(ob, p, q);
		S.MOVE(S.ADR(cb[0]), S.ADR(ob[p]), q); INC(p, q);
		n := x.h3.c.Write(s.rid, ob, 0, p, TRUE);
		x.Finish(s, code, msg, TRUE)
	END Close;

	PROCEDURE (s: Sess) Drain* ();
		VAR p, q, n: INTEGER;
	BEGIN
		IF s.ended OR (s.state # T.stOpen) THEN RETURN END;
		q := 0; T.PutHead(cb, q, T.cDrain, 0);
		p := 0; W.PutVar(ob, p, tData); W.PutVar(ob, p, q);
		S.MOVE(S.ADR(cb[0]), S.ADR(ob[p]), q); INC(p, q);
		n := s.x.h3.c.Write(s.rid, ob, 0, p, FALSE)
	END Drain;

	(* --- вход --- *)

	PROCEDURE (x: Ext) Delegates* (mod: Kernel.Module): BOOLEAN;
		(* слушатель — код приложения: сторож выгрузки WebH3 держит его модуль (ADR 0163) *)
	BEGIN
		RETURN (x.ep # NIL) & (x.ep.l # NIL) & (Kernel.TypeOf(x.ep.l^).mod = mod)
	END Delegates;

	PROCEDURE NewExt* (ep: T.Endpoint): H3.Ext;
		(** Прототип расширения для WebH3.Acceptor.SetExt: сервер WebTransport на ep. *)
		VAR x: Ext;
	BEGIN
		NEW(x); x.ep := ep;
		RETURN x
	END NewExt;

	PROCEDURE Attach* (s: H3.Session; ep: T.Endpoint);
		(** Клиент: включить WebTransport на клиентской сессии HTTP/3 (до рукопожатия); слушатель ep получает события клиентских сессий. *)
		VAR x: Ext;
	BEGIN
		x := NewExt(ep)(Ext);
		s.ext := x.Fork(s)
	END Attach;

	PROCEDURE ConnectOn* (s: H3.Session; id: LONGINT; IN token, path, authority, origin: ARRAY OF SHORTCHAR): T.Session;
		(** Клиент: CONNECT на уже открытом двустороннем потоке id (Q.Conn.OpenStream) — когда потоки сессии открываются раньше
			запроса. Остальное как у Connect. *)
		VAR x: Ext; hp, p: INTEGER; ok: BOOLEAN; ws: Sess;
	BEGIN
		IF (s.ext = NIL) OR ~(s.ext IS Ext) OR ~s.ready THEN RETURN NIL END;
		x := s.ext(Ext);
		hp := 0;
		ok := QP.Prefix(blk, hp) & QP.Encode(blk, hp, ":method", "CONNECT") & QP.Encode(blk, hp, ":scheme", "https")
			& QP.Encode(blk, hp, ":authority", authority) & QP.Encode(blk, hp, ":path", path)
			& QP.Encode(blk, hp, ":protocol", token);
		IF origin[0] # 0X THEN ok := ok & QP.Encode(blk, hp, "origin", origin) END;
		IF token = "webtransport" THEN ok := ok & QP.Encode(blk, hp, "sec-webtransport-http3-draft02", "1") END;
		IF ~ok THEN RETURN NIL END;
		p := 0; W.PutVar(ob, p, tHeaders); W.PutVar(ob, p, hp);
		S.MOVE(S.ADR(blk[0]), S.ADR(ob[p]), hp); INC(p, hp);
		IF ~x.Send(id, p, FALSE) THEN RETURN NIL END;
		s.Claim(id);
		NEW(ws); ws.Init(x.ep, FALSE, path, origin, ""); ws.x := x; ws.rid := id;
		x.AddSess(ws);
		RETURN ws
	END ConnectOn;

	PROCEDURE Connect* (s: H3.Session; IN token, path, authority, origin: ARRAY OF SHORTCHAR): T.Session;
		(** Клиент: открыть сессию (расширенный CONNECT с :protocol token — «webtransport» или «webtransport-h3»). NIL — сессия HTTP/3 не
			готова, потоков нет или не включён Attach. Сессия откроется (Listener.Open), когда придёт ответ 2xx. *)
		VAR id: LONGINT; ws: T.Session;
	BEGIN
		IF (s.ext = NIL) OR ~(s.ext IS Ext) OR ~s.ready THEN RETURN NIL END;
		id := s.c.OpenStream(TRUE);
		IF id < 0 THEN RETURN NIL END;
		ws := ConnectOn(s, id, token, path, authority, origin);
		IF ws = NIL THEN s.c.ResetStream(id, H3.eInternal) END;
		RETURN ws
	END Connect;

END WebH3Transport.

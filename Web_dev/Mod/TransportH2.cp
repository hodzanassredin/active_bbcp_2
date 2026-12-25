MODULE Web_devTransportH2;
(** WebTransport поверх HTTP/2 (ADR 0137, draft-ietf-webtrans-http2) по сырому TCP: расширенный CONNECT с :protocol webtransport,
	капсулы на потоке CONNECT, потоки сессии в обе стороны, датаграммы, закрытие, пределы потока данных (SETTINGS клиента,
	WebTransport-Init, WT_MAX_*, пополнение по чтению), порчи капсул, капсулы по одному байту. Клиент кадров — Web_devH2Client:
	капсулы клиента собираются здесь же вручную, так что сверка идёт по байтам черновика, а не по нашему же разбору. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, WebServer, WebH2, T := WebTransport, X := WebTransportH2,
		W := WebQuicWire, H := Web_devH2Client, UnitAssert;

	CONST
		connectWt = ":method=CONNECT|:protocol=webtransport|:scheme=https|:path=/wt|:authority=h2.test|origin=https://h2.test";
		sid = 1;

	TYPE
		L = POINTER TO RECORD (T.Listener) END;
		Guarded = RECORD a: ARRAY 8 OF BYTE; g: ARRAY 600 OF BYTE END;	(* g — память за концом a: Read не должен её трогать *)

	VAR
		srv: WebServer.Server;
		ep: X.Endpoint;
		cli: CommStreams.Stream;
		sSess: T.Session;
		sOpen, sClosed, sIncoming, sDgrams, sDrained, sWritable: INTEGER;
		sCode: LONGINT; sMsg: ARRAY 256 OF SHORTCHAR; sPath: ARRAY 128 OF SHORTCHAR; sOrigin: ARRAY 128 OF SHORTCHAR;
		sRefuse, sEcho, sEchoDg: BOOLEAN;
		sStr: T.Stream; sBuf: ARRAY 4096 OF BYTE; sn: INTEGER; sFin: BOOLEAN;
		sReset, sStopped: BOOLEAN; sResetCode, sStopCode: LONGINT;
		sUniBytes: INTEGER; sLastUni: T.Stream;
		tmp: ARRAY 4096 OF BYTE;
		out: ARRAY 4200 OF BYTE; outLen: INTEGER;
		sHoldUni: BOOLEAN;		(* Readable не читает односторонний поток: байты остаются в буфере приёма *)
		gb: Guarded; rn: INTEGER; rfin: BOOLEAN;

	PROCEDURE (l: L) Accept (s: T.Session): BOOLEAN;
	BEGIN
		RETURN ~sRefuse
	END Accept;

	PROCEDURE (l: L) Open (s: T.Session);
		VAR i: INTEGER;
	BEGIN
		INC(sOpen); sSess := s;
		i := 0; WHILE s.path[i] # 0X DO sPath[i] := s.path[i]; INC(i) END; sPath[i] := 0X;
		i := 0; WHILE s.origin[i] # 0X DO sOrigin[i] := s.origin[i]; INC(i) END; sOrigin[i] := 0X
	END Open;

	PROCEDURE (l: L) Incoming (s: T.Session; st: T.Stream);
	BEGIN
		INC(sIncoming);
		IF st.bidi THEN sStr := st ELSE sLastUni := st END
	END Incoming;

	PROCEDURE Echo;
		VAR k: INTEGER;
	BEGIN
		IF (sStr = NIL) OR ~sEcho THEN RETURN END;
		k := sStr.Write(sBuf, 0, sn, sFin);
		IF k > 0 THEN
			S.MOVE(S.ADR(sBuf[k]), S.ADR(sBuf[0]), sn - k); DEC(sn, k)
		END
	END Echo;

	PROCEDURE (l: L) Readable (s: T.Session; st: T.Stream);
		VAR n: INTEGER; fin: BOOLEAN;
	BEGIN
		IF st.reset & ~sReset THEN sReset := TRUE; sResetCode := st.resetCode END;
		IF st.stopped & ~sStopped THEN sStopped := TRUE; sStopCode := st.stopCode END;
		IF st = sStr THEN
			REPEAT
				st.Read(sBuf, sn, LEN(sBuf) - sn, n, fin); INC(sn, n);
				IF fin THEN sFin := TRUE END
			UNTIL n = 0;
			Echo
		ELSIF (st = sLastUni) & ~sHoldUni THEN
			REPEAT st.Read(tmp, 0, LEN(tmp), n, fin); INC(sUniBytes, n) UNTIL n = 0
		END
	END Readable;

	PROCEDURE (l: L) Writable (s: T.Session; st: T.Stream);
	BEGIN
		INC(sWritable); Echo
	END Writable;

	PROCEDURE (l: L) Datagram (s: T.Session; IN b: ARRAY OF BYTE; beg, len: INTEGER);
		VAR ok: BOOLEAN;
	BEGIN
		INC(sDgrams);
		IF sEchoDg THEN ok := s.SendDatagram(b, beg, len)END
	END Datagram;

	PROCEDURE (l: L) Drained (s: T.Session);
	BEGIN
		INC(sDrained)
	END Drained;

	PROCEDURE (l: L) Closed (s: T.Session);
		VAR i: INTEGER;
	BEGIN
		INC(sClosed); sCode := s.closeCode;
		i := 0; WHILE s.closeMsg[i] # 0X DO sMsg[i] := s.closeMsg[i]; INC(i) END; sMsg[i] := 0X
	END Closed;

	(* --- сервер и клиент --- *)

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

	PROCEDURE Setup (maxData, maxStreamData, maxStreams: LONGINT);
		VAR l: L;
	BEGIN
		srv := WebServer.NewServer(); NEW(l);
		ep := X.NewEndpoint(l, 64);
		IF maxData > 0 THEN ep.SetLimits(maxData, maxStreamData, maxStreams) END;
		srv.Handle("/wt", {1}, TRUE, ep);
		srv.SetLimits(1000, 8192, 16384, 300000);
		WebH2.Install(srv);
		WebH2.EnableH2c(srv, TRUE, TRUE);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		H.idle := Pump; cli := NIL;
		sSess := NIL; sOpen := 0; sClosed := 0; sIncoming := 0; sDgrams := 0; sDrained := 0; sWritable := 0; sCode := -7; sMsg[0] := 0X;
		sRefuse := FALSE; sEcho := FALSE; sEchoDg := FALSE; sStr := NIL; sn := 0; sFin := FALSE; sReset := FALSE; sStopped := FALSE;
		sResetCode := -9; sStopCode := -9; sUniBytes := 0; sLastUni := NIL; sHoldUni := FALSE
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		IF srv # NIL THEN srv.CloseAll; Pump(20); srv := NIL END;
		ep := NIL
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

	PROCEDURE Start (): BOOLEAN;
	BEGIN
		IF ~Connect() THEN RETURN FALSE END;
		H.Open(cli, TRUE);
		RETURN H.UntilCond(1, 3000) & H.UntilCond(2, 3000)
	END Start;

	PROCEDURE UntilStatus (idx, ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (H.status[idx] = 0) & (H.rst[idx] < 0) & (Kernel.Time() - t0 < ms) DO H.Wait(2) END;
		RETURN H.status[idx] # 0
	END UntilStatus;

	PROCEDURE Credit (data, streamData, streams: INTEGER);
		(* параметры SETTINGS клиента: пределы, которыми сервер ограничен при отправке *)
	BEGIN
		H.Settings(2B61H, data); H.Settings(2B62H, streamData); H.Settings(2B63H, streamData); H.Settings(2B66H, streamData);
		H.Settings(2B64H, streams); H.Settings(2B65H, streams)
	END Credit;

	PROCEDURE Open (IN extra: ARRAY OF SHORTCHAR; granted: BOOLEAN): BOOLEAN;
		(* h2c, SETTINGS, расширенный CONNECT; ответ 200 *)
	BEGIN
		IF ~Start() THEN RETURN FALSE END;
		IF granted THEN Credit(100000, 50000, 8) END;
		H.Custom(1, connectWt + extra, FALSE);
		RETURN UntilStatus(0, 3000)
	END Open;

	(* --- капсулы клиента --- *)

	PROCEDURE Cap (typ: LONGINT; IN body: ARRAY OF BYTE; n: INTEGER);
		(* одна капсула в кадре DATA на поток CONNECT *)
	BEGIN
		outLen := 0; T.PutHead(out, outLen, typ, n);
		IF n > 0 THEN S.MOVE(S.ADR(body[0]), S.ADR(out[outLen]), n); INC(outLen, n) END;
		H.Frame(0, 0, sid, out, outLen)
	END Cap;

	PROCEDURE CapVars (typ: LONGINT; a, b, c: LONGINT; n: INTEGER);
		VAR p: INTEGER; body: ARRAY 40 OF BYTE;
	BEGIN
		p := 0;
		IF n > 0 THEN W.PutVar(body, p, a) END;
		IF n > 1 THEN W.PutVar(body, p, b) END;
		IF n > 2 THEN W.PutVar(body, p, c) END;
		Cap(typ, body, p)
	END CapVars;

	PROCEDURE StreamCap (id: LONGINT; fin: BOOLEAN; IN data: ARRAY OF BYTE; n: INTEGER);
		VAR body: ARRAY 4200 OF BYTE; p: INTEGER; typ: LONGINT;
	BEGIN
		p := 0; W.PutVar(body, p, id);
		IF n > 0 THEN S.MOVE(S.ADR(data[0]), S.ADR(body[p]), n); INC(p, n) END;
		IF fin THEN typ := T.cStreamFin ELSE typ := T.cStream END;
		Cap(typ, body, p)
	END StreamCap;

	PROCEDURE Pat (i: INTEGER): BYTE;
	BEGIN
		RETURN S.VAL(BYTE, SHORT((i * 7 + i DIV 251) MOD 256))
	END Pat;

	PROCEDURE Fill (VAR b: ARRAY OF BYTE; n: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO b[i] := Pat(i) END
	END Fill;

	(* --- капсулы сервера --- *)

	PROCEDURE Next (VAR pos: INTEGER; OUT typ: LONGINT; OUT beg, len: INTEGER): BOOLEAN;
		(* следующая целая капсула в принятом потоке CONNECT (H.bodies) *)
		VAR p, e: INTEGER; l: LONGINT; b: POINTER TO ARRAY OF BYTE;
	BEGIN
		b := H.bodies; e := H.bodyLen[0]; p := pos;
		IF ~W.GetVar(b^, p, e, typ) OR ~W.GetVar(b^, p, e, l) OR (p + l > e) THEN RETURN FALSE END;
		beg := p; len := SHORT(l); pos := p + SHORT(l);
		RETURN TRUE
	END Next;

	PROCEDURE Find (typ: LONGINT; OUT beg, len: INTEGER): BOOLEAN;
		(* первая капсула типа typ *)
		VAR pos, b, l: INTEGER; t: LONGINT;
	BEGIN
		pos := 0;
		WHILE Next(pos, t, b, l) DO
			IF t = typ THEN beg := b; len := l; RETURN TRUE END
		END;
		RETURN FALSE
	END Find;

	PROCEDURE Count (typ: LONGINT): INTEGER;
		VAR pos, b, l, n: INTEGER; t: LONGINT;
	BEGIN
		pos := 0; n := 0;
		WHILE Next(pos, t, b, l) DO IF t = typ THEN INC(n) END END;
		RETURN n
	END Count;

	PROCEDURE Var (VAR p: INTEGER; e: INTEGER): LONGINT;
		VAR v: LONGINT; ok: BOOLEAN;
	BEGIN
		ok := W.GetVar(H.bodies^, p, e, v);
		RETURN v
	END Var;

	PROCEDURE UntilCap (typ: LONGINT; ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT; b, l: INTEGER;
	BEGIN
		t0 := Kernel.Time();
		WHILE ~Find(typ, b, l) & (Kernel.Time() - t0 < ms) DO H.Wait(2) END;
		RETURN Find(typ, b, l)
	END UntilCap;

	(* --- тесты --- *)

	PROCEDURE TestSession*;
		VAR b: BOOLEAN;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Start(), "старт");
		UnitAssert.EqualInt(1, H.connectProto, "SETTINGS_ENABLE_CONNECT_PROTOCOL = 1");
		UnitAssert.EqualInt(1048576, H.wtSet[1], "SETTINGS_WT_INITIAL_MAX_DATA");
		UnitAssert.EqualInt(262144, H.wtSet[2], "SETTINGS_WT_INITIAL_MAX_STREAM_DATA_UNI");
		UnitAssert.EqualInt(262144, H.wtSet[3], "BIDI_LOCAL");
		UnitAssert.EqualInt(262144, H.wtSet[6], "BIDI_REMOTE");
		UnitAssert.EqualInt(32, H.wtSet[4], "STREAMS_UNI");
		UnitAssert.EqualInt(32, H.wtSet[5], "STREAMS_BIDI");
		H.Custom(1, connectWt, FALSE);
		UnitAssert.True(UntilStatus(0, 3000), "ответ на CONNECT");
		UnitAssert.EqualInt(200, H.status[0], "200 вместо 101");
		UnitAssert.True(~H.headersEndStream[0] & ~H.ended[0], "поток открыт");
		Pump(20);
		UnitAssert.EqualInt(1, sOpen, "слушатель: сессия открыта");
		UnitAssert.True(sPath = "/wt", "путь");
		UnitAssert.True(sOrigin = "https://h2.test", "Origin");
		b := sSess.server; UnitAssert.True(b, "сервер");
		UnitAssert.EqualInt(T.stOpen, sSess.state, "состояние");
		Teardown
	END TestSession;

	PROCEDURE TestBadProtocol*;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Start(), "старт");
		H.Custom(1, ":method=CONNECT|:protocol=webtransport-x|:scheme=https|:path=/wt|:authority=h2.test", FALSE);
		UnitAssert.True(UntilStatus(0, 3000), "ответ");
		UnitAssert.EqualInt(501, H.status[0], "другой :protocol — 501");
		UnitAssert.EqualInt(0, sOpen, "сессии нет");
		Teardown
	END TestBadProtocol;

	PROCEDURE TestListenerRefuses*;
	BEGIN
		Setup(0, 0, 0); sRefuse := TRUE;
		UnitAssert.True(Start(), "старт");
		H.Custom(1, connectWt, FALSE);
		UnitAssert.True(UntilStatus(0, 3000), "ответ");
		UnitAssert.EqualInt(403, H.status[0], "отказ слушателя — 403");
		UnitAssert.EqualInt(0, sOpen, "не открыта");
		UnitAssert.EqualInt(0, ep.Core().n, "место не занято");
		Teardown
	END TestListenerRefuses;

	PROCEDURE TestBadInit*;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Start(), "старт");
		H.Custom(1, connectWt + "|webtransport-init=u=abc", FALSE);
		UnitAssert.True(UntilStatus(0, 3000), "ответ");
		UnitAssert.EqualInt(400, H.status[0], "WebTransport-Init не разобран — 400");
		Teardown
	END TestBadInit;

	PROCEDURE TestBidiEcho*;
		(* поток клиента (номер 0): данные в капсулах, эхо обратно тем же потоком, конец *)
		VAR d: ARRAY 3000 OF BYTE; i, b, l: INTEGER; pos: INTEGER; t: LONGINT; got: INTEGER; id: LONGINT; ok: BOOLEAN;
	BEGIN
		Setup(0, 0, 0); sEcho := TRUE;
		UnitAssert.True(Open("", TRUE), "сессия");
		Fill(d, 3000);
		StreamCap(0, FALSE, d, 1500);
		FOR i := 0 TO 1499 DO d[i] := Pat(1500 + i) END;
		StreamCap(0, TRUE, d, 1500);
		UnitAssert.True(UntilCap(T.cStreamFin, 3000), "эхо с концом");
		UnitAssert.EqualInt(1, sIncoming, "один поток");
		(* склеить данные эха *)
		pos := 0; got := 0;
		WHILE Next(pos, t, b, l) DO
			IF (t = T.cStream) OR (t = T.cStreamFin) THEN
				i := b; id := Var(i, b + l);
				UnitAssert.True(id = 0, "номер потока эха");
				FOR i := i TO b + l - 1 DO
					IF H.bodies[i] # Pat(got) THEN got := -100000 ELSE INC(got) END
				END
			END
		END;
		UnitAssert.EqualInt(3000, got, "эхо без искажений");
		Teardown
	END TestBidiEcho;

	PROCEDURE TestClientUni*;
		VAR d: ARRAY 700 OF BYTE;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		Fill(d, 700);
		StreamCap(2, TRUE, d, 700);
		Pump(100);
		UnitAssert.EqualInt(1, sIncoming, "сервер увидел поток");
		UnitAssert.EqualInt(700, sUniBytes, "байты дошли");
		UnitAssert.True(sLastUni.rxFin, "конец виден");
		UnitAssert.True(~sLastUni.bidi & ~sLastUni.local, "односторонний чужой");
		Teardown
	END TestClientUni;

	PROCEDURE ReadPast;
	BEGIN sLastUni.Read(gb.a, 0, 500, rn, rfin)	(* 100 байт потока при LEN(gb.a) = 8: 92 легли бы в gb.g *)
	END ReadPast;

	PROCEDURE ReadPastBeg;
	BEGIN sLastUni.Read(gb.a, 4, 8, rn, rfin)
	END ReadPastBeg;

	PROCEDURE TestReadRanges*;
		(* Stream.Read(b, beg, max): 0 <= beg, 0 <= max <= LEN(b) - beg, иначе трап 20, а не запись за концом массива *)
		VAR d: ARRAY 100 OF BYTE; i, k: INTEGER;
	BEGIN
		Setup(0, 0, 0); sHoldUni := TRUE;
		FOR i := 0 TO LEN(gb.g) - 1 DO gb.g[i] := 0 END;
		UnitAssert.True(Open("", TRUE), "сессия");
		FOR i := 0 TO 99 DO d[i] := 55H END;
		StreamCap(2, TRUE, d, 100);
		Pump(100);
		UnitAssert.True(sLastUni # NIL, "поток у сервера");
		IF sLastUni = NIL THEN Teardown; RETURN END;
		sLastUni.Read(gb.a, 0, 8, rn, rfin);
		UnitAssert.EqualInt(8, rn, "в пределах массива читается");
		UnitAssert.Traps(ReadPastBeg, "beg + max > LEN(b) — трап");
		UnitAssert.Traps(ReadPast, "max > LEN(b) - beg — трап, а не запись за концом массива");
		k := 0; FOR i := 0 TO LEN(gb.g) - 1 DO IF gb.g[i] # 0 THEN INC(k) END END;
		UnitAssert.EqualInt(0, k, "байт за концом массива изменено");
		Teardown
	END TestReadRanges;

	PROCEDURE TestServerStreams*;
		(* потоки сервера: номера 1 (двусторонний) и 3 (односторонний); данные и конец; ответ клиента в двусторонний *)
		VAR st, sb: T.Stream; d: ARRAY 64 OF BYTE; k, b, l, pos: INTEGER; t: LONGINT; n: INTEGER;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		Fill(d, 64);
		st := sSess.OpenStream(FALSE);
		UnitAssert.True(st # NIL, "односторонний");
		k := st.Write(d, 0, 50, TRUE);
		UnitAssert.EqualInt(50, k, "записано");
		sb := sSess.OpenStream(TRUE);
		UnitAssert.True(sb # NIL, "двусторонний");
		k := sb.Write(d, 0, 20, FALSE);
		UnitAssert.EqualInt(20, k, "записано 20");
		UnitAssert.True(UntilCap(T.cStreamFin, 3000), "односторонний дошёл с концом");
		Pump(20);
		pos := 0; n := 0;
		WHILE Next(pos, t, b, l) DO
			IF (t = T.cStream) OR (t = T.cStreamFin) THEN
				k := b;
				IF Var(k, b + l) = 3 THEN INC(n, 100); UnitAssert.True(t = T.cStreamFin, "FIN у односторонного") ELSE INC(n) END
			END
		END;
		UnitAssert.EqualInt(101, n, "потоки 3 (конец) и 1 (без конца)");
		(* ответ клиента в двусторонний поток сервера: номер 1 *)
		sStr := NIL;
		StreamCap(1, TRUE, d, 10);
		Pump(100);
		UnitAssert.EqualInt(0, sIncoming, "чужого потока нет: поток 1 свой");
		UnitAssert.True(sb.rxFin, "ответ клиента прочитан до конца");
		Teardown
	END TestServerStreams;

	PROCEDURE TestDatagrams*;
		VAR d: ARRAY 400 OF BYTE; i, n: INTEGER; pos, b, l: INTEGER; t: LONGINT; total: INTEGER;
	BEGIN
		Setup(0, 0, 0); sEchoDg := TRUE;
		UnitAssert.True(Open("", TRUE), "сессия");
		Fill(d, 400);
		FOR i := 1 TO 10 DO Cap(T.cDatagram, d, 30 * i) END;
		Pump(200); H.Wait(100);
		UnitAssert.EqualInt(10, sDgrams, "сервер принял 10");
		UnitAssert.True(sSess.MaxDatagram() > 1000, "предел тела");
		pos := 0; n := 0; total := 0;
		WHILE Next(pos, t, b, l) DO IF t = T.cDatagram THEN INC(n); INC(total, l) END END;
		UnitAssert.EqualInt(10 * 100000 + 30 * 55, n * 100000 + total, "эхо: число и сумма длин");
		Teardown
	END TestDatagrams;

	PROCEDURE TestCloseFromClient*;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		outLen := 0; T.PutClose(out, outLen, 4321, "client done");
		H.Frame(0, 0, sid, out, outLen);
		UnitAssert.True(H.Until(1, 3000), "сервер закончил поток");
		Pump(50);
		UnitAssert.EqualInt(1, sClosed, "слушатель закрыт");
		UnitAssert.True(sCode = 4321, "код");
		UnitAssert.True(sMsg = "client done", "сообщение");
		UnitAssert.EqualInt(0, ep.Core().n, "место освобождено");
		Teardown
	END TestCloseFromClient;

	PROCEDURE TestCloseFromServer*;
		VAR b, l, p: INTEGER; code: LONGINT; msg: ARRAY 256 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		sSess.Close(77, "bye");
		UnitAssert.True(H.Until(1, 3000), "поток закончен");
		UnitAssert.True(Find(T.cClose, b, l), "капсула CLOSE");
		ok := T.ParseClose(H.bodies^, b, l, code, msg);
		UnitAssert.True(ok & (code = 77) & (msg = "bye"), "код и сообщение");
		Pump(50);
		UnitAssert.EqualInt(1, sClosed, "слушатель закрыт один раз");
		UnitAssert.EqualInt(0, ep.Core().n, "место освобождено");
		Teardown
	END TestCloseFromServer;

	PROCEDURE TestDrain*;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		Cap(T.cDrain, tmp, 0);
		Pump(100);
		UnitAssert.EqualInt(1, sDrained, "сервер извещён");
		UnitAssert.EqualInt(T.stOpen, sSess.state, "сессия открыта");
		sSess.Drain;
		UnitAssert.True(UntilCap(T.cDrain, 3000), "капсула DRAIN у клиента");
		Teardown
	END TestDrain;

	PROCEDURE TestStopSendingAndReset*;
		(* WT_STOP_SENDING клиента: сервер отвечает WT_RESET_STREAM с тем же кодом; WT_RESET_STREAM клиента виден приложению *)
		VAR d: ARRAY 8 OF BYTE; b, l, p: INTEGER; id, code, rs: LONGINT;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		d[0] := 1;
		StreamCap(0, FALSE, d, 1);
		Pump(100);
		UnitAssert.True(sStr # NIL, "поток у сервера");
		CapVars(T.cStop, 0, 4660, 0, 2);
		UnitAssert.True(UntilCap(T.cReset, 3000), "WT_RESET_STREAM в ответ");
		UnitAssert.True(Find(T.cReset, b, l), "найден");
		p := b; id := Var(p, b + l); code := Var(p, b + l); rs := Var(p, b + l);
		UnitAssert.EqualInt(0, SHORT(id), "поток");
		UnitAssert.EqualInt(4660, SHORT(code), "код");
		UnitAssert.True(sStopped & (sStopCode = 4660), "приложение видит STOP_SENDING");
		CapVars(T.cReset, 0, 1234, 1, 3);
		Pump(100);
		UnitAssert.True(sReset & (sResetCode = 1234), "приложение видит сброс");
		Teardown
	END TestStopSendingAndReset;

	(* --- пределы --- *)

	PROCEDURE TestNoCreditNoSend*;
		(* клиент не дал ни одного предела: потоков сервер открыть не может, пока не придёт WT_MAX_STREAMS; потом данные — только в пределах *)
		VAR st: T.Stream; d: ARRAY 100 OF BYTE; k: INTEGER;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", FALSE), "сессия");
		Fill(d, 100);
		UnitAssert.True(sSess.OpenStream(TRUE) = NIL, "потоков нет: предел 0");
		CapVars(T.cMaxStreamsBidi, 2, 0, 0, 1);
		Pump(100);
		st := sSess.OpenStream(TRUE);
		UnitAssert.True(st # NIL, "после WT_MAX_STREAMS");
		UnitAssert.True(sSess.OpenStream(TRUE) # NIL, "второй");
		UnitAssert.True(sSess.OpenStream(TRUE) = NIL, "третий — сверх предела");
		k := st.Write(d, 0, 100, FALSE);
		UnitAssert.EqualInt(0, k, "данных нельзя: ни предела сессии, ни потока");
		CapVars(T.cMaxData, 60, 0, 0, 1);
		CapVars(T.cMaxStreamData, 1, 40, 0, 2);
		Pump(100);
		UnitAssert.True(sWritable > 0, "Writable после кредита");
		k := st.Write(d, 0, 100, FALSE);
		UnitAssert.EqualInt(40, k, "ровно предел потока");
		Teardown
	END TestNoCreditNoSend;

	PROCEDURE TestBlockedCapsules*;
		(* упёрлись в предел второй стороны — капсулы *_BLOCKED с этим пределом, по одной на значение (draft-ietf-webtrans-http2, 5.6) *)
		VAR st: T.Stream; d: ARRAY 100 OF BYTE; k, b, l, p: INTEGER;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", FALSE), "сессия");
		Fill(d, 100);
		UnitAssert.True(sSess.OpenStream(TRUE) = NIL, "потоков нет: предел 0");
		UnitAssert.True(sSess.OpenStream(TRUE) = NIL, "и снова");
		UnitAssert.True(sSess.OpenStream(FALSE) = NIL, "односторонних тоже");
		UnitAssert.True(UntilCap(T.cStreamsBlockedUni, 3000), "WT_STREAMS_BLOCKED (uni)");
		UnitAssert.EqualInt(1, Count(T.cStreamsBlockedBidi), "WT_STREAMS_BLOCKED (bidi) один раз на предел");
		UnitAssert.True(Find(T.cStreamsBlockedBidi, b, l), "bidi"); p := b; UnitAssert.EqualInt(0, Var(p, b + l), "предел 0");
		CapVars(T.cMaxStreamsBidi, 1, 0, 0, 1);
		Pump(100);
		st := sSess.OpenStream(TRUE);
		UnitAssert.True(st # NIL, "после WT_MAX_STREAMS");
		UnitAssert.True(sSess.OpenStream(TRUE) = NIL, "второй — сверх предела 1");
		k := st.Write(d, 0, 100, FALSE);
		UnitAssert.EqualInt(0, k, "данных нельзя");
		k := st.Write(d, 0, 100, FALSE);
		CapVars(T.cMaxData, 60, 0, 0, 1);
		CapVars(T.cMaxStreamData, 1, 40, 0, 2);
		Pump(100);
		k := st.Write(d, 0, 100, FALSE);
		UnitAssert.EqualInt(40, k, "ровно предел потока");
		k := st.Write(d, 0, 100, FALSE);
		UnitAssert.True(UntilCap(T.cDataBlocked, 3000), "WT_DATA_BLOCKED");
		Pump(50);
		UnitAssert.EqualInt(2, Count(T.cStreamsBlockedBidi), "WT_STREAMS_BLOCKED (bidi): пределы 0 и 1");
		UnitAssert.EqualInt(2, Count(T.cDataBlocked), "WT_DATA_BLOCKED: пределы 0 и 60, по разу");
		UnitAssert.True(Find(T.cDataBlocked, b, l), "data"); p := b; UnitAssert.EqualInt(0, Var(p, b + l), "предел сессии 0");
		UnitAssert.EqualInt(2, Count(T.cStreamDataBlocked), "WT_STREAM_DATA_BLOCKED: пределы 0 и 40");
		UnitAssert.True(Find(T.cStreamDataBlocked, b, l), "stream"); p := b;
		UnitAssert.EqualInt(1, Var(p, b + l), "номер потока");
		UnitAssert.EqualInt(0, Var(p, b + l), "предел потока 0");
		Teardown
	END TestBlockedCapsules;

	PROCEDURE TestInitHeader*;
		(* WebTransport-Init: u, bl, br — начальные пределы потоков *)
		VAR st: T.Stream; d: ARRAY 100 OF BYTE; k: INTEGER;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Start(), "старт");
		H.Settings(2B61H, 1000); H.Settings(2B65H, 4); H.Settings(2B64H, 4);
		H.Custom(1, connectWt + "|webtransport-init=u=30; bl=20, br=10", FALSE);
		UnitAssert.True(UntilStatus(0, 3000), "ответ");
		Pump(20);
		Fill(d, 100);
		st := sSess.OpenStream(TRUE);
		UnitAssert.True(st # NIL, "двусторонний");
		k := st.Write(d, 0, 100, FALSE);
		UnitAssert.EqualInt(10, k, "br: поток, открытый сервером");
		st := sSess.OpenStream(FALSE);
		k := st.Write(d, 0, 100, FALSE);
		UnitAssert.EqualInt(30, k, "u: односторонний");
		Teardown
	END TestInitHeader;

	PROCEDURE TestClientExceedsData*;
		(* клиент шлёт больше объявленного предела потока данных: сессия закрыта с WT_FLOW_CONTROL_ERROR *)
		VAR d: ARRAY 1200 OF BYTE; b, l, p: INTEGER; code: LONGINT; msg: ARRAY 256 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		Setup(1000, 100000, 8);
		UnitAssert.True(Open("", TRUE), "сессия");
		Fill(d, 1200);
		StreamCap(0, FALSE, d, 1100);
		UnitAssert.True(UntilCap(T.cClose, 3000), "CLOSE");
		UnitAssert.True(Find(T.cClose, b, l), "найден");
		ok := T.ParseClose(H.bodies^, b, l, code, msg);
		UnitAssert.True(ok & (code = T.errFlowControl), "WT_FLOW_CONTROL_ERROR");
		UnitAssert.True(H.Until(1, 3000), "поток закончен");
		Teardown
	END TestClientExceedsData;

	PROCEDURE TestClientExceedsStreamData*;
		VAR d: ARRAY 700 OF BYTE; b, l: INTEGER; code: LONGINT; msg: ARRAY 256 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		Setup(100000, 500, 8);
		UnitAssert.True(Open("", TRUE), "сессия");
		Fill(d, 700);
		StreamCap(0, FALSE, d, 600);
		UnitAssert.True(UntilCap(T.cClose, 3000), "CLOSE");
		UnitAssert.True(Find(T.cClose, b, l), "найден");
		ok := T.ParseClose(H.bodies^, b, l, code, msg);
		UnitAssert.True(ok & (code = T.errFlowControl), "WT_FLOW_CONTROL_ERROR");
		Teardown
	END TestClientExceedsStreamData;

	PROCEDURE TestClientExceedsStreams*;
		VAR d: ARRAY 8 OF BYTE; b, l: INTEGER; code: LONGINT; msg: ARRAY 256 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		Setup(100000, 5000, 2);
		UnitAssert.True(Open("", TRUE), "сессия");
		d[0] := 1;
		StreamCap(0, FALSE, d, 1);
		StreamCap(4, FALSE, d, 1);
		StreamCap(8, FALSE, d, 1);		(* третий двусторонний при пределе 2 *)
		UnitAssert.True(UntilCap(T.cClose, 3000), "CLOSE");
		UnitAssert.EqualInt(2, sIncoming, "потоков принято два");
		UnitAssert.True(Find(T.cClose, b, l), "найден");
		ok := T.ParseClose(H.bodies^, b, l, code, msg);
		UnitAssert.True(ok & (code = T.errFlowControl), "WT_FLOW_CONTROL_ERROR");
		Teardown
	END TestClientExceedsStreams;

	PROCEDURE TestCreditReplenished*;
		(* приложение читает — сервер возвращает кредит: WT_MAX_DATA и WT_MAX_STREAM_DATA *)
		VAR d: ARRAY 700 OF BYTE; i: INTEGER;
	BEGIN
		Setup(1000, 1000, 8);
		UnitAssert.True(Open("", TRUE), "сессия");
		Fill(d, 700);
		FOR i := 1 TO 3 DO StreamCap(0, FALSE, d, 300); Pump(50) END;
		UnitAssert.True(UntilCap(T.cMaxData, 3000), "WT_MAX_DATA");
		UnitAssert.True(Count(T.cMaxStreamData) > 0, "WT_MAX_STREAM_DATA");
		UnitAssert.EqualInt(0, sClosed, "сессия жива: 900 байт при пределе 1000 пополняются");
		Teardown
	END TestCreditReplenished;

	PROCEDURE TestStreamsReplenished*;
		(* закрытые потоки клиента возвращают кредит числа потоков: WT_MAX_STREAMS *)
		VAR d: ARRAY 8 OF BYTE; i: INTEGER;
	BEGIN
		Setup(100000, 5000, 4);
		UnitAssert.True(Open("", TRUE), "сессия");
		d[0] := 1;
		FOR i := 0 TO 2 DO StreamCap(2 + 4 * i, TRUE, d, 1) END;		(* три односторонних, каждый с концом *)
		UnitAssert.True(UntilCap(T.cMaxStreamsUni, 3000), "WT_MAX_STREAMS для односторонних");
		Teardown
	END TestStreamsReplenished;

	(* --- порчи --- *)

	PROCEDURE ExpectClosed (IN m: ARRAY OF CHAR);
	BEGIN
		UnitAssert.True(UntilCap(T.cClose, 3000), m);
		UnitAssert.True(H.Until(1, 3000), "поток закончен");
		Pump(30);
		UnitAssert.EqualInt(1, sClosed, "слушатель: закрыта один раз")
	END ExpectClosed;

	PROCEDURE TestCorruptCloseUtf8*;
		VAR b: ARRAY 8 OF BYTE;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		b[0] := 0; b[1] := 0; b[2] := 0; b[3] := 1; b[4] := S.VAL(BYTE, 0C3H); b[5] := 28H;
		Cap(T.cClose, b, 6);
		ExpectClosed("порченый CLOSE");
		Teardown
	END TestCorruptCloseUtf8;

	PROCEDURE TestCorruptStreamState*;
		(* данные в поток сервера, которого сервер не открывал, и в наш односторонний; пустая капсула без начала и конца *)
		VAR d: ARRAY 8 OF BYTE;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		d[0] := 1;
		StreamCap(1, FALSE, d, 1);		(* номер 1 — поток сервера, не открытый им *)
		ExpectClosed("чужой номер");
		Teardown
	END TestCorruptStreamState;

	PROCEDURE TestCorruptEmptyStream*;
		VAR d: ARRAY 8 OF BYTE;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		StreamCap(0, FALSE, d, 0);		(* пустая капсула, ни открытия, ни конца — ошибка *)
		ExpectClosed("пустая капсула потока");
		Teardown
	END TestCorruptEmptyStream;

	PROCEDURE TestCorruptResetReliable*;
		(* Reliable Size меньше принятого — ошибка сессии *)
		VAR d: ARRAY 8 OF BYTE;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		d[0] := 1; d[1] := 2; d[2] := 3;
		StreamCap(0, FALSE, d, 3);
		CapVars(T.cReset, 0, 5, 1, 3);
		ExpectClosed("Reliable Size меньше принятого");
		Teardown
	END TestCorruptResetReliable;

	PROCEDURE TestCorruptCode*;
		(* код приложения сверх 32 бит *)
		VAR d: ARRAY 8 OF BYTE;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		d[0] := 1;
		StreamCap(0, FALSE, d, 1);
		CapVars(T.cStop, 0, 4294967296, 0, 2);
		ExpectClosed("код больше 32 бит");
		Teardown
	END TestCorruptCode;

	PROCEDURE TestCorruptMaxDecrease*;
		VAR d: ARRAY 8 OF BYTE;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		CapVars(T.cMaxData, 50, 0, 0, 1);
		CapVars(T.cMaxData, 10, 0, 0, 1);		(* предел убыл — WT_FLOW_CONTROL_ERROR *)
		ExpectClosed("WT_MAX_DATA убыл");
		Teardown
	END TestCorruptMaxDecrease;

	PROCEDURE TestOversizeCapsule*;
		VAR b: ARRAY 16 OF BYTE; q: INTEGER;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		q := 0; T.PutHead(b, q, T.cDatagram, T.maxCapsule + 1);
		H.Frame(0, 0, sid, b, q);
		ExpectClosed("капсула сверх предела");
		Teardown
	END TestOversizeCapsule;

	PROCEDURE TestUnknownCapsuleIgnored*;
		VAR b: ARRAY 8 OF BYTE;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		b[0] := 1; b[1] := 2;
		Cap(1234567, b, 2);
		Cap(T.cPadding, b, 2);
		Cap(T.cDatagram, b, 2);
		Pump(100);
		UnitAssert.EqualInt(0, sClosed, "сессия жива");
		UnitAssert.EqualInt(1, sDgrams, "дальше работает");
		Teardown
	END TestUnknownCapsuleIgnored;

	PROCEDURE TestCapsuleByByte*;
		(* капсула DATAGRAM по одному байту в кадрах DATA собирается *)
		VAR b: ARRAY 64 OF BYTE; f: ARRAY 8 OF BYTE; q, i: INTEGER;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		q := 0; T.PutHead(b, q, T.cDatagram, 3); b[q] := 7; b[q + 1] := 8; b[q + 2] := 9; INC(q, 3);
		FOR i := 0 TO q - 1 DO f[0] := b[i]; H.Frame(0, 0, sid, f, 1); Pump(5) END;
		Pump(100);
		UnitAssert.EqualInt(1, sDgrams, "датаграмма собрана");
		UnitAssert.EqualInt(0, sClosed, "сессия жива");
		Teardown
	END TestCapsuleByByte;

	PROCEDURE TestResetConnectStream*;
		(* RST_STREAM на потоке CONNECT — сессия закончена без кода *)
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		H.Rst(1, 8);
		Pump(100);
		UnitAssert.EqualInt(1, sClosed, "сервер извещён");
		UnitAssert.True(sCode = -1, "без кода");
		Teardown
	END TestResetConnectStream;

	PROCEDURE TestSessionEndsWithStreams*;
		(* закрытие сессии сбрасывает её потоки: приложение видит сброс *)
		VAR d: ARRAY 8 OF BYTE;
	BEGIN
		Setup(0, 0, 0);
		UnitAssert.True(Open("", TRUE), "сессия");
		d[0] := 1;
		StreamCap(0, FALSE, d, 1);
		Pump(50);
		UnitAssert.True(sStr # NIL, "поток");
		sSess.Close(0, "");
		UnitAssert.True(sStr.reset, "поток сброшен");
		UnitAssert.True(sStr.Write(d, 0, 1, FALSE) < 0, "запись закрыта");
		UnitAssert.True(sSess.OpenStream(TRUE) = NIL, "новые потоки не открываются");
		Teardown
	END TestSessionEndsWithStreams;

BEGIN
END Web_devTransportH2.

MODULE Web_devH3Transport;
(** WebTransport поверх HTTP/3 целиком в памяти (ADR 0137): клиент WebH3 с WebH3Transport.Attach и сервер (QUIC Endpoint, приёмщик WebH3
	с WebH3Transport.NewExt) обмениваются датаграммами через проход с условным временем. Сессия, двусторонние и односторонние потоки
	в обе стороны, эхо 300 КБ без потерь и с потерями, датаграммы, закрытие с кодом и сообщением с обеих сторон, сброс и
	STOP_SENDING с кодами, пределы сессий, отказ слушателя, потоки раньше CONNECT (в пределах и сверх), неверный номер сессии,
	порченые капсулы (UTF-8, длина), капсулы по одному байту. Сертификат и ключ тестовые (как у Web_devH3). *)

	IMPORT S := SYSTEM, Q := WebQuic, W := WebQuicWire, H3 := WebH3, X := WebH3Transport, T := WebTransport, WebServer, CryptoTLS, UnitAssert;

	CONST
		cliAddr = 7; srvAddr = 9;
		big = 300000;

	TYPE
		SL = POINTER TO RECORD (T.Listener) END;		(* слушатель сервера: эхо потоков и датаграмм *)
		CL = POINTER TO RECORD (T.Listener) END;		(* слушатель клиента: записывает события *)
		Cond = PROCEDURE (): BOOLEAN;

	VAR
		srv: WebServer.Server;
		acc: H3.Acceptor;
		ep: Q.Endpoint; cl: Q.Conn; hs: H3.Session;
		tep, cep: T.Endpoint;
		sctx, cctx: CryptoTLS.Context;
		cert, key: ARRAY 2048 OF SHORTCHAR;
		now: LONGINT;
		dg: ARRAY 2048 OF BYTE;
		cnt, dropMod, dropAt: INTEGER;
		(* сервер *)
		sSess: T.Session; sOpen, sClosed, sDrained: INTEGER; sCode: LONGINT; sMsg: ARRAY 256 OF SHORTCHAR;
		sRefuse: BOOLEAN; sEchoStreams, sEchoDg: BOOLEAN;
		sStr: T.Stream; sBuf: POINTER TO ARRAY OF BYTE; sn, sw: INTEGER; sFin, sFinQ: BOOLEAN;
		sIncoming, sDgrams: INTEGER; sLastUni: T.Stream; sUniBytes: INTEGER;
		sReset: BOOLEAN; sResetCode: LONGINT; sStopped: BOOLEAN; sStopCode: LONGINT;
		sOrigin: ARRAY 128 OF SHORTCHAR; sPath: ARRAY 256 OF SHORTCHAR;
		(* клиент *)
		cSess: T.Session; cOpen, cClosed, cDgrams: INTEGER; cCode: LONGINT; cMsg: ARRAY 256 OF SHORTCHAR;
		cStr: T.Stream; cBuf: POINTER TO ARRAY OF BYTE; cn: INTEGER; cFin: BOOLEAN;
		cIncoming: INTEGER; cIncStr: T.Stream; cIncBytes: INTEGER; cReset: BOOLEAN; cResetCode: LONGINT; cStopped: BOOLEAN; cStopCode: LONGINT;
		cDgBytes: INTEGER;
		dgSmall: ARRAY 8 OF BYTE; dgRes: BOOLEAN;		(* предусловия SendDatagram: короткий массив *)
		extra: POINTER TO ARRAY OF T.Session;

	PROCEDURE Add (VAR d: ARRAY OF SHORTCHAR; IN line: ARRAY OF SHORTCHAR);
		VAR n, i: INTEGER;
	BEGIN
		n := 0; WHILE d[n] # 0X DO INC(n) END;
		i := 0; WHILE line[i] # 0X DO d[n + i] := line[i]; INC(i) END;
		d[n + i] := 0AX; d[n + i + 1] := 0X
	END Add;

	PROCEDURE B2I (b: BOOLEAN): INTEGER;
	BEGIN
		IF b THEN RETURN 1 ELSE RETURN 0 END
	END B2I;

	PROCEDURE Cp (IN a: ARRAY OF SHORTCHAR; OUT d: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (a[i] # 0X) & (i < LEN(d) - 1) DO d[i] := a[i]; INC(i) END;
		d[i] := 0X
	END Cp;

	PROCEDURE Pems;
	BEGIN
		cert[0] := 0X; key[0] := 0X;
		Add(cert, "-----BEGIN CERTIFICATE-----");
		Add(cert, "MIIBlDCCATugAwIBAgIUT6WGCV1t/NfvmcnMP+mnIe8bNBwwCgYIKoZIzj0EAwIw");
		Add(cert, "FDESMBAGA1UEAwwJbG9jYWxob3N0MCAXDTI2MTIwMzAwMjU0N1oYDzIxMjYxMTA5");
		Add(cert, "MDAyNTQ3WjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwWTATBgcqhkjOPQIBBggqhkjO");
		Add(cert, "PQMBBwNCAATFUGflYSUek2R3aKM7lmkqQqsJhXh+9zjK+Ox5X0Xp1cPQ9UVexyT0");
		Add(cert, "2YNNtuJK0MSzqTJFKkgB1iHN0Q0mC78Xo2kwZzAdBgNVHQ4EFgQUMApNgJdfhhER");
		Add(cert, "H7Hgb0arGhqaJuQwHwYDVR0jBBgwFoAUMApNgJdfhhERH7Hgb0arGhqaJuQwDwYD");
		Add(cert, "VR0TAQH/BAUwAwEB/zAUBgNVHREEDTALgglsb2NhbGhvc3QwCgYIKoZIzj0EAwID");
		Add(cert, "RwAwRAIgKqwVG2XW7l7xU8mK1m7HkrrfmUcpxysmUysfqOO/pW0CIAPa+MwGYm4f");
		Add(cert, "K/tai9+UIqSJ4Ejx/g3adRTUNqwnK45N");
		Add(cert, "-----END CERTIFICATE-----");
		Add(key, "-----BEGIN PRIVATE KEY-----");
		Add(key, "MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQg+Lntls2sQ973CvS1");
		Add(key, "i0lkX8btLG8KTA6HpK5wS/X7GoqhRANCAATFUGflYSUek2R3aKM7lmkqQqsJhXh+");
		Add(key, "9zjK+Ox5X0Xp1cPQ9UVexyT02YNNtuJK0MSzqTJFKkgB1iHN0Q0mC78X");
		Add(key, "-----END PRIVATE KEY-----");
	END Pems;

	PROCEDURE Pat (i: INTEGER): BYTE;
	BEGIN
		RETURN S.VAL(BYTE, SHORT((i * 7 + i DIV 251) MOD 256))
	END Pat;

	(* --- слушатель сервера --- *)

	PROCEDURE SFlush;
		(* эхо: принятое обратно в поток sStr; конец — после конца клиента *)
		VAR n: INTEGER;
	BEGIN
		IF (sStr = NIL) OR sFinQ THEN RETURN END;
		n := sStr.Write(sBuf^, sw, sn - sw, sFin);
		IF n > 0 THEN INC(sw, n) END;
		IF sFin & (sw = sn) & (n >= 0) THEN sFinQ := TRUE END
	END SFlush;

	PROCEDURE (l: SL) Accept (s: T.Session): BOOLEAN;
	BEGIN
		Cp(s.path, sPath); Cp(s.origin, sOrigin);
		RETURN ~sRefuse
	END Accept;

	PROCEDURE (l: SL) Open (s: T.Session);
	BEGIN
		INC(sOpen); sSess := s
	END Open;

	PROCEDURE (l: SL) Incoming (s: T.Session; st: T.Stream);
	BEGIN
		INC(sIncoming);
		IF st.bidi & sEchoStreams THEN sStr := st ELSIF ~st.bidi THEN sLastUni := st END
	END Incoming;

	PROCEDURE (l: SL) Readable (s: T.Session; st: T.Stream);
		VAR n: INTEGER; fin: BOOLEAN;
	BEGIN
		IF st.reset & ~sReset THEN sReset := TRUE; sResetCode := st.resetCode END;
		IF st.stopped & ~sStopped THEN sStopped := TRUE; sStopCode := st.stopCode END;
		IF st = sStr THEN
			REPEAT
				st.Read(sBuf^, sn, LEN(sBuf^) - sn, n, fin);
				INC(sn, n);
				IF fin THEN sFin := TRUE END
			UNTIL n = 0;
			SFlush
		ELSIF st = sLastUni THEN
			REPEAT
				st.Read(dg, 0, LEN(dg), n, fin);
				INC(sUniBytes, n)
			UNTIL n = 0
		END
	END Readable;

	PROCEDURE (l: SL) Writable (s: T.Session; st: T.Stream);
	BEGIN
		SFlush
	END Writable;

	PROCEDURE (l: SL) Datagram (s: T.Session; IN b: ARRAY OF BYTE; beg, len: INTEGER);
		VAR ok: BOOLEAN;
	BEGIN
		INC(sDgrams);
		IF sEchoDg THEN ok := s.SendDatagram(b, beg, len) END
	END Datagram;

	PROCEDURE (l: SL) Drained (s: T.Session);
	BEGIN
		INC(sDrained)
	END Drained;

	PROCEDURE (l: SL) Closed (s: T.Session);
	BEGIN
		INC(sClosed); sCode := s.closeCode; Cp(s.closeMsg, sMsg)
	END Closed;

	(* --- слушатель клиента --- *)

	PROCEDURE (l: CL) Open (s: T.Session);
	BEGIN
		INC(cOpen)
	END Open;

	PROCEDURE (l: CL) Incoming (s: T.Session; st: T.Stream);
	BEGIN
		INC(cIncoming); cIncStr := st
	END Incoming;

	PROCEDURE (l: CL) Readable (s: T.Session; st: T.Stream);
		VAR n: INTEGER; fin: BOOLEAN;
	BEGIN
		IF st.reset & ~cReset THEN cReset := TRUE; cResetCode := st.resetCode END;
		IF st.stopped & ~cStopped THEN cStopped := TRUE; cStopCode := st.stopCode END;
		IF st = cStr THEN
			REPEAT
				st.Read(cBuf^, cn, LEN(cBuf^) - cn, n, fin);
				INC(cn, n);
				IF fin THEN cFin := TRUE END
			UNTIL n = 0
		ELSIF st = cIncStr THEN
			REPEAT
				st.Read(dg, 0, LEN(dg), n, fin);
				INC(cIncBytes, n)
			UNTIL n = 0
		END
	END Readable;

	PROCEDURE (l: CL) Datagram (s: T.Session; IN b: ARRAY OF BYTE; beg, len: INTEGER);
	BEGIN
		INC(cDgrams); INC(cDgBytes, len)
	END Datagram;

	PROCEDURE (l: CL) Closed (s: T.Session);
	BEGIN
		INC(cClosed); cCode := s.closeCode; Cp(s.closeMsg, cMsg)
	END Closed;

	(* --- сеть в памяти --- *)

	PROCEDURE Lost (): BOOLEAN;
	BEGIN
		INC(cnt);
		RETURN (dropMod > 0) & (cnt MOD dropMod = dropAt)
	END Lost;

	PROCEDURE Exchange (): BOOLEAN;
		VAR n: INTEGER; to: LONGINT; moved: BOOLEAN;
	BEGIN
		moved := FALSE;
		n := cl.Send(dg, now);
		IF n > 0 THEN
			moved := TRUE;
			IF ~Lost() THEN ep.Datagram(dg, 0, n, cliAddr, now) END
		END;
		n := ep.Poll(dg, to, now);
		IF n > 0 THEN
			moved := TRUE;
			IF ~Lost() THEN cl.Recv(dg, 0, n, srvAddr, now) END
		END;
		RETURN moved
	END Exchange;

	PROCEDURE Step (until: LONGINT): BOOLEAN;
		(* один шаг обмена или переход к ближайшему сроку, но не дальше until (время не перескакивает через срок ожидания, иначе
			простаивающее соединение закрылось бы по тайм-ауту); FALSE — двигаться нечему *)
		VAR t, t1: LONGINT;
	BEGIN
		IF Exchange() THEN INC(now); RETURN TRUE END;
		acc.Tick;
		t := cl.NextTimer();
		IF ep.Count() > 0 THEN
			t1 := ep.NextTimer();
			IF (t < 0) OR ((t1 >= 0) & (t1 < t)) THEN t := t1 END
		END;
		IF t < 0 THEN RETURN FALSE END;
		IF t > until THEN now := until; RETURN FALSE END;
		IF t > now THEN now := t END;
		cl.OnTimer(now); ep.OnTimer(now);
		RETURN TRUE
	END Step;

	PROCEDURE Wait (c: Cond; limitMs: LONGINT): BOOLEAN;
		VAR t0: LONGINT; g: INTEGER;
	BEGIN
		t0 := now; g := 0;
		WHILE ~c() & (now - t0 < limitMs) & (g < 400000) DO
			INC(g);
			IF ~Step(t0 + limitMs) THEN RETURN c() END
		END;
		RETURN c()
	END Wait;

	PROCEDURE Pump (ms: LONGINT);
		(* ход времени ms мс; соединение не простаивает дольше тайм-аута, потому что обмен идёт сам *)
		VAR t0: LONGINT; g: INTEGER;
	BEGIN
		t0 := now; g := 0;
		WHILE (now - t0 < ms) & (g < 400000) DO
			INC(g);
			IF ~Step(t0 + ms) THEN now := t0 + ms END
		END
	END Pump;

	PROCEDURE Setup (maxPer: INTEGER);
		VAR ok: BOOLEAN; c, cc: Q.Config; sl: SL; cll: CL;
	BEGIN
		Pems;
		sctx := CryptoTLS.NewContext();
		ok := sctx.LoadCertificatePem(cert);
		IF ~sctx.LoadPrivateKeyPem(key) THEN ok := sctx.LoadEcPrivateKeyPem(key) END;
		sctx.SetAlpn("h3");
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(cert), "корень клиента");
		cctx.SetAlpn("h3");
		srv := WebServer.NewServer();
		acc := H3.NewAcceptor(srv);
		NEW(sl); tep := T.NewEndpoint(sl); tep.maxPerConn := maxPer;
		acc.SetExt(X.NewExt(tep));
		Q.DefaultConfig(c); X.Config(c);
		ep := Q.NewEndpoint(c, sctx, acc);
		Q.DefaultConfig(cc); X.Config(cc);
		cl := Q.NewClient(cc, cctx, "localhost", srvAddr, 1000);
		hs := H3.NewClient(cl);
		NEW(cll); cep := T.NewEndpoint(cll);
		X.Attach(hs, cep);
		NEW(sBuf, big + 16); NEW(cBuf, big + 16);
		NEW(extra, 8);
		cnt := 0; dropMod := 0; dropAt := 0; now := 1000;
		sSess := NIL; sOpen := 0; sClosed := 0; sDrained := 0; sCode := -7; sMsg[0] := 0X; sRefuse := FALSE;
		sEchoStreams := FALSE; sEchoDg := FALSE; sStr := NIL; sn := 0; sw := 0; sFin := FALSE; sFinQ := FALSE;
		sIncoming := 0; sDgrams := 0; sLastUni := NIL; sUniBytes := 0; sReset := FALSE; sResetCode := -9; sStopped := FALSE; sStopCode := -9;
		cSess := NIL; cOpen := 0; cClosed := 0; cDgrams := 0; cCode := -7; cMsg[0] := 0X; cStr := NIL; cn := 0; cFin := FALSE;
		cIncoming := 0; cIncStr := NIL; cIncBytes := 0; cReset := FALSE; cResetCode := -9; cStopped := FALSE; cStopCode := -9; cDgBytes := 0
	END Setup;

	(* --- условия ожидания --- *)

	PROCEDURE Ready (): BOOLEAN;
	BEGIN
		RETURN hs.ready
	END Ready;

	PROCEDURE BothOpen (): BOOLEAN;
	BEGIN
		RETURN (sOpen > 0) & (cOpen > 0)
	END BothOpen;

	PROCEDURE ClientClosed (): BOOLEAN;
	BEGIN
		RETURN cClosed > 0
	END ClientClosed;

	PROCEDURE ServerClosed (): BOOLEAN;
	BEGIN
		RETURN sClosed > 0
	END ServerClosed;

	PROCEDURE EchoDone (): BOOLEAN;
	BEGIN
		RETURN cFin
	END EchoDone;

	PROCEDURE Connect (): BOOLEAN;
		(* соединение и сессия на обеих сторонах *)
	BEGIN
		IF ~Wait(Ready, 5000) THEN RETURN FALSE END;
		cSess := X.Connect(hs, "webtransport-h3", "/wt/echo", "localhost", "https://example.test");
		IF cSess = NIL THEN RETURN FALSE END;
		RETURN Wait(BothOpen, 5000)
	END Connect;

	(* --- тесты --- *)

	PROCEDURE TestSession*;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия открыта на обеих сторонах");
		UnitAssert.True(sPath = "/wt/echo", "путь дошёл");
		UnitAssert.True(sOrigin = "https://example.test", "Origin дошёл");
		UnitAssert.True(sSess.server, "сервер");
		UnitAssert.True(~cSess.server, "клиент");
		UnitAssert.EqualInt(T.stOpen, sSess.state, "состояние сервера");
		UnitAssert.EqualInt(T.stOpen, cSess.state, "состояние клиента");
		UnitAssert.EqualInt(1, tep.n, "одна сессия в Endpoint")
	END TestSession;

	PROCEDURE TestSessionDraft02*;
		(* :protocol «webtransport» (черновик 02) тоже принимается *)
	BEGIN
		Setup(1);
		UnitAssert.True(Wait(Ready, 5000), "готово");
		cSess := X.Connect(hs, "webtransport", "/wt", "localhost", "");
		UnitAssert.True(Wait(BothOpen, 5000), "сессия открыта")
	END TestSessionDraft02;

	PROCEDURE TestBadProtocol*;
		(* другой :protocol — 501, сессии нет *)
	BEGIN
		Setup(1);
		UnitAssert.True(Wait(Ready, 5000), "готово");
		cSess := X.Connect(hs, "websocket", "/wt", "localhost", "");
		UnitAssert.True(Wait(ClientClosed, 5000), "клиент увидел отказ");
		UnitAssert.EqualInt(0, sOpen, "сервер сессию не открыл");
		UnitAssert.EqualInt(0, tep.n, "Endpoint пуст")
	END TestBadProtocol;

	PROCEDURE TestListenerRefuses*;
	BEGIN
		Setup(1); sRefuse := TRUE;
		UnitAssert.True(Wait(Ready, 5000), "готово");
		cSess := X.Connect(hs, "webtransport-h3", "/wt", "localhost", "https://evil.test");
		UnitAssert.True(Wait(ClientClosed, 5000), "отказ 403");
		UnitAssert.EqualInt(0, sOpen, "не открыта");
		UnitAssert.EqualInt(0, cOpen, "у клиента не открыта");
		UnitAssert.True(sOrigin = "https://evil.test", "слушатель видел Origin");
		UnitAssert.EqualInt(0, tep.n, "место не занято")
	END TestListenerRefuses;

	PROCEDURE EchoBidi (len: INTEGER; loss, at: INTEGER);
		VAR i, k, w: INTEGER; src: POINTER TO ARRAY OF BYTE;
	BEGIN
		Setup(1); sEchoStreams := TRUE;
		UnitAssert.True(Connect(), "сессия");
		dropMod := loss; dropAt := at;
		cStr := cSess.OpenStream(TRUE);
		UnitAssert.True(cStr # NIL, "поток открыт");
		NEW(src, len);
		FOR i := 0 TO len - 1 DO src[i] := Pat(i) END;
		w := 0;
		WHILE (w < len) & (cn < len) DO
			k := cStr.Write(src^, w, len - w, TRUE);
			UnitAssert.True(k >= 0, "запись идёт");
			IF k > 0 THEN INC(w, k) END;
			IF ~Step(now + 600000) THEN w := len END
		END;
		UnitAssert.True(Wait(EchoDone, 600000), "эхо получено");
		UnitAssert.EqualInt(len, cn, "длина эха");
		i := 0; WHILE (i < len) & (cBuf[i] = Pat(i)) DO INC(i) END;
		UnitAssert.EqualInt(len, i, "содержимое эха");
		UnitAssert.EqualInt(1, sIncoming, "сервер увидел один поток")
	END EchoBidi;

	PROCEDURE TestEchoSmall*;
	BEGIN
		EchoBidi(100, 0, 0)
	END TestEchoSmall;

	PROCEDURE TestEchoBig*;
	BEGIN
		EchoBidi(big, 0, 0)
	END TestEchoBig;

	PROCEDURE TestEchoBigWithLoss*;
	BEGIN
		EchoBidi(big, 7, 3)
	END TestEchoBigWithLoss;

	PROCEDURE TestClientUni*;
		(* односторонний поток клиента: тип 0x54 и номер сессии, данные доходят, конец виден *)
		VAR st: T.Stream; b: ARRAY 700 OF BYTE; i, k: INTEGER;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		st := cSess.OpenStream(FALSE);
		UnitAssert.True(st # NIL, "открыт");
		UnitAssert.True(~st.bidi & st.local, "односторонний, свой");
		FOR i := 0 TO 699 DO b[i] := Pat(i) END;
		k := st.Write(b, 0, 700, TRUE);
		UnitAssert.EqualInt(700, k, "записано");
		Pump(300);
		UnitAssert.EqualInt(1, sIncoming, "сервер увидел поток");
		UnitAssert.True(sLastUni # NIL, "поток передан слушателю");
		UnitAssert.True(~sLastUni.bidi & ~sLastUni.local, "односторонний, чужой");
		UnitAssert.EqualInt(700, sUniBytes, "байты дошли");
		UnitAssert.True(sLastUni.rxFin, "конец виден")
	END TestClientUni;

	PROCEDURE TestServerStreams*;
		(* потоки, открытые сервером: односторонний и двусторонний (признак 0x41 у сервера), данные в обе стороны *)
		VAR st, sb: T.Stream; b: ARRAY 64 OF BYTE; i, k: INTEGER;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		st := sSess.OpenStream(FALSE);
		UnitAssert.True(st # NIL, "односторонний открыт");
		FOR i := 0 TO 49 DO b[i] := Pat(i) END;
		k := st.Write(b, 0, 50, TRUE);
		UnitAssert.EqualInt(50, k, "записано");
		Pump(200);
		UnitAssert.EqualInt(1, cIncoming, "клиент увидел односторонний");
		UnitAssert.EqualInt(50, cIncBytes, "байты дошли");
		sb := sSess.OpenStream(TRUE);
		UnitAssert.True(sb # NIL, "двусторонний открыт");
		k := sb.Write(b, 0, 20, FALSE);
		UnitAssert.EqualInt(20, k, "записано 20");
		Pump(200);
		UnitAssert.EqualInt(2, cIncoming, "клиент увидел двусторонний");
		UnitAssert.True(cIncStr.bidi, "двусторонний");
		UnitAssert.EqualInt(70, cIncBytes, "байты дошли");
		(* ответ клиента в тот же поток *)
		k := cIncStr.Write(b, 0, 10, TRUE);
		UnitAssert.EqualInt(10, k, "ответ записан");
		Pump(200)
	END TestServerStreams;

	PROCEDURE TestDatagrams*;
		VAR b: ARRAY 1200 OF BYTE; i, m: INTEGER;	(* m + 1 байт помещаются в b: проверяется предел, а не границы массива *)
	BEGIN
		Setup(1); sEchoDg := TRUE;
		UnitAssert.True(Connect(), "сессия");
		m := cSess.MaxDatagram();
		UnitAssert.True((m > 1000) & (m <= 1100), "предел тела: пакет минус номер потока");
		FOR i := 0 TO 299 DO b[i] := Pat(i) END;
		FOR i := 1 TO 10 DO UnitAssert.True(cSess.SendDatagram(b, 0, 30 * i), "отправлена") END;
		UnitAssert.True(~cSess.SendDatagram(b, 0, m + 1), "больше предела отвергнута");
		Pump(300);
		UnitAssert.EqualInt(10, sDgrams, "сервер принял 10");
		UnitAssert.EqualInt(10, cDgrams, "эхо 10");
		UnitAssert.EqualInt(30 * 55, cDgBytes, "сумма длин")
	END TestDatagrams;

	PROCEDURE DgPast;
	BEGIN dgRes := cSess.SendDatagram(dgSmall, 0, 500)	(* 492 байта за концом dgSmall ушли бы второй стороне *)
	END DgPast;

	PROCEDURE DgNegPos;
	BEGIN dgRes := cSess.SendDatagram(dgSmall, -4, 4)
	END DgNegPos;

	PROCEDURE DgWrap;
	BEGIN dgRes := cSess.SendDatagram(dgSmall, MAX(INTEGER) - 2, 10)
	END DgWrap;

	PROCEDURE TestDatagramRanges*;
		(* Sess.SendDatagram(b, beg, len): 0 <= beg, 0 <= len <= LEN(b) - beg, иначе трап 20, а не чужая память в датаграмме *)
	BEGIN
		Setup(1); sEchoDg := TRUE;
		UnitAssert.True(Connect(), "сессия");
		UnitAssert.Traps(DgPast, "len > LEN(b) - beg — трап, а не чтение за концом массива");
		UnitAssert.Traps(DgNegPos, "beg < 0 — трап");
		UnitAssert.Traps(DgWrap, "beg + len через MAX(INTEGER) — трап");
		UnitAssert.True(cSess.SendDatagram(dgSmall, 0, 8), "весь массив");
		Pump(300);
		UnitAssert.EqualInt(1, sDgrams, "сервер принял одну");
		UnitAssert.EqualInt(8, cDgBytes, "эхо: только байты массива")
	END TestDatagramRanges;

	PROCEDURE TestCloseFromClient*;
		VAR st: T.Stream; b: ARRAY 8 OF BYTE; k: INTEGER;
	BEGIN
		Setup(1); sEchoStreams := TRUE;
		UnitAssert.True(Connect(), "сессия");
		cStr := cSess.OpenStream(TRUE);
		b[0] := 1; k := cStr.Write(b, 0, 1, FALSE);
		Pump(100);
		UnitAssert.EqualInt(1, sIncoming, "поток дошёл");
		UnitAssert.True(sStr # NIL, "поток у сервера");
		IF sStr = NIL THEN RETURN END;
		cSess.Close(4321, "client done");
		Pump(300);
		UnitAssert.EqualInt(1, sClosed, "сервер извещён");
		UnitAssert.True(sCode = 4321, "код закрытия");
		UnitAssert.True(sMsg = "client done", "сообщение");
		UnitAssert.EqualInt(1, cClosed, "клиент тоже");
		UnitAssert.True(cSess.closedByUs, "закрыли мы");
		UnitAssert.EqualInt(T.stClosed, sSess.state, "состояние сервера");
		UnitAssert.EqualInt(0, tep.n, "место освобождено");
		UnitAssert.True(sStr.reset, "поток сессии сброшен у сервера");
		UnitAssert.True(sStr.Write(b, 0, 1, FALSE) < 0, "запись в сброшенный поток — минус");
		UnitAssert.True(cSess.OpenStream(TRUE) = NIL, "новые потоки закрытой сессии не открываются");
		UnitAssert.True(~cSess.SendDatagram(b, 0, 1), "датаграммы закрытой сессии не уходят")
	END TestCloseFromClient;

	PROCEDURE TestCloseFromServer*;
		VAR b: ARRAY 8 OF BYTE;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		sSess.Close(0, "");
		Pump(300);
		UnitAssert.EqualInt(1, cClosed, "клиент извещён");
		UnitAssert.True(cCode = 0, "код 0");
		UnitAssert.EqualInt(1, sClosed, "сервер тоже");
		UnitAssert.EqualInt(0, tep.n, "место освобождено")
	END TestCloseFromServer;

	PROCEDURE TestCleanFinIsCloseZero*;
		(* поток CONNECT закрыт без капсулы — как CLOSE с кодом 0 и пустым сообщением (draft-ietf-webtrans-http3, 6): клиент пишет FIN *)
		VAR k: INTEGER; none: ARRAY 1 OF BYTE;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		k := cl.Write(0, none, 0, 0, TRUE);
		UnitAssert.True(k = 0, "конец записан");
		Pump(300);
		UnitAssert.EqualInt(1, sClosed, "сервер извещён");
		UnitAssert.True(sCode = 0, "код 0")
	END TestCleanFinIsCloseZero;

	PROCEDURE TestResetConnectStream*;
		(* обрыв потока CONNECT — сессия закончена без кода *)
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		cl.ResetStream(0, 77);
		Pump(300);
		UnitAssert.EqualInt(1, sClosed, "сервер извещён");
		UnitAssert.True(sCode = -1, "без кода")
	END TestResetConnectStream;

	PROCEDURE TestStreamResetAndStop*;
		(* RESET_STREAM и STOP_SENDING с кодами приложения доходят и возвращаются как есть *)
		VAR b: ARRAY 8 OF BYTE; k: INTEGER;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		sEchoStreams := TRUE;
		cStr := cSess.OpenStream(TRUE);
		b[0] := 5; k := cStr.Write(b, 0, 1, FALSE);
		Pump(200);
		UnitAssert.True(sStr # NIL, "поток у сервера");
		cStr.Reset(1234);
		Pump(200);
		UnitAssert.True(sReset, "сервер увидел сброс");
		UnitAssert.EqualInt(1234, sResetCode, "код сброса");
		sStr.StopSending(99);
		Pump(200)
	END TestStreamResetAndStop;

	PROCEDURE ResetBeforeData;
		(* поток открыт, данные записаны и сразу сброшены — ни байта ещё не ушло: RESET_STREAM_AT с надёжным заголовком
		   (0x41 и номер сессии) даёт серверу узнать сессию потока и код сброса; простой RESET_STREAM поток бы потерял *)
		VAR b: ARRAY 1000 OF BYTE; k: INTEGER;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		UnitAssert.True(cl.pResetAt, "сервер объявил reset_stream_at");
		cStr := cSess.OpenStream(TRUE);
		FOR k := 0 TO 999 DO b[k] := SHORT(SHORT(k MOD 100)) END;
		k := cStr.Write(b, 0, 1000, FALSE);
		cStr.Reset(4321);
		Pump(500);
		UnitAssert.EqualInt(1, sIncoming, "сервер узнал поток сессии");
		UnitAssert.True(sReset, "сервер увидел сброс");
		UnitAssert.EqualInt(4321, sResetCode, "код сброса")
	END ResetBeforeData;

	PROCEDURE TestResetBeforeData*;
	BEGIN
		ResetBeforeData
	END TestResetBeforeData;

	PROCEDURE TestResetBeforeDataMutation*;
		(* порча WebQuic.mutResetAtNoData (надёжный заголовок после сброса не шлётся) ловится сценарием выше *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Q.mutations := {Q.mutResetAtNoData};
		ResetBeforeData;
		Q.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча ловится")
	END TestResetBeforeDataMutation;

	PROCEDURE TestSessionExporter*;
		(* экспортёр сессии: у клиента и сервера одинаков; другая метка, другой контекст — другое значение; метка длиннее 255 — отказ *)
		VAR a, b, d: ARRAY 32 OF BYTE; ctx: ARRAY 4 OF BYTE; i: INTEGER; same, diff1, diff2: BOOLEAN;
			long: ARRAY 300 OF SHORTCHAR;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		ctx[0] := 1; ctx[1] := 2; ctx[2] := 3;
		UnitAssert.True(cSess.Export("app", 3, ctx, 3, a, 32), "клиент");
		UnitAssert.True(sSess.Export("app", 3, ctx, 3, b, 32), "сервер");
		same := TRUE; FOR i := 0 TO 31 DO IF a[i] # b[i] THEN same := FALSE END END;
		UnitAssert.True(same, "одинаков на обеих сторонах");
		UnitAssert.True(sSess.Export("apq", 3, ctx, 3, d, 32), "другая метка");
		diff1 := FALSE; FOR i := 0 TO 31 DO IF a[i] # d[i] THEN diff1 := TRUE END END;
		UnitAssert.True(sSess.Export("app", 3, ctx, 2, d, 32), "другой контекст");
		diff2 := FALSE; FOR i := 0 TO 31 DO IF a[i] # d[i] THEN diff2 := TRUE END END;
		UnitAssert.True(diff1 & diff2, "метка и контекст входят в значение");
		FOR i := 0 TO 298 DO long[i] := "a" END; long[299] := 0X;
		UnitAssert.True(~sSess.Export(long, 256, ctx, 0, d, 32), "метка длиннее 255 — отказ")
	END TestSessionExporter;

	PROCEDURE TestStopSendingCode*;
		VAR b: ARRAY 8 OF BYTE; k: INTEGER; srvSide: T.Stream;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		sEchoStreams := TRUE;
		cStr := cSess.OpenStream(TRUE);
		b[0] := 5; k := cStr.Write(b, 0, 1, FALSE);
		Pump(200);
		srvSide := sStr;
		UnitAssert.True(srvSide # NIL, "поток у сервера");
		srvSide.StopSending(4660);
		Pump(300);
		UnitAssert.True(cStopped, "клиент увидел STOP_SENDING");
		UnitAssert.EqualInt(4660, cStopCode, "код");
		UnitAssert.True(cStr.Write(b, 0, 1, FALSE) < 0, "запись запрещена")
	END TestStopSendingCode;

	PROCEDURE TestSessionLimit*;
		(* вторая сессия на том же соединении при пределе 1 — 429; при пределе 2 проходит *)
		VAR s2: T.Session;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "первая");
		s2 := X.Connect(hs, "webtransport-h3", "/wt/second", "localhost", "");
		UnitAssert.True(s2 # NIL, "запрос послан");
		UnitAssert.True(Wait(ClientClosed, 5000), "отказ");
		UnitAssert.EqualInt(1, sOpen, "у сервера одна");
		UnitAssert.EqualInt(1, tep.n, "в Endpoint одна");
		Setup(2);
		UnitAssert.True(Connect(), "первая при пределе 2");
		s2 := X.Connect(hs, "webtransport-h3", "/wt/second", "localhost", "");
		Pump(300);
		UnitAssert.EqualInt(2, sOpen, "две сессии");
		UnitAssert.EqualInt(2, cOpen, "две у клиента");
		UnitAssert.EqualInt(2, tep.n, "две в Endpoint")
	END TestSessionLimit;

	PROCEDURE TestTotalLimit*;
		(* предел Endpoint.maxTotal: сессий сверх него нет *)
	BEGIN
		Setup(4); tep.maxTotal := 1;
		UnitAssert.True(Connect(), "первая");
		cSess := X.Connect(hs, "webtransport-h3", "/wt/second", "localhost", "");
		UnitAssert.True(Wait(ClientClosed, 5000), "отказ");
		UnitAssert.EqualInt(1, tep.n, "одна")
	END TestTotalLimit;

	PROCEDURE TestDrain*;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		cSess.Drain;
		Pump(200);
		UnitAssert.EqualInt(1, sDrained, "сервер извещён о DRAIN");
		UnitAssert.True(sSess.draining, "признак");
		UnitAssert.EqualInt(T.stOpen, sSess.state, "сессия открыта: DRAIN не закрывает")
	END TestDrain;

	(* --- потоки раньше CONNECT --- *)

	PROCEDURE RawStream (bidi: BOOLEAN; sid: LONGINT; nbytes: INTEGER): LONGINT;
		(* поток клиента с заголовком WebTransport на номер сессии sid и данными, минуя Connect *)
		VAR id: LONGINT; b: ARRAY 64 OF BYTE; p, i, k: INTEGER;
	BEGIN
		id := cl.OpenStream(bidi);
		IF id < 0 THEN RETURN -1 END;
		p := 0;
		IF bidi THEN W.PutVar(b, p, 41H) ELSE W.PutVar(b, p, 54H) END;
		W.PutVar(b, p, sid);
		FOR i := 0 TO nbytes - 1 DO b[p + i] := Pat(i) END;
		k := cl.Write(id, b, 0, p + nbytes, FALSE);
		RETURN id
	END RawStream;

	PROCEDURE TestStreamBeforeConnect*;
		(* поток сессии пришёл раньше CONNECT: ждёт, потом передан слушателю с данными *)
		VAR id0, id1: LONGINT; s: T.Session;
	BEGIN
		Setup(1);
		UnitAssert.True(Wait(Ready, 5000), "готово");
		id0 := cl.OpenStream(TRUE);			(* будущий поток CONNECT: 0 *)
		UnitAssert.True(id0 = 0, "номер сессии 0");
		id1 := RawStream(FALSE, 0, 40);
		Pump(200);
		UnitAssert.EqualInt(0, sIncoming, "сессии ещё нет: поток ждёт");
		s := X.ConnectOn(hs, id0, "webtransport-h3", "/wt", "localhost", "");
		UnitAssert.True(s # NIL, "CONNECT послан");
		UnitAssert.True(Wait(BothOpen, 5000), "сессия открыта");
		Pump(200);
		UnitAssert.EqualInt(1, sIncoming, "ждавший поток передан");
		UnitAssert.EqualInt(40, sUniBytes, "его данные")
	END TestStreamBeforeConnect;

	PROCEDURE TestTooManyPending*;
		(* ждущих потоков не больше 8: остальные отвергнуты, пока сессии нет; номер сессии потом всё равно открывается *)
		VAR i: INTEGER; id0, id: LONGINT; s: T.Session;
	BEGIN
		Setup(1);
		UnitAssert.True(Wait(Ready, 5000), "готово");
		id0 := cl.OpenStream(TRUE);
		FOR i := 1 TO 12 DO id := RawStream(FALSE, 0, 3) END;
		Pump(300);
		UnitAssert.EqualInt(0, sIncoming, "сессии нет: никто не передан");
		s := X.ConnectOn(hs, id0, "webtransport-h3", "/wt", "localhost", "");
		UnitAssert.True(Wait(BothOpen, 5000), "сессия открыта");
		Pump(300);
		UnitAssert.EqualInt(8, sIncoming, "передано ровно 8 ждавших");
		UnitAssert.True(~cl.IsClosed(), "соединение живо: отвергнутые потоки не ломают его")
	END TestTooManyPending;

	PROCEDURE QpackStream (bytes: ARRAY OF BYTE; n: INTEGER);
		(* n байтов инструкций в поток кодировщика QPACK клиентской сессии (её кодировщик сам ничего не шлёт: таблица
		   сервера ещё не нужна ему) *)
		VAR k: INTEGER;
	BEGIN
		k := cl.Write(hs.encId, bytes, 0, n, FALSE)
	END QpackStream;

	PROCEDURE TestQpackCapacityZero*;
		(* Chromium шлёт «ёмкость таблицы 0» (байт 20H): соединение живо; вставка в нулевую таблицу — ошибка соединения *)
		VAR b: ARRAY 4 OF BYTE;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		b[0] := 20H; QpackStream(b, 1);
		Pump(300);
		UnitAssert.True(~cl.IsClosed(), "ёмкость 0 допустима");
		Setup(1);
		UnitAssert.True(Connect(), "сессия 2");
		b[0] := 20H; b[1] := S.VAL(BYTE, 0C1H); b[2] := 1; b[3] := 2FH; QpackStream(b, 4);		(* вставка «:path /» *)
		Pump(300);
		UnitAssert.True(cl.IsClosed(), "вставка при нулевой таблице закрывает соединение")
	END TestQpackCapacityZero;

	PROCEDURE TestBadSessionId*;
		(* номер сессии не кратен 4 — поток сброшен, соединение живо *)
		VAR id: LONGINT;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		id := RawStream(FALSE, 5, 4);
		Pump(300);
		UnitAssert.EqualInt(0, sIncoming, "поток не передан");
		UnitAssert.EqualInt(0, sClosed, "сессия жива")
	END TestBadSessionId;

	(* --- порчи капсул на потоке CONNECT --- *)

	PROCEDURE RawFrame (IN cap: ARRAY OF BYTE; n: INTEGER);
		(* кадр DATA с готовыми байтами капсулы на потоке CONNECT (0), мимо WebH3Transport *)
		VAR f: ARRAY 2100 OF BYTE; p, k: INTEGER;
	BEGIN
		p := 0; W.PutVar(f, p, 0); W.PutVar(f, p, n);
		S.MOVE(S.ADR(cap[0]), S.ADR(f[p]), n); INC(p, n);
		k := cl.Write(0, f, 0, p, FALSE)
	END RawFrame;

	PROCEDURE RawCapsule (typ: LONGINT; IN body: ARRAY OF BYTE; n: INTEGER);
		VAR b: ARRAY 2000 OF BYTE; q: INTEGER;
	BEGIN
		q := 0; T.PutHead(b, q, typ, n);
		IF n > 0 THEN S.MOVE(S.ADR(body[0]), S.ADR(b[q]), n); INC(q, n) END;
		RawFrame(b, q)
	END RawCapsule;

	PROCEDURE TestCorruptCloseUtf8*;
		(* CLOSE с сообщением не UTF-8 — ошибка сессии, закрыта без кода *)
		VAR b: ARRAY 8 OF BYTE;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		b[0] := 0; b[1] := 0; b[2] := 0; b[3] := 1; b[4] := S.VAL(BYTE, 0C3H); b[5] := 028H;		(* C3 28 — обрезанная последовательность *)
		RawCapsule(T.cClose, b, 6);
		Pump(300);
		UnitAssert.EqualInt(1, sClosed, "сессия закончена");
		UnitAssert.True(sCode = -1, "без кода")
	END TestCorruptCloseUtf8;

	PROCEDURE TestCorruptCloseShort*;
		(* CLOSE короче кода *)
		VAR b: ARRAY 8 OF BYTE;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		b[0] := 0; b[1] := 1;
		RawCapsule(T.cClose, b, 2);
		Pump(300);
		UnitAssert.EqualInt(1, sClosed, "сессия закончена");
		UnitAssert.True(sCode = -1, "без кода")
	END TestCorruptCloseShort;

	PROCEDURE TestCapsuleAfterClose*;
		(* капсула после CLOSE — ошибка потока (draft: после CLOSE данных быть не может); сессия уже закончена один раз *)
		VAR b: ARRAY 8 OF BYTE;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		b[0] := 0; b[1] := 0; b[2] := 0; b[3] := 5;
		RawCapsule(T.cClose, b, 4);
		RawCapsule(T.cDrain, b, 0);
		Pump(300);
		UnitAssert.EqualInt(1, sClosed, "закрыта один раз");
		UnitAssert.True(sCode = 5, "код первого CLOSE")
	END TestCapsuleAfterClose;

	PROCEDURE TestUnknownCapsuleIgnored*;
		(* неизвестный тип капсулы пропускается (RFC 9297, 3.2) *)
		VAR b: ARRAY 8 OF BYTE; d: ARRAY 4 OF BYTE; ok: BOOLEAN;
	BEGIN
		Setup(1); sEchoDg := TRUE;
		UnitAssert.True(Connect(), "сессия");
		b[0] := 1; b[1] := 2;
		RawCapsule(1234567, b, 2);
		d[0] := 9; ok := cSess.SendDatagram(d, 0, 1);
		Pump(300);
		UnitAssert.EqualInt(0, sClosed, "сессия жива");
		UnitAssert.EqualInt(1, sDgrams, "дальше работает")
	END TestUnknownCapsuleIgnored;

	PROCEDURE TestCapsuleByByte*;
		(* капсула DATAGRAM по одному байту в кадрах DATA собирается *)
		VAR b: ARRAY 64 OF BYTE; f: ARRAY 8 OF BYTE; q, i, k: INTEGER;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		q := 0; T.PutHead(b, q, T.cDatagram, 3); b[q] := 7; b[q + 1] := 8; b[q + 2] := 9; INC(q, 3);
		FOR i := 0 TO q - 1 DO
			f[0] := 0; f[1] := 1; f[2] := b[i];
			k := cl.Write(0, f, 0, 3, FALSE);
			Pump(5)
		END;
		Pump(300);
		UnitAssert.EqualInt(1, sDgrams, "датаграмма собрана");
		UnitAssert.EqualInt(0, sClosed, "сессия жива")
	END TestCapsuleByByte;

	PROCEDURE TestOversizeCapsule*;
		(* заголовок капсулы с длиной сверх предела — ошибка сессии без выделения такого буфера *)
		VAR b: ARRAY 16 OF BYTE; q: INTEGER;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		q := 0; T.PutHead(b, q, T.cDatagram, T.maxCapsule + 1);
		RawFrame(b, q);
		Pump(300);
		UnitAssert.EqualInt(1, sClosed, "сессия закончена");
		UnitAssert.True(sCode = -1, "без кода")
	END TestOversizeCapsule;

	PROCEDURE TestEarlyDatagramDropped*;
		(* датаграмма на номер сессии, которой нет, отбрасывается и считается *)
		VAR b: ARRAY 8 OF BYTE; p: INTEGER; before: LONGINT; ok: BOOLEAN;
	BEGIN
		Setup(1);
		UnitAssert.True(Connect(), "сессия");
		before := X.Dropped();
		p := 0; W.PutVar(b, p, 55); b[p] := 1;
		ok := cl.SendDatagram(b, 0, p + 1);
		UnitAssert.True(ok, "послана");
		Pump(200);
		UnitAssert.EqualInt(0, sDgrams, "до приложения не дошла");
		UnitAssert.True(X.Dropped() > before, "посчитана")
	END TestEarlyDatagramDropped;

BEGIN
END Web_devH3Transport.

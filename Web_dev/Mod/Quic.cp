MODULE Web_devQuic;
(** WebQuic целиком в памяти: клиент (Conn) и сервер (Endpoint) обмениваются датаграммами через проход с условным
	временем. Рукопожатие TLS 1.3 по CRYPTO-кадрам, эхо потока, большой обмен, детерминированные потери, Retry,
	Version Negotiation, закрытие, простой, малое окно потока. Сертификат и ключ тестовые (как у Web_devH2Tls). *)

	IMPORT S := SYSTEM, Q := WebQuic, CryptoTLS, UnitAssert;

	CONST
		big = 400000;
		cliAddr = 7; srvAddr = 9; cliAddr2 = 17; evilAddr = 66;
		prefSrv = 5 * 65536 + 11;					(* предпочтительный адрес сервера (preferred_address): ip 5, порт 11; второй сокет — local 1 *)

	TYPE
		SApp = POINTER TO RECORD (Q.App) END;
		CApp = POINTER TO RECORD (Q.App) END;
		Acc = POINTER TO RECORD (Q.Acceptor) END;

	VAR
		ep: Q.Endpoint; cl, srv: Q.Conn;
		sctx, cctx: CryptoTLS.Context;
		cert, key: ARRAY 2048 OF SHORTCHAR;
		now: LONGINT;
		dg: ARRAY 2048 OF BYTE;
		cnt, dropMod, dropAt, dropFirst: INTEGER;
		sbuf, cbuf, src: POINTER TO ARRAY OF BYTE;
		sn, sw, cn, cw: INTEGER;
		sfin, cfin, sfinQ, opened, cclosed, sclosed: BOOLEAN;
		sid, cstream, sCode, cCode: LONGINT;
		sRemote, oneWay, filled: BOOLEAN;
		cfgS: Q.Config;
		sDg, cDg, sDgBytes, cDgBytes, sDgBad: INTEGER;		(* принято датаграмм сервером и клиентом: число, сумма длин, неверных по содержимому *)
		echoDg: BOOLEAN;										(* сервер возвращает каждую принятую датаграмму *)
		dgSmall: ARRAY 8 OF BYTE; dgRes: BOOLEAN;			(* предусловия SendDatagram: короткий массив *)
		cAddr: LONGINT;										(* текущий адрес клиента: сервер доходит до клиента только по нему *)
		spoofNext: BOOLEAN;									(* следующая датаграмма клиента придёт с evilAddr *)
		evilIn, evilOut, mark: INTEGER;						(* байты с evilAddr и на него; mark — порог принятого сервером *)
		lastDcid: ARRAY 8 OF BYTE;							(* DCID последнего короткого пакета сервера *)
		pathMtu: INTEGER;									(* датаграммы длиннее теряются (0 — без предела); ADR 0185 *)
		mut: SET;											(* порчи WebQuic, которые ставит Setup *)
		prefDead: BOOLEAN;									(* предпочтительный адрес сервера недоступен *)
		prefIn: INTEGER;										(* датаграмм клиента на предпочтительный адрес *)
		sResetAt: INTEGER; sResetCode: LONGINT;					(* сервер увидел сброс потока: прочитано к тому моменту и код; -1 — не видел *)
		blackUntil: LONGINT;									(* до этого времени теряется всё (ADR 0208) *)
		minCw: LONGINT;										(* наименьшее окно перегрузки клиента за Run *)

	PROCEDURE Add (VAR d: ARRAY OF SHORTCHAR; IN line: ARRAY OF SHORTCHAR);
		VAR n, i: INTEGER;
	BEGIN
		n := 0; WHILE d[n] # 0X DO INC(n) END;
		i := 0; WHILE line[i] # 0X DO d[n + i] := line[i]; INC(i) END;
		d[n + i] := 0AX; d[n + i + 1] := 0X
	END Add;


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

	PROCEDURE SFlush;
		VAR n: INTEGER;
	BEGIN
		IF (srv = NIL) OR sfinQ THEN RETURN END;
		n := srv.Write(sid, sbuf, sw, sn - sw, sfin);
		IF n > 0 THEN INC(sw, n) END;
		IF sfin & (sw = sn) THEN sfinQ := TRUE END
	END SFlush;

	PROCEDURE (a: SApp) Opened (c: Q.Conn);
	END Opened;

	PROCEDURE (a: SApp) Readable (c: Q.Conn; id: LONGINT);
		VAR n: INTEGER; fin: BOOLEAN;
	BEGIN
		sid := id;
		REPEAT
			IF (sResetAt < 0) & (c.Get(id) # NIL) & c.Get(id).Reset() THEN sResetAt := sn; sResetCode := c.Get(id).ResetCode() END;
			c.Read(id, sbuf^, sn, LEN(sbuf^) - sn, n, fin);
			INC(sn, n);
			IF fin THEN sfin := TRUE END
		UNTIL n = 0;
		IF (sResetAt < 0) & (c.Get(id) # NIL) & c.Get(id).Reset() THEN sResetAt := sn; sResetCode := c.Get(id).ResetCode() END;
		IF oneWay & sfin & ~filled THEN
			filled := TRUE; sn := 0;
			WHILE sn < big DO sbuf[sn] := Pat(sn); INC(sn) END
		END;
		SFlush
	END Readable;

	PROCEDURE DgOk (IN b: ARRAY OF BYTE; beg, len: INTEGER): BOOLEAN;
		(* содержимое датаграммы: байт i = (len + i) MOD 251 *)
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < len) & (b[beg + i] MOD 256 = (len + i) MOD 251) DO INC(i) END;
		RETURN i = len
	END DgOk;

	PROCEDURE (a: SApp) Datagram (c: Q.Conn; IN b: ARRAY OF BYTE; beg, len: INTEGER);
		VAR ok: BOOLEAN;
	BEGIN
		INC(sDg); INC(sDgBytes, len);
		IF ~DgOk(b, beg, len) THEN INC(sDgBad) END;
		IF echoDg THEN ok := c.SendDatagram(b, beg, len) END
	END Datagram;

	PROCEDURE (a: SApp) Writable (c: Q.Conn);
	BEGIN
		SFlush
	END Writable;

	PROCEDURE (a: SApp) Closed (c: Q.Conn; code: LONGINT; remote, byApp: BOOLEAN);
	BEGIN
		sclosed := TRUE; sCode := code; sRemote := remote
	END Closed;

	PROCEDURE (a: Acc) Accept (c: Q.Conn);
		VAR s: SApp;
	BEGIN
		NEW(s); c.app := s; srv := c
	END Accept;

	PROCEDURE CFeed;
		VAR n: INTEGER;
	BEGIN
		IF (cstream >= 0) & (cw < LEN(src^)) THEN
			n := cl.Write(cstream, src^, cw, LEN(src^) - cw, TRUE);
			IF n > 0 THEN INC(cw, n) END
		END
	END CFeed;

	PROCEDURE (a: CApp) Opened (c: Q.Conn);
	BEGIN
		opened := TRUE
	END Opened;

	PROCEDURE (a: CApp) Readable (c: Q.Conn; id: LONGINT);
		VAR n: INTEGER; fin: BOOLEAN;
	BEGIN
		REPEAT
			c.Read(id, cbuf^, cn, LEN(cbuf^) - cn, n, fin);
			INC(cn, n);
			IF fin THEN cfin := TRUE END
		UNTIL n = 0
	END Readable;

	PROCEDURE (a: CApp) Datagram (c: Q.Conn; IN b: ARRAY OF BYTE; beg, len: INTEGER);
	BEGIN
		INC(cDg); INC(cDgBytes, len)
	END Datagram;

	PROCEDURE (a: CApp) Writable (c: Q.Conn);
	BEGIN
		CFeed
	END Writable;

	PROCEDURE (a: CApp) Closed (c: Q.Conn; code: LONGINT; remote, byApp: BOOLEAN);
	BEGIN
		cclosed := TRUE; cCode := code
	END Closed;

	(* --- сеть в памяти --- *)

	PROCEDURE Lost (): BOOLEAN;
	BEGIN
		INC(cnt);
		RETURN (now < blackUntil) OR (cnt <= dropFirst) OR ((dropMod > 0) & (cnt MOD dropMod = dropAt))
	END Lost;

	PROCEDURE Exchange (): BOOLEAN;
		VAR n, i: INTEGER; to: LONGINT; moved: BOOLEAN;
	BEGIN
		moved := FALSE;
		n := cl.Send(dg, now);
		IF n > 0 THEN
			moved := TRUE;
			IF spoofNext THEN spoofNext := FALSE; INC(evilIn, n); ep.Datagram(dg, 0, n, evilAddr, now)
			ELSIF (pathMtu > 0) & (n > pathMtu) THEN
			ELSIF cl.dest = prefSrv THEN
				INC(prefIn); IF ~prefDead & ~Lost() THEN ep.DatagramAt(dg, 0, n, cAddr, 1, now) END
			ELSIF ~Lost() THEN ep.Datagram(dg, 0, n, cAddr, now) END
		END;
		n := ep.Poll(dg, to, now);
		IF n > 0 THEN
			moved := TRUE;
			IF to = evilAddr THEN INC(evilOut, n) END;
			IF dg[0] MOD 256 < 128 THEN FOR i := 0 TO 7 DO lastDcid[i] := dg[1 + i] END END;
			IF (pathMtu > 0) & (n > pathMtu) THEN (* длиннее пути — потеряна *)
			ELSIF ep.local = 1 THEN
				IF (to = cAddr) & ~prefDead & ~Lost() THEN cl.Recv(dg, 0, n, prefSrv, now) END
			ELSIF (to = cAddr) & ~Lost() THEN cl.Recv(dg, 0, n, srvAddr, now) END
		END;
		RETURN moved
	END Exchange;

	PROCEDURE Done (mode: INTEGER): BOOLEAN;
	BEGIN
		CASE mode OF
			0: RETURN opened & (srv # NIL) & srv.Established()
		| 1: RETURN cfin & (cn = big)
		| 2: RETURN cclosed & sclosed
		| 3: RETURN cfin
		| 5: RETURN sclosed
		| 6: RETURN cl.IsClosed() & (ep.Count() = 0)
		| 7: RETURN sn >= mark
		END
	END Done;

	PROCEDURE Run (mode: INTEGER; limitMs: LONGINT): BOOLEAN;
		(* ход времени до выполнения условия; FALSE — вышел срок *)
		VAR t0, t1, t: LONGINT; guard: INTEGER;
	BEGIN
		t0 := now; guard := 0;
		WHILE ~Done(mode) & (now - t0 < limitMs) & (guard < 200000) DO
			INC(guard);
			IF cl.Cwnd() < minCw THEN minCw := cl.Cwnd() END;
			IF opened & (cstream < 0) & (mode # 0) & (mode # 2) THEN cstream := cl.OpenStream(TRUE) END;
			CFeed;
			IF Exchange() THEN INC(now)
			ELSE
				t := cl.NextTimer();
				IF ep.Count() > 0 THEN
					t1 := ep.NextTimer();
					IF (t < 0) OR ((t1 >= 0) & (t1 < t)) THEN t := t1 END
				END;
				IF t < 0 THEN RETURN Done(mode) END;
				IF t > now THEN now := t END;
				cl.OnTimer(now); ep.OnTimer(now)
			END
		END;
		RETURN Done(mode)
	END Run;

	PROCEDURE Setup*;
		VAR i: INTEGER; a: Acc; ca: CApp; ok: BOOLEAN;
	BEGIN
		Pems;
		sctx := CryptoTLS.NewContext();
		ok := sctx.LoadCertificatePem(cert);
		IF ~sctx.LoadPrivateKeyPem(key) THEN ok := sctx.LoadEcPrivateKeyPem(key) END;
		sctx.SetAlpn("h3");
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(cert), "корень клиента");
		cctx.SetAlpn("h3");
		NEW(sbuf, big + 10); NEW(cbuf, big + 10); NEW(src, 1000);
		FOR i := 0 TO 999 DO src[i] := Pat(i) END;
		oneWay := FALSE; filled := FALSE;
		sn := 0; sw := 0; cn := 0; cw := 0; sfin := FALSE; cfin := FALSE; sfinQ := FALSE;
		opened := FALSE; cclosed := FALSE; sclosed := FALSE; cstream := -1; sid := -1; srv := NIL;
		cnt := 0; dropMod := 0; dropAt := 0; dropFirst := 0; now := 1000; blackUntil := 0; minCw := MAX(LONGINT);
		sDg := 0; cDg := 0; sDgBytes := 0; cDgBytes := 0; sDgBad := 0; echoDg := FALSE;
		Q.testZeroLen := 0;
		prefDead := FALSE; prefIn := 0; sResetAt := -1; sResetCode := -1;
		cAddr := cliAddr; spoofNext := FALSE; evilIn := 0; evilOut := 0; mark := 0;
		pathMtu := 0; Q.mutations := mut;
		Q.DefaultConfig(cfgS);
		NEW(a); ep := Q.NewEndpoint(cfgS, sctx, a);
		NEW(ca)
	END Setup;

	PROCEDURE Connect (IN cc: Q.Config);
		VAR ca: CApp;
	BEGIN
		cl := Q.NewClient(cc, cctx, "localhost", srvAddr, now);
		NEW(ca); cl.app := ca
	END Connect;

	PROCEDURE Reload (n: INTEGER);
		VAR i: INTEGER;
	BEGIN
		NEW(src, n);
		FOR i := 0 TO n - 1 DO src[i] := Pat(i) END
	END Reload;

	PROCEDURE SameData (n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < n) & (cbuf[i] = Pat(i)) DO INC(i) END;
		RETURN i = n
	END SameData;

	PROCEDURE TestHandshake*;
		VAR a: ARRAY 16 OF SHORTCHAR; c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c);
		UnitAssert.True(Run(0, 5000), "рукопожатие завершено");
		cl.Alpn(a);
		UnitAssert.True(a = "h3", "ALPN h3");
		UnitAssert.EqualInt(1, ep.Count(), "одно соединение на сервере");
		UnitAssert.True(cl.Established(), "клиент установлен");
		UnitAssert.True(cl.Rtt() > 0, "RTT измерен")
	END TestHandshake;

	PROCEDURE TestEcho*;
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); Reload(1000);
		UnitAssert.True(Run(3, 5000), "эхо получено");
		UnitAssert.EqualInt(1000, cn, "длина эха");
		UnitAssert.True(SameData(1000), "содержимое эха")
	END TestEcho;

	PROCEDURE EmptyFin (len: INTEGER);
		(* ADR 0147: данные потока len байт, затем пустой FIN. Все датаграммы с данными, кроме первой, теряются; пустой FIN
			приходит первым, за ним первая датаграмма — конец потока (rhigh) уходит за буфер приёма. Рост буфера и сдвиг после
			чтения переносят только то, что лежит в буфере (раньше — rhigh - rbase байт: чтение и запись за концом буфера,
			на Windows — нарушение доступа). Остальное приходит повтором *)
		VAR c: Q.Config; n, first: INTEGER; keep: ARRAY 2048 OF BYTE;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); Reload(len);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		cstream := cl.OpenStream(TRUE);
		UnitAssert.EqualInt(len, cl.Write(cstream, src^, 0, len, FALSE), "данные в очереди");
		cw := len;
		first := cl.Send(keep, now);
		UnitAssert.True(first > 0, "первая датаграмма с данными");
		REPEAT n := cl.Send(dg, now) UNTIL n = 0;	(* остальные теряются *)
		UnitAssert.EqualInt(0, cl.Write(cstream, src^, 0, 0, TRUE), "пустой FIN");
		n := cl.Send(dg, now);
		UnitAssert.True(n > 0, "датаграмма с пустым FIN");
		ep.Datagram(dg, 0, n, cAddr, now);
		ep.Datagram(keep, 0, first, cAddr, now);
		UnitAssert.True(Run(3, 60000), "эхо после повтора данных");
		UnitAssert.EqualInt(len, cn, "длина эха");
		UnitAssert.True(SameData(len), "содержимое эха")
	END EmptyFin;

	PROCEDURE TestEmptyFinBeforeData*;
	BEGIN
		EmptyFin(1000)
	END TestEmptyFinBeforeData;

	PROCEDURE TestEmptyFinBeyondBuffer*;
	BEGIN
		EmptyFin(6000)
	END TestEmptyFinBeyondBuffer;

	PROCEDURE Bulk (loss, dropAt0: INTEGER; limit: LONGINT);
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); Reload(big);
		dropMod := loss; dropAt := dropAt0;
		UnitAssert.True(Run(1, limit), "большой обмен завершён");
		UnitAssert.EqualInt(big, cn, "длина");
		UnitAssert.True(SameData(big), "содержимое")
	END Bulk;

	PROCEDURE TestLargeTransfer*;
	BEGIN
		Bulk(0, 0, 60000)
	END TestLargeTransfer;

	PROCEDURE TestLossEvery7*;
	BEGIN
		Bulk(7, 3, 2500)
	END TestLossEvery7;

	PROCEDURE Loss3Scenario;
	BEGIN
		Bulk(3, 1, 2500)
	END Loss3Scenario;

	PROCEDURE TestLossEvery3*;
		(* ADR 0205: 400 КБ эхом за ~1400 мс условного времени (каждый седьмой — ~780 мс). Прежде — ~3000 мс: второй зонд
		   PTO уходил и после ACK, терялся и держал пакет в полёте *)
	BEGIN
		Loss3Scenario
	END TestLossEvery3;

	PROCEDURE TestLossByPacketThreshold*;
		(* RFC 9002, 6.1.1: пакет потерян, когда подтверждён пакет на 3 номера дальше. Часы стоят: порог времени (9/8 RTT)
		   не наступает, так что потерю находит только порог пакетов. Первая датаграмма клиента после рукопожатия
		   (поток, начало данных) пропала; остальные дошли и подтверждены; сервер без таймеров получает начало потока *)
		VAR c: Q.Config; t0: LONGINT; moves: INTEGER;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); Reload(20000);
		UnitAssert.True(Run(0, 5000), "рукопожатие завершено");
		cstream := cl.OpenStream(TRUE); CFeed;
		t0 := now; cnt := 0; dropFirst := 1; moves := 0;
		WHILE Exchange() & (moves < 2000) DO INC(moves); CFeed END;	(* без INC(now) и без таймеров *)
		UnitAssert.EqualInt(SHORT(t0), SHORT(now), "часы не двигались");
		UnitAssert.True(moves < 2000, "обмен закончился сам");
		UnitAssert.True(sn > 2000, "начало потока дошло по порогу пакетов, не по таймеру")
	END TestLossByPacketThreshold;

	PROCEDURE OneWay (loss, at: INTEGER);
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); Reload(1000);
		oneWay := TRUE; dropMod := loss; dropAt := at;
		UnitAssert.True(Run(1, 1200000), "ответ получен");
		UnitAssert.EqualInt(big, cn, "длина");
		UnitAssert.True(SameData(big), "содержимое")
	END OneWay;

	PROCEDURE TestOneWay*;
	BEGIN
		OneWay(0, 0)
	END TestOneWay;

	PROCEDURE TestOneWayLoss*;
	BEGIN
		OneWay(11, 4)
	END TestOneWayLoss;

	PROCEDURE TestLossHandshake*;
		VAR c: Q.Config;
	BEGIN
		(* первые три датаграммы подряд пропали: рукопожатие поднимается по таймеру PTO *)
		Setup; Q.DefaultConfig(c); Connect(c);
		dropFirst := 3;
		UnitAssert.True(Run(0, 20000), "рукопожатие")
	END TestLossHandshake;

	PROCEDURE TestRetry*;
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); ep.retry := TRUE;
		UnitAssert.True(Run(0, 5000), "рукопожатие после Retry");
		UnitAssert.EqualInt(1, ep.retries, "Retry отправлен один раз")
	END TestRetry;

	PROCEDURE TestVersionNegotiation*;
		VAR i, n: INTEGER; to: LONGINT; c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c);
		FOR i := 0 TO 1199 DO dg[i] := 0 END;
		dg[0] := S.VAL(BYTE, 0C0H);
		dg[1] := 1AH; dg[2] := 2AH; dg[3] := 3AH; dg[4] := 4AH;
		dg[5] := 8; FOR i := 0 TO 7 DO dg[6 + i] := S.VAL(BYTE, SHORT(11 + i)) END;
		dg[14] := 8; FOR i := 0 TO 7 DO dg[15 + i] := S.VAL(BYTE, SHORT(50 + i)) END;
		ep.Datagram(dg, 0, 1200, cliAddr, now);
		n := ep.Poll(dg, to, now);
		UnitAssert.EqualInt(27, n, "длина Version Negotiation");
		UnitAssert.True((dg[0] MOD 256) >= 128, "длинный заголовок");
		UnitAssert.EqualInt(0, (dg[1] MOD 256) + (dg[2] MOD 256) + (dg[3] MOD 256) + (dg[4] MOD 256), "версия 0");
		UnitAssert.EqualInt(8, dg[5], "длина DCID");
		UnitAssert.EqualInt(50, dg[6] MOD 256, "DCID — SCID клиента");
		UnitAssert.EqualInt(11, dg[15] MOD 256, "SCID — DCID клиента");
		UnitAssert.EqualInt(1, dg[26] MOD 256, "поддержана версия 1");
		UnitAssert.EqualInt(1, ep.vneg, "счётчик");
		UnitAssert.EqualInt(0, ep.Count(), "соединение не создано")
	END TestVersionNegotiation;

	PROCEDURE TestShortInitialDropped*;
		VAR c: Q.Config; i: INTEGER; to: LONGINT;
	BEGIN
		(* Initial короче 1200 байт отвергается (RFC 9000, 14.1) *)
		Setup; Q.DefaultConfig(c);
		FOR i := 0 TO 1199 DO dg[i] := 0 END;
		dg[0] := S.VAL(BYTE, 0C0H); dg[4] := 1; dg[5] := 8; dg[14] := 8;
		ep.Datagram(dg, 0, 600, cliAddr, now);
		UnitAssert.EqualInt(0, ep.Count(), "нет соединения");
		UnitAssert.EqualInt(0, ep.Poll(dg, to, now), "нет ответа")
	END TestShortInitialDropped;

	PROCEDURE TestAmplificationLimit*;
		VAR c: Q.Config; n, rcv, total, i: INTEGER; to, t: LONGINT;
	BEGIN
		(* до проверки адреса сервер отправляет не больше трёх размеров принятого (RFC 9000, 8.1), в том числе повторами по PTO *)
		Setup; Q.DefaultConfig(c); Connect(c);
		rcv := 0; n := cl.Send(dg, now);		(* ClientHello с гибридным обменом занимает несколько Initial *)
		WHILE n > 0 DO
			UnitAssert.True(n >= 1200, "Initial клиента не короче 1200");
			INC(rcv, n); ep.Datagram(dg, 0, n, cliAddr, now);
			n := cl.Send(dg, now)
		END;
		total := 0; i := 0;
		WHILE i < 400 DO
			INC(i);
			n := ep.Poll(dg, to, now);
			IF n > 0 THEN INC(total, n)
			ELSE
				t := ep.NextTimer();
				IF t < 0 THEN i := 400 ELSE
					IF t > now THEN now := t END;
					ep.OnTimer(now)
				END
			END
		END;
		UnitAssert.True(total > 0, "сервер ответил");
		UnitAssert.True(total <= 3 * rcv, "не больше трёх размеров принятого")
	END TestAmplificationLimit;

	PROCEDURE TestGarbage*;
		VAR i: INTEGER; to: LONGINT;
	BEGIN
		Setup;
		FOR i := 0 TO 99 DO dg[i] := S.VAL(BYTE, SHORT((i * 37 + 5) MOD 256)) END;
		dg[0] := S.VAL(BYTE, 40H);
		ep.Datagram(dg, 0, 100, cliAddr, now);
		UnitAssert.EqualInt(0, ep.Count(), "нет соединения")
	END TestGarbage;

	PROCEDURE TestCloseByClient*;
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		cl.Close(77, "bye");
		UnitAssert.True(Run(5, 10000), "сервер получил закрытие");
		UnitAssert.EqualInt(77, sCode, "код на сервере");
		UnitAssert.True(sRemote, "закрыла вторая сторона");
		UnitAssert.True(Run(6, 30000), "после периода закрытия клиент закрыт, сервер убрал соединение")
	END TestCloseByClient;

	PROCEDURE TestIdleTimeout*;
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); c.idleMs := 2000; Connect(c);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		UnitAssert.True(Run(2, 30000), "простой закрыл соединение");
		UnitAssert.True(cl.IsClosed() OR cclosed, "клиент закрыт")
	END TestIdleTimeout;

	PROCEDURE TestSmallWindow*;
		VAR c: Q.Config; a: Acc;
	BEGIN
		(* сервер даёт окно 20 КБ потока и 30 КБ соединения: обмен 200 КБ идёт через MAX_DATA/MAX_STREAM_DATA *)
		Setup; Q.DefaultConfig(c); c.streamData := 20000; c.maxData := 30000; cfgS := c;
		NEW(a); ep := Q.NewEndpoint(cfgS, sctx, a);
		Connect(c); Reload(big);
		UnitAssert.True(Run(1, 600000), "обмен через малое окно");
		UnitAssert.EqualInt(big, cn, "длина");
		UnitAssert.True(SameData(big), "содержимое")
	END TestSmallWindow;

	(* --- DATAGRAM (RFC 9221, ADR 0137) --- *)

	PROCEDURE DgSend (len: INTEGER; from: Q.Conn): BOOLEAN;
		VAR b: ARRAY 1300 OF BYTE; i: INTEGER;
	BEGIN
		FOR i := 0 TO len - 1 DO b[i] := S.VAL(BYTE, SHORT((len + i) MOD 251)) END;
		RETURN from.SendDatagram(b, 0, len)
	END DgSend;

	PROCEDURE DgConnect (srvDg, cliDg: INTEGER);
		VAR c: Q.Config;
	BEGIN
		Setup; cfgS.dgram := srvDg; ep.cfg.dgram := srvDg;
		Q.DefaultConfig(c); c.dgram := cliDg; Connect(c);
		UnitAssert.True(Run(0, 5000), "рукопожатие завершено")
	END DgConnect;

	PROCEDURE Pump (ms: LONGINT);
		VAR t0: LONGINT; g: INTEGER;
	BEGIN
		t0 := now; g := 0;
		WHILE (now - t0 < ms) & (g < 100000) DO
			INC(g);
			IF Exchange() THEN INC(now) ELSE INC(now, 5); cl.OnTimer(now); ep.OnTimer(now) END
		END
	END Pump;

	PROCEDURE TestDatagramEcho*;
		(* обмен датагримами в обе стороны: размеры 0, 1, 500, предельный; содержимое проверено *)
		VAR m: INTEGER;
	BEGIN
		DgConnect(1200, 1200);
		echoDg := TRUE;
		m := cl.MaxDatagram();
		UnitAssert.EqualInt(1100, m, "предел тела: меньше пакета");
		UnitAssert.EqualInt(1100, srv.MaxDatagram(), "предел тела на сервере");
		UnitAssert.True(DgSend(0, cl), "пустая");
		UnitAssert.True(DgSend(1, cl), "один байт");
		UnitAssert.True(DgSend(500, cl), "500");
		UnitAssert.True(DgSend(m, cl), "предельная");
		UnitAssert.True(~DgSend(m + 1, cl), "больше предела отвергнута");
		Pump(500);
		UnitAssert.EqualInt(4, sDg, "сервер принял четыре");
		UnitAssert.EqualInt(0, sDgBad, "содержимое верно");
		UnitAssert.EqualInt(1 + 500 + m, sDgBytes, "сумма длин на сервере");
		UnitAssert.EqualInt(4, cDg, "эхо дошло до клиента");
		UnitAssert.EqualInt(1 + 500 + m, cDgBytes, "сумма длин эха")
	END TestDatagramEcho;

	PROCEDURE TestDatagramNotNegotiated*;
		(* параметр не объявлен хотя бы с одной стороны: отправлять нельзя, предел 0 *)
		VAR b: ARRAY 4 OF BYTE;
	BEGIN
		DgConnect(0, 1200);
		UnitAssert.EqualInt(0, cl.MaxDatagram(), "сервер не принимает");
		UnitAssert.True(~cl.SendDatagram(b, 0, 1), "клиент отвергнут");
		UnitAssert.EqualInt(1100, srv.MaxDatagram(), "сервер может слать клиенту")
	END TestDatagramNotNegotiated;

	PROCEDURE TestDatagramPeerLimit*;
		(* предел второй стороны: max_datagram_frame_size = 100 — тело не больше 97 *)
		VAR m: INTEGER;
	BEGIN
		DgConnect(100, 1200);
		m := cl.MaxDatagram();
		UnitAssert.EqualInt(97, m, "предел 100 - 3");
		UnitAssert.True(DgSend(m, cl), "97 принята");
		UnitAssert.True(~DgSend(m + 1, cl), "98 отвергнута");
		Pump(200);
		UnitAssert.EqualInt(1, sDg, "дошла одна");
		UnitAssert.EqualInt(97, sDgBytes, "длина")
	END TestDatagramPeerLimit;

	PROCEDURE TestDatagramQueueFull*;
		(* очередь отправки — 32 места: тридцать третья отвергнута; после отправки места снова есть *)
		VAR i: INTEGER; ok: BOOLEAN;
	BEGIN
		DgConnect(1200, 1200);
		ok := TRUE;
		FOR i := 1 TO 32 DO ok := ok & DgSend(10 + i, cl) END;
		UnitAssert.True(ok, "32 приняты");
		UnitAssert.True(~DgSend(5, cl), "33-я отвергнута");
		Pump(300);
		UnitAssert.EqualInt(32, sDg, "все 32 дошли");
		UnitAssert.EqualInt(0, sDgBad, "содержимое верно");
		UnitAssert.True(DgSend(5, cl), "место освободилось")
	END TestDatagramQueueFull;

	PROCEDURE TestDatagramLossNoRetransmit*;
		(* потерянная датаграмма не повторяется: из 20 по одной в пакете при потере каждого второго пакета дошло меньше 20 и не больше 20.
		   Теряется нечётная датаграмма сети: при чётной (cnt MOD 2 = 0) после ADR 0207 ритм обмена отдаёт потери серверу *)
		VAR i: INTEGER;
	BEGIN
		DgConnect(1200, 1200);
		dropMod := 2; dropAt := 1;
		FOR i := 1 TO 20 DO
			UnitAssert.True(DgSend(100 + i, cl), "поставлена");
			Pump(60)
		END;
		Pump(3000);
		UnitAssert.True(sDg < 20, "часть потеряна");
		UnitAssert.True(sDg >= 5, "часть дошла");
		UnitAssert.EqualInt(0, sDgBad, "содержимое верно")
	END TestDatagramLossNoRetransmit;

	PROCEDURE TestDatagramWithStream*;
		(* датаграммы идут рядом с потоком в 400 КБ: поток цел, датаграммы доходят *)
		VAR i: INTEGER;
	BEGIN
		DgConnect(1200, 1200);
		Reload(big);
		cstream := cl.OpenStream(TRUE); CFeed;
		FOR i := 1 TO 20 DO UnitAssert.True(DgSend(300 + i, srv), "от сервера") END;
		FOR i := 1 TO 20 DO UnitAssert.True(DgSend(300 + i, cl), "от клиента") END;
		UnitAssert.True(Run(1, 600000), "поток передан");
		UnitAssert.True(SameData(big), "содержимое потока");
		Pump(200);
		UnitAssert.EqualInt(20, sDg, "сервер получил 20");
		UnitAssert.EqualInt(20, cDg, "клиент получил 20")
	END TestDatagramWithStream;

	PROCEDURE DgPast;
	BEGIN dgRes := cl.SendDatagram(dgSmall, 0, 500)	(* 492 байта за концом dgSmall ушли бы второй стороне *)
	END DgPast;

	PROCEDURE DgNegPos;
	BEGIN dgRes := cl.SendDatagram(dgSmall, -4, 4)
	END DgNegPos;

	PROCEDURE DgWrap;
	BEGIN dgRes := cl.SendDatagram(dgSmall, MAX(INTEGER) - 2, 10)	(* pos + len через MAX(INTEGER) *)
	END DgWrap;

	PROCEDURE TestDatagramRanges*;
		(* SendDatagram(b, pos, len): 0 <= pos, 0 <= len <= LEN(b) - pos, иначе трап 20, а не копия чужой памяти в датаграмму *)
	BEGIN
		DgConnect(1200, 1200);
		UnitAssert.Traps(DgPast, "len > LEN(b) - pos — трап, а не чтение за концом массива");
		UnitAssert.Traps(DgNegPos, "pos < 0 — трап");
		UnitAssert.Traps(DgWrap, "pos + len через MAX(INTEGER) — трап");
		UnitAssert.True(cl.SendDatagram(dgSmall, 0, 8), "весь массив");
		UnitAssert.True(cl.SendDatagram(dgSmall, 8, 0), "пустая на границе");
		Pump(300);
		UnitAssert.EqualInt(2, sDg, "дошли две");
		UnitAssert.EqualInt(8, sDgBytes, "только байты массива")
	END TestDatagramRanges;

	(* --- обновление ключей (RFC 9001, 6; ADR 0145) --- *)

	PROCEDURE TestKeyUpdate*;
		(* клиент сам обновляет ключи посреди обмена 400 КБ: сервер отвечает своим обновлением, данные целы; второе
		   обновление до подтверждения пакета новой фазы запрещено *)
	BEGIN
		DgConnect(1200, 1200); Reload(big);
		UnitAssert.True(DgSend(10, cl), "пакет 1-RTT");
		Pump(100);
		UnitAssert.True(cl.UpdateKeys(), "обновление разрешено");
		UnitAssert.True(~cl.UpdateKeys(), "второе — до подтверждения новой фазы — нет");
		UnitAssert.True(Run(1, 60000), "обмен после обновления");
		UnitAssert.True(SameData(big), "содержимое");
		UnitAssert.EqualInt(1, cl.keyUpdates, "клиент: одно обновление");
		UnitAssert.EqualInt(1, srv.keyUpdates, "сервер ответил обновлением")
	END TestKeyUpdate;

	PROCEDURE TestKeyUpdateAutoWithLoss*;
		(* предел пакетов на фазу 30 у обеих сторон и потеря каждой 7-й датаграммы: много обновлений, поток цел *)
		VAR c: Q.Config;
	BEGIN
		Setup; ep.cfg.keyUpdate := 30;
		Q.DefaultConfig(c); c.keyUpdate := 30; Connect(c); Reload(big);
		dropMod := 7; dropAt := 3;
		UnitAssert.True(Run(1, 600000), "обмен");
		UnitAssert.True(SameData(big), "содержимое");
		UnitAssert.True(cl.keyUpdates >= 5, "клиент обновлял ключи");
		UnitAssert.True(srv.keyUpdates >= 5, "сервер обновлял ключи")
	END TestKeyUpdateAutoWithLoss;

	PROCEDURE TestKeyPhaseForged*;
		(* пакет с перевёрнутым битом фазы не открывается ключами следующей фазы: фаза сервера не меняется, обмен идёт *)
		VAR c: Q.Config; n: INTEGER;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); Reload(1000);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		Pump(100);
		cstream := cl.OpenStream(TRUE); CFeed;
		n := cl.Send(dg, now);
		UnitAssert.True((n > 0) & (dg[0] MOD 256 < 128), "короткий заголовок");
		dg[0] := S.VAL(BYTE, SHORT(ORD(BITS(dg[0] MOD 256) / {2})));
		ep.Datagram(dg, 0, n, cliAddr, now);
		UnitAssert.EqualInt(0, srv.keyUpdates, "фаза сервера не сменилась");
		UnitAssert.True(Run(3, 5000), "эхо после подделки");
		UnitAssert.True(SameData(1000), "содержимое")
	END TestKeyPhaseForged;

	PROCEDURE TestKeyUpdateReorder*;
		(* датаграмма старой фазы пришла после пакетов новой: сервер открывает её прежними ключами (DATAGRAM не повторяется,
		   так что дошли обе только если старая принята) *)
		VAR held: ARRAY 1300 OF BYTE; hn, n, i: INTEGER; to: LONGINT;
	BEGIN
		DgConnect(1200, 1200);
		UnitAssert.True(DgSend(10, cl), "пакет 1-RTT");
		Pump(100);
		UnitAssert.True(DgSend(50, cl), "первая");
		hn := cl.Send(held, now);
		UnitAssert.True(hn > 0, "пакет старой фазы задержан");
		UnitAssert.True(cl.UpdateKeys(), "обновление");
		UnitAssert.True(DgSend(60, cl), "вторая");
		n := cl.Send(dg, now);
		UnitAssert.True(n > 0, "пакет новой фазы");
		ep.Datagram(dg, 0, n, cliAddr, now);
		UnitAssert.EqualInt(1, srv.keyUpdates, "сервер перешёл на новую фазу");
		ep.Datagram(held, 0, hn, cliAddr, now);
		UnitAssert.EqualInt(3, sDg, "обе датаграммы приняты");
		UnitAssert.EqualInt(120, sDgBytes, "длины");
		i := 0; WHILE (i < 50) & (ep.Poll(dg, to, now) > 0) DO INC(i) END
	END TestKeyUpdateReorder;

	PROCEDURE TestKeyUpdateNeedsAck*;
		(* 6.5: сервер обновил ключи, клиент ответил новой фазой; пока пакет клиента в новой фазе не отправлен или не
		   подтверждён, следующее обновление клиента запрещено; после подтверждения — разрешено *)
		VAR n, r: INTEGER; to: LONGINT;
	BEGIN
		DgConnect(1200, 1200);
		UnitAssert.True(DgSend(10, cl) & DgSend(10, srv), "пакеты 1-RTT");
		Pump(100);
		r := 0;
		IF srv.UpdateKeys() THEN INC(r, 1) END;
		UnitAssert.True(DgSend(30, srv), "пакет сервера");
		n := ep.Poll(dg, to, now);
		cl.Recv(dg, 0, n, srvAddr, now);
		IF (cl.keyUpdates = 1) & (cl.rxPhase = 1) THEN INC(r, 10) END;
		IF ~cl.UpdateKeys() THEN INC(r, 100) END;
		UnitAssert.True(DgSend(20, cl), "пакет клиента в новой фазе");
		n := cl.Send(dg, now);
		IF ~cl.UpdateKeys() THEN INC(r, 1000) END;
		ep.Datagram(dg, 0, n, cliAddr, now);
		Pump(200);
		IF cl.UpdateKeys() THEN INC(r, 10000) END;
		UnitAssert.EqualInt(11111, r, "по шагам: сервер обновил, клиент ответил, запрет без пакета, запрет без подтверждения, разрешение после")
	END TestKeyUpdateNeedsAck;

	(* --- миграция и проверка пути (RFC 9000, 9; ADR 0145) --- *)

	PROCEDURE StartBig;
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); Reload(big);
		UnitAssert.True(Run(0, 5000), "рукопожатие")
	END StartBig;

	PROCEDURE SameDcid (IN a: ARRAY OF BYTE): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < 8) & (a[i] = lastDcid[i]) DO INC(i) END;
		RETURN i = 8
	END SameDcid;

	PROCEDURE TestMigrationRebind*;
		(* NAT поменял адрес клиента посреди эха 400 КБ (идентификатор тот же): сервер переходит на новый адрес, проверяет
		   путь, отвечает туда; старый адрес больше не доходит *)
	BEGIN
		StartBig;
		mark := big DIV 3;
		UnitAssert.True(Run(7, 60000), "треть отправлена");
		cAddr := cliAddr2;
		UnitAssert.True(Run(1, 120000), "обмен после смены адреса");
		UnitAssert.True(SameData(big), "содержимое");
		UnitAssert.EqualInt(cliAddr2, srv.peer, "сервер на новом адресе");
		UnitAssert.EqualInt(1, srv.migrations, "одна миграция");
		UnitAssert.True(srv.pathOk, "путь проверен")
	END TestMigrationRebind;

	PROCEDURE TestMigrationNewCid*;
		(* клиент трижды уходит на новый адрес с новым идентификатором сервера (Migrate): сервер каждый раз переходит на
		   новый идентификатор клиента; третий раз возможен только с идентификатором, выданным взамен отозванного *)
		VAR k: INTEGER; before: ARRAY 8 OF BYTE; i: INTEGER;
	BEGIN
		StartBig;
		FOR k := 1 TO 3 DO
			mark := big * k DIV 4;
			UnitAssert.True(Run(7, 60000), "часть отправлена");
			Pump(50);
			FOR i := 0 TO 7 DO before[i] := lastDcid[i] END;
			UnitAssert.True(cl.Migrate(), "есть запасной идентификатор сервера");
			cAddr := cliAddr + 100 * k;
			mark := sn + 20000;
			UnitAssert.True(Run(7, 60000), "обмен на новом адресе");
			UnitAssert.EqualInt(cAddr, srv.peer, "сервер на новом адресе");
			UnitAssert.True(~SameDcid(before), "сервер сменил идентификатор клиента");
		END;
		UnitAssert.True(Run(1, 120000), "обмен до конца");
		UnitAssert.True(SameData(big), "содержимое");
		UnitAssert.EqualInt(3, srv.migrations, "три миграции")
	END TestMigrationNewCid;

	PROCEDURE TestMigrationSpoofed*;
		(* датаграмма клиента пришла с подменённым адресом: сервер шлёт туда не больше трёх её размеров (проверка пути),
		   следующая с настоящего адреса возвращает его обратно; обмен цел *)
	BEGIN
		StartBig;
		mark := big DIV 3;
		UnitAssert.True(Run(7, 60000), "треть отправлена");
		spoofNext := TRUE;
		UnitAssert.True(Run(1, 120000), "обмен после подмены");
		UnitAssert.True(SameData(big), "содержимое");
		UnitAssert.True(evilIn > 0, "подменённая дошла");
		UnitAssert.True(evilOut > 0, "сервер проверял подменённый адрес");
		UnitAssert.True(evilOut <= 3 * evilIn, "на подменённый не больше трёх принятых");
		UnitAssert.EqualInt(cliAddr, srv.peer, "сервер вернулся на настоящий адрес")
	END TestMigrationSpoofed;

	PROCEDURE TestPathProbe*;
		(* клиент зондирует новый путь (ProbePath с другого адреса): датаграмма зонда не короче 1200, сервер отвечает на адрес
		   зонда, сам адрес второй стороны не меняет; клиент получает подтверждение пути *)
		VAR n: INTEGER; to: LONGINT;
	BEGIN
		StartBig;
		Pump(300);
		cl.ProbePath();
		n := cl.Send(dg, now);
		UnitAssert.True(n >= 1200, "зонд дополнен до 1200");
		ep.Datagram(dg, 0, n, cliAddr2, now);
		n := ep.Poll(dg, to, now);
		UnitAssert.True(n > 0, "ответ сервера");
		UnitAssert.EqualInt(cliAddr2, to, "ответ — на адрес зонда");
		UnitAssert.EqualInt(cliAddr, srv.peer, "адрес второй стороны прежний");
		cl.Recv(dg, 0, n, srvAddr, now);
		UnitAssert.True(cl.pathOk, "путь подтверждён");
		UnitAssert.EqualInt(0, srv.migrations, "без миграции")
	END TestPathProbe;

	PROCEDURE SpoofOne;
		(* датаграмма клиента с DATAGRAM-кадром приходит с подменённого адреса *)
		VAR n: INTEGER;
	BEGIN
		UnitAssert.True(DgSend(10, cl), "датаграмма");
		n := cl.Send(dg, now);
		UnitAssert.True(n > 0, "пакет клиента");
		INC(evilIn, n); ep.Datagram(dg, 0, n, evilAddr, now);
		UnitAssert.EqualInt(evilAddr, srv.peer, "сервер перешёл на подменённый адрес");
		UnitAssert.True(srv.validating, "и проверяет его")
	END SpoofOne;

	PROCEDURE TestMigrationRevert*;
		(* после подмены следующий пакет с прежнего проверенного адреса возвращает сервер туда сразу, без новой проверки *)
		VAR n: INTEGER;
	BEGIN
		DgConnect(1200, 1200);
		Pump(100);
		SpoofOne;
		UnitAssert.True(DgSend(11, cl), "датаграмма");
		n := cl.Send(dg, now);
		ep.Datagram(dg, 0, n, cliAddr, now);
		UnitAssert.EqualInt(cliAddr, srv.peer, "сервер вернулся");
		UnitAssert.True(~srv.validating, "без новой проверки");
		UnitAssert.True(srv.pathOk, "путь проверен")
	END TestMigrationRevert;

	PROCEDURE TestMigrationTimeoutRevert*;
		(* после подмены клиент молчит: проверка пути не проходит, по сроку сервер возвращается на прежний адрес; на
		   подменённый ушло не больше трёх принятых с него *)
		VAR n, i: INTEGER; t, to: LONGINT;
	BEGIN
		DgConnect(1200, 1200);
		Pump(100);
		SpoofOne;
		i := 0;
		WHILE (i < 200) & (now < 20000) DO
			INC(i);
			n := ep.Poll(dg, to, now);
			IF n > 0 THEN
				IF to = evilAddr THEN INC(evilOut, n) END
			ELSE
				t := ep.NextTimer();
				IF t < 0 THEN i := 200 ELSE IF t > now THEN now := t END; ep.OnTimer(now) END
			END
		END;
		UnitAssert.EqualInt(cliAddr, srv.peer, "сервер вернулся по сроку");
		UnitAssert.True(~srv.validating, "проверка закончена");
		UnitAssert.True(evilOut > 0, "проверял подменённый");
		UnitAssert.True(evilOut <= 3 * evilIn, "не больше трёх принятых")
	END TestMigrationTimeoutRevert;

	PROCEDURE TestNoMigrationBeforeConfirm*;
		(* вторая половина рукопожатия клиента пришла с другого адреса: до подтверждения рукопожатия такое отбрасывается
		   (9), сервер не завершает рукопожатие и не меняет адрес *)
		VAR c: Q.Config; n, i: INTEGER; to, from: LONGINT;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c);
		FOR i := 1 TO 60 DO
			n := cl.Send(dg, now);
			IF n > 0 THEN
				IF cl.Established() THEN from := cliAddr2 ELSE from := cliAddr END;
				ep.Datagram(dg, 0, n, from, now)
			END;
			n := ep.Poll(dg, to, now);
			IF n > 0 THEN cl.Recv(dg, 0, n, srvAddr, now) END;
			INC(now, 20); cl.OnTimer(now); ep.OnTimer(now)
		END;
		UnitAssert.True(cl.Established(), "клиент завершил свою часть");
		UnitAssert.True((srv # NIL) & ~srv.Established(), "сервер — нет");
		UnitAssert.EqualInt(cliAddr, srv.peer, "адрес прежний");
		UnitAssert.EqualInt(0, srv.migrations, "без миграции")
	END TestNoMigrationBeforeConfirm;

	(* --- 0-RTT (RFC 9001, 4.6; ADR 0145) --- *)

	PROCEDURE Ticket (stateless: BOOLEAN);
		(* первое соединение: сервер выдаёт тикет с 0-RTT, клиент его запоминает *)
		VAR c: Q.Config;
	BEGIN
		Setup;
		sctx.SetTickets(TRUE); sctx.SetEarlyData(1); sctx.SetStatelessTickets(stateless);
		cctx.SetQuicEarly(TRUE);
		Q.DefaultConfig(c); Connect(c);
		UnitAssert.True(Run(0, 5000), "первое рукопожатие");
		UnitAssert.True(~cl.EarlyOffered(), "без тикета 0-RTT нет");
		Pump(300);
		UnitAssert.True(cctx.HasClientTicket("localhost"), "тикет получен по 1-RTT");
		opened := FALSE; srv := NIL; cstream := -1; sn := 0; sw := 0; cn := 0; cw := 0;
		sfin := FALSE; cfin := FALSE; sfinQ := FALSE
	END Ticket;

	PROCEDURE ZeroStart (len: INTEGER; VAR flight: ARRAY OF BYTE; VAR lens: ARRAY OF INTEGER; OUT nf: INTEGER);
		(* второе соединение с 0-RTT: поток с len байтами открыт до рукопожатия; первый полёт клиента — в flight *)
		VAR c: Q.Config; n, at: INTEGER;
	BEGIN
		Q.DefaultConfig(c); Connect(c);
		UnitAssert.True(cl.EarlyOffered(), "0-RTT предложен");
		Reload(len);
		cstream := cl.OpenStream(TRUE);
		UnitAssert.True(cstream >= 0, "поток открыт до рукопожатия");
		CFeed;
		nf := 0; at := 0;
		n := cl.Send(dg, now);
		WHILE (n > 0) & (nf < LEN(lens)) DO
			S.MOVE(S.ADR(dg[0]), S.ADR(flight[at]), n); lens[nf] := n; INC(nf); INC(at, n);
			n := cl.Send(dg, now)
		END;
		UnitAssert.True(cl.zeroPkts > 0, "пакеты 0-RTT ушли в первом полёте")
	END ZeroStart;

	PROCEDURE Deliver (e: Q.Endpoint; IN flight: ARRAY OF BYTE; IN lens: ARRAY OF INTEGER; nf: INTEGER; from: LONGINT);
		VAR i, at: INTEGER;
	BEGIN
		at := 0;
		FOR i := 0 TO nf - 1 DO e.Datagram(flight, at, lens[i], from, now); INC(at, lens[i]) END
	END Deliver;

	PROCEDURE ZeroAccepted (stateless: BOOLEAN);
		(* данные потока приходят серверу в первом полёте (до конца рукопожатия), эхо верно *)
		VAR flight: ARRAY 16000 OF BYTE; lens: ARRAY 12 OF INTEGER; nf: INTEGER;
	BEGIN
		Ticket(stateless);
		ZeroStart(1000, flight, lens, nf);
		Deliver(ep, flight, lens, nf, cliAddr);
		UnitAssert.True(srv # NIL, "соединение на сервере");
		UnitAssert.True(srv.EarlyAccepted(), "сервер принял 0-RTT");
		UnitAssert.True(srv.zeroPkts > 0, "сервер разобрал пакеты 0-RTT");
		UnitAssert.True(~srv.Established(), "рукопожатие ещё не закончено");
		UnitAssert.True(Run(3, 5000), "эхо");
		UnitAssert.EqualInt(1000, cn, "длина эха");
		UnitAssert.True(SameData(1000), "содержимое");
		UnitAssert.True(cl.EarlyAccepted(), "клиент знает, что 0-RTT принят")
	END ZeroAccepted;

	PROCEDURE TestZeroRtt*;
	BEGIN
		ZeroAccepted(FALSE)
	END TestZeroRtt;

	PROCEDURE TestZeroRttStateless*;
	BEGIN
		ZeroAccepted(TRUE)
	END TestZeroRttStateless;

	PROCEDURE ZeroReplay (stateless: BOOLEAN);
		(* первый полёт с 0-RTT переигран на другом экземпляре сервера с тем же контекстом TLS: 0-RTT отвергнут *)
		VAR flight: ARRAY 16000 OF BYTE; lens: ARRAY 12 OF INTEGER; nf: INTEGER; a: Acc; ep2: Q.Endpoint;
	BEGIN
		Ticket(stateless);
		ZeroStart(1000, flight, lens, nf);
		Deliver(ep, flight, lens, nf, cliAddr);
		UnitAssert.True(srv.zeroPkts > 0, "подлинный полёт принят");
		UnitAssert.True(Run(3, 5000), "эхо");
		NEW(a); ep2 := Q.NewEndpoint(cfgS, sctx, a); srv := NIL;
		Deliver(ep2, flight, lens, nf, evilAddr);
		UnitAssert.True(srv # NIL, "повтор дошёл до сервера");
		UnitAssert.True(~srv.EarlyAccepted(), "0-RTT повтора отвергнут");
		UnitAssert.EqualInt(0, srv.zeroPkts, "пакеты 0-RTT повтора не разобраны")
	END ZeroReplay;

	PROCEDURE TestZeroRttReplay*;
	BEGIN
		ZeroReplay(FALSE)
	END TestZeroRttReplay;

	PROCEDURE TestZeroRttReplayStateless*;
	BEGIN
		ZeroReplay(TRUE)
	END TestZeroRttReplayStateless;

	PROCEDURE TestZeroRttRejectedRetransmits*;
		(* у сервера уменьшились пределы (контекст ранних данных другой): 0-RTT отвергнут, данные уходят заново в 1-RTT
		   сразу по концу рукопожатия (LoseZero): первый же полёт клиента после ответа сервера несёт все данные потока —
		   без подтверждений сервера и без таймера потерь *)
		VAR flight: ARRAY 16000 OF BYTE; lens: ARRAY 12 OF INTEGER; nf, n: INTEGER; to: LONGINT;
	BEGIN
		Ticket(FALSE);
		ep.cfg.maxData := 500000;
		ZeroStart(1000, flight, lens, nf);
		Deliver(ep, flight, lens, nf, cliAddr);
		UnitAssert.True(~srv.EarlyAccepted(), "0-RTT отвергнут");
		UnitAssert.EqualInt(0, srv.zeroPkts, "пакеты 0-RTT не разобраны");
		n := ep.Poll(dg, to, now);
		WHILE n > 0 DO cl.Recv(dg, 0, n, srvAddr, now); n := ep.Poll(dg, to, now) END;
		UnitAssert.True(cl.Established(), "клиент закончил рукопожатие");
		UnitAssert.True(~cl.EarlyAccepted(), "клиент знает об отказе");
		n := cl.Send(dg, now);
		WHILE n > 0 DO ep.Datagram(dg, 0, n, cliAddr, now); n := cl.Send(dg, now) END;
		UnitAssert.EqualInt(1000, sn, "данные 0-RTT пришли в первом полёте 1-RTT");
		UnitAssert.True(Run(3, 10000), "эхо после повтора в 1-RTT");
		UnitAssert.True(SameData(1000), "содержимое")
	END TestZeroRttRejectedRetransmits;

	PROCEDURE ZeroExtra (forbidden: BOOLEAN);
		(* в каждый пакет 0-RTT клиента дописан кадр: PATH_RESPONSE запрещён в 0-RTT (RFC 9000, 12.4) — сервер закрывает
		   соединение; PING разрешён — 0-RTT принят *)
		VAR flight: ARRAY 16000 OF BYTE; lens: ARRAY 12 OF INTEGER; nf, i: INTEGER;
	BEGIN
		Ticket(FALSE);
		IF forbidden THEN
			Q.testZero[0] := 1BH; FOR i := 1 TO 8 DO Q.testZero[i] := SHORT(SHORT(i)) END; Q.testZeroLen := 9
		ELSE Q.testZero[0] := 1; Q.testZeroLen := 1 END;
		ZeroStart(1000, flight, lens, nf);
		Q.testZeroLen := 0;
		Deliver(ep, flight, lens, nf, cliAddr);
		UnitAssert.True(srv # NIL, "соединение на сервере");
		IF forbidden THEN
			UnitAssert.True(srv.errText = "frame not allowed in 0-RTT", "PATH_RESPONSE в 0-RTT — ошибка протокола")
		ELSE
			UnitAssert.True(srv.errText = "", "PING в 0-RTT разрешён");
			UnitAssert.True(srv.zeroPkts > 0, "пакеты 0-RTT с PING разобраны");
			UnitAssert.True(Run(3, 5000), "эхо");
			UnitAssert.True(SameData(1000), "содержимое")
		END
	END ZeroExtra;

	PROCEDURE TestZeroRttForbiddenFrame*;
	BEGIN
		ZeroExtra(TRUE)
	END TestZeroRttForbiddenFrame;

	PROCEDURE TestZeroRttAllowedFrame*;
	BEGIN
		ZeroExtra(FALSE)
	END TestZeroRttAllowedFrame;

	PROCEDURE TestZeroRttKeysDropped*;
		(* сервер забывает ключи приёма 0-RTT по концу рукопожатия (RFC 9001, 4.9.3): датаграмма с пакетом 0-RTT, задержанная
		   до конца рукопожатия, не разбирается; её данные доходят повтором в 1-RTT *)
		VAR flight: ARRAY 16000 OF BYTE; lens: ARRAY 12 OF INTEGER; nf, i, at, held, heldAt, z, b: INTEGER;
	BEGIN
		Ticket(FALSE);
		ZeroStart(3000, flight, lens, nf);
		held := -1; heldAt := 0; at := 0;
		FOR i := 0 TO nf - 1 DO
			b := flight[at] MOD 256;
			IF (b >= 0C0H) & ((b DIV 16) MOD 4 = 1) THEN held := i; heldAt := at END;
			INC(at, lens[i])
		END;
		UnitAssert.True(held >= 0, "в полёте есть датаграмма только с 0-RTT");
		at := 0;
		FOR i := 0 TO nf - 1 DO
			IF i # held THEN ep.Datagram(flight, at, lens[i], cliAddr, now) END;
			INC(at, lens[i])
		END;
		UnitAssert.True(srv # NIL, "соединение на сервере");
		UnitAssert.True(srv.zeroPkts > 0, "остальные пакеты 0-RTT разобраны");
		UnitAssert.True(Run(3, 10000), "эхо: задержанные данные пришли повтором");
		UnitAssert.True(SameData(3000), "содержимое");
		UnitAssert.True(srv.Established(), "рукопожатие закончено");
		z := srv.zeroPkts;
		ep.Datagram(flight, heldAt, lens[held], cliAddr, now);
		UnitAssert.EqualInt(z, srv.zeroPkts, "после рукопожатия пакет 0-RTT не разобран: ключей приёма нет");
		UnitAssert.True(srv.errText = "", "соединение живо")
	END TestZeroRttKeysDropped;

	(* --- подбор размера датаграммы и пейсинг (ADR 0185) --- *)

	PROCEDURE Idle (ms: INTEGER);
		(* ms мс шагами по 1 мс без потока (Run перескочил бы к сроку простоя) *)
		VAR t0: LONGINT;
	BEGIN
		t0 := now;
		WHILE now - t0 < ms DO
			IF Exchange() THEN INC(now) ELSE INC(now); cl.OnTimer(now); ep.OnTimer(now) END
		END
	END Idle;

	PROCEDURE MtuBulk (cliMtu, path: INTEGER; limit: LONGINT): BOOLEAN;
		(* большое эхо по пути с пределом path (0 — без предела); клиент объявляет max_udp_payload_size cliMtu (0 — как есть) *)
		VAR c: Q.Config;
	BEGIN
		Q.DefaultConfig(c); IF cliMtu > 0 THEN c.mtu := cliMtu END;
		Connect(c); Reload(big); pathMtu := path;
		RETURN Run(1, limit) & (cn = big) & SameData(big)
	END MtuBulk;

	PROCEDURE TestPmtuRaise*;
		(* путь без предела: обе стороны поднимают датаграмму до 1452 *)
	BEGIN
		Setup;
		UnitAssert.True(MtuBulk(0, 0, 60000), "эхо целиком");
		UnitAssert.EqualInt(1452, cl.mtu, "датаграмма клиента");
		UnitAssert.EqualInt(1452, srv.mtu, "датаграмма сервера");
		UnitAssert.True(srv.mtuProbes >= 1, "зонд был")
	END TestPmtuRaise;

	PROCEDURE TestPmtuPath*;
		(* путь пропускает до 1300: поиск останавливается не дальше шага 16 ниже *)
	BEGIN
		Setup;
		UnitAssert.True(MtuBulk(0, 1300, 120000), "эхо целиком");
		UnitAssert.True((srv.mtu <= 1300) & (srv.mtu > 1300 - 16), "датаграмма сервера у предела пути");
		UnitAssert.True((cl.mtu <= 1300) & (cl.mtu > 1300 - 16), "датаграмма клиента у предела пути")
	END TestPmtuPath;

	PROCEDURE ProbeCwnd (): BOOLEAN;
		(* только рукопожатие и поиск размера по пути 1300: окна перегрузки обеих сторон не меньше начального *)
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); pathMtu := 1300;
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		Idle(5000);
		UnitAssert.True(srv.mtuProbes >= 4, "зонды больше пути терялись");
		RETURN (srv.Cwnd() >= 12000) & (cl.Cwnd() >= 12000)
	END ProbeCwnd;

	PROCEDURE TestPmtuProbeLossNoCc*;
	BEGIN
		UnitAssert.True(ProbeCwnd(), "потеря зонда размера не уменьшает окно")
	END TestPmtuProbeLossNoCc;

	PROCEDURE TestPmtuPeerLimit*;
		(* клиент объявил max_udp_payload_size 1250: сервер больше не шлёт *)
	BEGIN
		Setup;
		UnitAssert.True(MtuBulk(1250, 0, 60000), "эхо целиком");
		UnitAssert.True((srv.mtu <= 1250) & (srv.mtu > 1250 - 16), "датаграмма сервера по пределу клиента");
		UnitAssert.True(cl.mtu <= 1250, "клиент не выше своего Config.mtu")
	END TestPmtuPeerLimit;

	PROCEDURE TestPmtuOff*;
		(* Config.mtu = 1200: зондов нет *)
	BEGIN
		Setup;
		UnitAssert.True(MtuBulk(1200, 0, 60000), "эхо целиком");
		UnitAssert.EqualInt(1200, cl.mtu, "клиент");
		UnitAssert.EqualInt(0, cl.mtuProbes, "клиент зондов не шлёт");
		UnitAssert.EqualInt(1200, srv.mtu, "сервер по пределу клиента")
	END TestPmtuOff;

	PROCEDURE BlackHole (): BOOLEAN;
		(* размер подобран (1452), затем путь сузился до 1300: обмен доходит *)
		VAR c: Q.Config; ok: BOOLEAN;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		Idle(3000);	(* без потока: только поиск размера *)
		UnitAssert.EqualInt(1452, srv.mtu, "размер подобран");
		pathMtu := 1300; Reload(big);
		ok := Run(1, 300000);
		RETURN ok & (cn = big) & SameData(big) & (srv.mtu <= 1300) & (cl.mtu <= 1300)
	END BlackHole;


	PROCEDURE TestPmtuBlackHole*;
	BEGIN
		UnitAssert.True(BlackHole(), "после сужения пути эхо целиком, датаграммы не больше пути")
	END TestPmtuBlackHole;

	PROCEDURE Paced (delay: INTEGER; OUT seen: INTEGER): BOOLEAN;
		(* ответ big байт сервера по пути с задержкой delay мс к клиенту (к серверу — сразу; RTT меньше delay на поправку
		   max_ack_delay); шаг — 1 мс. TRUE — ответ дошёл
		   и ни в одну мс при окне сервера от 100000 сервер не отправил больше четверти окна; seen — таких мс *)
		CONST slots = 512;
		VAR c: Q.Config; q: POINTER TO ARRAY OF BYTE; ql: ARRAY slots OF INTEGER; qt: ARRAY slots OF LONGINT;
			head, count, n, burst, worst: INTEGER; to, t0, t: LONGINT; ok: BOOLEAN;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); Reload(1000); oneWay := TRUE;
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		NEW(q, slots * 2048); head := 0; count := 0; seen := 0; ok := TRUE; worst := 0;
		cstream := cl.OpenStream(TRUE);
		t0 := now;
		WHILE ~((cn = big) & cfin) & (now - t0 < 120000) DO
			CFeed;
			REPEAT n := cl.Send(dg, now); IF n > 0 THEN ep.Datagram(dg, 0, n, cAddr, now) END UNTIL n = 0;
			burst := 0;
			REPEAT
				n := ep.Poll(dg, to, now);
				IF (n > 0) & (count < slots) THEN
					INC(burst, n);
					t := (head + count) MOD slots;
					S.MOVE(S.ADR(dg[0]), S.ADR(q[t * 2048]), n); ql[t] := n; qt[t] := now + delay; INC(count)
				END
			UNTIL n = 0;
			IF (srv # NIL) & (srv.Cwnd() >= 100000) THEN
				INC(seen); IF burst > worst THEN worst := burst END;
				IF burst > srv.Cwnd() DIV 4 THEN ok := FALSE END
			END;
			WHILE (count > 0) & (qt[head] <= now) DO
				cl.Recv(q, head * 2048, ql[head], srvAddr, now);
				head := (head + 1) MOD slots; DEC(count)
			END;
			INC(now);
			cl.OnTimer(now); ep.OnTimer(now)
		END;
		UnitAssert.True((cn = big) & SameData(big), "ответ целиком");
		UnitAssert.True(srv.Rtt() >= delay DIV 2, "RTT сервера порядка задержки");
		RETURN ok
	END Paced;

	PROCEDURE TestPacing*;
		VAR seen: INTEGER;
	BEGIN
		UnitAssert.True(Paced(40, seen), "пачка за мс не больше четверти окна");
		UnitAssert.True(seen > 0, "окно сервера доросло до 100000")
	END TestPacing;

	PROCEDURE TestMutNoPmtu*;
	BEGIN
		mut := {Q.mutNoPmtu}; Setup; mut := {};
		UnitAssert.True(MtuBulk(0, 0, 60000), "эхо целиком");
		Q.mutations := {};
		UnitAssert.EqualInt(1200, srv.mtu, "порча видна: размер не растёт")
	END TestMutNoPmtu;

	PROCEDURE TestMutProbeCc*;
		VAR ok: BOOLEAN;
	BEGIN
		mut := {Q.mutProbeCc};
		ok := ProbeCwnd();
		mut := {}; Q.mutations := {};
		UnitAssert.True(~ok, "порча видна: окно уменьшилось от потери зонда")
	END TestMutProbeCc;

	PROCEDURE TestMutNoBlackHole*;
		VAR ok: BOOLEAN;
	BEGIN
		mut := {Q.mutNoBlackHole};
		ok := BlackHole();
		mut := {}; Q.mutations := {};
		UnitAssert.True(~ok, "порча видна: обмен не доходит")
	END TestMutNoBlackHole;

	PROCEDURE TestMutNoPace*;
		VAR ok: BOOLEAN; seen: INTEGER;
	BEGIN
		mut := {Q.mutNoPace};
		ok := Paced(40, seen);
		mut := {}; Q.mutations := {};
		UnitAssert.True(~ok, "порча видна: окно уходит пачкой")
	END TestMutNoPace;
	(* --- stateless reset, preferred_address, disable_active_migration (RFC 9000, 10.3, 9.6, 18.2; ADR 0186) --- *)

	PROCEDURE SetKey (e: Q.Endpoint);
		VAR k: ARRAY 33 OF SHORTCHAR;
	BEGIN
		k := "0123456789abcdef0123456789ABCDEF"; e.SetKey(k)
	END SetKey;

	PROCEDURE ResetScenario (newCid: BOOLEAN);
		(* сервер перезапущен с тем же ключом и соединения не знает: на короткий пакет клиента отвечает stateless reset
		   (короче вызвавшего, не короче 21 байта); клиент узнаёт токен — нулевого идентификатора из параметра
		   stateless_reset_token или выданного NEW_CONNECTION_ID — и замолкает (draining), приложение получает Closed *)
		VAR c: Q.Config; a: Acc; n, m: INTEGER; to: LONGINT; rb: ARRAY 2048 OF BYTE;
	BEGIN
		Setup; SetKey(ep); Q.DefaultConfig(c); Connect(c);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		Pump(100);
		IF newCid THEN
			UnitAssert.True(~cl.pNoMig, "без запрета миграции (поля Config заданы DefaultConfig)");
			UnitAssert.True(cl.Migrate(), "новый идентификатор сервера"); Pump(100) END;
		NEW(a); ep := Q.NewEndpoint(cfgS, sctx, a); SetKey(ep); srv := NIL;
		cl.ProbePath;
		n := cl.Send(dg, now);
		UnitAssert.True(n >= 1200, "пакет клиента");
		ep.Datagram(dg, 0, n, cliAddr, now);
		m := ep.Poll(rb, to, now);
		UnitAssert.EqualInt(1, SHORT(ep.resets), "сервер ответил сбросом");
		UnitAssert.True((m >= 21) & (m < n), "сброс короче вызвавшего и не короче 21");
		UnitAssert.EqualInt(cliAddr, to, "сброс — отправителю");
		UnitAssert.True((rb[0] MOD 256) DIV 64 = 1, "короткий заголовок с фиксированным битом");
		cl.Recv(rb, 0, m, srvAddr, now);
		UnitAssert.True(cl.resetRecv, "клиент узнал сброс");
		UnitAssert.True(cclosed, "приложение клиента закрыто");
		UnitAssert.EqualInt(-2, cCode, "код закрытия — сброс");
		cl.ProbePath;
		UnitAssert.EqualInt(0, cl.Send(dg, now), "после сброса клиент молчит")
	END ResetScenario;

	PROCEDURE ResetZero; BEGIN ResetScenario(FALSE) END ResetZero;
	PROCEDURE ResetNew; BEGIN ResetScenario(TRUE) END ResetNew;

	PROCEDURE TestStatelessReset*;
	BEGIN
		ResetZero
	END TestStatelessReset;

	PROCEDURE TestStatelessResetNewCid*;
	BEGIN
		ResetNew
	END TestStatelessResetNewCid;

	PROCEDURE ForgedScenario;
		(* короткий пакет, который не вскрывается и хвост которого не токен, — не сброс: соединение живо, эхо проходит *)
		VAR c: Q.Config; i: INTEGER; b: ARRAY 64 OF BYTE;
	BEGIN
		Setup; SetKey(ep); Q.DefaultConfig(c); Connect(c); Reload(1000);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		FOR i := 0 TO 63 DO b[i] := S.VAL(BYTE, SHORT((i * 37 + 5) MOD 256)) END;
		b[0] := 45H;
		cl.Recv(b, 0, 64, srvAddr, now);
		UnitAssert.True(~cl.resetRecv & cl.IsOpen(), "соединение живо");
		UnitAssert.True(Run(3, 5000), "эхо после чужого пакета");
		UnitAssert.True(SameData(1000), "содержимое")
	END ForgedScenario;

	PROCEDURE TestResetForgedIgnored*;
	BEGIN
		ForgedScenario
	END TestResetForgedIgnored;

	PROCEDURE TestResetSmallNone*;
		(* короткий пакет к незнакомому идентификатору длиной 21 байт: сброс был бы не короче — не шлётся; 22 байта — шлётся 21 *)
		VAR a: Acc; b: ARRAY 64 OF BYTE; i, m: INTEGER; to: LONGINT;
	BEGIN
		Setup; NEW(a); ep := Q.NewEndpoint(cfgS, sctx, a);
		FOR i := 0 TO 63 DO b[i] := S.VAL(BYTE, SHORT(i + 1)) END; b[0] := 41H;
		ep.Datagram(b, 0, 21, cliAddr, now);
		UnitAssert.EqualInt(0, ep.Poll(dg, to, now), "на 21 байт — без ответа");
		UnitAssert.EqualInt(0, SHORT(ep.resets), "сбросов нет");
		ep.Datagram(b, 0, 22, cliAddr, now);
		m := ep.Poll(dg, to, now);
		UnitAssert.EqualInt(21, m, "на 22 байта — сброс в 21");
		UnitAssert.EqualInt(1, SHORT(ep.resets), "один сброс")
	END TestResetSmallNone;

	PROCEDURE PrefConnect (noMig: BOOLEAN);
		VAR c: Q.Config;
	BEGIN
		Setup; ep.cfg.prefAddr := prefSrv; ep.cfg.noMigration := noMig;
		Q.DefaultConfig(c); Connect(c); Reload(big);
		UnitAssert.True(Run(0, 5000), "рукопожатие")
	END PrefConnect;

	PROCEDURE PrefScenario;
		(* сервер объявил предпочтительный адрес: клиент после подтверждения рукопожатия проверяет путь к нему (PATH_CHALLENGE
		   с идентификатором из параметра) и переходит; сервер отвечает со второго сокета; эхо 400 КБ цело *)
	BEGIN
		PrefConnect(FALSE);
		UnitAssert.True(Run(1, 120000), "эхо");
		UnitAssert.True(SameData(big), "содержимое");
		UnitAssert.EqualInt(prefSrv, cl.peer, "клиент на предпочтительном адресе");
		UnitAssert.EqualInt(3, cl.prefState, "переход состоялся");
		UnitAssert.EqualInt(1, srv.lcl, "сервер отвечает со второго сокета");
		UnitAssert.True(prefIn > 0, "датаграммы шли на предпочтительный адрес")
	END PrefScenario;

	PROCEDURE TestPreferredAddress*;
	BEGIN
		PrefScenario
	END TestPreferredAddress;

	PROCEDURE PrefDeadScenario;
		(* предпочтительный адрес недоступен: проверка пути не проходит, клиент остаётся на прежнем адресе, обмен не страдает *)
	BEGIN
		PrefConnect(FALSE); prefDead := TRUE;
		UnitAssert.True(Run(1, 120000), "эхо");
		UnitAssert.True(SameData(big), "содержимое");
		Pump(5000);
		UnitAssert.EqualInt(srvAddr, cl.peer, "клиент на прежнем адресе");
		UnitAssert.EqualInt(4, cl.prefState, "переход не удался");
		UnitAssert.True(prefIn > 0, "зонд уходил")
	END PrefDeadScenario;

	PROCEDURE TestPreferredDead*;
	BEGIN
		PrefDeadScenario
	END TestPreferredDead;

	PROCEDURE NoMigScenario;
		(* сервер с disable_active_migration: клиент не мигрирует сам (Migrate отказывает) *)
		VAR c: Q.Config;
	BEGIN
		Setup; ep.cfg.noMigration := TRUE; Q.DefaultConfig(c); Connect(c);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		Pump(100);
		UnitAssert.True(cl.pNoMig, "клиент знает о запрете");
		UnitAssert.True(~cl.Migrate(), "миграция запрещена")
	END NoMigScenario;

	PROCEDURE TestNoActiveMigration*;
	BEGIN
		NoMigScenario
	END TestNoActiveMigration;

	PROCEDURE NoMigPrefScenario;
		(* запрет не мешает переходу на предпочтительный адрес, а после него миграция разрешена (RFC 9000, 18.2) *)
	BEGIN
		PrefConnect(TRUE);
		UnitAssert.True(Run(1, 120000), "эхо");
		UnitAssert.True(cl.pNoMig, "клиент знает о запрете");
		UnitAssert.EqualInt(3, cl.prefState, "переход состоялся");
		UnitAssert.EqualInt(prefSrv, cl.peer, "на предпочтительном адресе, несмотря на запрет");
		UnitAssert.True(cl.Migrate(), "после перехода миграция разрешена")
	END NoMigPrefScenario;

	PROCEDURE TestNoMigrationAfterPref*;
	BEGIN
		NoMigPrefScenario
	END TestNoMigrationAfterPref;

	(* --- RESET_STREAM_AT (draft-ietf-quic-reliable-stream-reset; ADR о п.40) --- *)

	PROCEDURE ResetAtConnect (srvAt, cliAt: BOOLEAN);
		VAR c: Q.Config;
	BEGIN
		Setup; cfgS.resetAt := srvAt; ep.cfg.resetAt := srvAt;
		Q.DefaultConfig(c); c.resetAt := cliAt; Connect(c);
		UnitAssert.True(Run(0, 5000), "рукопожатие завершено")
	END ResetAtConnect;

	PROCEDURE ResetAtRun (loss: INTEGER);
		(* клиент пишет 30 000 байт и сразу сбрасывает поток с надёжным размером 20 000 (ничего ещё не отправлено): сервер
		   читает ровно 20 000 верных байтов и только потом видит сброс с кодом 77 *)
		VAR id: LONGINT; n, i: INTEGER; ok: BOOLEAN;
	BEGIN
		ResetAtConnect(TRUE, TRUE);
		UnitAssert.True(cl.pResetAt & srv.pResetAt, "параметр reset_stream_at принят обеими сторонами");
		IF loss = 7 THEN dropMod := 7; dropAt := 3 ELSIF loss = 3 THEN dropMod := 3; dropAt := 1 END;
		Reload(30000);
		id := cl.OpenStream(TRUE);
		n := cl.Write(id, src^, 0, 30000, FALSE);
		UnitAssert.EqualInt(30000, n, "записано");
		UnitAssert.True(cl.ResetStreamAt(id, 77, 20000), "ResetStreamAt принят");
		UnitAssert.True(~cl.ResetStreamAt(id, 77, 25000), "рост надёжного размера отвергнут");
		Pump(20000);
		UnitAssert.EqualInt(20000, sResetAt, "сброс виден после 20 000 байтов");
		UnitAssert.EqualInt(20000, sn, "за надёжным размером ничего не прочитано");
		UnitAssert.EqualInt(77, sResetCode, "код сброса");
		ok := TRUE; FOR i := 0 TO 19999 DO IF sbuf[i] # Pat(i) THEN ok := FALSE END END;
		UnitAssert.True(ok, "содержимое надёжной части");
		UnitAssert.True(cl.Settled(), "отправитель: надёжная часть подтверждена")
	END ResetAtRun;

	PROCEDURE ResetAtScenario; BEGIN ResetAtRun(0) END ResetAtScenario;
	PROCEDURE ResetAtLossScenario; BEGIN ResetAtRun(7) END ResetAtLossScenario;
	PROCEDURE ResetAtLoss3Scenario; BEGIN ResetAtRun(3) END ResetAtLoss3Scenario;

	PROCEDURE TestResetStreamAt*;
	BEGIN
		ResetAtScenario
	END TestResetStreamAt;

	PROCEDURE TestResetStreamAtLoss*;
		(* каждый седьмой пакет теряется: надёжная часть повторяется и после сброса *)
	BEGIN
		ResetAtLossScenario
	END TestResetStreamAtLoss;

	PROCEDURE TestResetStreamAtLoss3*;
		(* ADR 0205: каждый третий пакет теряется. Обмен ложится в ритм «пакет сервера, ответ клиента, пакет сервера», и
		   теряется всегда третий: прежде сервер без конца повторял уже подтверждённые HANDSHAKE_DONE, NEW_CONNECTION_ID,
		   MAX_STREAMS и слал второй зонд PTO после ACK, а ACK на данные клиента попадал в теряемое место — клиент ждал на
		   растущем PTO и за 20 с не получал подтверждения *)
	BEGIN
		ResetAtLoss3Scenario
	END TestResetStreamAtLoss3;

	PROCEDURE TestResetStreamAtNotNegotiated*;
		(* сервер не объявил reset_stream_at: клиент не может ResetStreamAt; простой сброс работает *)
		VAR id: LONGINT; n: INTEGER;
	BEGIN
		ResetAtConnect(FALSE, TRUE);
		UnitAssert.True(~cl.pResetAt, "у сервера параметра нет");
		UnitAssert.True(srv.pResetAt, "у клиента есть");
		Reload(5000);
		id := cl.OpenStream(TRUE);
		n := cl.Write(id, src^, 0, 5000, FALSE);
		UnitAssert.True(~cl.ResetStreamAt(id, 5, 100), "отвергнут без параметра");
		cl.ResetStream(id, 5);
		Pump(2000);
		UnitAssert.EqualInt(5, sResetCode, "простой сброс дошёл")
	END TestResetStreamAtNotNegotiated;

	PROCEDURE TestResetStreamAtLowered*;
		(* после ResetStreamAt(20 000) — ResetStream: надёжный размер 0, код прежний *)
		VAR id: LONGINT; n: INTEGER;
	BEGIN
		ResetAtConnect(TRUE, TRUE);
		Reload(30000);
		id := cl.OpenStream(TRUE);
		n := cl.Write(id, src^, 0, 30000, FALSE);
		UnitAssert.True(cl.ResetStreamAt(id, 9, 20000), "ResetStreamAt принят");
		cl.ResetStream(id, 10);
		Pump(3000);
		UnitAssert.EqualInt(9, sResetCode, "код первого сброса");
		UnitAssert.True((sResetAt >= 0) & (sResetAt < 20000), "надёжной части больше нет")
	END TestResetStreamAtLowered;

	(* --- потеря каждого второго пакета (ADR 0207) --- *)

	PROCEDURE Loss2Run (at: INTEGER; idle: LONGINT);
		(* эхо 1000 байтов, теряется каждая вторая датаграмма (cnt MOD 2 = at). Пока шлют обе стороны, вторая в шаге теряет
		   всё; доходят одиночные датаграммы. idle > 0 — max_idle_timeout клиента *)
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); IF idle > 0 THEN c.idleMs := idle END; Connect(c); Reload(1000);
		dropMod := 2; dropAt := at;
		UnitAssert.True(Run(3, 40000), "эхо при потере каждого второго");
		UnitAssert.EqualInt(1000, cn, "длина эха");
		UnitAssert.True(SameData(1000), "содержимое эха")
	END Loss2Run;

	PROCEDURE Loss2At0Scenario; BEGIN Loss2Run(0, 0) END Loss2At0Scenario;
	PROCEDURE Loss2At1Scenario; BEGIN Loss2Run(1, 0) END Loss2At1Scenario;
	PROCEDURE Loss2IdleScenario; BEGIN Loss2Run(1, 3000) END Loss2IdleScenario;

	PROCEDURE TestLossEvery2*;
		(* ADR 0207: прежде обмен стоял без конца. Сервер не отбрасывал ключи Initial, если первым разобранным пакетом
		   Handshake был Finished клиента, — его пакеты Initial навсегда занимали окно перегрузки; ACK, ушедший один раз и
		   потерянный, не повторялся и в зондах PTO; PTO повторял пакеты из одного ACK вместо пакета с HANDSHAKE_DONE.
		   Теперь — около 10 и 25 с условного времени *)
	BEGIN
		Loss2At0Scenario;
		Loss2At1Scenario
	END TestLossEvery2;

	PROCEDURE TestLossEvery2Idle*;
		(* max_idle_timeout клиента 3 с, а PTO при потере каждого второго — секунды и десятки секунд: простой не короче
		   трёх текущих PTO (RFC 9000, 10.1), иначе клиент закрывается, не дождавшись зонда *)
	BEGIN
		Loss2IdleScenario
	END TestLossEvery2Idle;

	PROCEDURE RetireScenario;
		(* RETIRE_CONNECTION_ID: первая копия потеряна, повтор в зонде PTO подтверждён; потеря первой копии, найденная после
		   этого подтверждения, не ставит кадр снова: всего два кадра *)
		VAR c: Q.Config; n: INTEGER; t: LONGINT;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		Pump(200);
		UnitAssert.True(cl.Migrate(), "новый идентификатор сервера");
		n := cl.Send(dg, now);											(* PING и RETIRE_CONNECTION_ID — потеряна *)
		UnitAssert.True(n > 0, "датаграмма с отзывом");
		UnitAssert.EqualInt(1, cl.retireSent, "первый кадр отзыва");
		t := cl.NextTimer(); IF t > now THEN now := t END;
		cl.OnTimer(now);												(* PTO: повтор в зонде *)
		Pump(3000);
		UnitAssert.EqualInt(2, cl.retireSent, "отзыв повторён один раз")
	END RetireScenario;

	PROCEDURE TestRetireAckedNoRepeat*;
	BEGIN
		RetireScenario
	END TestRetireAckedNoRepeat;

	(* --- устойчивая перегрузка и обрезка диапазонов ACK (ADR 0208) --- *)

	PROCEDURE PersistentScenario;
		(* эхо 400 КБ; после 20 000 байт сеть пропадает на 3 с (больше трёх PTO), потом возвращается. Потеряно всё, что
		   клиент слал за это время: окно — к минимуму (RFC 9002, 7.6), а не вдвое *)
		VAR c: Q.Config;
	BEGIN
		Setup; Q.DefaultConfig(c); Connect(c); Reload(big);
		UnitAssert.True(Run(0, 5000), "рукопожатие");
		mark := 20000;
		UnitAssert.True(Run(7, 5000), "начало эха");
		UnitAssert.True(cl.Cwnd() > 4800, "окно до обрыва больше двух минимумов");
		blackUntil := now + 3000; minCw := MAX(LONGINT);
		UnitAssert.True(Run(1, 120000), "эхо после обрыва");
		UnitAssert.True(SameData(big), "содержимое");
		UnitAssert.True(cl.persistent >= 1, "устойчивая перегрузка найдена");
		UnitAssert.True(minCw <= 2400, "окно сброшено к минимуму")
	END PersistentScenario;

	PROCEDURE TestPersistentCongestion*;
	BEGIN
		PersistentScenario
	END TestPersistentCongestion;

	PROCEDURE AckTrimScenario;
		(* эхо 400 КБ, теряется каждая седьмая датаграмма: у получателя дыра на каждый седьмой номер. Диапазоны ниже
		   подтверждённого второй стороной ACK не повторяются (RFC 9000, 13.2.4), а клиент, который в конце шлёт одни ACK,
		   добавляет PING раз в RTT, чтобы узнать, что его ACK дошли: в среднем меньше трёх на кадр (было 2,8 у сервера и 28
		   у клиента) *)
	BEGIN
		Bulk(7, 3, 2500);
		UnitAssert.True(srv.ackFrames > 0, "сервер слал ACK");
		UnitAssert.True(srv.ackRanges < 3 * srv.ackFrames, "сервер: диапазонов на кадр меньше трёх");
		UnitAssert.True(cl.ackRanges < 3 * cl.ackFrames, "клиент: диапазонов на кадр меньше трёх")
	END AckTrimScenario;

	PROCEDURE TestAckRangesTrimmed*;
	BEGIN
		AckTrimScenario
	END TestAckRangesTrimmed;

	PROCEDURE RedSet (m: SET; sc: PROCEDURE): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		mut := m; Q.mutations := m;		(* Setup ставит mut *)
		sc;
		mut := {}; Q.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END RedSet;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
	BEGIN
		RETURN RedSet({m}, sc)
	END Red;

	PROCEDURE TestMutations*;
		(* порчи сброса, предпочтительного адреса и запрета миграции ловятся сценариями выше *)
	BEGIN
		UnitAssert.True(Red(Q.mutNoResetRecv, ResetZero), "сброс не узнаётся — ловится");
		UnitAssert.True(Red(Q.mutResetAnyTail, ForgedScenario), "любой невскрытый пакет — сброс — ловится");
		UnitAssert.True(Red(Q.mutResetNotSmaller, ResetZero), "сброс не короче вызвавшего — ловится");
		UnitAssert.True(Red(Q.mutNoResetParam, ResetZero), "нет stateless_reset_token — ловится");
		UnitAssert.True(Red(Q.mutNoResetParam, ResetZero) & ~Red(Q.mutNoResetParam, ResetNew), "токен NEW_CONNECTION_ID — свой путь");
		UnitAssert.True(Red(Q.mutResetRandTok, ResetNew), "случайный токен NEW_CONNECTION_ID — ловится");
		UnitAssert.True(Red(Q.mutPrefNoProbe, PrefDeadScenario), "переход без проверки пути — ловится");
		UnitAssert.True(Red(Q.mutPrefNoSwitch, PrefScenario), "нет перехода — ловится");
		UnitAssert.True(Red(Q.mutPrefSameLocal, PrefScenario), "ответ не с того сокета — ловится");
		UnitAssert.True(Red(Q.mutIgnoreNoMig, NoMigScenario), "запрет миграции не соблюдается — ловится");
		UnitAssert.True(Red(Q.mutNoMigAfterPref, NoMigPrefScenario), "запрет и после перехода — ловится");
		UnitAssert.True(Red(Q.mutResetAtEarly, ResetAtScenario), "RESET_STREAM_AT: сброс виден сразу — ловится");
		UnitAssert.True(Red(Q.mutResetAtNoData, ResetAtScenario), "RESET_STREAM_AT: надёжная часть не шлётся — ловится");
		UnitAssert.True(Red(Q.mutResetAtNoData, ResetAtLossScenario), "RESET_STREAM_AT: надёжная часть не повторяется — ловится");
		(* PING в пакете из одного ACK (ADR 0208) тоже рвёт цикл 0205: зонд после ACK ловится без него *)
		(* обрезка диапазонов ACK и PING в пакете из одного ACK (ADR 0208) тоже рвут цикл 0205: зонд после ACK ловится без них *)
		UnitAssert.True(~RedSet({Q.mutAckNoPing, Q.mutAckAllRanges}, Loss3Scenario)
			& RedSet({Q.mutProbeAfterAck, Q.mutAckNoPing, Q.mutAckAllRanges}, Loss3Scenario),
			"зонд PTO после ACK (каждый третий) — ловится");
		UnitAssert.True(Red(Q.mutRequeueAcked, RetireScenario), "повтор подтверждённого RETIRE_CONNECTION_ID — ловится");
		UnitAssert.True(Red(Q.mutKeepInitial, Loss2At0Scenario), "Initial сервера не отброшен — ловится");
		UnitAssert.True(Red(Q.mutProbeNoAck, Loss2At0Scenario), "зонд PTO без ACK — ловится");
		UnitAssert.True(Red(Q.mutPtoOldestAny, Loss2At1Scenario), "PTO повторяет пакеты из одного ACK — ловится");
		UnitAssert.True(Red(Q.mutIdleNoPto, Loss2IdleScenario), "простой короче трёх PTO — ловится");
		UnitAssert.True(Red(Q.mutNoPersistent, PersistentScenario), "устойчивая перегрузка без сброса окна — ловится");
		UnitAssert.True(Red(Q.mutAckAllRanges, AckTrimScenario), "ACK со старыми диапазонами — ловится");
		UnitAssert.True(Red(Q.mutAckNoPing, AckTrimScenario), "одни ACK без PING — ловится")
	END TestMutations;

BEGIN
END Web_devQuic.

MODULE Web_devQuicServer;
(** WebQuicServer на настоящем UDP (ADR 0147): клиент WebQuic + WebH3 шлёт датаграммы через Os.UdpSend на 127.0.0.1, сервер
	принимает их своим сокетом; шаг сервера — Step (Poller и таймер Services в тесте не крутятся). Рукопожатие, GET /hello,
	POST с телом больше датаграммы, два соединения. Одни и те же проверки на Linux amd64, i386 и Windows (wine). Сертификат и
	ключ тестовые (как у Web_devH3). *)

	IMPORT S := SYSTEM, Dialog, Os, Q := WebQuic, H3 := WebH3, QS := WebQuicServer, WebServer, CryptoTLS, UnitAssert;

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;
		Cli = RECORD fd, port: INTEGER; cl: Q.Conn; hs: H3.Session END;

	VAR
		srv: WebServer.Server;
		qs: QS.Server;
		sctx, cctx: CryptoTLS.Context;
		cert, key: ARRAY 2048 OF SHORTCHAR;
		dg: ARRAY 2048 OF BYTE;
		resp: ARRAY 20000 OF BYTE;
		loopback: INTEGER;
		target: INTEGER;	(* адрес, на который клиент шлёт серверу; ответы обязаны прийти с него (ADR 0186) *)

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

	PROCEDURE (h: Hd) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work;
	BEGIN
		w := c.w;
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello h3")
		ELSIF c.PathIs("/alt") THEN
			IF c.AltSvc() THEN c.ReplyStr(200, "text/plain", "1") ELSE c.ReplyStr(200, "text/plain", "0") END
		ELSIF c.PathIs("/echo") THEN c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen)
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE SetupAt (bind, to: INTEGER);
		VAR h: Hd; ok: BOOLEAN;
	BEGIN
		Pems;
		target := to;
		sctx := CryptoTLS.NewContext();
		ok := sctx.LoadCertificatePem(cert);
		IF ~sctx.LoadPrivateKeyPem(key) THEN ok := sctx.LoadEcPrivateKeyPem(key) END;
		sctx.SetAlpn("h3");
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(cert), "корень клиента");
		cctx.SetAlpn("h3");
		srv := WebServer.NewServer(); NEW(h);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.SetLimits(1000, 8192, 16384, 1048576);
		UnitAssert.True(QS.Start(srv, sctx, bind, 0, qs), "сервер на UDP, порт 0");
		UnitAssert.True((qs.port > 0) & (qs.port < 65536), "порт назначен")
	END SetupAt;

	PROCEDURE Setup;
	BEGIN
		loopback := QS.Ip(127, 0, 0, 1);
		SetupAt(loopback, loopback)
	END Setup;

	PROCEDURE Open (VAR c: Cli);
		VAR cfg: Q.Config;
	BEGIN
		c.fd := Os.hook.UdpOpen(loopback, 0, c.port);
		UnitAssert.True(c.fd >= 0, "сокет клиента");
		Q.DefaultConfig(cfg);
		c.cl := Q.NewClient(cfg, cctx, "localhost", QS.Peer(target, qs.port), Os.hook.NowMs());
		c.hs := H3.NewClient(c.cl)
	END Open;

	PROCEDURE Move (VAR c: Cli): BOOLEAN;
		(* один круг: клиент -> сокет -> сервер (Step) -> сокет -> клиент; TRUE — что-то сдвинулось *)
		VAR n, ip, port: INTEGER; now: LONGINT; moved: BOOLEAN;
	BEGIN
		moved := FALSE; now := Os.hook.NowMs();
		LOOP
			n := c.cl.Send(dg, now);
			IF n <= 0 THEN EXIT END;
			UnitAssert.EqualInt(n, Os.hook.UdpSend(c.fd, S.ADR(dg[0]), n, target, qs.port), "датаграмма клиента ушла");
			moved := TRUE
		END;
		qs.Step;
		LOOP
			n := Os.hook.UdpRecv(c.fd, S.ADR(dg[0]), LEN(dg), ip, port);
			IF n <= 0 THEN EXIT END;
			UnitAssert.EqualInt(qs.port, port, "ответ с порта сервера");
			IF Dialog.platform # Dialog.windows THEN UnitAssert.EqualInt(target, ip, "ответ с адреса, на который спросили") END;
			c.cl.Recv(dg, 0, n, QS.Peer(ip, port), Os.hook.NowMs());
			moved := TRUE
		END;
		c.cl.OnTimer(Os.hook.NowMs());
		RETURN moved
	END Move;

	PROCEDURE Ready (VAR c: Cli): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Os.hook.NowMs();
		WHILE ~c.hs.ready & (Os.hook.NowMs() - t0 < 10000) DO
			IF ~Move(c) THEN Os.hook.SleepUs(1000) END
		END;
		RETURN c.hs.ready
	END Ready;

	PROCEDURE Wait (VAR c: Cli; id: LONGINT; OUT st, n: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Os.hook.NowMs(); st := 0; n := 0;
		WHILE ~c.hs.Response(id, st, resp, n) & (Os.hook.NowMs() - t0 < 10000) DO
			IF ~Move(c) THEN Os.hook.SleepUs(1000) END
		END;
		RETURN c.hs.Response(id, st, resp, n)
	END Wait;

	PROCEDURE Close (VAR c: Cli);
	BEGIN
		Os.hook.NetClose(c.fd)
	END Close;

	PROCEDURE TestProcHandshakeAndGet*;
		VAR c: Cli; id: LONGINT; st, n: INTEGER; none: ARRAY 1 OF BYTE; a: ARRAY 8 OF SHORTCHAR;
	BEGIN
		Setup; Open(c);
		UnitAssert.True(Ready(c), "рукопожатие и сессия HTTP/3 по UDP");
		c.cl.Alpn(a); UnitAssert.True(a = "h3", "ALPN h3");
		UnitAssert.EqualInt(1, qs.Count(), "одно соединение на сервере");
		UnitAssert.True(c.hs.Request("GET", "/hello", "localhost", none, 0, id), "запрос открыт");
		UnitAssert.True(Wait(c, id, st, n), "ответ получен");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(8, n, "длина тела");
		UnitAssert.EqualInt(ORD("H"), resp[0], "тело: H");
		UnitAssert.True((qs.received >= 3) & (qs.sent >= 3), "датаграммы через сокет сервера");
		Close(c); qs.Stop
	END TestProcHandshakeAndGet;

	PROCEDURE TestProcPostLarge*;
		(* тело 10 000 байт — много датаграмм в обе стороны *)
		VAR c: Cli; id: LONGINT; st, n, i: INTEGER; body: ARRAY 10000 OF BYTE; same: BOOLEAN;
	BEGIN
		Setup; Open(c);
		FOR i := 0 TO LEN(body) - 1 DO body[i] := S.VAL(BYTE, SHORT((i * 7 + i DIV 251) MOD 256)) END;
		UnitAssert.True(Ready(c), "сессия");
		UnitAssert.True(c.hs.Request("POST", "/echo", "localhost", body, LEN(body), id), "запрос открыт");
		UnitAssert.True(Wait(c, id, st, n), "ответ получен");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(LEN(body), n, "эхо целиком");
		same := TRUE; FOR i := 0 TO LEN(body) - 1 DO IF resp[i] # body[i] THEN same := FALSE END END;
		UnitAssert.True(same, "эхо без искажений");
		Close(c); qs.Stop
	END TestProcPostLarge;

	PROCEDURE TestProcTwoClients*;
		(* два сокета клиента — два адреса: сервер различает соединения и отвечает каждому на его порт *)
		VAR a, b: Cli; ia, ib: LONGINT; st, n: INTEGER; none: ARRAY 1 OF BYTE;
	BEGIN
		Setup; Open(a); Open(b);
		UnitAssert.True(a.port # b.port, "разные порты клиентов");
		UnitAssert.True(Ready(a) & Ready(b), "обе сессии");
		UnitAssert.EqualInt(2, qs.Count(), "два соединения на сервере");
		UnitAssert.True(a.hs.Request("GET", "/hello", "localhost", none, 0, ia), "запрос a");
		UnitAssert.True(b.hs.Request("GET", "/nope", "localhost", none, 0, ib), "запрос b");
		UnitAssert.True(Wait(b, ib, st, n), "ответ b");
		UnitAssert.EqualInt(404, st, "b: 404");
		UnitAssert.True(Wait(a, ia, st, n), "ответ a");
		UnitAssert.EqualInt(200, st, "a: 200");
		Close(a); Close(b); qs.Stop
	END TestProcTwoClients;

	PROCEDURE Port (p: INTEGER; VAR s: ARRAY OF SHORTCHAR);
		VAR d: ARRAY 8 OF SHORTCHAR; k, n: INTEGER;
	BEGIN
		k := 0; REPEAT d[k] := SHORT(CHR(48 + p MOD 10)); p := p DIV 10; INC(k) UNTIL p = 0;
		n := 0; WHILE k > 0 DO DEC(k); s[n] := d[k]; INC(n) END; s[n] := 0X
	END Port;

	PROCEDURE AltGet (VAR c: Cli): INTEGER;
		(* GET /alt по h3: 1 — ответ понёс бы Alt-Svc, 0 — нет *)
		VAR id: LONGINT; st, n: INTEGER; none: ARRAY 1 OF BYTE;
	BEGIN
		UnitAssert.True(c.hs.Request("GET", "/alt", "localhost", none, 0, id), "запрос /alt");
		UnitAssert.True(Wait(c, id, st, n), "ответ /alt");
		UnitAssert.EqualInt(1, n, "тело /alt");
		RETURN resp[0] - ORD("0")
	END AltGet;

	PROCEDURE TestProcAltSvc*;
		(* слушатель h3 поднят — сервер зовёт на него (Alt-Svc с назначенным портом); ответ по самому h3 без Alt-Svc;
		   Stop снимает Alt-Svc (ADR 0171) *)
		VAR c: Cli; want, p: ARRAY 48 OF SHORTCHAR; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		Setup;
		Port(qs.port, p); want := 'h3=":' + p$ + '"; ma=86400';
		UnitAssert.True(srv.altSvc = want, "Alt-Svc сервера: порт слушателя h3");
		UnitAssert.EqualInt(LEN(want$), srv.altLen, "длина");
		Open(c);
		UnitAssert.True(Ready(c), "сессия");
		UnitAssert.EqualInt(0, AltGet(c), "ответ HTTP/3 без Alt-Svc");
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutAltOnH3};
		UnitAssert.EqualInt(0, AltGet(c), "ответ HTTP/3 без Alt-Svc");
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «Alt-Svc и по h3» ловится");
		Close(c); qs.Stop;
		UnitAssert.EqualInt(0, srv.altLen, "h3 остановлен — Alt-Svc снят")
	END TestProcAltSvc;

	PROCEDURE TestProcAnyAddress*;
		(* сервер на 0.0.0.0, клиент спрашивает 127.0.0.2: ответы идут с 127.0.0.2, а не с адреса, который выбрала бы ОС
			(127.0.0.1) — иначе клиент QUIC их отбросит (ADR 0188, IP_PKTINFO). На Windows IP_PKTINFO нет: клиент спрашивает 127.0.0.1 — проверяется только сервер на 0.0.0.0 *)
		VAR c: Cli; id: LONGINT; st, n: INTEGER; none: ARRAY 1 OF BYTE;
	BEGIN
		loopback := QS.Ip(127, 0, 0, 1);
		IF Dialog.platform = Dialog.windows THEN SetupAt(0, loopback)	(* без IP_PKTINFO ответ с 127.0.0.2 не выйдет *)
		ELSE SetupAt(0, QS.Ip(127, 0, 0, 2))
		END;
		Open(c);
		UnitAssert.True(Ready(c), "сессия через 127.0.0.2");
		UnitAssert.True(c.hs.Request("GET", "/hello", "localhost", none, 0, id), "запрос открыт");
		UnitAssert.True(Wait(c, id, st, n), "ответ получен");
		UnitAssert.EqualInt(200, st, "код");
		Close(c); qs.Stop
	END TestProcAnyAddress;

END Web_devQuicServer.

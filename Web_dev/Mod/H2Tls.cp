MODULE Web_devH2Tls;
(** HTTP/2 поверх TLS: ALPN h2 согласуется между клиентом и сервером CryptoTLS, сервер переходит на WebH2, запрос идёт
	кадрами; клиент без h2 остаётся на HTTP/1.1. Сертификат и ключ
	тестовые (те же, что у Web_devWsTls). *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, AsyncIO, CommStreams, CommTCP, WebServer, WebTls, WebH2,
		CryptoTLS, H := Web_devH2Client, HC := WebH2Client, UnitAssert;

	CONST bigLen = 1000000;

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;
		Gen = POINTER TO RECORD (WebServer.Source) pos: INTEGER END;
		Job = POINTER TO RECORD (Tasks.Task) op: INTEGER END;

	VAR
		srv: WebServer.Server;
		serverCtx, clientCtx: CryptoTLS.Context;
		cert, key: ARRAY 2048 OF SHORTCHAR;
		done: BOOLEAN;
		port: INTEGER;
		alpn: ARRAY 16 OF SHORTCHAR;
		st: INTEGER;
		bodyOk: BOOLEAN;
		got: INTEGER;
		fd: INTEGER;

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

	PROCEDURE (g: Gen) Fill (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
		VAR i: INTEGER;
	BEGIN
		n := max; IF n > bigLen - g.pos THEN n := bigLen - g.pos END;
		FOR i := 0 TO n - 1 DO x[beg + i] := S.VAL(BYTE, (g.pos + i) MOD 251) END;
		INC(g.pos, n); eof := g.pos >= bigLen
	END Fill;

	PROCEDURE (h: Hd) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work; g: Gen;
	BEGIN
		w := c.w;
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello h2")
		ELSIF c.PathIs("/echo") THEN
			IF w.bodyLen = 0 THEN c.ReplyStr(200, "text/plain", "empty")
			ELSE c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
		ELSIF c.PathIs("/big") THEN
			NEW(g); g.pos := 0; c.ReplySource(200, "application/octet-stream", bigLen, g)
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE NewPlain* (): WebServer.Server;
		(** Тот же набор маршрутов без TLS: h2c по приглашению клиента и по Upgrade. *)
		VAR s: WebServer.Server; h: Hd;
	BEGIN
		s := WebServer.NewServer(); NEW(h);
		s.Handle("/", WebServer.allMethods, FALSE, h);
		s.SetLimits(1000, 8192, 16384, 1048576);
		WebH2.Install(s);
		WebH2.EnableH2c(s, TRUE, TRUE);
		RETURN s
	END NewPlain;

	PROCEDURE NewServer* (): WebServer.Server;
		(** Сервер HTTPS с h2 (ALPN h2,http/1.1), маршруты /hello /echo /big. *)
		VAR s: WebServer.Server; h: Hd; ok: BOOLEAN;
	BEGIN
		Pems;
		serverCtx := CryptoTLS.NewContext();
		ok := serverCtx.LoadCertificatePem(cert);
		IF ~serverCtx.LoadPrivateKeyPem(key) THEN ok := serverCtx.LoadEcPrivateKeyPem(key) END;
		serverCtx.SetAlpn("h2,http/1.1");
		s := WebServer.NewServer(); NEW(h);
		s.Handle("/", WebServer.allMethods, FALSE, h);
		s.SetLimits(1000, 8192, 16384, 1048576);
		s.SetWrap(WebTls.NewWrapper(serverCtx));
		WebH2.Install(s);
		RETURN s
	END NewServer;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END; srv.Expire UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup*;
		VAR p: INTEGER;
	BEGIN
		srv := NewServer();
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		port := srv.Port();
		clientCtx := CryptoTLS.NewContext();
		UnitAssert.True(clientCtx.AddTrustedPem(cert), "корень клиента");
		done := FALSE
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		srv.CloseAll; Pump(20); srv := NIL
	END Teardown;

	PROCEDURE TaskWait (ms: INTEGER);
	BEGIN
		AsyncIO.WaitFdFor(fd, Poller.In, ms)
	END TaskWait;

	PROCEDURE Adr (OUT a: ARRAY OF CHAR);
		VAR t: ARRAY 8 OF CHAR;
	BEGIN
		t[0] := CHR(48 + port DIV 10000 MOD 10); t[1] := CHR(48 + port DIV 1000 MOD 10); t[2] := CHR(48 + port DIV 100 MOD 10);
		t[3] := CHR(48 + port DIV 10 MOD 10); t[4] := CHR(48 + port MOD 10); t[5] := 0X;
		a := "127.0.0.1:"; a := a + t
	END Adr;

	PROCEDURE ClientRun;
		(* WebH2Client по https: ALPN h2, GET /hello и POST /echo 50000 байт *)
		VAR c: HC.Conn; r: HC.Response; a: ARRAY 64 OF SHORTCHAR; t: ARRAY 8 OF SHORTCHAR; res, i: INTEGER;
			d: ARRAY 50000 OF BYTE;
	BEGIN
		st := -1; bodyOk := FALSE; got := 0;
		t[0] := SHORT(CHR(48 + port DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + port DIV 1000 MOD 10));
		t[2] := SHORT(CHR(48 + port DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + port DIV 10 MOD 10));
		t[4] := SHORT(CHR(48 + port MOD 10)); t[5] := 0X;
		a := "https://localhost:"; a := a + t;
		res := HC.Open(a, 5000, clientCtx, c);
		IF res # HC.ok THEN st := -100 - res; RETURN END;
		r := c.Get("/hello");
		st := r.status; bodyOk := (r.bodyLen = 8) & (r.body[0] = 72);
		FOR i := 0 TO 49999 DO d[i] := S.VAL(BYTE, i MOD 241) END;
		r := c.Post("/echo", "application/octet-stream", d, 50000);
		got := r.bodyLen;
		FOR i := 0 TO 49999 DO IF (i >= got) OR (r.body[i] # d[i]) THEN bodyOk := FALSE END END;
		c.Close
	END ClientRun;

	PROCEDURE (t: Job) Run;
		(* op 1: h2 GET и POST; 2: клиент только с http/1.1; 3: клиент без ALPN *)
		VAR raw, s: CommStreams.Stream; a: ARRAY 32 OF CHAR; res, i, n, w, k: INTEGER; ok: BOOLEAN;
			d: ARRAY 50000 OF BYTE; b: ARRAY 64 OF CHAR; req: ARRAY 120 OF SHORTCHAR; rb: ARRAY 600 OF BYTE; t0: LONGINT;
	BEGIN
		IF t.op = 4 THEN ClientRun; done := TRUE; RETURN END;
		st := -1; bodyOk := FALSE; alpn := ""; got := 0;
		Adr(a);
		CommTCP.NewStream("", a, raw, res);
		IF (res # CommStreams.done) OR (raw = NIL) THEN done := TRUE; RETURN END;
		fd := raw.Handle();
		clientCtx := CryptoTLS.NewContext();
		ok := clientCtx.AddTrustedPem(cert);
		CASE t.op OF
			1: clientCtx.SetAlpn("h2,http/1.1")
		| 2: clientCtx.SetAlpn("http/1.1")
		ELSE END;
		IF ~WebTls.NewClient(raw, clientCtx, "localhost", 5000, s) THEN done := TRUE; RETURN END;
		WITH s: WebTls.Stream DO s.Alpn(alpn) END;
		IF t.op = 1 THEN
			H.idle := TaskWait;
			H.Open(s, TRUE);
			ok := H.UntilCond(1, 5000) & H.UntilCond(2, 5000);
			H.Request(1, "GET", "/hello", "", TRUE);
			ok := H.Until(1, 5000);
			st := H.status[0]; H.Body(1, b); bodyOk := b = "Hello h2";
			FOR i := 0 TO 49999 DO d[i] := S.VAL(BYTE, i MOD 241) END;
			H.Request(3, "POST", "/echo", "", FALSE);
			ok := H.SendBody(3, d, 50000, TRUE);
			ok := H.Until(3, 8000);
			got := H.bodyLen[1];
			FOR i := 0 TO 49999 DO IF H.bodies[H.bodyCap + i] # d[i] THEN bodyOk := FALSE END END
		ELSE
			req := "GET /hello HTTP/1.1" + 0DX + 0AX + "Host: t" + 0DX + 0AX + "Connection: close" + 0DX + 0AX + 0DX + 0AX;
			n := 0; WHILE req[n] # 0X DO rb[n] := S.VAL(BYTE, ORD(req[n])); INC(n) END;
			k := 0;
			WHILE k < n DO s.WriteBytes(rb, k, n - k, w); INC(k, w); IF w = 0 THEN AsyncIO.WaitFdFor(fd, Poller.Out, 5) END END;
			k := 0; t0 := Kernel.Time();
			WHILE (Kernel.Time() - t0 < 5000) & (k < 590) DO
				s.ReadBytes(rb, k, 590 - k, w);
				IF w > 0 THEN INC(k, w) ELSIF ~s.IsConnected() THEN k := 600 ELSE AsyncIO.WaitFdFor(fd, Poller.In, 5) END
			END;
			IF k > 12 THEN
				IF (rb[9] = 50) & (rb[10] = 48) & (rb[11] = 48) THEN st := 200 END;
				bodyOk := rb[0] = 72
			END
		END;
		s.Close;
		done := TRUE
	END Run;

	PROCEDURE Run (op: INTEGER; ms: LONGINT): BOOLEAN;
		VAR j: Job; t0: LONGINT;
	BEGIN
		NEW(j); j.op := op; done := FALSE; Tasks.Start(j);
		t0 := Kernel.Time();
		WHILE ~done & (Kernel.Time() - t0 < ms) DO Pump(2) END;
		RETURN done
	END Run;

	PROCEDURE TestH2OverTls*;
	BEGIN
		UnitAssert.True(Run(1, 15000), "завершён");
		UnitAssert.True(alpn = "h2", "ALPN согласовал h2");
		UnitAssert.EqualInt(200, st, "статус");
		UnitAssert.True(bodyOk, "тела ответов и эхо");
		UnitAssert.EqualInt(50000, got, "длина эха")
	END TestH2OverTls;

	PROCEDURE TestAlpnHttp1*;
	BEGIN
		UnitAssert.True(Run(2, 10000), "завершён");
		UnitAssert.True(alpn = "http/1.1", "ALPN http/1.1");
		UnitAssert.EqualInt(200, st, "HTTP/1.1 200");
		UnitAssert.True(bodyOk, "строка состояния")
	END TestAlpnHttp1;

	PROCEDURE TestNoAlpn*;
	BEGIN
		UnitAssert.True(Run(3, 10000), "завершён");
		UnitAssert.True(alpn = "", "ALPN не согласован");
		UnitAssert.EqualInt(200, st, "HTTP/1.1 200")
	END TestNoAlpn;

	PROCEDURE TestClientOverTls*;
	BEGIN
		UnitAssert.True(Run(4, 15000), "завершён");
		UnitAssert.EqualInt(200, st, "статус");
		UnitAssert.True(bodyOk, "тела ответов и эхо");
		UnitAssert.EqualInt(50000, got, "длина эха")
	END TestClientOverTls;

END Web_devH2Tls.

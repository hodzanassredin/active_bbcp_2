MODULE Web_devWsTls;
(** wss:// и HTTPS: сервер WebServer с WebTls и клиент WebWsClient в одном процессе (ядро active).
	Сертификат и ключ — тестовые (ECDSA P-256, localhost, 100 лет), нигде больше не используются. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, WebServer, WebWsServer, WebWsClient, WebTls, CryptoTLS, UnitAssert;

	CONST
		opEcho = 1; opBig = 2; opBadCert = 3;

	TYPE
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;
		Job = POINTER TO RECORD (Tasks.Task) op: INTEGER END;

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		serverCtx, clientCtx: CryptoTLS.Context;
		done: BOOLEAN;
		url: ARRAY 64 OF SHORTCHAR;
		r1, r2, r3, got, firstByte, lastByte: INTEGER;
		big: ARRAY 70000 OF BYTE;
		cert, key: ARRAY 2048 OF SHORTCHAR;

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

	PROCEDURE (l: Echo) Open (ws: WebWsServer.Ws);
	BEGIN END Open;

	PROCEDURE (l: Echo) Message (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
	BEGIN ws.SendBytes(data, beg, len, binary)
	END Message;

	PROCEDURE (l: Echo) Closed (ws: WebWsServer.Ws);
	BEGIN END Closed;

	PROCEDURE Pump (ms: LONGINT);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END; srv.Expire UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE (t: Job) Run;
		VAR c: WebWsClient.Conn; i: INTEGER; bad: CryptoTLS.Context; ok: BOOLEAN;
	BEGIN
		r1 := -1; r2 := -1; r3 := -1;
		CASE t.op OF
			opEcho:
			r1 := WebWsClient.OpenTls(url, 5000, clientCtx, c);
			IF r1 = WebWsClient.ok THEN
				r2 := c.SendText("hello over tls");
				r3 := c.Recv(5000);
				got := c.msgLen; firstByte := c.msg[0] MOD 256;
				c.Close(1000)
			END
		| opBig:
			r1 := WebWsClient.OpenTls(url, 5000, clientCtx, c);
			IF r1 = WebWsClient.ok THEN
				FOR i := 0 TO 69999 DO big[i] := S.VAL(BYTE, i MOD 251) END;
				r2 := c.SendBytes(big, 0, 70000, TRUE);
				r3 := c.Recv(8000);
				got := c.msgLen; firstByte := c.msg[1] MOD 256; lastByte := c.msg[69999] MOD 256;
				c.Close(1000)
			END
		| opBadCert:
			(* контекст без нашего корня: сертификат самоподписанный, соединение отвергается *)
			bad := CryptoTLS.NewContext();
			r1 := WebWsClient.OpenTls(url, 5000, bad, c)
		END;
		done := TRUE
	END Run;

	PROCEDURE Setup*;
		VAR l: Echo; p: INTEGER; t: ARRAY 8 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		Pems;
		serverCtx := CryptoTLS.NewContext();
		ok := serverCtx.LoadCertificatePem(cert);
		IF ~serverCtx.LoadPrivateKeyPem(key) THEN ok := serverCtx.LoadEcPrivateKeyPem(key) END;
		clientCtx := CryptoTLS.NewContext();
		UnitAssert.True(clientCtx.AddTrustedPem(cert), "корень клиента");
		srv := WebServer.NewServer(); NEW(l);
		ep := WebWsServer.NewEndpoint(l);
		srv.Handle("/ws", {1}, TRUE, ep);
		srv.SetWrap(WebTls.NewWrapper(serverCtx));
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		p := srv.Port();
		t[0] := SHORT(CHR(48 + p DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + p DIV 1000 MOD 10));
		t[2] := SHORT(CHR(48 + p DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + p DIV 10 MOD 10)); t[4] := SHORT(CHR(48 + p MOD 10));
		t[5] := 0X;
		url := "wss://localhost:"; url := url + t; url := url + "/ws";
		got := 0; done := FALSE
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		srv.CloseAll; Pump(20); srv := NIL; ep := NIL
	END Teardown;

	PROCEDURE RunOp (op: INTEGER; ms: LONGINT): BOOLEAN;
		VAR j: Job; t0: LONGINT;
	BEGIN
		NEW(j); j.op := op; done := FALSE; Tasks.Start(j);
		t0 := Kernel.Time();
		WHILE ~done & (Kernel.Time() - t0 < ms) DO Pump(2) END;
		RETURN done
	END RunOp;

	PROCEDURE TestWssEcho*;
	BEGIN
		UnitAssert.True(RunOp(opEcho, 8000), "завершён");
		UnitAssert.EqualInt(0, r1, "рукопожатие TLS и WebSocket"); UnitAssert.EqualInt(0, r2, "отправка");
		UnitAssert.EqualInt(0, r3, "приём"); UnitAssert.EqualInt(14, got, "длина"); UnitAssert.EqualInt(104, firstByte, "h")
	END TestWssEcho;

	PROCEDURE TestWssBig*;
	BEGIN
		UnitAssert.True(RunOp(opBig, 12000), "завершён");
		UnitAssert.EqualInt(0, r3, "приём");
		UnitAssert.EqualInt(70000, got, "длина");
		UnitAssert.EqualInt(1, firstByte, "i=1"); UnitAssert.EqualInt(69999 MOD 251, lastByte, "последний")
	END TestWssBig;

	PROCEDURE TestUntrustedCert*;
	BEGIN
		UnitAssert.True(RunOp(opBadCert, 8000), "завершён");
		UnitAssert.EqualInt(WebWsClient.errConnect, r1, "чужой сертификат отвергнут")
	END TestUntrustedCert;

END Web_devWsTls.

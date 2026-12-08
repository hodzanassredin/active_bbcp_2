MODULE Web_devWsTls;
(** wss:// и HTTPS: сервер WebServer с WebTls и клиент WebWsClient в одном процессе (ядро active).
	Сертификат и ключ — тестовые (ECDSA P-256, localhost, 100 лет), нигде больше не используются. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, CommStreams, CommTCP, WebHttp, WebServer, WebWsServer, WebWsClient, WebTls, CryptoTLS, UnitAssert;

	CONST
		opEcho = 1; opBig = 2; opBadCert = 3; opRaw = 4;

	TYPE
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;
		Job = POINTER TO RECORD (Tasks.Task) op: INTEGER END;
		Ok = POINTER TO RECORD (WebServer.Handler) END;

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		serverCtx, clientCtx: CryptoTLS.Context;
		done: BOOLEAN;
		url: ARRAY 64 OF SHORTCHAR;
		r1, r2, r3, got, firstByte, lastByte: INTEGER;
		big: ARRAY 70000 OF BYTE;
		cert, key: ARRAY 2048 OF SHORTCHAR;
		tls, rawS: CommStreams.Stream;	(* opRaw: поток TLS клиента после рукопожатия и сокет под ним *)
		rx: ARRAY 4096 OF BYTE; rxLen: INTEGER;
		port: ARRAY 8 OF SHORTCHAR;

	PROCEDURE (h: Ok) Serve (c: WebServer.Conn);
	BEGIN c.ReplyStr(200, "text/plain", "ok")
	END Serve;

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
		VAR c: WebWsClient.Conn; i: INTEGER; bad: CryptoTLS.Context; ok: BOOLEAN; raw: CommStreams.Stream;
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
		| opRaw:
			(* только рукопожатие: дальше главный цикл пишет и читает поток сам *)
			CommTCP.NewStream("", "127.0.0.1:" + LONG(port$), raw, i);
			rawS := raw;
			IF (raw # NIL) & WebTls.NewClient(raw, clientCtx, "localhost", 5000, tls) THEN r1 := 0 END
		| opBadCert:
			(* контекст без нашего корня: сертификат самоподписанный, соединение отвергается *)
			bad := CryptoTLS.NewContext();
			r1 := WebWsClient.OpenTls(url, 5000, bad, c)
		END;
		done := TRUE
	END Run;

	PROCEDURE Setup*;
		VAR l: Echo; p: INTEGER; t: ARRAY 8 OF SHORTCHAR; ok: BOOLEAN; h: Ok;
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
		NEW(h); srv.Handle("/ok", {WebHttp.mPost}, TRUE, h);
		srv.SetWrap(WebTls.NewWrapper(serverCtx));
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		p := srv.Port();
		t[0] := SHORT(CHR(48 + p DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + p DIV 1000 MOD 10));
		t[2] := SHORT(CHR(48 + p DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + p DIV 10 MOD 10)); t[4] := SHORT(CHR(48 + p MOD 10));
		t[5] := 0X; port := t$;
		url := "wss://localhost:"; url := url + t; url := url + "/ws";
		got := 0; done := FALSE
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF tls # NIL THEN tls.Close; tls := NIL END; rawS := NIL;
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

	PROCEDURE Has (IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, j: INTEGER;
	BEGIN
		FOR i := 0 TO rxLen - 1 DO
			j := 0;
			WHILE (pat[j] # 0X) & (i + j < rxLen) & (rx[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF pat[j] = 0X THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Has;

	PROCEDURE TestErrorLingerTls*;
		(* ответ-ошибка под TLS при недочитанном запросе: close_notify, FIN и дочитывание, а не close с RST — клиент, который
		   ещё шлёт тело, не получает сброса, ответ и close_notify дошли (ADR 0157; открытый текст — TestErrorLinger, ADR 0152) *)
		VAR b: ARRAY 1300 OF BYTE; i, n, w, ok: INTEGER; s: ARRAY 1300 OF SHORTCHAR; t0: LONGINT;
	BEGIN
		UnitAssert.True(RunOp(opRaw, 8000) & (r1 = 0), "рукопожатие");
		s := "POST /ok HTTP/1.1" + 0DX + 0AX + "Host: t" + 0DX + 0AX + "Transfer-Encoding: chunked" + 0DX + 0AX + 0DX + 0AX + "1;";
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		WHILE n < 1200 DO b[n] := ORD("e"); INC(n) END;
		i := 0; t0 := Kernel.Time();
		WHILE (i < n) & (Kernel.Time() - t0 < 2000) DO tls.WriteBytes(b, i, n - i, w); INC(i, w); Pump(1) END;
		UnitAssert.EqualInt(n, i, "запрос ушёл");
		rxLen := 0; t0 := Kernel.Time();
		WHILE ~Has("HTTP/1.1 400") & (Kernel.Time() - t0 < 2000) DO
			Pump(2); tls.ReadBytes(rx, rxLen, LEN(rx) - rxLen, w); IF w > 0 THEN INC(rxLen, w) END
		END;
		UnitAssert.True(Has("HTTP/1.1 400"), "400");
		t0 := Kernel.Time();
		WHILE ~tls(WebTls.Stream).PeerClosed() & (Kernel.Time() - t0 < 2000) DO
			Pump(2); tls.ReadBytes(rx, rxLen, LEN(rx) - rxLen, w); IF w > 0 THEN INC(rxLen, w) END
		END;
		UnitAssert.True(tls(WebTls.Stream).PeerClosed(), "close_notify от сервера");
		(* клиент дописывает тело: записи, отправленные до прихода ответа, ещё в пути — пишем в сокет под сеансом (сеанс клиента
		   уже принял close_notify и сам не пишет; сервер выбрасывает вход, не расшифровывая) *)
		FOR i := 0 TO 511 DO b[i] := ORD("e") END;
		ok := 0;
		FOR i := 1 TO 5 DO
			Pump(30);
			IF rawS.Handle() # -1 THEN rawS.WriteBytes(b, 0, 512, w); IF w = 512 THEN INC(ok) END END
		END;
		UnitAssert.EqualInt(5, ok, "запись после ответа-ошибки не сброшена сервером")
	END TestErrorLingerTls;

END Web_devWsTls.

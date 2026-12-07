MODULE Web_devH3Serve;
(** Сервер HTTP/3 для внешних клиентов (curl --http3, aioquic): UDP-порт WEB_PORT (по умолчанию 18443); tools/test-web-h3.sh.
	Маршруты: /hello, /echo (тело в ответ), /big (1 МБ по Source), остальные 404. Сертификат и ключ тестовые (localhost).
	Только Linux. *)

	IMPORT S := SYSTEM, WebServer, LinQuicServer, LinQuicUdp, CryptoTLS, Libc := LinLibc, Console;

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;
		Gen = POINTER TO RECORD (WebServer.Source) pos: INTEGER END;

	CONST bigLen = 1000000;

	VAR
		srv: WebServer.Server;
		qs: LinQuicServer.Server;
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


	PROCEDURE (g: Gen) Fill (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
		VAR i: INTEGER;
	BEGIN
		n := max; IF n > bigLen - g.pos THEN n := bigLen - g.pos END;
		FOR i := 0 TO n - 1 DO x[beg + i] := S.VAL(BYTE, SHORT((g.pos + i) MOD 251)) END;
		INC(g.pos, n); eof := g.pos >= bigLen
	END Fill;

	PROCEDURE (h: Hd) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work; g: Gen;
	BEGIN
		w := c.w;
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello h3")
		ELSIF c.PathIs("/echo") THEN
			IF w.bodyLen = 0 THEN c.ReplyStr(200, "text/plain", "empty")
			ELSE c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
		ELSIF c.PathIs("/big") THEN
			NEW(g); g.pos := 0; c.ReplySource(200, "application/octet-stream", bigLen, g)
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE Port (): INTEGER;
		VAR name: ARRAY 16 OF SHORTCHAR; p: Libc.PtrSTR; v, i: INTEGER;
	BEGIN
		name := "WEB_PORT";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(name)));
		v := 0;
		IF p # NIL THEN
			i := 0; WHILE (p[i] >= "0") & (p[i] <= "9") DO v := v * 10 + ORD(p[i]) - 48; INC(i) END
		END;
		IF v = 0 THEN v := 18443 END;
		RETURN v
	END Port;

	PROCEDURE Serve*;
		(** Сервер на 127.0.0.1:WEB_PORT. *)
		VAR h: Hd; ctx: CryptoTLS.Context; ok: BOOLEAN; port: INTEGER;
	BEGIN
		Pems;
		ctx := CryptoTLS.NewContext();
		ok := ctx.LoadCertificatePem(cert);
		IF ~ctx.LoadPrivateKeyPem(key) THEN ok := ctx.LoadEcPrivateKeyPem(key) END;
		ctx.SetAlpn("h3");
		srv := WebServer.NewServer(); NEW(h);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.SetLimits(1000, 8192, 16384, 1048576);
		port := Port();
		IF LinQuicServer.Start(srv, ctx, LinQuicUdp.Peer(127, 0, 0, 1, 0) DIV 65536, port, qs) THEN
			Console.WriteStr("Web_devH3Serve: ready"); Console.WriteLn
		ELSE
			Console.WriteStr("Web_devH3Serve: нет сокета"); Console.WriteLn
		END
	END Serve;

	PROCEDURE ServeRetry*;
		(** То же с проверкой адреса (Retry). *)
	BEGIN
		Serve;
		IF qs # NIL THEN qs.RequireRetry(TRUE) END
	END ServeRetry;

	PROCEDURE Stop*;
	BEGIN
		IF qs # NIL THEN qs.Stop; qs := NIL END
	END Stop;

END Web_devH3Serve.

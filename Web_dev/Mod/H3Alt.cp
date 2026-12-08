MODULE Web_devH3Alt;
(** Переход клиента на HTTP/3 по Alt-Svc (ADR 0171) для curl: на одном номере порта WEB_PORT (по умолчанию 18443) — HTTPS
	по TCP (h2 и http/1.1, Web_devH2Tls: /hello отвечает «Hello h2») и HTTP/3 по UDP (WebQuicServer над тем же
	WebServer.Server). Ответы TCP несут «Alt-Svc: h3=":порт"; ma=86400», HTTP/2 — ещё кадр ALTSVC; curl --alt-svc на
	втором запросе идёт по h3 (tools/test-web-h3.sh). Только Linux amd64. Сертификаты тестовые (localhost). *)

	IMPORT Os, WebServer, QS := WebQuicServer, CryptoTLS, Web_devH2Tls, Console;

	VAR
		srv: WebServer.Server;
		qs: QS.Server;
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

	PROCEDURE Serve*;
		(** TCP и UDP на 127.0.0.1:WEB_PORT. *)
		VAR ctx: CryptoTLS.Context; ok: BOOLEAN; v: LONGINT; port, i, k: INTEGER; addr: ARRAY 32 OF CHAR; d: ARRAY 8 OF CHAR;
	BEGIN
		Pems;
		v := Os.hook.EnvInt("WEB_PORT");
		IF (v <= 0) OR (v > 65535) THEN v := 18443 END;
		port := SHORT(v);
		srv := Web_devH2Tls.NewServer();
		i := 0; REPEAT d[i] := CHR(48 + SHORT(v MOD 10)); v := v DIV 10; INC(i) UNTIL v = 0;
		addr := "127.0.0.1:"; k := 10;
		WHILE i > 0 DO DEC(i); addr[k] := d[i]; INC(k) END;
		addr[k] := 0X;
		ctx := CryptoTLS.NewContext();
		ok := ctx.LoadCertificatePem(cert);
		IF ~ctx.LoadPrivateKeyPem(key) THEN ok := ctx.LoadEcPrivateKeyPem(key) END;
		ctx.SetAlpn("h3");
		IF srv.Listen(addr) & QS.Start(srv, ctx, QS.Ip(127, 0, 0, 1), port, qs) THEN
			Console.WriteStr("Web_devH3Alt: ready"); Console.WriteLn
		ELSE
			Console.WriteStr("Web_devH3Alt: нет сокета"); Console.WriteLn
		END
	END Serve;

	PROCEDURE Stop*;
	BEGIN
		IF qs # NIL THEN qs.Stop; qs := NIL END;
		IF srv # NIL THEN srv.Stop; srv := NIL END
	END Stop;

END Web_devH3Alt.

MODULE Crypto_devTlsPush;
(** TLS-автомат CryptoTLSPush в памяти (клиент и сервер, ECDSA P-256, TLS 1.3): после рукопожатия автомат отпускает
	его состояние (TrimHandshake: ожидающие состояния записи TLS 1.2, группа ECDHE, хеши транскрипта, сессия), а
	записи идут дальше, итоги согласования читаются. *)

	IMPORT CryptoTLS, CryptoTLSPush, CryptoCnsa, UnitAssert;

	CONST big = 40000;	(* несколько записей TLS (предел записи 16 КиБ) *)

	VAR cert, key: ARRAY 2048 OF SHORTCHAR;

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

	PROCEDURE Pump (a, b: CryptoTLSPush.Session): BOOLEAN;
		(* вывод a — ввод b; TRUE, если что-то перетекло *)
		VAR buf: ARRAY 4096 OF BYTE; n: INTEGER; moved: BOOLEAN;
	BEGIN
		moved := FALSE;
		LOOP
			a.Output(buf, 0, LEN(buf), n);
			IF n <= 0 THEN EXIT END;
			a.Consumed(n); b.Feed(buf, 0, n); b.Step; moved := TRUE
		END;
		RETURN moved
	END Pump;

	PROCEDURE Settle (s, c: CryptoTLSPush.Session);
		VAR k: INTEGER; ok: BOOLEAN;
	BEGIN
		k := 0;
		WHILE (k < 60) & ~(s.Established() & c.Established() & (s.Pending() = 0) & (c.Pending() = 0)) DO
			ok := Pump(c, s); ok := Pump(s, c); INC(k)
		END;
		k := 0;
		WHILE (k < 5) & (Pump(c, s) OR Pump(s, c)) DO INC(k) END
	END Settle;

	PROCEDURE Send (from, to: CryptoTLSPush.Session; seed: INTEGER): BOOLEAN;
		(* big байт от from к to, сверка содержимого; FALSE при расхождении. Step после чтения нужен: приёмник
			останавливает разбор, пока в очереди открытого текста больше 32 КиБ. *)
		VAR src, dst: POINTER TO ARRAY OF BYTE; i, n, got, k: INTEGER; ok: BOOLEAN;
	BEGIN
		NEW(src, big); NEW(dst, big);
		FOR i := 0 TO big - 1 DO src[i] := SHORT(SHORT((i * 31 + seed) MOD 100)) END;
		got := 0; k := 0;
		IF ~from.Write(src, 0, big) THEN RETURN FALSE END;
		WHILE (got < big) & (k < 400) DO
			ok := Pump(from, to); ok := Pump(to, from); to.Step;
			to.ReadPlain(dst, got, big - got, n); INC(got, n); INC(k)
		END;
		IF got # big THEN RETURN FALSE END;
		i := 0; WHILE (i < big) & (dst[i] = src[i]) DO INC(i) END;
		RETURN i = big
	END Send;

	PROCEDURE Session (serverPq, clientPq: BOOLEAN; OUT s, c: CryptoTLSPush.Session);
		VAR sctx, cctx: CryptoTLS.Context; ok: BOOLEAN;
	BEGIN
		Pems;
		sctx := CryptoTLS.NewContext(); sctx.SetPqHybrid(serverPq);
		UnitAssert.True(sctx.LoadCertificatePem(cert), "сертификат сервера");
		IF ~sctx.LoadPrivateKeyPem(key) THEN ok := sctx.LoadEcPrivateKeyPem(key) END;
		cctx := CryptoTLS.NewContext(); cctx.SetPqHybrid(clientPq);
		UnitAssert.True(cctx.AddTrustedPem(cert), "корень клиента");
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие завершено")
	END Session;

	PROCEDURE Group (serverPq, clientPq: BOOLEAN; want: INTEGER; IN what: ARRAY OF CHAR);
		VAR s, c: CryptoTLSPush.Session; ss, sg, cs, cg: INTEGER;
	BEGIN
		Session(serverPq, clientPq, s, c);
		s.Negotiated(ss, sg); c.Negotiated(cs, cg);
		UnitAssert.True((ss # 0) & (ss = cs), what + ": набор шифров согласован и известен обеим сторонам");
		UnitAssert.EqualInt(want, sg, what + ": группа на сервере");
		UnitAssert.EqualInt(want, cg, what + ": группа на клиенте");
		UnitAssert.True(Send(c, s, 3), what + ": клиент -> сервер, несколько записей");
		UnitAssert.True(Send(s, c, 5), what + ": сервер -> клиент, несколько записей")
	END Group;

	PROCEDURE TestHybridDefault*;
		(* по умолчанию обе стороны выбирают X25519MLKEM768 (0x11EC = 4588) *)
	BEGIN
		Group(TRUE, TRUE, 4588, "гибрид по умолчанию")
	END TestHybridDefault;

	PROCEDURE TestHybridFallback*;
		(* одна из сторон гибрида не знает или он выключен: X25519 без повторного ClientHello и без отказа *)
	BEGIN
		Group(FALSE, TRUE, 29, "клиент с гибридом, сервер без");
		Group(TRUE, FALSE, 29, "клиент без гибрида, сервер с ним");
		Group(FALSE, FALSE, 29, "оба без гибрида")
	END TestHybridFallback;

	PROCEDURE TestTrimmedSession*;
		VAR s, c: CryptoTLSPush.Session; ss, sg, cs, cg: INTEGER;
	BEGIN
		Session(TRUE, TRUE, s, c);
		s.Negotiated(ss, sg); c.Negotiated(cs, cg);
		UnitAssert.True((ss # 0) & (sg # 0), "итоги согласования известны после рукопожатия");
		UnitAssert.True(Send(c, s, 3), "клиент -> сервер: несколько записей");
		UnitAssert.True(Send(s, c, 5), "сервер -> клиент: несколько записей");
		UnitAssert.True(Send(c, s, 9), "клиент -> сервер, вторая серия");
		s.Negotiated(ss, sg);
		UnitAssert.True((ss = cs) & (sg = cg), "итоги согласования те же после обмена")
	END TestTrimmedSession;

	PROCEDURE TestCnsaFlag*;
		(* по умолчанию соединение не CNSA (TLS_AES_128_GCM_SHA256, гибрид с X25519); флаг и причины видны с обеих сторон *)
		VAR s, c: CryptoTLSPush.Session; rs, rc: ARRAY 400 OF SHORTCHAR;
	BEGIN
		CryptoCnsa.Reset;
		Session(TRUE, TRUE, s, c);
		UnitAssert.True(~s.Cnsa() & ~c.Cnsa(), "соединение по умолчанию не CNSA");
		s.NonCnsaReasons(rs); c.NonCnsaReasons(rc);
		UnitAssert.True((rs # "") & (rc # ""), "причины названы");
		UnitAssert.True(CryptoCnsa.Distinct() > 0, "предупреждения записаны");
		UnitAssert.True(Send(c, s, 3), "флаг не мешает обмену")
	END TestCnsaFlag;

END Crypto_devTlsPush.

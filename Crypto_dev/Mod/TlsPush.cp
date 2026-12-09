MODULE Crypto_devTlsPush;
(** TLS-автомат CryptoTLSPush в памяти (клиент и сервер, ECDSA P-256, TLS 1.3): после рукопожатия автомат отпускает
	его состояние (TrimHandshake: ожидающие состояния записи TLS 1.2, группа ECDHE, хеши транскрипта, сессия), а
	записи идут дальше, итоги согласования читаются. *)

	IMPORT Kernel, CryptoTLS, CryptoTLSPush, CryptoCnsa, UnitAssert;

	CONST big = 40000;
		connMax = 432;	(* предел записи CryptoTLS.Connection, байт (ADR 0196): поля рукопожатия и QUIC — в отдельных записях *)	(* несколько записей TLS (предел записи 16 КиБ) *)

	VAR cert, key, cert384, key384: ARRAY 2048 OF SHORTCHAR;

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

	PROCEDURE Pems384;
	BEGIN
		cert384[0] := 0X; key384[0] := 0X;
		Add(cert384, "-----BEGIN CERTIFICATE-----");
		Add(cert384, "MIIBsDCCATegAwIBAgIUTHnVH+JHL2LzqldcF4JOgNm+D3MwCgYIKoZIzj0EAwMw");
		Add(cert384, "FDESMBAGA1UEAwwJbG9jYWxob3N0MCAXDTI2MTIwMzEwMjg1OFoYDzIxMjYxMTA5");
		Add(cert384, "MTAyODU4WjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwdjAQBgcqhkjOPQIBBgUrgQQA");
		Add(cert384, "IgNiAASjZ9WMS7p/ZyNFhpE6IDA9r+ad2Hto416cOoaWndRz1zkra9kSdrSLdLol");
		Add(cert384, "R+/7yvqbEpv7cDsUiWgIhIPGZUwYrQN8XJn2geWG8qD3B5jUtL9TbisljJDw4TXq");
		Add(cert384, "UxjUyQ2jSDBGMBQGA1UdEQQNMAuCCWxvY2FsaG9zdDAPBgNVHRMBAf8EBTADAQH/");
		Add(cert384, "MB0GA1UdDgQWBBTZCj2hjKbb6hCrQVm79BCwQLm9BzAKBggqhkjOPQQDAwNnADBk");
		Add(cert384, "AjBE+wldDR+ePWDdcY4JAtF23mqJAIyN1G3Dtk3eoAcviBFetFJFLqXDVh7aHUcs");
		Add(cert384, "pAsCMBdHSLe/jPlvGYyCgQKEigFDpNuJ5h7rxpl9X4gE/Aqvl/jhcnySK8+qjEjz");
		Add(cert384, "XzCrUg==");
		Add(cert384, "-----END CERTIFICATE-----");
		Add(key384, "-----BEGIN PRIVATE KEY-----");
		Add(key384, "MIG2AgEAMBAGByqGSM49AgEGBSuBBAAiBIGeMIGbAgEBBDADFO2/JLqkSpLx4TpA");
		Add(key384, "McKdzRL/ZiIWMwbWIZq3HBZuptaLXNKrBdeQl7iw9hu0arqhZANiAASjZ9WMS7p/");
		Add(key384, "ZyNFhpE6IDA9r+ad2Hto416cOoaWndRz1zkra9kSdrSLdLolR+/7yvqbEpv7cDsU");
		Add(key384, "iWgIhIPGZUwYrQN8XJn2geWG8qD3B5jUtL9TbisljJDw4TXqUxjUyQ0=");
		Add(key384, "-----END PRIVATE KEY-----");
	END Pems384;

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

	PROCEDURE TestConnSize*;
		(* запись соединения без полей рукопожатия, QUIC и счётчиков в куче: не больше connMax байт;
		   при провале сообщение показывает настоящий размер *)
		VAR c: CryptoTLS.Connection; size: INTEGER;
	BEGIN
		NEW(c); size := Kernel.TypeOf(c^).size;
		IF size <= connMax THEN size := connMax END;
		UnitAssert.EqualInt(connMax, size, "размер записи CryptoTLS.Connection не больше предела")
	END TestConnSize;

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

	PROCEDURE Cnsa (serverCnsa, clientCnsa, p384: BOOLEAN; OUT s, c: CryptoTLSPush.Session);
		(* сервер и клиент с сертификатом P-384 (или P-256); режим CNSA — по флагам *)
		VAR sctx, cctx: CryptoTLS.Context; ok: BOOLEAN;
	BEGIN
		Pems; Pems384;
		sctx := CryptoTLS.NewContext(); cctx := CryptoTLS.NewContext();
		IF serverCnsa THEN sctx.SetCnsa(TRUE) END;
		IF clientCnsa THEN cctx.SetCnsa(TRUE) END;
		IF p384 THEN
			UnitAssert.True(sctx.LoadCertificatePem(cert384), "сертификат сервера P-384");
			IF ~sctx.LoadPrivateKeyPem(key384) THEN ok := sctx.LoadEcPrivateKeyPem(key384) END;
			UnitAssert.True(cctx.AddTrustedPem(cert384), "корень клиента P-384")
		ELSE
			UnitAssert.True(sctx.LoadCertificatePem(cert), "сертификат сервера P-256");
			IF ~sctx.LoadPrivateKeyPem(key) THEN ok := sctx.LoadEcPrivateKeyPem(key) END;
			UnitAssert.True(cctx.AddTrustedPem(cert), "корень клиента P-256")
		END;
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c)
	END Cnsa;

	PROCEDURE TestCnsaBoth*;
		(* обе стороны в режиме CNSA: TLS_AES_256_GCM_SHA384, SecP384r1MLKEM1024, ECDSA P-384; соединение CNSA *)
		VAR s, c: CryptoTLSPush.Session; ss, sg, cs, cg: INTEGER; r: ARRAY 400 OF SHORTCHAR;
	BEGIN
		Cnsa(TRUE, TRUE, TRUE, s, c);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие CNSA завершено");
		s.Negotiated(ss, sg); c.Negotiated(cs, cg);
		UnitAssert.EqualInt(4866, ss, "набор на сервере"); UnitAssert.EqualInt(4866, cs, "набор на клиенте");
		UnitAssert.EqualInt(4589, sg, "группа на сервере"); UnitAssert.EqualInt(4589, cg, "группа на клиенте");
		s.NonCnsaReasons(r);
		UnitAssert.True(s.Cnsa() & c.Cnsa(), "соединение CNSA: " + r$);
		UnitAssert.True(Send(c, s, 3), "клиент -> сервер, несколько записей");
		UnitAssert.True(Send(s, c, 5), "сервер -> клиент, несколько записей")
	END TestCnsaBoth;

	PROCEDURE TestCnsaClientOnly*;
		(* клиент в режиме CNSA, сервер по умолчанию: сервер выбирает группу ML-KEM-1024 и набор AES-256 *)
		VAR s, c: CryptoTLSPush.Session; ss, sg, cs, cg: INTEGER;
	BEGIN
		Cnsa(FALSE, TRUE, TRUE, s, c);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие завершено");
		s.Negotiated(ss, sg); c.Negotiated(cs, cg);
		UnitAssert.True((sg = 4589) & (cs = 4866) & (cg = 4589), "согласованы наборы CNSA");
		UnitAssert.True(c.Cnsa(), "клиент видит соединение CNSA")
	END TestCnsaClientOnly;

	PROCEDURE TestCnsaServerRejects*;
		(* сервер в режиме CNSA отвергает клиента по умолчанию (гибрид 768, x25519, набор по умолчанию) *)
		VAR s, c: CryptoTLSPush.Session;
	BEGIN
		Cnsa(TRUE, FALSE, TRUE, s, c);
		UnitAssert.True(~(s.Established() & c.Established()), "клиент без CNSA отвергнут")
	END TestCnsaServerRejects;

	PROCEDURE TestCnsaClientRejects*;
		(* клиент в режиме CNSA не принимает сервер с ключом P-256: сервер не найдёт подпись CNSA *)
		VAR s, c: CryptoTLSPush.Session;
	BEGIN
		Cnsa(TRUE, TRUE, FALSE, s, c);
		UnitAssert.True(~(s.Established() & c.Established()), "сертификат P-256 в режиме CNSA отвергнут")
	END TestCnsaClientRejects;

END Crypto_devTlsPush.

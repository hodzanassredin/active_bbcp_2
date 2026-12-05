MODULE Crypto_devTlsMlDsa;
(** ML-DSA в TLS 1.3 (ADR 0090), сервер и клиент в памяти: схемы подписи mldsa44/65/87 в CertificateVerify, закрытый ключ
	PKCS#8 в формах seed, расширенной и обеих (draft-ietf-lamps-dilithium-certificates), режим CNSA — только mldsa87,
	несовпадение ключа и сертификата. Сертификаты и ключи — openssl 3.5.4, данные Crypto_devTlsMlDsaData. *)

	IMPORT CryptoTLS, CryptoTLSPush, CryptoX509, CryptoMLDSA, D := Crypto_devTlsMlDsaData, UnitAssert;

	TYPE Pem = ARRAY 16384 OF SHORTCHAR;

	PROCEDURE Unpipe (IN s: ARRAY OF SHORTCHAR; VAR d: Pem);
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE s[i] # 0X DO
			IF s[i] = '|' THEN d[i] := 0AX ELSE d[i] := s[i] END;
			INC(i)
		END;
		d[i] := 0AX; d[i + 1] := 0X
	END Unpipe;

	PROCEDURE Pump (a, b: CryptoTLSPush.Session): BOOLEAN;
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
		END
	END Settle;

	(* Рукопожатие: сертификат cert, ключ key, режим CNSA по флагам; TRUE, если обе стороны завершили его. *)
	PROCEDURE Handshake (IN cert, key: ARRAY OF SHORTCHAR; serverCnsa, clientCnsa: BOOLEAN; OUT cnsa: BOOLEAN): BOOLEAN;
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; pc, pk: Pem;
	BEGIN
		Unpipe(cert, pc); Unpipe(key, pk);
		sctx := CryptoTLS.NewContext(); cctx := CryptoTLS.NewContext();
		IF serverCnsa THEN sctx.SetCnsa(TRUE) END;
		IF clientCnsa THEN cctx.SetCnsa(TRUE) END;
		UnitAssert.True(sctx.LoadCertificatePem(pc), "сертификат сервера");
		UnitAssert.True(sctx.LoadMlDsaPrivateKeyPem(pk), "закрытый ключ ML-DSA");
		UnitAssert.True(cctx.AddTrustedPem(pc), "корень клиента");
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		cnsa := s.Cnsa() & c.Cnsa();
		RETURN s.Established() & c.Established()
	END Handshake;

	PROCEDURE TestHandshake44*;
		VAR cnsa: BOOLEAN;
	BEGIN
		UnitAssert.True(Handshake(D.C44, D.K44, FALSE, FALSE, cnsa), "ML-DSA-44, ключ seed");
		UnitAssert.True(~cnsa, "ML-DSA-44 не CNSA")
	END TestHandshake44;

	PROCEDURE TestHandshake65*;
		VAR cnsa: BOOLEAN;
	BEGIN
		UnitAssert.True(Handshake(D.C65, D.K65, FALSE, FALSE, cnsa), "ML-DSA-65, расширенный ключ");
		UnitAssert.True(~cnsa, "ML-DSA-65 не CNSA")
	END TestHandshake65;

	PROCEDURE TestHandshake87*;
		VAR cnsa: BOOLEAN;
	BEGIN
		UnitAssert.True(Handshake(D.C87, D.K87B, FALSE, FALSE, cnsa), "ML-DSA-87, ключ в обеих формах");
		UnitAssert.True(Handshake(D.C87, D.K87S, FALSE, FALSE, cnsa), "ML-DSA-87, ключ seed");
		UnitAssert.True(Handshake(D.C87, D.K87P, FALSE, FALSE, cnsa), "ML-DSA-87, расширенный ключ")
	END TestHandshake87;

	PROCEDURE TestCnsa*;
		(* режим CNSA: ML-DSA-87 с группой ML-KEM-1024 даёт соединение CNSA; ML-DSA-44 и 65 отвергаются у обеих сторон *)
		VAR cnsa: BOOLEAN;
	BEGIN
		UnitAssert.True(Handshake(D.C87, D.K87B, TRUE, TRUE, cnsa), "CNSA с ML-DSA-87");
		UnitAssert.True(cnsa, "соединение CNSA");
		UnitAssert.True(Handshake(D.C87, D.K87B, FALSE, TRUE, cnsa), "клиент CNSA, сервер по умолчанию: ML-DSA-87");
		UnitAssert.True(~Handshake(D.C65, D.K65, TRUE, FALSE, cnsa), "сервер CNSA не подписывает ML-DSA-65");
		UnitAssert.True(~Handshake(D.C44, D.K44, FALSE, TRUE, cnsa), "клиент CNSA не принимает ML-DSA-44")
	END TestCnsa;

	PROCEDURE TestMutual*;
		(* клиентский сертификат на ключе ML-DSA-87: клиент подписывает CertificateVerify схемой mldsa87 (SendClientFlight13 раньше
		   считал, что у клиента нет сертификата, если нет ключа RSA или EC) *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; pc, pk: Pem;
	BEGIN
		Unpipe(D.C87, pc); Unpipe(D.K87B, pk);
		sctx := CryptoTLS.NewContext(); cctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(pc) & sctx.LoadMlDsaPrivateKeyPem(pk), "сервер: сертификат и ключ");
		UnitAssert.True(sctx.AddTrustedPem(pc), "сервер: корень клиентов");
		sctx.RequireClientCertificate(TRUE);
		UnitAssert.True(cctx.AddTrustedPem(pc), "клиент: корень");
		UnitAssert.True(cctx.LoadClientCertificatePem(pc) & cctx.LoadClientMlDsaPrivateKeyPem(pk), "клиент: сертификат и ключ");
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		UnitAssert.True(s.Established() & c.Established(), "взаимное рукопожатие с ML-DSA-87 завершено")
	END TestMutual;

	PROCEDURE TestKeyMismatch*;
		(* ключ другого набора, чем сертификат: сервер не может подписать *)
		VAR cnsa: BOOLEAN;
	BEGIN
		UnitAssert.True(~Handshake(D.C65, D.K44, FALSE, FALSE, cnsa), "сертификат 65, ключ 44")
	END TestKeyMismatch;

	PROCEDURE Key (IN k: ARRAY OF SHORTCHAR; VAR set: INTEGER; VAR sk: CryptoX509.MlDsaKey): BOOLEAN;
		VAR p: Pem; res: INTEGER;
	BEGIN
		Unpipe(k, p);
		RETURN CryptoX509.ReadPemMlDsaPrivateKey(p, set, sk, res)
	END Key;

	PROCEDURE TestKeyForms*;
		(* три формы одного ключа ML-DSA-87 дают один и тот же расширенный ключ, которым подписывается и по сертификату проверяется *)
		VAR s1, s2, s3, i, res: INTEGER; k1, k2, k3: CryptoX509.MlDsaKey; same: BOOLEAN;
			p: Pem; c: CryptoX509.Certificate; msg, rnd, ctx: ARRAY 16 OF SHORTCHAR; sig: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		UnitAssert.True(Key(D.K87B, s1, k1) & Key(D.K87S, s2, k2) & Key(D.K87P, s3, k3), "три формы разобраны");
		UnitAssert.True((s1 = 87) & (s2 = 87) & (s3 = 87), "набор 87");
		UnitAssert.EqualInt(CryptoMLDSA.SkSize(87), LEN(k1^), "размер ключа");
		same := TRUE;
		FOR i := 0 TO LEN(k1^) - 1 DO
			IF (k1[i] # k2[i]) OR (k1[i] # k3[i]) THEN same := FALSE END
		END;
		UnitAssert.True(same, "формы дают один ключ");
		Unpipe(D.C87, p); c := CryptoX509.ReadPemChain(p, res);
		UnitAssert.True(c # NIL, "сертификат");
		FOR i := 0 TO 15 DO msg[i] := SHORT(CHR(i)); rnd[i] := 0X; ctx[i] := 0X END;
		NEW(sig, CryptoMLDSA.SigSize(87));
		UnitAssert.True(CryptoMLDSA.SignRandom(87, k3^, ctx, 0, msg, 16, sig^), "подпись ключом из расширенной формы");
		UnitAssert.True(CryptoMLDSA.Verify(87, c.mldsaKey^, ctx, 0, msg, 16, sig^), "проверка по ключу сертификата")
	END TestKeyForms;

	PROCEDURE TestBadKeys*;
		VAR p: Pem; set, res, i, n: INTEGER; sk: CryptoX509.MlDsaKey;
	BEGIN
		UnitAssert.True(Key(D.K44, set, sk) & (set = 44), "набор 44 из seed");
		UnitAssert.True(Key(D.K65, set, sk) & (set = 65), "набор 65 из расширенной формы");
		(* порча тела ключа в форме обеих частей: seed не даёт записанный расширенный ключ *)
		Unpipe(D.K87B, p); n := 0; WHILE p[n] # 0X DO INC(n) END;
		i := n - 60; (* внутри base64 расширенного ключа, до нижней границы PEM *)
		IF p[i] = 'A' THEN p[i] := 'B' ELSE p[i] := 'A' END;
		UnitAssert.True(~CryptoX509.ReadPemMlDsaPrivateKey(p, set, sk, res), "расхождение seed и расширенного ключа отвергнуто");
		(* обрубок PEM *)
		Unpipe(D.K87S, p); p[60] := 0X;
		UnitAssert.True(~CryptoX509.ReadPemMlDsaPrivateKey(p, set, sk, res), "обрубок PEM отвергнут");
		(* ключ EC в разборщике ML-DSA *)
		p := "-----BEGIN PRIVATE KEY-----"; p[27] := 0AX; p[28] := 0X;
		UnitAssert.True(~CryptoX509.ReadPemMlDsaPrivateKey(p, set, sk, res), "пустой PEM отвергнут")
	END TestBadKeys;

END Crypto_devTlsMlDsa.

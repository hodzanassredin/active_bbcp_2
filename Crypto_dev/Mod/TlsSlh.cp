MODULE Crypto_devTlsSlh;
(** SLH-DSA в TLS 1.3 (ADR 0109), сервер и клиент в памяти: схемы подписи slhdsa_sha2_128s (0x0911) и далее по
	draft-reddy-tls-slhdsa-02 в CertificateVerify, сертификат с подписью и ключом SLH-DSA (ключ — пример RFC 9909, C.2;
	сертификат собирает Crypto_devSlhCerts), взаимная проверка, режим CNSA, ключ не от сертификата, закрытый ключ
	PKCS#8 под паролем для SLH-DSA и ML-DSA. *)

	IMPORT CryptoTLS, CryptoTLSPush, CryptoX509, CryptoPKCS8, CryptoMLDSA, CryptoSLHDSA,
		D := Crypto_devX509SlhData, H := Crypto_devSlhCerts, UnitAssert;

	TYPE Bytes = H.Bytes;

	VAR cachedCert, cachedKey: POINTER TO ARRAY OF SHORTCHAR;

	PROCEDURE Pem (der: Bytes; IN what: ARRAY OF SHORTCHAR; VAR out: POINTER TO ARRAY OF SHORTCHAR);
	BEGIN
		CryptoX509.DerToPem(der^, LEN(der^), what, out)
	END Pem;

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
		WHILE (k < 80) & ~(s.Established() & c.Established() & (s.Pending() = 0) & (c.Pending() = 0)) DO
			ok := Pump(c, s); ok := Pump(s, c); INC(k)
		END
	END Settle;

	(* Самоподписанный лист на ключе RFC 9909 (DNS:localhost), его PEM и PEM ключа; подписывается один раз за прогон. *)
	PROCEDURE Ident (VAR cert, key: POINTER TO ARRAY OF SHORTCHAR);
		VAR spki, pk, skb: Bytes; i: INTEGER; der: Bytes; sk: CryptoX509.SlhDsaKey; set, res: INTEGER;
	BEGIN
		IF cachedCert # NIL THEN cert := cachedCert; key := cachedKey; RETURN END;
		spki := H.Hex(D.RfcSpki); NEW(pk, 32); FOR i := 0 TO 31 DO pk[i] := spki[18 + i] END;
		der := H.Hex(D.RfcKey);
		UnitAssert.True(CryptoX509.ReadDerSlhDsaPrivateKey(der^, LEN(der^), set, sk, res), "ключ RFC");
		NEW(skb, LEN(sk^)); FOR i := 0 TO LEN(sk^) - 1 DO skb[i] := sk[i] END;
		Pem(H.Cert("localhost", "localhost", "localhost", 7, FALSE, H.SpkiSlh(0, pk), 0, skb), "CERTIFICATE", cert);
		Pem(der, "PRIVATE KEY", key);
		cachedCert := cert; cachedKey := key
	END Ident;

	PROCEDURE TestHandshake*;
		(* сервер подписывает CertificateVerify схемой SLH-DSA, клиент проверяет по сертификату и корню *)
		VAR cert, key: POINTER TO ARRAY OF SHORTCHAR; sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session;
	BEGIN
		Ident(cert, key);
		sctx := CryptoTLS.NewContext(); cctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(cert^), "сертификат сервера");
		UnitAssert.True(sctx.LoadSlhDsaPrivateKeyPem(key^, ""), "закрытый ключ SLH-DSA");
		UnitAssert.True(cctx.AddTrustedPem(cert^), "корень клиента");
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие завершено")
	END TestHandshake;

	PROCEDURE TestMutual*;
		(* клиентский сертификат на ключе SLH-DSA: клиент подписывает CertificateVerify тоже схемой SLH-DSA *)
		VAR cert, key: POINTER TO ARRAY OF SHORTCHAR; sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session;
	BEGIN
		Ident(cert, key);
		sctx := CryptoTLS.NewContext(); cctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(cert^) & sctx.LoadSlhDsaPrivateKeyPem(key^, ""), "сервер: сертификат и ключ");
		UnitAssert.True(sctx.AddTrustedPem(cert^), "сервер: корень клиентов");
		sctx.RequireClientCertificate(TRUE);
		UnitAssert.True(cctx.AddTrustedPem(cert^), "клиент: корень");
		UnitAssert.True(cctx.LoadClientCertificatePem(cert^) & cctx.LoadClientSlhDsaPrivateKeyPem(key^, ""), "клиент: сертификат и ключ");
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		UnitAssert.True(s.Established() & c.Established(), "взаимное рукопожатие завершено")
	END TestMutual;

	PROCEDURE TestCnsa*;
		(* SLH-DSA не входит в список CNSA 2.0 (ADR 0102): сервер в режиме CNSA не подписывает, клиент в режиме CNSA не называет схему *)
		VAR cert, key: POINTER TO ARRAY OF SHORTCHAR; sctx: CryptoTLS.Context; cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session;
	BEGIN
		Ident(cert, key);
		sctx := CryptoTLS.NewContext(); cctx := CryptoTLS.NewContext();
		sctx.SetCnsa(TRUE); cctx.SetCnsa(TRUE);
		UnitAssert.True(sctx.LoadCertificatePem(cert^) & sctx.LoadSlhDsaPrivateKeyPem(key^, ""), "сервер: сертификат и ключ");
		UnitAssert.True(cctx.AddTrustedPem(cert^), "клиент: корень");
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		UnitAssert.True(~(s.Established() & c.Established()), "соединение CNSA с SLH-DSA отвергнуто")
	END TestCnsa;

	PROCEDURE TestKeyMismatch*;
		(* ключ SLH-DSA того же набора, но не от сертификата: сервер не подписывает *)
		VAR cert, key: POINTER TO ARRAY OF SHORTCHAR; sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session;
			a, b, d: ARRAY 16 OF SHORTCHAR; pk, sk: Bytes; i: INTEGER; wr: POINTER TO ARRAY OF SHORTCHAR; kp: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		Ident(cert, key);
		FOR i := 0 TO 15 DO a[i] := SHORT(CHR(i + 9)); b[i] := SHORT(CHR(i * 3 + 1)); d[i] := SHORT(CHR(i * 7 + 4)) END;
		NEW(pk, 32); NEW(sk, 64);
		UnitAssert.True(CryptoSLHDSA.KeyGenDet(0, a, b, d, pk^, sk^), "другой ключ создан");
		UnitAssert.True(CryptoX509.WriteDerSlhDsaPrivateKey(0, sk^, wr), "запись ключа");
		NEW(pk, LEN(wr^)); FOR i := 0 TO LEN(wr^) - 1 DO pk[i] := wr[i] END;
		Pem(pk, "PRIVATE KEY", kp);
		sctx := CryptoTLS.NewContext(); cctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(cert^) & sctx.LoadSlhDsaPrivateKeyPem(kp^, ""), "сервер: сертификат и чужой ключ");
		UnitAssert.True(cctx.AddTrustedPem(cert^), "клиент: корень");
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		UnitAssert.True(~(s.Established() & c.Established()), "ключ не от сертификата отвергнут")
	END TestKeyMismatch;

	PROCEDURE TestEncryptedKeys*;
		(* закрытый ключ под паролем: SLH-DSA (RFC 9909) и ML-DSA-65 читаются Context с верным паролем, с чужим — отказ *)
		VAR cert, key, encPem, mlPem: POINTER TO ARRAY OF SHORTCHAR; ctx: CryptoTLS.Context; der, enc: Bytes;
			encRaw, wr: POINTER TO ARRAY OF SHORTCHAR; seed, pk, dsk: Bytes; i: INTEGER; pw: ARRAY 8 OF SHORTCHAR;
	BEGIN
		Ident(cert, key);
		pw := "s3cret";
		der := H.Hex(D.RfcKey);
		UnitAssert.True(CryptoPKCS8.Encrypt(der^, LEN(der^), pw, 6, CryptoPKCS8.PrfSha256, CryptoPKCS8.SchemeCbc, 100, encRaw), "шифрование ключа SLH-DSA");
		NEW(enc, LEN(encRaw^)); FOR i := 0 TO LEN(enc^) - 1 DO enc[i] := encRaw[i] END;
		Pem(enc, "ENCRYPTED PRIVATE KEY", encPem);
		ctx := CryptoTLS.NewContext();
		UnitAssert.True(ctx.LoadSlhDsaPrivateKeyPem(encPem^, pw), "SLH-DSA: верный пароль");
		UnitAssert.True(~ctx.LoadSlhDsaPrivateKeyPem(encPem^, "wrong!"), "SLH-DSA: чужой пароль отвергнут");
		UnitAssert.True(~ctx.LoadSlhDsaPrivateKeyPem(encPem^, ""), "SLH-DSA: пустой пароль отвергнут");
		UnitAssert.True(ctx.LoadSlhDsaPrivateKeyPem(key^, "ignored"), "SLH-DSA: открытый ключ читается и с лишним паролем");
		ctx := CryptoTLS.NewContext();
		UnitAssert.True(~ctx.LoadSlhDsaPrivateKeyPem(encPem^, "wrong!"), "после отказа ключа нет");
		(* ML-DSA-65 *)
		NEW(seed, 32); FOR i := 0 TO 31 DO seed[i] := SHORT(CHR(i * 5 + 3)) END;
		NEW(pk, CryptoMLDSA.PkSize(65)); NEW(dsk, CryptoMLDSA.SkSize(65));
		UnitAssert.True(CryptoMLDSA.KeyGenDet(65, seed^, pk^, dsk^), "ML-DSA: KeyGen");
		UnitAssert.True(CryptoX509.WriteDerMlDsaPrivateKey(65, seed^, dsk^, CryptoX509.FormSeed, wr), "ML-DSA: запись");
		UnitAssert.True(CryptoPKCS8.Encrypt(wr^, LEN(wr^), pw, 6, CryptoPKCS8.PrfSha384, CryptoPKCS8.SchemeGcm, 100, encRaw), "ML-DSA: шифрование");
		NEW(enc, LEN(encRaw^)); FOR i := 0 TO LEN(enc^) - 1 DO enc[i] := encRaw[i] END;
		Pem(enc, "ENCRYPTED PRIVATE KEY", mlPem);
		UnitAssert.True(ctx.LoadMlDsaPrivateKeyPemPw(mlPem^, pw), "ML-DSA: верный пароль");
		UnitAssert.True(ctx.LoadClientMlDsaPrivateKeyPemPw(mlPem^, pw), "ML-DSA клиент: верный пароль");
		UnitAssert.True(~ctx.LoadMlDsaPrivateKeyPemPw(mlPem^, "nope"), "ML-DSA: чужой пароль отвергнут")
	END TestEncryptedKeys;

END Crypto_devTlsSlh.

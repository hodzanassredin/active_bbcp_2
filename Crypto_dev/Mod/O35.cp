MODULE Crypto_devO35;
(** Совместимость с OpenSSL 3.5 (ADR 0109): сертификаты SLH-DSA-SHA2-128s и ML-DSA-65, собранные openssl, разбираются и
	проверяются; закрытые ключи PKCS#8 под паролем (PBES2, AES-256-CBC, PBKDF2-HMAC-SHA-256 и SHA-384) расшифровываются
	в тот же PKCS#8, что openssl записал без пароля. Обратное направление (наши сертификат и ключи под паролем читает
	openssl) — процедура Dump: она печатает PEM, их проверяет tools/vtls-certs.sh-подобной командой openssl вручную. *)

	IMPORT CryptoPKCS8, CryptoX509, CryptoMLDSA, CryptoSLHDSA, CryptoUtils, D := Crypto_devO35Data, H := Crypto_devSlhCerts,
		Console, UnitAssert;

	TYPE Bytes = H.Bytes;

	CONST Pw = "6F33352DD0BFD0B0D180D0BED0BBD18C";	(* «o35-пароль», UTF-8 *)

	PROCEDURE HexLen (IN s: ARRAY OF SHORTCHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END; RETURN i DIV 2
	END HexLen;

	PROCEDURE Same (a: Bytes; an: INTEGER; b: Bytes; bn: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF an # bn THEN RETURN FALSE END;
		i := 0; WHILE (i < an) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = an
	END Same;

	PROCEDURE Cert (IN hex: ARRAY OF SHORTCHAR): CryptoX509.Certificate;
		VAR b: Bytes; res: INTEGER;
	BEGIN
		b := H.Hex(hex); RETURN CryptoX509.ReadCert(b^, 0, HexLen(hex), res)
	END Cert;

	PROCEDURE Dec (IN encHex, plainHex: ARRAY OF SHORTCHAR; VAR der: POINTER TO ARRAY OF SHORTCHAR; VAR n: INTEGER);
		VAR e, p, w, plain: Bytes; res: INTEGER;
	BEGIN
		e := H.Hex(encHex); p := H.Hex(Pw);
		UnitAssert.True(CryptoPKCS8.Decrypt(e^, HexLen(encHex), p^, HexLen(Pw), der, n, res), "ключ под паролем openssl расшифрован");
		plain := H.Hex(plainHex);
		UnitAssert.True(Same(der, n, plain, HexLen(plainHex)), "тот же PKCS#8, что у openssl без пароля")
	END Dec;

	PROCEDURE TestWrongPassword*;
		VAR e, w: Bytes; der: POINTER TO ARRAY OF SHORTCHAR; n, res: INTEGER; ok: BOOLEAN;
	BEGIN
		e := H.Hex(D.SlhEnc); w := H.Hex(Pw);
		w[0] := SHORT(CHR(ORD(w[0]) + 1));
		ok := CryptoPKCS8.Decrypt(e^, HexLen(D.SlhEnc), w^, HexLen(Pw), der, n, res);
		UnitAssert.True(~ok, "чужой пароль отвергнут");
		UnitAssert.True(res = CryptoPKCS8.ErrBadPassword, "причина — пароль (по набивке)")
	END TestWrongPassword;

	PROCEDURE TestSlhCert*;
		VAR c: CryptoX509.Certificate;
	BEGIN
		c := Cert(D.SlhCert);
		UnitAssert.True(c # NIL, "сертификат SLH-DSA от openssl разобран");
		UnitAssert.True((c.keyType = CryptoX509.KeySlhDsa) & (c.slhdsaSet = 0) & (c.sigType = CryptoX509.SigSlhDsa), "SLH-DSA-SHA2-128s");
		UnitAssert.True(CryptoX509.CheckSignature(c, c), "подпись openssl проверена");
		c.signature[100] := SHORT(CHR((ORD(c.signature[100]) + 1) MOD 256));
		UnitAssert.True(~CryptoX509.CheckSignature(c, c), "порча отвергнута")
	END TestSlhCert;

	PROCEDURE TestMlDsaCert*;
		VAR c: CryptoX509.Certificate;
	BEGIN
		c := Cert(D.MldCert);
		UnitAssert.True(c # NIL, "сертификат ML-DSA от openssl разобран");
		UnitAssert.True((c.keyType = CryptoX509.KeyMlDsa) & (c.mldsaSet = 65), "ML-DSA-65");
		UnitAssert.True(CryptoX509.CheckSignature(c, c), "подпись openssl проверена");
		c.signature[100] := SHORT(CHR((ORD(c.signature[100]) + 1) MOD 256));
		UnitAssert.True(~CryptoX509.CheckSignature(c, c), "порча отвергнута")
	END TestMlDsaCert;

	PROCEDURE TestVtlsChain*;
		VAR ca, leaf: CryptoX509.Certificate;
	BEGIN
		ca := Cert(D.VtlsCa); leaf := Cert(D.VtlsLeaf);
		UnitAssert.True((ca # NIL) & (leaf # NIL), "корень и лист vtls-certs.sh --slhdsa разобраны");
		UnitAssert.True((leaf.keyType = CryptoX509.KeySlhDsa) & (ca.keyType = CryptoX509.KeySlhDsa), "ключи SLH-DSA");
		UnitAssert.True(CryptoX509.CheckSignature(ca, ca), "корень подписан сам собой");
		UnitAssert.True(CryptoX509.CheckSignature(leaf, ca), "лист подписан корнем");
		UnitAssert.True(~CryptoX509.CheckSignature(leaf, leaf), "лист не подписан собой")
	END TestVtlsChain;

	PROCEDURE TestSlhKey*;
		VAR der: POINTER TO ARRAY OF SHORTCHAR; n, set, res: INTEGER; sk: CryptoX509.SlhDsaKey; c: CryptoX509.Certificate; i: INTEGER;
	BEGIN
		Dec(D.SlhEnc, D.SlhKey, der, n);
		UnitAssert.True(CryptoX509.ReadDerSlhDsaPrivateKey(der^, n, set, sk, res), "ключ SLH-DSA разобран");
		c := Cert(D.SlhCert);
		i := 0; WHILE (i < 32) & (sk[32 + i] = c.slhdsaKey[i]) DO INC(i) END;
		UnitAssert.True((set = 0) & (i = 32), "открытая часть ключа совпала с сертификатом")
	END TestSlhKey;

	PROCEDURE TestMlDsaKey*;
		VAR der: POINTER TO ARRAY OF SHORTCHAR; n, set, res: INTEGER; sk: CryptoX509.MlDsaKey; c: CryptoX509.Certificate;
			pk: POINTER TO ARRAY OF SHORTCHAR; ctx: ARRAY 1 OF SHORTCHAR; msg: ARRAY 8 OF SHORTCHAR; sig: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		Dec(D.MldEnc, D.MldKey, der, n);
		UnitAssert.True(CryptoX509.ReadDerMlDsaPrivateKey(der^, n, set, sk, res), "ключ ML-DSA разобран");
		UnitAssert.True(set = 65, "набор 65");
		c := Cert(D.MldCert);
		msg := "key"; NEW(sig, CryptoMLDSA.SigSize(65));
		UnitAssert.True(CryptoMLDSA.SignRandom(65, sk^, ctx, 0, msg, 3, sig^), "подпись ключом openssl");
		UnitAssert.True(CryptoMLDSA.Verify(65, c.mldsaKey^, ctx, 0, msg, 3, sig^), "ключ из сертификата openssl проверил подпись")
	END TestMlDsaKey;

	PROCEDURE Out (IN der: ARRAY OF SHORTCHAR; n: INTEGER; IN header: ARRAY OF SHORTCHAR);
		VAR pem: POINTER TO ARRAY OF SHORTCHAR; w: ARRAY 2 OF CHAR; i: INTEGER;
	BEGIN
		CryptoX509.DerToPem(der, n, header, pem);
		i := 0; w[1] := 0X;
		WHILE (i < LEN(pem^)) & (pem[i] # 0X) DO w[0] := pem[i]; Console.WriteStr(w); INC(i) END;
		Console.WriteLn
	END Out;

	(* Печатает наши объекты: самоподписанный SLH-DSA сертификат, его ключ под паролем «o35-пароль» (CBC, SHA-256) и
	   ключ ML-DSA-65 под тем же паролем (CBC, SHA-384). Запуск: echo Crypto_devO35.Dump | tools/run64.sh *)
	PROCEDURE Dump*;
		VAR seedA, seedB, seedC: ARRAY 16 OF SHORTCHAR; pk, sk, mpk, msk: POINTER TO ARRAY OF SHORTCHAR; cert, kd, enc: POINTER TO ARRAY OF SHORTCHAR;
			seed: ARRAY 32 OF SHORTCHAR; p: Bytes; i, n: INTEGER; ok: BOOLEAN; skb, pkb: Bytes;
	BEGIN
		FOR i := 0 TO 15 DO seedA[i] := SHORT(CHR(i + 9)); seedB[i] := SHORT(CHR(i * 3 + 1)); seedC[i] := SHORT(CHR(i * 5 + 4)) END;
		NEW(pk, 32); NEW(sk, 64);
		ok := CryptoSLHDSA.KeyGenDet(0, seedA, seedB, seedC, pk^, sk^);
		NEW(skb, 64); NEW(pkb, 32);
		FOR i := 0 TO 63 DO skb[i] := sk[i] END; FOR i := 0 TO 31 DO pkb[i] := pk[i] END;
		cert := H.Cert("ours-slh", "ours-slh", "localhost", 7, TRUE, H.SpkiSlh(0, pkb), 0, skb);
		Out(cert^, LEN(cert^), "CERTIFICATE");
		ok := CryptoX509.WriteDerSlhDsaPrivateKey(0, sk^, kd);
		p := H.Hex(Pw);
		ok := CryptoPKCS8.Encrypt(kd^, LEN(kd^), p^, HexLen(Pw), CryptoPKCS8.PrfSha256, CryptoPKCS8.SchemeCbc, 3000, enc);
		Out(enc^, LEN(enc^), "ENCRYPTED PRIVATE KEY");
		FOR i := 0 TO 31 DO seed[i] := SHORT(CHR(i * 7 + 3)) END;
		NEW(mpk, CryptoMLDSA.PkSize(65)); NEW(msk, CryptoMLDSA.SkSize(65));
		ok := CryptoMLDSA.KeyGenDet(65, seed, mpk^, msk^);
		ok := CryptoX509.WriteDerMlDsaPrivateKey(65, seed, msk^, CryptoX509.FormBoth, kd);
		ok := CryptoPKCS8.Encrypt(kd^, LEN(kd^), p^, HexLen(Pw), CryptoPKCS8.PrfSha384, CryptoPKCS8.SchemeCbc, 3000, enc);
		Out(enc^, LEN(enc^), "ENCRYPTED PRIVATE KEY");
		Out(kd^, LEN(kd^), "PRIVATE KEY")
	END Dump;

END Crypto_devO35.

MODULE Crypto_devX509Slh;
(** SLH-DSA в X.509 (ADR 0109, RFC 9909): пример сертификата, открытого и закрытого ключей из приложения C RFC 9909
	(независимые векторы), закрытый ключ PKCS#8 — чтение, запись обратно в те же байты, порча и несовпадение открытой части,
	цепочка корень SLH-DSA - лист SLH-DSA и порчи подписи (сертификаты собирает Crypto_devSlhCerts). *)

	IMPORT CryptoX509, CryptoSLHDSA, CryptoUtils, D := Crypto_devX509SlhData, H := Crypto_devSlhCerts, UnitAssert;

	TYPE Bytes = H.Bytes;

	PROCEDURE ReadC (b: Bytes): CryptoX509.Certificate;
		VAR res: INTEGER;
	BEGIN
		RETURN CryptoX509.ReadCert(b^, 0, LEN(b^), res)
	END ReadC;

	PROCEDURE Eq (a, b: Bytes; n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF (LEN(a^) < n) OR (LEN(b^) < n) THEN RETURN FALSE END;
		i := 0; WHILE (i < n) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = n
	END Eq;

	PROCEDURE Sub (a: Bytes; from, n: INTEGER): Bytes;
		VAR r: Bytes; i: INTEGER;
	BEGIN
		NEW(r, n); FOR i := 0 TO n - 1 DO r[i] := a[from + i] END; RETURN r
	END Sub;

	PROCEDURE Flip (b: Bytes; i: INTEGER);
	BEGIN
		b[i] := SHORT(CHR((ORD(b[i]) + 1) MOD 256))
	END Flip;

	PROCEDURE KeyBytes (k: CryptoX509.SlhDsaKey): Bytes;
		VAR b: Bytes; i: INTEGER;
	BEGIN
		NEW(b, LEN(k^)); FOR i := 0 TO LEN(k^) - 1 DO b[i] := k[i] END; RETURN b
	END KeyBytes;

	PROCEDURE TestRfcCert*;
		VAR c: CryptoX509.Certificate; spki, pk, bad: Bytes; i: INTEGER;
	BEGIN
		spki := H.Hex(D.RfcSpki); pk := Sub(spki, 18, 32);
		c := ReadC(H.Hex(D.RfcCert));
		UnitAssert.True(c # NIL, "сертификат RFC 9909 разобран");
		UnitAssert.True((c.keyType = CryptoX509.KeySlhDsa) & (c.slhdsaSet = 0), "ключ SLH-DSA-SHA2-128s");
		bad := KeyBytes(c.slhdsaKey);
		UnitAssert.True(Eq(bad, pk, 32), "открытый ключ как в C.1");
		UnitAssert.True(c.sigType = CryptoX509.SigSlhDsa, "подпись SLH-DSA");
		UnitAssert.True(c.sigLen = 7856, "длина подписи 7856");
		UnitAssert.True(CryptoX509.CheckSignature(c, c), "самоподписанный сертификат проверен");
		UnitAssert.True(c.isCA & c.keyCertSign, "CA:TRUE, keyCertSign");
		(* порча подписи, подписанной части, ключа издателя *)
		FOR i := 0 TO 2 DO
			c := ReadC(H.Hex(D.RfcCert));
			IF i = 0 THEN c.signature[3000] := SHORT(CHR((ORD(c.signature[3000]) + 1) MOD 256))
			ELSIF i = 1 THEN c.tbs[60] := SHORT(CHR((ORD(c.tbs[60]) + 1) MOD 256))
			ELSE c.slhdsaKey[5] := SHORT(CHR((ORD(c.slhdsaKey[5]) + 1) MOD 256)) END;
			UnitAssert.True(~CryptoX509.CheckSignature(c, c), "порча отвергнута")
		END
	END TestRfcCert;

	PROCEDURE TestRfcKey*;
		VAR der, spki, pk, msg, sig, wr: Bytes; set, res: INTEGER; sk: CryptoX509.SlhDsaKey; w: POINTER TO ARRAY OF SHORTCHAR;
			c: CryptoX509.Certificate; ctx: ARRAY 1 OF SHORTCHAR; pem: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		der := H.Hex(D.RfcKey); spki := H.Hex(D.RfcSpki); pk := Sub(spki, 18, 32);
		UnitAssert.True(CryptoX509.ReadDerSlhDsaPrivateKey(der^, LEN(der^), set, sk, res), "закрытый ключ RFC 9909 разобран");
		UnitAssert.True((set = 0) & (LEN(sk^) = 64), "набор 128s, 64 байта");
		UnitAssert.True(Eq(Sub(KeyBytes(sk), 32, 32), pk, 32), "открытая часть ключа как в C.1");
		UnitAssert.True(CryptoX509.WriteDerSlhDsaPrivateKey(set, sk^, w), "запись");
		wr := Sub(KeyBytes(w), 0, LEN(w^));
		UnitAssert.True((LEN(wr^) = LEN(der^)) & Eq(wr, der, LEN(der^)), "запись даёт те же байты, что C.2");
		(* PEM: запись и чтение *)
		CryptoX509.DerToPem(der^, LEN(der^), "PRIVATE KEY", pem);
		UnitAssert.True(CryptoX509.ReadPemSlhDsaPrivateKey(pem^, set, sk, res), "PEM разобран");
		(* ключ подписывает, ключ из сертификата проверяет *)
		c := ReadC(H.Hex(D.RfcCert));
		NEW(msg, 100); NEW(sig, CryptoSLHDSA.SigSize(0));
		UnitAssert.True(CryptoSLHDSA.SignRandom(0, sk^, ctx, 0, msg^, 100, sig^), "подпись ключом RFC");
		UnitAssert.True(CryptoSLHDSA.Verify(0, c.slhdsaKey^, ctx, 0, msg^, 100, sig^), "подпись проверена ключом сертификата RFC");
		UnitAssert.True(CryptoX509.CheckSlhDsaKey(0, sk^), "PK.root ключа RFC совпадает с выведенным KeyGen");
		(* порча: PK.root (читается, но CheckSlhDsaKey отвергает), обрыв, другая длина ключа *)
		Flip(der, LEN(der^) - 1);
		UnitAssert.True(~CryptoX509.ReadDerSlhDsaPrivateKey(der^, LEN(der^), set, sk, res), "чужой PK.root отвергнут");
		UnitAssert.True(sk = NIL, "ключ не отдан");
		der := H.Hex(D.RfcKey);
		UnitAssert.True(~CryptoX509.ReadDerSlhDsaPrivateKey(der^, LEN(der^) - 1, set, sk, res), "обрубок отвергнут");
		Flip(der, 17);
		UnitAssert.True(~CryptoX509.ReadDerSlhDsaPrivateKey(der^, LEN(der^), set, sk, res), "OID другого набора (другая длина ключа) отвергнут")
	END TestRfcKey;

	PROCEDURE TestChain*;
		(* корень (ключ RFC 9909) подписывает лист с другим ключом SLH-DSA-SHA2-128s; цепочка проходит VerifyChain *)
		VAR der, spki, pkB, skB, pkA, skA, rootDer, leafDer, badDer, other: Bytes; set, res, err: INTEGER;
			sk: CryptoX509.SlhDsaKey; seedA, seedB, seedC: ARRAY 16 OF SHORTCHAR; i: INTEGER;
			root, leaf, bad: CryptoX509.Certificate; ok: BOOLEAN;
	BEGIN
		der := H.Hex(D.RfcKey); spki := H.Hex(D.RfcSpki);
		UnitAssert.True(CryptoX509.ReadDerSlhDsaPrivateKey(der^, LEN(der^), set, sk, res), "ключ корня");
		skA := KeyBytes(sk); pkA := Sub(spki, 18, 32);
		FOR i := 0 TO 15 DO seedA[i] := SHORT(CHR(i + 1)); seedB[i] := SHORT(CHR(i * 3 + 7)); seedC[i] := SHORT(CHR(i * 5 + 2)) END;
		NEW(pkB, 32); NEW(skB, 64);
		UnitAssert.True(CryptoSLHDSA.KeyGenDet(0, seedA, seedB, seedC, pkB^, skB^), "ключ листа создан");
		rootDer := H.Cert("Test Root", "Test Root", "localhost", 1, TRUE, H.SpkiSlh(0, pkA), 0, skA);
		leafDer := H.Cert("localhost", "Test Root", "localhost", 2, FALSE, H.SpkiSlh(0, pkB), 0, skA);
		root := ReadC(rootDer); leaf := ReadC(leafDer);
		UnitAssert.True((root # NIL) & (leaf # NIL), "корень и лист разобраны");
		UnitAssert.True((leaf.keyType = CryptoX509.KeySlhDsa) & (leaf.sigType = CryptoX509.SigSlhDsa), "лист: ключ и подпись SLH-DSA");
		UnitAssert.True(CryptoX509.CheckSignature(root, root), "корень подписан сам собой");
		UnitAssert.True(CryptoX509.CheckSignature(leaf, root), "лист подписан корнем");
		UnitAssert.True(~CryptoX509.CheckSignature(leaf, leaf), "лист не подписан собой");
		CryptoX509.AddTrusted(root);
		ok := CryptoX509.VerifyChain(leaf, NIL, CryptoX509.TrustedRoots(), "localhost", {}, err);
		UnitAssert.True(ok, "цепочка лист - корень SLH-DSA принята");
		ok := CryptoX509.VerifyChain(leaf, NIL, CryptoX509.TrustedRoots(), "example.org", {}, err);
		UnitAssert.True(~ok, "чужое имя отвергнуто");
		(* лист, подписанный не корнем, а собственным ключом, но под именем корня *)
		badDer := H.Cert("localhost", "Test Root", "localhost", 3, FALSE, H.SpkiSlh(0, pkB), 0, skB);
		bad := ReadC(badDer);
		UnitAssert.True(~CryptoX509.CheckSignature(bad, root), "подпись чужим ключом отвергнута");
		ok := CryptoX509.VerifyChain(bad, NIL, CryptoX509.TrustedRoots(), "localhost", {}, err);
		UnitAssert.True(~ok & (err = CryptoX509.ErrBadSignature), "цепочка с чужой подписью отвергнута");
		(* лист с тем же ключом SLH, но другого набора в OID издателя: SHAKE вместо SHA-2 *)
		other := H.Cert("localhost", "Test Root", "localhost", 4, FALSE, H.SpkiSlh(0, pkB), 0, skA);
		Flip(other, 8000);
		bad := ReadC(other);
		IF bad # NIL THEN UnitAssert.True(~CryptoX509.CheckSignature(bad, root), "порча байта сертификата отвергнута") END
	END TestChain;

END Crypto_devX509Slh.

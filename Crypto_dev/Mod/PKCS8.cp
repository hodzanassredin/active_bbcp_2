MODULE Crypto_devPKCS8;
(** Закрытый ключ PKCS#8 под паролем (PBES2, ADR 0109): PBKDF2 против hashlib, EncryptedPrivateKeyInfo ключа EC от openssl
	3.0 (SHA-256/384/512, AES-256-CBC), ключи ML-DSA-44 в PBES2 с AES-256-CBC и AES-256-GCM, собранные независимо на
	Python, байты запись с заданными солью и IV, круговой обход, запись ключа ML-DSA в трёх формах, неверный пароль,
	порча, предел числа итераций. *)

	IMPORT CryptoPKCS8, CryptoX509, CryptoMLDSA, CryptoUtils, D := Crypto_devPKCS8Data, UnitAssert;

	TYPE Bytes = POINTER TO ARRAY OF SHORTCHAR;

	PROCEDURE StrLen (IN s: ARRAY OF SHORTCHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END; RETURN i
	END StrLen;

	PROCEDURE Hex (IN s: ARRAY OF SHORTCHAR): Bytes;
		VAR b: Bytes; n: INTEGER;
	BEGIN
		n := StrLen(s) DIV 2; NEW(b, n + 1); CryptoUtils.Hex2Bin(s, 0, b^, 0, n); RETURN b
	END Hex;

	PROCEDURE HexLen (IN s: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		RETURN StrLen(s) DIV 2
	END HexLen;

	PROCEDURE Same (a: Bytes; an: INTEGER; b: Bytes; bn: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF an # bn THEN RETURN FALSE END;
		i := 0; WHILE (i < an) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = an
	END Same;

	PROCEDURE Copy (k: CryptoX509.MlDsaKey): Bytes;
		VAR b: Bytes; i: INTEGER;
	BEGIN
		NEW(b, LEN(k^)); FOR i := 0 TO LEN(k^) - 1 DO b[i] := k[i] END; RETURN b
	END Copy;

	PROCEDURE Pw (IN s: ARRAY OF SHORTCHAR): Bytes;
		VAR b: Bytes; n, i: INTEGER;
	BEGIN
		n := StrLen(s); NEW(b, n + 1);
		FOR i := 0 TO n - 1 DO b[i] := s[i] END;
		RETURN b
	END Pw;

	PROCEDURE Kdf (prf: INTEGER; IN pw, salt: ARRAY OF SHORTCHAR; it: INTEGER; IN want: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR w, got, p, s: Bytes; n: INTEGER;
	BEGIN
		w := Hex(want); n := HexLen(want); NEW(got, n); p := Pw(pw); s := Pw(salt);
		UnitAssert.True(CryptoPKCS8.Pbkdf2(prf, p^, StrLen(pw), s^, StrLen(salt), it, n, got^), what + ": выполнен");
		UnitAssert.True(Same(got, n, w, n), what + ": как в hashlib")
	END Kdf;

	PROCEDURE TestPbkdf2*;
	BEGIN
		Kdf(CryptoPKCS8.PrfSha256, "passwd", "salt", 1, D.Kdf256a, "SHA-256, c=1 (RFC 7914, 11)");
		Kdf(CryptoPKCS8.PrfSha256, "Password", "NaCl", 80000, D.Kdf256b, "SHA-256, c=80000 (RFC 7914, 11)");
		Kdf(CryptoPKCS8.PrfSha384, "password", "saltSALTsaltSALTsaltSALTsaltSALTsalt", 4096, D.Kdf384, "SHA-384, 3 блока");
		Kdf(CryptoPKCS8.PrfSha512, "password", "salt", 2, D.Kdf512, "SHA-512")
	END TestPbkdf2;

	PROCEDURE Dec (IN enc, pw: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR; OUT der: Bytes; OUT derLen: INTEGER; OUT res: INTEGER): BOOLEAN;
		VAR e, p: Bytes; r: INTEGER; n: INTEGER; ok: BOOLEAN;
	BEGIN
		e := Hex(enc); p := Pw(pw);
		ok := CryptoPKCS8.Decrypt(e^, HexLen(enc), p^, StrLen(pw), der, n, r);
		derLen := n; res := r;
		RETURN ok
	END Dec;

	PROCEDURE OpenSsl (IN what: ARRAY OF CHAR; IN encHex: ARRAY OF SHORTCHAR);
		VAR der, plain: Bytes; n, res: INTEGER;
	BEGIN
		UnitAssert.True(Dec(encHex, "s3cret-pw", what, der, n, res), what + ": расшифрован");
		plain := Hex(D.EcPlain);
		UnitAssert.True(Same(der, n, plain, HexLen(D.EcPlain)), what + ": тот же PKCS#8, что openssl -nocrypt");
		UnitAssert.True(~Dec(encHex, "s3cret-pX", what, der, n, res), what + ": чужой пароль отвергнут");
		UnitAssert.True(res = CryptoPKCS8.ErrBadPassword, what + ": причина — пароль")
	END OpenSsl;

	PROCEDURE TestOpenssl*;
	BEGIN
		OpenSsl("openssl SHA-256", D.EcOsslSha256);
		OpenSsl("openssl SHA-384", D.EcOsslSha384);
		OpenSsl("openssl SHA-512", D.EcOsslSha512)
	END TestOpenssl;

	PROCEDURE CheckMl2 (ok: BOOLEAN; der: Bytes; n: INTEGER; IN what: ARRAY OF CHAR);
		VAR plain, pk, dsk, seed: Bytes; set, res: INTEGER; sk2: CryptoX509.MlDsaKey;
	BEGIN
		UnitAssert.True(ok, what + ": расшифрован");
		plain := Hex(D.MlPlain);
		UnitAssert.True(Same(der, n, plain, HexLen(D.MlPlain)), what + ": тот же PKCS#8, что собрал Python");
		UnitAssert.True(CryptoX509.ReadDerMlDsaPrivateKey(der^, n, set, sk2, res), what + ": ключ ML-DSA разобран");
		UnitAssert.True(set = 44, what + ": набор 44");
		seed := Hex(D.MlSeed);
		NEW(pk, CryptoMLDSA.PkSize(44)); NEW(dsk, CryptoMLDSA.SkSize(44));
		UnitAssert.True(CryptoMLDSA.KeyGenDet(44, seed^, pk^, dsk^), what + ": KeyGen");
		UnitAssert.True(Same(Copy(sk2), LEN(sk2^), dsk, LEN(dsk^)), what + ": ключ выведен из seed")
	END CheckMl2;

	PROCEDURE CheckMl (IN encHex, pw: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR der, plain, pk, dsk, seed, p: Bytes; n, set, res: INTEGER; sk2: CryptoX509.MlDsaKey; ok: BOOLEAN;
	BEGIN
		ok := Dec(encHex, pw, what, der, n, res);
		CheckMl2(ok, der, n, what)
	END CheckMl;

	PROCEDURE CheckMlHex (IN encHex, pwHex: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR e, p, der: Bytes; n, res: INTEGER; ok: BOOLEAN;
	BEGIN
		e := Hex(encHex); p := Hex(pwHex);
		ok := CryptoPKCS8.Decrypt(e^, HexLen(encHex), p^, HexLen(pwHex), der, n, res);
		CheckMl2(ok, der, n, what)
	END CheckMlHex;


	PROCEDURE TestMlDsaVectors*;
		VAR der: Bytes; n, res: INTEGER; e: Bytes;
	BEGIN
		CheckMlHex(D.MlCbc256, "70772DD0BFD0B0D180D0BED0BBD18C", "SHA-256 + CBC, пароль UTF-8");
		CheckMl(D.MlGcm384, "gcm-pw", "SHA-384 + GCM");
		CheckMl(D.MlCbc512, "", "SHA-512 + CBC, пустой пароль");
		UnitAssert.True(~Dec(D.MlGcm384, "gcm-pX", "gcm", der, n, res), "GCM: чужой пароль отвергнут");
		UnitAssert.True(res = CryptoPKCS8.ErrBadPassword, "GCM: причина — тег");
		e := Hex(D.MlGcm384);
		e[HexLen(D.MlGcm384) - 20] := SHORT(CHR((ORD(e[HexLen(D.MlGcm384) - 20]) + 1) MOD 256));
		UnitAssert.True(~CryptoPKCS8.Decrypt(e^, HexLen(D.MlGcm384), "gcm-pw", 6, der, n, res), "GCM: порча шифртекста отвергнута");
		UnitAssert.True(res = CryptoPKCS8.ErrBadPassword, "GCM: порча — отказ по тегу")
	END TestMlDsaVectors;

	PROCEDURE Det (prf, scheme, it: INTEGER; IN pwHex: ARRAY OF SHORTCHAR; IN want: ARRAY OF SHORTCHAR; nonce: Bytes; IN what: ARRAY OF CHAR);
		VAR plain, salt, p, w, out: Bytes; ok: BOOLEAN;
	BEGIN
		plain := Hex(D.MlPlain); salt := Hex(D.Salt); p := Hex(pwHex); w := Hex(want);
		ok := CryptoPKCS8.EncryptDet(plain^, HexLen(D.MlPlain), p^, HexLen(pwHex), prf, scheme, it, salt^, 16, nonce^, out);
		UnitAssert.True(ok, what + ": запись");
		UnitAssert.True(Same(out, LEN(out^), w, HexLen(want)), what + ": байты как у Python")
	END Det;

	PROCEDURE TestEncryptDet*;
	BEGIN
		Det(CryptoPKCS8.PrfSha256, CryptoPKCS8.SchemeCbc, 1000, "70772DD0BFD0B0D180D0BED0BBD18C", D.MlCbc256, Hex(D.Iv16), "SHA-256 + CBC");
		Det(CryptoPKCS8.PrfSha384, CryptoPKCS8.SchemeGcm, 1500, "67636D2D7077", D.MlGcm384, Hex(D.Iv12), "SHA-384 + GCM");
		Det(CryptoPKCS8.PrfSha512, CryptoPKCS8.SchemeCbc, 3, "", D.MlCbc512, Hex(D.Iv16), "SHA-512 + CBC")
	END TestEncryptDet;

	PROCEDURE Round (prf, scheme: INTEGER; IN what: ARRAY OF CHAR);
		VAR plain, enc, der: Bytes; n, res: INTEGER; pw: ARRAY 8 OF SHORTCHAR;
	BEGIN
		plain := Hex(D.MlPlain); pw := "krug";
		UnitAssert.True(CryptoPKCS8.Encrypt(plain^, HexLen(D.MlPlain), pw, StrLen(pw), prf, scheme, 50, enc), what + ": запись");
		UnitAssert.True(CryptoPKCS8.Decrypt(enc^, LEN(enc^), pw, StrLen(pw), der, n, res), what + ": чтение");
		UnitAssert.True(Same(der, n, plain, HexLen(D.MlPlain)), what + ": тот же PKCS#8");
		UnitAssert.True(~CryptoPKCS8.Decrypt(enc^, LEN(enc^), "x", 1, der, n, res), what + ": чужой пароль отвергнут")
	END Round;

	PROCEDURE TestRoundTrip*;
	BEGIN
		Round(CryptoPKCS8.PrfSha256, CryptoPKCS8.SchemeCbc, "SHA-256 CBC");
		Round(CryptoPKCS8.PrfSha384, CryptoPKCS8.SchemeCbc, "SHA-384 CBC");
		Round(CryptoPKCS8.PrfSha512, CryptoPKCS8.SchemeCbc, "SHA-512 CBC");
		Round(CryptoPKCS8.PrfSha256, CryptoPKCS8.SchemeGcm, "SHA-256 GCM");
		Round(CryptoPKCS8.PrfSha384, CryptoPKCS8.SchemeGcm, "SHA-384 GCM");
		Round(CryptoPKCS8.PrfSha512, CryptoPKCS8.SchemeGcm, "SHA-512 GCM")
	END TestRoundTrip;

	(* Детерминированный перебор соли и IV вместо случайных: чужой пароль у CBC проходит проверку дополнения в одном
	   случае из 255 (последний байт 01), и Decrypt обязан отвергнуть такой мусор по строению PrivateKeyInfo (ADR 0120).
	   Перебор из 4000 зёрен содержит заведомо десятки таких случаев; красным он был до проверки строения. *)
	PROCEDURE TestWrongPasswordSweep*;
		VAR plain, enc, der, salt, iv: Bytes; n, res, i, j, passed, wrong: INTEGER; pw: ARRAY 8 OF SHORTCHAR;
			ok: BOOLEAN;
	BEGIN
		plain := Hex(D.MlPlain); pw := "krug"; NEW(salt, 16); NEW(iv, 16); wrong := 0; passed := 0;
		FOR i := 0 TO 3999 DO
			FOR j := 0 TO 15 DO salt[j] := SHORT(CHR((i * 7 + j * 13) MOD 256)); iv[j] := SHORT(CHR((i * 31 + j * 5 + i DIV 256) MOD 256)) END;
			salt[0] := SHORT(CHR(i MOD 256)); salt[1] := SHORT(CHR(i DIV 256));
			UnitAssert.True(CryptoPKCS8.EncryptDet(plain^, HexLen(D.MlPlain), pw, 4, CryptoPKCS8.PrfSha256, CryptoPKCS8.SchemeCbc, 1, salt^, 16, iv^, enc), "запись");
			ok := CryptoPKCS8.Decrypt(enc^, LEN(enc^), "x", 1, der, n, res);
			IF ok THEN INC(wrong) END;
			IF ~ok & (res # CryptoPKCS8.ErrBadPassword) THEN INC(passed) END;
			UnitAssert.True(CryptoPKCS8.Decrypt(enc^, LEN(enc^), pw, 4, der, n, res), "верный пароль принят");
			UnitAssert.True(Same(der, n, plain, HexLen(D.MlPlain)), "верный пароль: тот же PKCS#8")
		END;
		UnitAssert.True(wrong = 0, "чужой пароль не принят ни в одном из 4000 зёрен");
		UnitAssert.True(passed = 0, "причина отказа — пароль")
	END TestWrongPasswordSweep;

	(* Верный пароль, но открытый текст не PrivateKeyInfo (дополнение верно): не успех, и не PKCS#8 наружу. *)
	PROCEDURE TestNotPrivateKeyInfo*;
		VAR junk, enc, der, salt, iv: Bytes; n, res, i: INTEGER; pw: ARRAY 8 OF SHORTCHAR;
	BEGIN
		NEW(junk, 40); FOR i := 0 TO 39 DO junk[i] := SHORT(CHR(i + 1)) END;
		NEW(salt, 16); NEW(iv, 16); pw := "krug";
		UnitAssert.True(CryptoPKCS8.EncryptDet(junk^, 40, pw, 4, CryptoPKCS8.PrfSha256, CryptoPKCS8.SchemeCbc, 1, salt^, 16, iv^, enc), "CBC: запись");
		UnitAssert.True(~CryptoPKCS8.Decrypt(enc^, LEN(enc^), pw, 4, der, n, res), "CBC: не PrivateKeyInfo — отказ");
		UnitAssert.True(der = NIL, "CBC: открытый текст наружу не выдан");
		UnitAssert.True(CryptoPKCS8.EncryptDet(junk^, 40, pw, 4, CryptoPKCS8.PrfSha256, CryptoPKCS8.SchemeGcm, 1, salt^, 16, iv^, enc), "GCM: запись");
		UnitAssert.True(~CryptoPKCS8.Decrypt(enc^, LEN(enc^), pw, 4, der, n, res), "GCM: не PrivateKeyInfo — отказ");
		UnitAssert.True(res = CryptoPKCS8.ErrMalformed, "GCM: тег верен, строение нет — повреждён")
	END TestNotPrivateKeyInfo;

	PROCEDURE Form (set, form: INTEGER; IN what: ARRAY OF CHAR);
		VAR seed, sk, pk, dsk, der: Bytes; sk2: CryptoX509.MlDsaKey; set2, res, i: INTEGER;
			wr: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		NEW(seed, 32); FOR i := 0 TO 31 DO seed[i] := SHORT(CHR(i * 9 + set MOD 256)) END;
		NEW(pk, CryptoMLDSA.PkSize(set)); NEW(dsk, CryptoMLDSA.SkSize(set));
		UnitAssert.True(CryptoMLDSA.KeyGenDet(set, seed^, pk^, dsk^), what + ": KeyGen");
		UnitAssert.True(CryptoX509.WriteDerMlDsaPrivateKey(set, seed^, dsk^, form, wr), what + ": запись");
		UnitAssert.True(CryptoX509.ReadDerMlDsaPrivateKey(wr^, LEN(wr^), set2, sk2, res), what + ": чтение");
		UnitAssert.True(set2 = set, what + ": набор");
		UnitAssert.True(Same(Copy(sk2), LEN(sk2^), dsk, LEN(dsk^)), what + ": тот же ключ");
		(* то же через PEM и пароль *)
		UnitAssert.True(~CryptoX509.WriteDerMlDsaPrivateKey(set, seed^, dsk^, 7, wr), what + ": неизвестная форма отвергнута")
	END Form;

	PROCEDURE TestWriteForms*;
	BEGIN
		Form(44, CryptoX509.FormSeed, "ML-DSA-44 seed"); Form(44, CryptoX509.FormExpanded, "ML-DSA-44 expanded");
		Form(65, CryptoX509.FormBoth, "ML-DSA-65 both"); Form(87, CryptoX509.FormSeed, "ML-DSA-87 seed");
		Form(87, CryptoX509.FormExpanded, "ML-DSA-87 expanded"); Form(87, CryptoX509.FormBoth, "ML-DSA-87 both")
	END TestWriteForms;

	PROCEDURE TestPemPassword*;
		(* ключ ML-DSA-65: запись PKCS#8 (обе части) — шифрование — PEM «ENCRYPTED PRIVATE KEY» — разбор блока — расшифровка — чтение *)
		VAR seed, pk, dsk, plain, der, derBuf: Bytes; enc: POINTER TO ARRAY OF SHORTCHAR; pem: POINTER TO ARRAY OF SHORTCHAR;
			blk: POINTER TO ARRAY OF SHORTCHAR; wr: POINTER TO ARRAY OF SHORTCHAR;
			i, n, res, set2: INTEGER; sk2: CryptoX509.MlDsaKey; bl: INTEGER; pw: ARRAY 8 OF SHORTCHAR;
	BEGIN
		pw := "pem-pw";
		NEW(seed, 32); FOR i := 0 TO 31 DO seed[i] := SHORT(CHR(i * 5 + 1)) END;
		NEW(pk, CryptoMLDSA.PkSize(65)); NEW(dsk, CryptoMLDSA.SkSize(65));
		UnitAssert.True(CryptoMLDSA.KeyGenDet(65, seed^, pk^, dsk^), "KeyGen");
		UnitAssert.True(CryptoX509.WriteDerMlDsaPrivateKey(65, seed^, dsk^, CryptoX509.FormBoth, wr), "запись PKCS#8");
		UnitAssert.True(CryptoPKCS8.Encrypt(wr^, LEN(wr^), pw, 6, CryptoPKCS8.PrfSha384, CryptoPKCS8.SchemeGcm, 100, enc), "шифрование");
		CryptoX509.DerToPem(enc^, LEN(enc^), "ENCRYPTED PRIVATE KEY", pem);
		UnitAssert.True(pem[0] = "-", "PEM начинается с заголовка");
		NEW(derBuf, 16384);
		UnitAssert.True(CryptoX509.PemBlockToDer(pem^, "ENCRYPTED PRIVATE KEY", derBuf^, bl), "блок PEM разобран");
		UnitAssert.True(~CryptoX509.PemBlockToDer(pem^, "PRIVATE KEY", derBuf^, bl), "обычного блока в файле нет");
		UnitAssert.True(CryptoPKCS8.Decrypt(derBuf^, bl, pw, 6, der, n, res), "расшифровка");
		UnitAssert.True(CryptoX509.ReadDerMlDsaPrivateKey(der^, n, set2, sk2, res), "чтение ключа");
		UnitAssert.True((set2 = 65) & Same(Copy(sk2), LEN(sk2^), dsk, LEN(dsk^)), "ключ тот же")
	END TestPemPassword;

	PROCEDURE TestMalformed*;
		VAR e, der: Bytes; n, len, i, res, k: INTEGER;
	BEGIN
		e := Hex(D.MlCbc512); len := HexLen(D.MlCbc512);
		(* обрубок на любой длине *)
		FOR k := 0 TO len - 1 DO
			IF CryptoPKCS8.Decrypt(e^, k, "", 0, der, n, res) THEN UnitAssert.True(FALSE, "обрубок принят") END
		END;
		UnitAssert.True(TRUE, "обрубки отвергнуты");
		(* число итераций 3 -> 0 (INTEGER 02 01 03 после соли) *)
		i := 0; WHILE (i + 2 < len) & ~((e[i] = 2X) & (e[i + 1] = 1X) & (e[i + 2] = 3X)) DO INC(i) END;
		UnitAssert.True(i + 2 < len, "поле итераций найдено");
		e[i + 2] := 0X;
		UnitAssert.True(~CryptoPKCS8.Decrypt(e^, len, "", 0, der, n, res), "итераций 0 — отказ");
		e[i + 2] := 3X;
		(* hmacWithSHA512 -> hmacWithSHA1 (…0B -> …07): умолчание RFC 8018 не принимается *)
		k := 0; WHILE (k + 8 < len) & ~((e[k] = 2AX) & (e[k + 7] = 0BX) & (e[k + 6] = 2X)) DO INC(k) END;
		UnitAssert.True(k + 8 < len, "OID hmac найден");
		e[k + 7] := 7X;
		UnitAssert.True(~CryptoPKCS8.Decrypt(e^, len, "", 0, der, n, res), "hmacWithSHA1 — отказ");
		UnitAssert.True(res = CryptoPKCS8.ErrUnsupported, "hmacWithSHA1 — не поддержан");
		e[k + 7] := 0BX;
		UnitAssert.True(CryptoPKCS8.Decrypt(e^, len, "", 0, der, n, res), "исправленный вход снова читается");
		(* не PBES2 *)
		e[8] := SHORT(CHR(ORD(e[8]) + 1));
		UnitAssert.True(~CryptoPKCS8.Decrypt(e^, len, "", 0, der, n, res), "не PBES2 — отказ")
	END TestMalformed;

END Crypto_devPKCS8.

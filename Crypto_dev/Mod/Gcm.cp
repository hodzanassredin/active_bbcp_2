MODULE Crypto_devGcm;
(** Тесты режима GCM на векторах NIST SP 800-38D.

	Проверяются тег пустого сообщения, шифрование с AAD и дешифрование,
	а также работа на месте. *)

	IMPORT CryptoGcm, CryptoAesNi, CryptoCiphers, CryptoUtils, BIT := CryptoAosBIT, UnitAssert;

	PROCEDURE Equal (IN a, b: ARRAY OF SHORTCHAR; len: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < len) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = len
	END Equal;

	PROCEDURE TestTableMul*;
	BEGIN
		UnitAssert.True(CryptoGcm.TestTableMul(), "умножение на H по таблице совпадает с побитовым")
	END TestTableMul;

	PROCEDURE Seal (VAR g: CryptoGcm.GcmMode; c: CryptoCiphers.Cipher; IN iv, p, a: ARRAY OF SHORTCHAR; n: INTEGER;
			VAR ct, tag: ARRAY OF SHORTCHAR);
	BEGIN
		NEW(g); g.Init(c, iv, 12);
		g.Encrypt(p, a, 0, n, 5, 128, ct, tag, 0)
	END Seal;

	PROCEDURE TestNiAgainstSoftware*;
		(* AES-NI/PCLMULQDQ и программный путь дают один шифртекст и тег, 0..130 байт, ключи 128 и 256 бит *)
		VAR g1, g2: CryptoGcm.GcmMode; c: CryptoCiphers.Cipher; key, iv, a: ARRAY 32 OF SHORTCHAR;
			p, ct1, ct2, back: ARRAY 200 OF SHORTCHAR; t1, t2: ARRAY 16 OF SHORTCHAR; n, i, kb, res, seed: INTEGER; ok: BOOLEAN;
	BEGIN
		IF ~CryptoAesNi.Available THEN RETURN END;
		seed := 7; ok := TRUE;
		FOR kb := 0 TO 1 DO
			FOR i := 0 TO 31 DO seed := seed * 1103515245 + 12345; key[i] := SHORT(CHR(seed DIV 65536 MOD 256)) END;
			FOR i := 0 TO 11 DO iv[i] := SHORT(CHR(i * 7)) END;
			FOR i := 0 TO 4 DO a[i] := SHORT(CHR(23 + i)) END;
			c := CryptoCiphers.NewCipher("CryptoAES");
			IF kb = 0 THEN c.InitKey(key, 128) ELSE c.InitKey(key, 256) END;
			FOR n := 0 TO 130 DO
				FOR i := 0 TO n DO seed := seed * 1103515245 + 12345; p[i] := SHORT(CHR(seed DIV 65536 MOD 256)) END;
				CryptoAesNi.Enabled := TRUE; Seal(g1, c, iv, p, a, n, ct1, t1);
				CryptoAesNi.Enabled := FALSE; Seal(g2, c, iv, p, a, n, ct2, t2);
				CryptoAesNi.Enabled := TRUE;
				IF ~Equal(ct1, ct2, n) OR ~Equal(t1, t2, 16) THEN ok := FALSE END;
				g1.Decrypt(ct1, a, t1, 0, n, 5, 128, back, 0, res);
				IF (res # 0) OR ~Equal(back, p, n) THEN ok := FALSE END
			END
		END;
		UnitAssert.True(ok, "AES-NI и программный GCM совпадают, обратное расшифрование верно")
	END TestNiAgainstSoftware;

	PROCEDURE TestSetKeyNonce*;
		(* ключ задан один раз (SetKey; на AES-NI шифр отпущен), на каждую запись — Nonce: шифртекст и тег как у Init
			с шифром, 0..130 байт (в том числе неполный последний блок), несколько nonce подряд, оба режима AES-NI *)
		VAR g1, g2: CryptoGcm.GcmMode; c: CryptoCiphers.Cipher; key, iv, a: ARRAY 32 OF SHORTCHAR;
			p, ct1, ct2, back: ARRAY 200 OF SHORTCHAR; t1, t2: ARRAY 16 OF SHORTCHAR;
			n, i, kb, res, seed, mode: INTEGER; ok: BOOLEAN;
	BEGIN
		seed := 11; ok := TRUE;
		FOR mode := 0 TO 1 DO
			CryptoAesNi.Enabled := (mode = 0);
			FOR kb := 0 TO 1 DO
				FOR i := 0 TO 31 DO seed := seed * 1103515245 + 12345; key[i] := SHORT(CHR(seed DIV 65536 MOD 256)) END;
				FOR i := 0 TO 4 DO a[i] := SHORT(CHR(31 + i)) END;
				c := CryptoCiphers.NewCipher("CryptoAES");
				IF kb = 0 THEN c.InitKey(key, 128) ELSE c.InitKey(key, 256) END;
				NEW(g2); g2.SetKey(c); c := NIL;
				c := CryptoCiphers.NewCipher("CryptoAES");
				IF kb = 0 THEN c.InitKey(key, 128) ELSE c.InitKey(key, 256) END;
				FOR n := 0 TO 130 DO
					FOR i := 0 TO 11 DO seed := seed * 1103515245 + 12345; iv[i] := SHORT(CHR(seed DIV 65536 MOD 256)) END;
					FOR i := 0 TO n DO seed := seed * 1103515245 + 12345; p[i] := SHORT(CHR(seed DIV 65536 MOD 256)) END;
					Seal(g1, c, iv, p, a, n, ct1, t1);
					g2.Nonce(iv, 12);
					g2.Encrypt(p, a, 0, n, 5, 128, ct2, t2, 0);
					IF ~Equal(ct1, ct2, n) OR ~Equal(t1, t2, 16) THEN ok := FALSE END;
					g2.Nonce(iv, 12);
					g2.Decrypt(ct2, a, t2, 0, n, 5, 128, back, 0, res);
					IF (res # 0) OR ~Equal(back, p, n) THEN ok := FALSE END
				END
			END
		END;
		CryptoAesNi.Enabled := TRUE;
		UnitAssert.True(ok, "SetKey и Nonce дают тот же шифртекст и тег, что Init с шифром")
	END TestSetKeyNonce;

	PROCEDURE TestEmpty*;
		VAR key, iv, plain, aad, tag, want: ARRAY 32 OF SHORTCHAR;
			g: CryptoGcm.GcmMode; c: CryptoCiphers.Cipher;
	BEGIN
		CryptoUtils.Hex2Bin("11754cd72aec309bf52f7687212e8957", 0, key, 0, 16);
		CryptoUtils.Hex2Bin("3c819d9a9bed087615030b65", 0, iv, 0, 12);
		CryptoUtils.Hex2Bin("250327c674aaf477aef2675748cf6971", 0, want, 0, 16);
		c := CryptoCiphers.NewCipher("CryptoAES");
		c.InitKey(key, 128);
		NEW(g);
		g.Init(c, iv, 12);
		g.Encrypt(plain, aad, 0, 0, 0, 128, plain, tag, 0);
		UnitAssert.True(Equal(tag, want, 16), "GCM NIST vector 1 tag")
	END TestEmpty;

	PROCEDURE TestVector2*;
		VAR key, iv, plain, aad, want, ciphertext, tag: ARRAY 257 OF SHORTCHAR;
			got, decrypted: ARRAY 257 OF SHORTCHAR;
			g: CryptoGcm.GcmMode; c: CryptoCiphers.Cipher; res: INTEGER;
			hex: ARRAY 512 OF SHORTCHAR;
	BEGIN
		CryptoUtils.Hex2Bin("fe47fcce5fc32665d2ae399e4eec72ba", 0, key, 0, 16);
		CryptoUtils.Hex2Bin("5adb9609dbaeb58cbd6e7275", 0, iv, 0, 12);
		hex := "7c0e88c88899a779228465074797cd4c2e1498d259b54390b85e3eef1c02df60e743f1b840382c4bccaf" +
			"3bafb4ca8429bea063";
		CryptoUtils.Hex2Bin(hex, 0, plain, 0, LEN(hex$) DIV 2);
		hex := "88319d6e1d3ffa5f987199166c8a9b56c2aeba5a";
		CryptoUtils.Hex2Bin(hex, 0, aad, 0, LEN(hex$) DIV 2);
		hex := "98f4826f05a265e6dd2be82db241c0fbbbf9ffb1c173aa83964b7cf5393043736365253ddb" +
			"c5db8778371495da76d269e5db3e";
		CryptoUtils.Hex2Bin(hex, 0, want, 0, LEN(hex$) DIV 2);
		CryptoUtils.Hex2Bin("291ef1982e4defedaa2249f898556b47", 0, tag, 0, 16);
		c := CryptoCiphers.NewCipher("CryptoAES");
		c.InitKey(key, 128);
		NEW(g);
		g.Init(c, iv, 12);
		g.Encrypt(plain, aad, 0, 51, 20, 128, got, ciphertext, 0);
		UnitAssert.True(Equal(got, want, 51), "GCM NIST vector 2 ciphertext");
		UnitAssert.True(Equal(ciphertext, tag, 16), "GCM NIST vector 2 tag");
		g.Decrypt(got, aad, ciphertext, 0, 51, 20, 128, decrypted, 0, res);
		UnitAssert.EqualInt(0, res, "GCM NIST vector 2 decrypt status");
		UnitAssert.True(Equal(decrypted, plain, 51), "GCM NIST vector 2 plaintext")
	END TestVector2;

	PROCEDURE TestInplace*;
		VAR key, iv, text, ad, tag: ARRAY 257 OF SHORTCHAR;
			g: CryptoGcm.GcmMode; c: CryptoCiphers.Cipher; res: INTEGER;
	BEGIN
		CryptoUtils.Hex2Bin("c7d9358af0fd737b118dbf4347fd252a", 0, key, 0, 16);
		CryptoUtils.Hex2Bin("5adb9609dbaeb58cbd6e7275", 0, iv, 0, 12);
		text := "123hello world456";
		ad := "ad";
		c := CryptoCiphers.NewCipher("CryptoAES");
		c.InitKey(key, 128);
		NEW(g);
		g.Init(c, iv, 12);
		g.Encrypt(text, ad, 3, 11, 2, 128, text, tag, 3);
		g.Decrypt(text, ad, tag, 3, 11, 2, 128, text, 3, res);
		UnitAssert.EqualInt(0, res, "GCM in-place decrypt status");
		UnitAssert.True(text = "123hello world456", "GCM in-place plaintext")
	END TestInplace;

	PROCEDURE TestTampered*;
		(* Тег и шифртекст аутентифицируются: изменение последнего байта
		   тега или первого байта шифртекста обязано дать отказ. *)
		VAR key, iv, text, ad, cipher, tag, out: ARRAY 64 OF SHORTCHAR;
			g: CryptoGcm.GcmMode; c: CryptoCiphers.Cipher; res: INTEGER;
	BEGIN
		CryptoUtils.Hex2Bin("c7d9358af0fd737b118dbf4347fd252a", 0, key, 0, 16);
		CryptoUtils.Hex2Bin("5adb9609dbaeb58cbd6e7275", 0, iv, 0, 12);
		text := "0123456789abcdef";
		ad := "aad";
		c := CryptoCiphers.NewCipher("CryptoAES");
		c.InitKey(key, 128);
		NEW(g);
		g.Init(c, iv, 12);
		g.Encrypt(text, ad, 0, 16, 3, 128, cipher, tag, 0);
		res := -1;
		g.Decrypt(cipher, ad, tag, 0, 16, 3, 128, out, 0, res);
		UnitAssert.EqualInt(0, res, "GCM valid tag accepted");
		tag[15] := BIT.CXOR(tag[15], 1X);
		res := 0;
		g.Decrypt(cipher, ad, tag, 0, 16, 3, 128, out, 0, res);
		UnitAssert.True(res # 0, "GCM tampered tag rejected");
		tag[15] := BIT.CXOR(tag[15], 1X);
		cipher[0] := BIT.CXOR(cipher[0], 1X);
		res := 0;
		g.Decrypt(cipher, ad, tag, 0, 16, 3, 128, out, 0, res);
		UnitAssert.True(res # 0, "GCM tampered ciphertext rejected")
	END TestTampered;

	PROCEDURE TestAES256*;
		(** AES-256-GCM: NIST SP 800-38D, случай с нулевым ключом. *)
		VAR key, iv, plain, aad, cipher, tag, wantC, wantT: ARRAY 64 OF SHORTCHAR;
			g: CryptoGcm.GcmMode; c: CryptoCiphers.Cipher; res: INTEGER; i: INTEGER;
	BEGIN
		FOR i := 0 TO 31 DO key[i] := 0X END;
		FOR i := 0 TO 11 DO iv[i] := 0X END;
		FOR i := 0 TO 15 DO plain[i] := 0X; aad[i] := 0X END;
		CryptoUtils.Hex2Bin("CEA7403D4D606B6E074EC5D3BAF39D18", 0, wantC, 0, 16);
		CryptoUtils.Hex2Bin("D0D1C8A799996BF0265B98B5D48AB919", 0, wantT, 0, 16);
		c := CryptoCiphers.NewCipher("CryptoAES");
		c.InitKey(key, 256);
		NEW(g);
		g.Init(c, iv, 12);
		g.Encrypt(plain, aad, 0, 16, 0, 128, cipher, tag, 0);
		UnitAssert.True(Equal(cipher, wantC, 16), "AES-256-GCM ciphertext");
		UnitAssert.True(Equal(tag, wantT, 16), "AES-256-GCM tag");
		g.Decrypt(cipher, aad, tag, 0, 16, 0, 128, plain, 0, res);
		UnitAssert.EqualInt(0, res, "AES-256-GCM tag accepted")
	END TestAES256;

END Crypto_devGcm.

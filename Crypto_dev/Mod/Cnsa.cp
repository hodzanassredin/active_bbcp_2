MODULE Crypto_devCnsa;
(** Тесты CryptoCnsa: однократное предупреждение, счётчик, подмена вывода, классификаторы и хуки фабрик (ADR 0081). *)

	IMPORT CryptoCnsa, CryptoHashes, CryptoCiphers, CryptoEC, CryptoX25519, CryptoDiffieHellman, UnitAssert;

	VAR
		hookCalls: INTEGER;
		last: ARRAY 64 OF SHORTCHAR;

	PROCEDURE Hook (IN alg: ARRAY OF SHORTCHAR);
	BEGIN INC(hookCalls); last := alg$ END Hook;

	PROCEDURE Fresh;
	BEGIN hookCalls := 0; last := ""; CryptoCnsa.Reset; CryptoCnsa.SetWarnHook(Hook) END Fresh;

	PROCEDURE Done;
	BEGIN CryptoCnsa.SetWarnHook(NIL); CryptoCnsa.Reset END Done;

	PROCEDURE TestNoteOnce*;
	BEGIN
		Fresh;
		CryptoCnsa.Note("alg-a"); CryptoCnsa.Note("alg-a"); CryptoCnsa.Note("alg-b");
		UnitAssert.True(CryptoCnsa.Count() = 3, "счётчик считает все вызовы");
		UnitAssert.True(CryptoCnsa.Distinct() = 2, "разных алгоритмов два");
		UnitAssert.True(hookCalls = 2, "предупреждение один раз на алгоритм");
		UnitAssert.True(last = "alg-b", "последнее предупреждение");
		CryptoCnsa.Reset;
		CryptoCnsa.Note("alg-a");
		UnitAssert.True(hookCalls = 3, "после Reset предупреждает заново");
		Done
	END TestNoteOnce;

	PROCEDURE TestNoteNum*;
	BEGIN
		Fresh;
		CryptoCnsa.NoteNum("suite", 4865);
		UnitAssert.True(last = "suite 4865", "имя с числом");
		CryptoCnsa.NoteNum("suite", 0);
		UnitAssert.True(last = "suite 0", "ноль");
		Done
	END TestNoteNum;

	PROCEDURE TestClassifiers*;
		VAR s: ARRAY 400 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(CryptoCnsa.HashOk("CryptoSHA384") & CryptoCnsa.HashOk("CryptoSHA512"), "SHA-384, SHA-512");
		UnitAssert.True(~CryptoCnsa.HashOk("CryptoSHA256") & ~CryptoCnsa.HashOk("CryptoSHA1") & ~CryptoCnsa.HashOk("CryptoMD5"), "остальные хеши");
		UnitAssert.True(CryptoCnsa.AesKeyOk(256) & ~CryptoCnsa.AesKeyOk(128) & ~CryptoCnsa.AesKeyOk(192), "AES-256");
		UnitAssert.True(CryptoCnsa.RsaBitsOk(3072) & CryptoCnsa.RsaBitsOk(4096) & ~CryptoCnsa.RsaBitsOk(2048), "RSA от 3072");
		UnitAssert.True(CryptoCnsa.CurveBitsOk(384) & ~CryptoCnsa.CurveBitsOk(256), "P-384");
		UnitAssert.True(CryptoCnsa.VersionOk(772) & ~CryptoCnsa.VersionOk(771) & ~CryptoCnsa.VersionOk(769), "TLS 1.3");
		UnitAssert.True(CryptoCnsa.SuiteOk(4866) & ~CryptoCnsa.SuiteOk(4865) & ~CryptoCnsa.SuiteOk(4867), "набор AES-256");
		UnitAssert.True(CryptoCnsa.GroupOk(4589) & CryptoCnsa.GroupOk(514) & ~CryptoCnsa.GroupOk(24) & ~CryptoCnsa.GroupOk(23) & ~CryptoCnsa.GroupOk(29) & ~CryptoCnsa.GroupOk(4588), "группы");
		UnitAssert.True(CryptoCnsa.SchemeOk(0503H) & CryptoCnsa.SchemeOk(0805H) & ~CryptoCnsa.SchemeOk(0403H) & ~CryptoCnsa.SchemeOk(0807H), "подписи");
		CryptoCnsa.ReasonText({}, s);
		UnitAssert.True(s = "", "причин нет");
		CryptoCnsa.ReasonText({CryptoCnsa.ReasonVersion, CryptoCnsa.ReasonGroup}, s);
		UnitAssert.True(s # "", "причины названы")
	END TestClassifiers;

	PROCEDURE TestHashFactory*;
		VAR h: CryptoHashes.Hash;
	BEGIN
		Fresh;
		h := CryptoHashes.NewHash("CryptoSHA384");
		UnitAssert.True((h # NIL) & (CryptoCnsa.Distinct() = 0), "SHA-384 без предупреждения");
		h := CryptoHashes.NewHash("CryptoSHA256");
		UnitAssert.True((h # NIL) & (CryptoCnsa.Distinct() = 1) & (last = "CryptoSHA256"), "SHA-256 предупреждает");
		h := CryptoHashes.NewHash("CryptoSHA1");
		UnitAssert.True(CryptoCnsa.Distinct() = 2, "SHA-1 предупреждает");
		Done
	END TestHashFactory;

	PROCEDURE TestCipherFactory*;
		VAR c: CryptoCiphers.Cipher; key: ARRAY 32 OF SHORTCHAR; i: INTEGER;
	BEGIN
		FOR i := 0 TO 31 DO key[i] := SHORT(CHR(i)) END;
		Fresh;
		c := CryptoCiphers.NewCipher("CryptoAES");
		c.InitKey(key, 256);
		UnitAssert.True(CryptoCnsa.Distinct() = 0, "AES-256 без предупреждения");
		c := CryptoCiphers.NewCipher("CryptoAES");
		c.InitKey(key, 128);
		UnitAssert.True((CryptoCnsa.Distinct() = 1) & (last = "AES key bits 128"), "AES-128 предупреждает");
		c := CryptoCiphers.NewCipher("CryptoARC4");
		UnitAssert.True((c # NIL) & (CryptoCnsa.Distinct() = 2), "ARC4 предупреждает");
		Done
	END TestCipherFactory;

	PROCEDURE Has (IN alg: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i: INTEGER; s: ARRAY 64 OF SHORTCHAR;
	BEGIN
		FOR i := 0 TO CryptoCnsa.Distinct() - 1 DO
			CryptoCnsa.Seen(i, s);
			IF s = alg THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Has;

	PROCEDURE TestKeyExchange*;
		VAR c: CryptoEC.Curve; kp: CryptoX25519.X25519KeyPair; dh: CryptoDiffieHellman.DH;
	BEGIN
		Fresh;
		c := CryptoEC.P384();
		UnitAssert.True(CryptoCnsa.Distinct() = 0, "P-384 без предупреждения");
		c := CryptoEC.P256();
		UnitAssert.True(Has("ECC P-256"), "P-256 предупреждает");
		CryptoX25519.GenerateKeyPair(kp);
		UnitAssert.True(Has("X25519"), "X25519 предупреждает");
		NEW(dh); dh.Init(0, "dh.ssh.group14");
		UnitAssert.True(Has("DH group under 3072 bits"), "DH 2048 предупреждает");
		Done
	END TestKeyExchange;

	PROCEDURE TestStrictFlag*;
	BEGIN
		UnitAssert.True(~CryptoCnsa.Strict(), "по умолчанию режим CNSA выключен");
		CryptoCnsa.SetStrict(TRUE);
		UnitAssert.True(CryptoCnsa.Strict(), "включён");
		CryptoCnsa.SetStrict(FALSE)
	END TestStrictFlag;

END Crypto_devCnsa.

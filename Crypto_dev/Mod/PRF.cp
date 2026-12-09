MODULE Crypto_devPRF;
(** Эталонный вектор PRF TLS 1.2 (RFC 5246, P_SHA256), сравнение
	постоянного времени и источник энтропии ОС.

	Вектор: secret = 00..2f, label = "master secret", seed = 32 байта
	'A'; ожидаемые 48 байт получены независимой реализацией P_SHA256
	на Python/hmac (см. Crypto_dev/Vectors/prf.txt). *)

	IMPORT TLS := CryptoTLS, U := CryptoUtils, OsRandom := CryptoOsRandom, AO := CryptoAosCompat, UnitAssert;

	PROCEDURE Hex (IN s: ARRAY OF SHORTCHAR; VAR b: ARRAY OF SHORTCHAR; len: INTEGER);
	BEGIN
		U.Hex2Bin(s, 0, b, 0, len)
	END Hex;

	PROCEDURE Same (IN a, b: ARRAY OF SHORTCHAR; len: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < len) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = len
	END Same;

	PROCEDURE TestPRF*;
		VAR secret, seed, out, want: ARRAY 64 OF SHORTCHAR;
	BEGIN
		Hex("000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F" +
			"202122232425262728292A2B2C2D2E2F", secret, 48);
		Hex("4141414141414141414141414141414141414141414141414141414141414141", seed, 32);
		TLS.PRFBytes(secret, "master secret", seed, 48, 32, 48, out);
		Hex("35C4ED36804F98F2F98BACAAC69A4CF747040FD83F39B560B8102E12E9F43A70" +
			"B33428F81A2F665639D4BC62C5C99D24", want, 48);
		UnitAssert.True(Same(out, want, 48), "TLS 1.2 PRF P_SHA256 vector")
	END TestPRF;

	(* Экспортёр TLS 1.2 (RFC 5705): PRF(master_secret, метка, client_random + server_random [+ длина + контекст]).
	   Ожидаемые значения посчитаны независимо (hmac/hashlib Python, P_SHA256/P_SHA384 и MD5 xor SHA-1 TLS 1.0/1.1):
	   master = 00..2f, client_random = 32 байта 'A', server_random = 80..9f. Без контекста, пустой контекст и «abc» —
	   три разных значения (длина контекста входит в seed, только если контекст есть). *)
	PROCEDURE TestExporter12*;
		VAR master, rnd, out, want: ARRAY 64 OF SHORTCHAR; i: INTEGER;
	BEGIN
		FOR i := 0 TO 47 DO master[i] := SHORT(CHR(i)) END;
		FOR i := 0 TO 31 DO rnd[i] := "A"; rnd[32 + i] := SHORT(CHR(80H + i)) END;
		UnitAssert.True(TLS.TLS12Exporter("CryptoSHA256", master, rnd, "EXPORTER-test", 13, "", -1, out, 32), "без контекста");
		Hex("906B17F287AEF2027CCED6281F9DA465FADA7B12C3B11AFCA325B94BEB623FD9", want, 32);
		UnitAssert.True(Same(out, want, 32), "экспортёр SHA-256 без контекста");
		UnitAssert.True(TLS.TLS12Exporter("CryptoSHA256", master, rnd, "EXPORTER-test", 13, "", 0, out, 32), "пустой контекст");
		Hex("882254F399F5DDDB24902404B11F5864EC685517C4222D50F0DADB8BE9662D3A", want, 32);
		UnitAssert.True(Same(out, want, 32), "экспортёр SHA-256, пустой контекст");
		UnitAssert.True(TLS.TLS12Exporter("CryptoSHA256", master, rnd, "EXPORTER-test", 13, "abc", 3, out, 32), "abc");
		Hex("DC9B0019DE40B5895E3501FA3807E21744C54B7932CEE8179CE0160D4F8E52C7", want, 32);
		UnitAssert.True(Same(out, want, 32), "экспортёр SHA-256, контекст abc");
		UnitAssert.True(TLS.TLS12Exporter("CryptoSHA384", master, rnd, "EXPORTER-test", 13, "abc", 3, out, 48), "384");
		Hex("C5F8852E68B5412DA7646647E0CE2F4AEBE23A2F49EAFB5E7B641F351E8030EB" +
			"EAF3F420AF7F18F8897D2BC54447DE92", want, 48);
		UnitAssert.True(Same(out, want, 48), "экспортёр SHA-384, контекст abc");
		UnitAssert.True(TLS.TLS12Exporter("SHA1 XOR MD5", master, rnd, "EXPORTER-test", 13, "", -1, out, 20), "TLS 1.0");
		Hex("0B13F40441A1690DCD67EA3EB099050B4F19A17B", want, 20);
		UnitAssert.True(Same(out, want, 20), "экспортёр MD5 xor SHA-1 (TLS 1.0/1.1)");
		TLS.mutations := {TLS.mutExp12NoCtxLen};
		UnitAssert.True(TLS.TLS12Exporter("CryptoSHA256", master, rnd, "EXPORTER-test", 13, "", 0, out, 32), "порча");
		TLS.mutations := {};
		Hex("882254F399F5DDDB24902404B11F5864EC685517C4222D50F0DADB8BE9662D3A", want, 32);
		UnitAssert.True(~Same(out, want, 32), "порча mutExp12NoCtxLen: пустой контекст как отсутствующий — тест красный");
		UnitAssert.True(~TLS.TLS12Exporter("CryptoSHA256", master, rnd, "EXPORTER-test", 13, "", -1, out, 65), "длина больше out");
		UnitAssert.True(~TLS.TLS12Exporter("CryptoSHA256", master, rnd, "EXPORTER-test", 14, "", -1, out, 32), "метка длиннее массива")
	END TestExporter12;

	PROCEDURE TestConstantTime*;
		VAR a, b: ARRAY 32 OF SHORTCHAR; i: INTEGER; allDiff: BOOLEAN;
	BEGIN
		FOR i := 0 TO 31 DO a[i] := SHORT(CHR(i)); b[i] := SHORT(CHR(i)) END;
		UnitAssert.True(U.EqualBytesCT(a, b, 0, 0, 32), "CT equal");
		allDiff := TRUE;
		FOR i := 0 TO 31 DO
			b[i] := SHORT(CHR(255 - i));
			IF U.EqualBytesCT(a, b, 0, 0, 32) THEN allDiff := FALSE END;
			b[i] := SHORT(CHR(i))
		END;
		UnitAssert.True(allDiff, "CT detects a difference at every position");
		(* две разницы, взаимно гасящиеся по XOR (1 xor 1 = 0): сумма разниц по XOR пропускала подделку подписи RSA,
		   тега GCM и т. п. с вероятностью 1/256 (ADR 0162) *)
		FOR i := 0 TO 31 DO a[i] := 0X; b[i] := 0X END;
		b[3] := 1X; b[7] := 1X;
		UnitAssert.True(~U.EqualBytesCT(a, b, 0, 0, 32), "CT: differences cancelling by XOR are still a difference")
	END TestConstantTime;

	PROCEDURE TestDefaults*;
		VAR suites : ARRAY 20 OF AO.SIGNED32; n : AO.SIZE;
	BEGIN
		TLS.DefaultSuites(suites, n);
		UnitAssert.EqualInt(9, n, "nine default suites");
		IF n >= 9 THEN
			(* TLS 1.3 идёт первой, затем ECDHE+AEAD TLS 1.2. *)
			UnitAssert.EqualInt(1302H, suites[0], "default 1: TLS_AES_256_GCM_SHA384");
			UnitAssert.EqualInt(1303H, suites[1], "default 2: TLS_CHACHA20_POLY1305_SHA256");
			UnitAssert.EqualInt(1301H, suites[2], "default 3: TLS_AES_128_GCM_SHA256");
			UnitAssert.EqualInt(0C02CH, suites[3], "default 4: ECDHE-ECDSA-AES256-GCM-SHA384");
			UnitAssert.EqualInt(0C030H, suites[4], "default 5: ECDHE-RSA-AES256-GCM-SHA384");
			UnitAssert.EqualInt(0CCA9H, suites[5], "default 6: ECDHE-ECDSA-CHACHA20-POLY1305-SHA256");
			UnitAssert.EqualInt(0CCA8H, suites[6], "default 7: ECDHE-RSA-CHACHA20-POLY1305-SHA256");
			UnitAssert.EqualInt(0C02BH, suites[7], "default 8: ECDHE-ECDSA-AES128-GCM-SHA256");
			UnitAssert.EqualInt(0C02FH, suites[8], "default 9: ECDHE-RSA-AES128-GCM-SHA256")
		END
	END TestDefaults;

	PROCEDURE TestEntropy*;
		VAR a, b: ARRAY 64 OF SHORTCHAR; i, same, zeros: INTEGER; ok: BOOLEAN;
	BEGIN
		ok := OsRandom.Fill(a, 0, 32);
		UnitAssert.True(ok, "/dev/urandom readable");
		ok := OsRandom.Fill(b, 0, 32);
		UnitAssert.True(ok, "/dev/urandom readable twice");
		same := 0; zeros := 0;
		FOR i := 0 TO 31 DO
			IF a[i] = b[i] THEN INC(same) END;
			IF a[i] = 0X THEN INC(zeros) END
		END;
		UnitAssert.True(same < 32, "two OS entropy blocks differ");
		UnitAssert.True(zeros < 32, "OS entropy is not all zero");
		UnitAssert.True(~OsRandom.Fill(a, 60, 8), "Fill checks bounds")
	END TestEntropy;

END Crypto_devPRF.

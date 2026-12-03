MODULE Crypto_devRSA;
(** Тест RSA: генерация ключей, подпись и проверка.

	Простые числа 512 бит дают модуль 1024 бита. Тест помечен TestSlow,
	потому что поиск простых чисел занимает время. *)

	IMPORT CryptoRSA, CryptoPrimes, BN := CryptoAosBigNumbers, Services, StdLog, UnitAssert;

	PROCEDURE TestSlowRSA*;
		CONST Size = 1024;
		VAR pub, priv: CryptoRSA.Key;
			p, q, e, signature: BN.BigNumber;
			digest: ARRAY 64 OF SHORTCHAR;
	BEGIN
		p := CryptoPrimes.NewPrime(Size DIV 2, FALSE);
		q := CryptoPrimes.NewPrime(Size DIV 2, FALSE);
		BN.AssignInt(e, 3);
		CryptoRSA.MakeKeys(p, q, e, "Test Key", pub, priv);
		digest := "Everyone gets Friday off her panties.";
		signature := priv.Sign(digest, 32);
		UnitAssert.NotNil(signature, "RSA signature");
		IF signature # NIL THEN
			UnitAssert.True(pub.Verify(digest, 32, signature), "RSA sign and verify")
		END
	END TestSlowRSA;

	PROCEDURE TestSlowBlinding*;
		(* ослепление не меняет результата: подпись одного хэша повторяется, расшифровка возвращает исходное;
		   цена ослепления (степень по e и обращение по модулю) против всей подписи печатается в журнал *)
		CONST Size = 1024; Rounds = 200;
		VAR pub, priv: CryptoRSA.Key;
			p, q, e, s1, s2, m, c, d, r, rinv, rb: BN.BigNumber;
			digest: ARRAY 64 OF SHORTCHAR; i: INTEGER; t0, tSign, tBlind: LONGINT;
	BEGIN
		p := CryptoPrimes.NewPrime(Size DIV 2, FALSE);
		q := CryptoPrimes.NewPrime(Size DIV 2, FALSE);
		BN.AssignInt(e, 65537);
		CryptoRSA.MakeKeys(p, q, e, "Blind", pub, priv);
		digest := "Blinding must not change the signature";
		s1 := priv.Sign(digest, 32); s2 := priv.Sign(digest, 32);
		UnitAssert.True(BN.Cmp(s1, s2) = 0, "подпись повторяется");
		UnitAssert.True(pub.Verify(digest, 32, s1), "подпись верна");
		BN.AssignInt(m, 123456789);
		c := pub.Encrypt(m); d := priv.Decrypt(c);
		UnitAssert.True(BN.Cmp(d, m) = 0, "расшифровка возвращает исходное");
		t0 := Services.Ticks();
		FOR i := 1 TO Rounds DO s1 := priv.Sign(digest, 32) END;
		tSign := Services.Ticks() - t0;
		BN.AssignInt(r, 987654321);
		t0 := Services.Ticks();
		FOR i := 1 TO Rounds DO
			rinv := BN.ModInverse(r, pub.modulus); rb := BN.ModExp(r, pub.exponent, pub.modulus)
		END;
		tBlind := Services.Ticks() - t0;
		StdLog.String("RSA-1024 e=65537: подпись с ослеплением "); StdLog.Int(SHORT(tSign));
		StdLog.String(" мс на "); StdLog.Int(Rounds); StdLog.String("; из них обращение и степень по e "); StdLog.Int(SHORT(tBlind));
		StdLog.String(" мс"); StdLog.Ln
	END TestSlowBlinding;

END Crypto_devRSA.

MODULE CryptoOsRandom__Win;
(** Windows-делегат CryptoOsRandom: BCryptGenRandom (bcrypt.dll) с системным ГСЧ (BCRYPT_USE_SYSTEM_PREFERRED_RNG).
	Кусками по 4 КБ: под wine 9.0 вызов с куском 64 КБ возвращает 0 и оставляет буфер нулевым (замер 03.12.2026,
	тест Crypto_devOsRandom.TestBigChunk); на настоящей Windows ограничения нет, но кусок мал и цена нулевая. *)

	IMPORT SYSTEM, B := WinBCrypt, AO := CryptoAosCompat, CryptoOsRandom;

	CONST
		chunk = 4096;

	TYPE
		Impl = POINTER TO RECORD (CryptoOsRandom.Hook) END;

	PROCEDURE (h: Impl) Fill (VAR buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE): BOOLEAN;
		VAR done, n: AO.SIZE;
	BEGIN
		done := 0;
		WHILE done < len DO
			n := len - done; IF n > chunk THEN n := chunk END;
			IF B.BCryptGenRandom(0, SYSTEM.ADR(buf[ofs + done]), SHORT(n), B.BCRYPT_USE_SYSTEM_PREFERRED_RNG) # 0 THEN RETURN FALSE END;
			INC(done, n)
		END;
		RETURN TRUE
	END Fill;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); CryptoOsRandom.Set(h)
	END Init;

BEGIN
	Init
END CryptoOsRandom__Win.

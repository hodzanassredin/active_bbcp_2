MODULE Crypto_devLMS;
(** LMS и HSS (RFC 8554): тестовые примеры приложения F (два уровня, H5 + W8 и H10 + W4), проверка одной подписи LMS верхнего
	уровня, порча каждой области подписи, ключа и сообщения, подписи не той длины, неизвестные типы. *)

	IMPORT CryptoLMS, CryptoUtils, D := Crypto_devLMSData, UnitAssert;

	TYPE Bytes = POINTER TO ARRAY OF SHORTCHAR;

	PROCEDURE StrLen (IN s: ARRAY OF SHORTCHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END; RETURN i
	END StrLen;

	PROCEDURE Hex (IN s: ARRAY OF SHORTCHAR): Bytes;
		VAR b: Bytes; n: INTEGER;
	BEGIN
		n := StrLen(s) DIV 2; NEW(b, MAX(n, 1)); IF n > 0 THEN CryptoUtils.Hex2Bin(s, 0, b^, 0, n) END; RETURN b
	END Hex;

	PROCEDURE Sub (a: Bytes; o, n: INTEGER): Bytes;
		VAR b: Bytes; i: INTEGER;
	BEGIN
		NEW(b, n); FOR i := 0 TO n - 1 DO b[i] := a[o + i] END; RETURN b
	END Sub;

	PROCEDURE Flip (a: Bytes; o: INTEGER): Bytes;
		VAR b: Bytes;
	BEGIN
		b := Sub(a, 0, LEN(a^)); b[o] := SHORT(CHR((ORD(b[o]) + 1) MOD 256)); RETURN b
	END Flip;

	PROCEDURE Case (IN pub, msg, sig: ARRAY OF SHORTCHAR; IN nm: ARRAY OF CHAR);
		VAR p, m, s, t: Bytes; n, ml, i, o: INTEGER;
	BEGIN
		p := Hex(pub); m := Hex(msg); s := Hex(sig); n := LEN(s^); ml := StrLen(msg) DIV 2;
		UnitAssert.True(CryptoLMS.Verify(p^, 60, m^, ml, s^, n), nm + ": подпись из RFC годна");
		(* порча: Nspk, q первого уровня, тип LM-OTS, C, y, путь, ключ второго уровня, последняя подпись *)
		FOR i := 0 TO 6 DO
			CASE i OF
				0: o := 3
			| 1: o := 7
			| 2: o := 11
			| 3: o := 20
			| 4: o := 100
			| 5: o := n DIV 2
			| 6: o := n - 1
			END;
			t := Flip(s, o);
			UnitAssert.True(~CryptoLMS.Verify(p^, 60, m^, ml, t^, n), nm + ": порча подписи в одной из областей")
		END;
		t := Flip(m, 0);
		UnitAssert.True(~CryptoLMS.Verify(p^, 60, t^, ml, s^, n), nm + ": порча сообщения");
		t := Flip(p, 30);
		UnitAssert.True(~CryptoLMS.Verify(t^, 60, m^, ml, s^, n), nm + ": порча корня ключа");
		t := Flip(p, 3);
		UnitAssert.True(~CryptoLMS.Verify(t^, 60, m^, ml, s^, n), nm + ": другое число уровней");
		t := Sub(s, 0, n - 1);
		UnitAssert.True(~CryptoLMS.Verify(p^, 60, m^, ml, t^, n - 1), nm + ": подпись короче");
		NEW(t, n + 1); FOR i := 0 TO n - 1 DO t[i] := s[i] END;
		UnitAssert.True(~CryptoLMS.Verify(p^, 60, m^, ml, t^, n + 1), nm + ": подпись длиннее");
		UnitAssert.True(~CryptoLMS.Verify(p^, 59, m^, ml, s^, n), nm + ": короткий ключ");
		UnitAssert.True(~CryptoLMS.Verify(p^, 60, m^, ml, s^, 3), nm + ": обрубок подписи")
	END Case;

	PROCEDURE TestRfc8554*;
	BEGIN
		Case(D.T1_pub, D.T1_msg, D.T1_sig, "случай 1 (H5, W8)");
		Case(D.T2_pub, D.T2_msg, D.T2_sig, "случай 2 (H10, W4)")
	END TestRfc8554;

	(* Подпись верхнего уровня как отдельная подпись LMS: сообщение — ключ второго уровня (56 байт после неё). *)
	PROCEDURE Single (IN pub, sig: ARRAY OF SHORTCHAR; ol, h: INTEGER; IN nm: ARRAY OF CHAR);
		VAR p, s, k, l0, nxt, t: Bytes; sl: INTEGER;
	BEGIN
		p := Hex(pub); s := Hex(sig); sl := 4 + ol + 4 + 32 * h + 4;
		k := Sub(p, 4, 56);
		l0 := Sub(s, 4, sl - 4); nxt := Sub(s, sl, 56);
		UnitAssert.True(CryptoLMS.VerifyLms(k^, nxt^, 56, l0^, LEN(l0^)), nm + ": подпись LMS верхнего уровня");
		t := Flip(nxt, 5);
		UnitAssert.True(~CryptoLMS.VerifyLms(k^, t^, 56, l0^, LEN(l0^)), nm + ": чужое сообщение");
		UnitAssert.True(~CryptoLMS.VerifyLms(k^, nxt^, 56, l0^, LEN(l0^) - 1), nm + ": подпись короче")
	END Single;

	PROCEDURE TestSingle*;
	BEGIN
		Single(D.T1_pub, D.T1_sig, 4 + 32 + 32 * 34, 5, "случай 1");
		Single(D.T2_pub, D.T2_sig, 4 + 32 + 32 * 67, 10, "случай 2")
	END TestSingle;

END Crypto_devLMS.

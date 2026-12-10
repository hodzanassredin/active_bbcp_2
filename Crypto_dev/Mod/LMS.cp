MODULE Crypto_devLMS;
(** LMS и HSS (RFC 8554): тестовые примеры приложения F (два уровня, H5 + W8 и H10 + W4), проверка одной подписи LMS
	верхнего уровня, порча каждой области подписи, ключа и сообщения, подписи не той длины, неизвестные типы;
	подпись по закрытому ключу примера 2 (совпадение с подписью RFC байт в байт), состояние счётчика листьев
	(сохранение до выдачи подписи, невозможность повторного использования листа, отказ при потерянном, испорченном
	и чужом состоянии, восстановление после сбоя, переполнение уровня, исчерпание ключа), хранилище в файле. Наборы SP 800-208 (RFC 9858): SHA-256/192 и SHAKE256 с n = 24 и 32 — примеры
	приложения A (проверка, порча, подпись байт в байт), смешение семейств и длин уровней. *)

	IMPORT CryptoLMS, CryptoUtils, Cnsa := CryptoCnsa, SigState := CryptoSigState, FileSync := CryptoFileSync, Files, Kernel, Log := StdLog, D := Crypto_devLMSData, M := Crypto_devLMSMoreData,
		UnitAssert, UnitRunner;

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

	PROCEDURE Rd32 (IN b: ARRAY OF SHORTCHAR; ofs: INTEGER): INTEGER;
	BEGIN
		RETURN ((ORD(b[ofs]) * 256 + ORD(b[ofs + 1])) * 256 + ORD(b[ofs + 2])) * 256 + ORD(b[ofs + 3])
	END Rd32;

	PROCEDURE Same (a: Bytes; IN b: ARRAY OF SHORTCHAR; n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF LEN(a^) # n THEN RETURN FALSE END;
		i := 0;
		WHILE (i < n) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = n
	END Same;

	PROCEDURE SameBytes (a, b: Bytes): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF LEN(a^) # LEN(b^) THEN RETURN FALSE END;
		i := 0;
		WHILE (i < LEN(a^)) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = LEN(a^)
	END SameBytes;

	(* ---- подпись ---- *)

	PROCEDURE Key2 (IN i0, seed: ARRAY OF SHORTCHAR; l0, o0, l1, o1: INTEGER; VAR priv: ARRAY OF SHORTCHAR;
			VAR plen: INTEGER);
		VAR lms, ots: ARRAY 2 OF INTEGER; a, b: Bytes;
	BEGIN
		lms[0] := l0; lms[1] := l1; ots[0] := o0; ots[1] := o1;
		a := Hex(i0); b := Hex(seed);
		UnitAssert.True(CryptoLMS.KeyFromSeed(2, lms, ots, a^, b^, priv, plen), "закрытый ключ HSS из I и SEED")
	END Key2;

	PROCEDURE TestSignRfc8554*;
		(** пример 2 RFC 8554: подпись по закрытому ключу RFC, счётчики (3, 4), C выводится из ключа *)
		VAR priv: ARRAY 128 OF SHORTCHAR; plen, pubLen, res, slen, n, i: INTEGER;
			store: SigState.MemStore; s: CryptoLMS.Signer; pub: ARRAY 60 OF SHORTCHAR;
			msg, want: Bytes; sig: POINTER TO ARRAY OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		Key2(D.T2_I_top, D.T2_seed_top, 6, 3, 5, 4, priv, plen);
		UnitAssert.EqualInt(68, plen, "длина закрытого ключа");
		UnitAssert.EqualInt(3860, CryptoLMS.HssSigLen(priv, plen), "длина подписи HSS по ключу");
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, plen, store), "начальное состояние");
		s := CryptoLMS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoLMS.Ok, res, "подписывающий создан");
		UnitAssert.NotNil(s, "подписывающий");
		UnitAssert.True(s.PublicKey(pub, pubLen), "открытый ключ построен");
		UnitAssert.True(Same(Hex(D.T2_pub), pub, 60), "открытый ключ совпадает с RFC");
		UnitAssert.EqualInt(0, s.Leaf(0), "счётчик верхнего уровня с нуля");
		(* 33 приращения на лист родителя (32 листа и подпись, открывающая новое дерево): 3·33 + 1 + 3 = 100 → (3, 4) *)
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Reserve(100), "сжечь 100 листьев: (0, 0) → (3, 4)");
		UnitAssert.EqualInt(3, s.Leaf(0), "лист верхнего уровня 3");
		UnitAssert.EqualInt(4, s.Leaf(1), "лист нижнего уровня 4");
		msg := Hex(D.T2_msg);
		NEW(sig, 3860);
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg^, LEN(msg^), "", 0, sig^, slen), "подпись выдана");
		want := Hex(D.T2_sig);
		UnitAssert.EqualInt(3860, slen, "длина подписи HSS");
		UnitAssert.True(SameBytes(want, sig), "подпись совпадает с RFC байт в байт");
		UnitAssert.True(CryptoLMS.Verify(pub, 60, msg^, LEN(msg^), sig^, slen), "своя подпись проверяется");
		UnitAssert.EqualInt(3, s.Leaf(0), "лист родителя не сдвигается, пока не полон потомок");
		UnitAssert.EqualInt(5, s.Leaf(1), "нижний счётчик сохранён до выдачи подписи: 4 → 5");
		(* следующая подпись — другой лист: подписи не совпадают *)
		n := slen;
		NEW(want, n);
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg^, LEN(msg^), "", 0, want^, slen), "вторая подпись выдана");
		ok := TRUE;
		FOR i := 0 TO n - 1 DO IF want[i] # sig[i] THEN ok := FALSE END END;
		UnitAssert.True(~ok, "повторное использование листа невозможно: подписи различны")
	END TestSignRfc8554;

	PROCEDURE TestSignRoundtrip*;
		(** свой ключ (H5 + W8 на обоих уровнях): подписи с явной случайностью C и с выводом C, проверка, порча *)
		VAR priv: ARRAY 128 OF SHORTCHAR; plen, pubLen, res, slen, i, j: INTEGER;
			store: SigState.MemStore; s: CryptoLMS.Signer; pub: ARRAY 60 OF SHORTCHAR;
			msg: ARRAY 40 OF SHORTCHAR; rnd: ARRAY 64 OF SHORTCHAR; sig, bad: Bytes;
	BEGIN
		FOR i := 0 TO 15 DO msg[i] := SHORT(CHR(65 + i)) END;
		FOR i := 0 TO 63 DO rnd[i] := SHORT(CHR((i * 7 + 3) MOD 256)) END;
		Key2("000102030405060708090A0B0C0D0E0F", "1F1E1D1C1B1A191817161514131211100F0E0D0C0B0A09080706050403020100",
			5, 4, 5, 4, priv, plen);
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, plen, store), "начальное состояние");
		s := CryptoLMS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoLMS.Ok, res, "подписывающий создан");
		UnitAssert.True(s.PublicKey(pub, pubLen), "открытый ключ");
		NEW(sig, 4000); NEW(bad, 4000);
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 16, rnd, 64, sig^, slen), "подпись с явной C");
		UnitAssert.True(CryptoLMS.Verify(pub, 60, msg, 16, sig^, slen), "подпись с явной C проверяется");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 16, "", 0, sig^, slen), "подпись с выводом C");
		UnitAssert.True(CryptoLMS.Verify(pub, 60, msg, 16, sig^, slen), "подпись с выводом C проверяется");
		UnitAssert.True(~CryptoLMS.Verify(pub, 60, msg, 15, sig^, slen), "чужое сообщение не проверяется");
		UnitAssert.True(~CryptoLMS.Verify(pub, 60, msg, 16, sig^, slen - 1), "подпись короче не проверяется");
		(* порча: Nspk, q, тип LM-OTS, C, y, тип LMS, путь, ключ нижнего уровня *)
		FOR j := 0 TO 7 DO
			CASE j OF
				0: i := 3
			| 1: i := 7
			| 2: i := 11
			| 3: i := 20
			| 4: i := 100
			| 5: i := 4 + 4 + 32 + 32 * 34
			| 6: i := slen - 1
			| 7: i := slen DIV 2
			END;
			bad := Sub(sig, 0, slen);
			bad[i] := SHORT(CHR((ORD(bad[i]) + 1) MOD 256));
			UnitAssert.True(~CryptoLMS.Verify(pub, 60, msg, 16, bad^, slen), "порча подписи не проверяется")
		END
	END TestSignRoundtrip;

	PROCEDURE TestStateOrder*;
		(** счётчик сохраняется ДО выдачи подписи; сбой записи и сбой после записи лист не возвращают *)
		VAR priv: ARRAY 128 OF SHORTCHAR; plen, res, slen, q, n: INTEGER; store: SigState.MemStore; s: CryptoLMS.Signer;
			msg: ARRAY 8 OF SHORTCHAR; sig: ARRAY 4000 OF SHORTCHAR; small: ARRAY 100 OF SHORTCHAR;
	BEGIN
		FOR q := 0 TO 7 DO msg[q] := SHORT(CHR(48 + q)) END;
		Key2("0F0E0D0C0B0A09080706050403020100", "000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F",
			5, 4, 5, 4, priv, plen);
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, plen, store), "начальное состояние");
		UnitAssert.EqualInt(CryptoLMS.StateExists, CryptoLMS.InitState(priv, plen, store), "состояние не пересоздаётся");
		s := CryptoLMS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoLMS.Ok, res, "подписывающий создан");
		(* отказ записи состояния: подписи нет, счётчик не сдвинут *)
		store.SetFail(TRUE, FALSE);
		UnitAssert.EqualInt(CryptoLMS.StateFailed, s.Sign(msg, 8, "", 0, sig, slen), "запись состояния не удалась — подписи нет");
		UnitAssert.EqualInt(0, slen, "подпись не выдана");
		UnitAssert.EqualInt(0, s.Leaf(1), "счётчик не сдвинут");
		store.SetFail(FALSE, FALSE);
		(* сбой после записи состояния (буфер подписи мал): лист сожжён, следующая подпись — на другом листе *)
		UnitAssert.EqualInt(CryptoLMS.BadArg, s.Sign(msg, 8, "", 0, small, n), "буфер мал — подписи нет");
		UnitAssert.EqualInt(1, s.Leaf(1), "лист сожжён: счётчик уже сохранён");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "следующая подпись выдана");
		UnitAssert.EqualInt(2, s.Leaf(1), "счётчик снова сдвинут");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "третья подпись выдана");
		UnitAssert.EqualInt(3, s.Leaf(1), "счётчик 3");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Reserve(5), "сжечь пять листьев");
		UnitAssert.EqualInt(8, s.Leaf(1), "счётчик 8");
		UnitAssert.EqualInt(CryptoLMS.BadArg, s.Reserve(0), "нулевой резерв отвергнут")
	END TestStateOrder;

	PROCEDURE TestStateRefuse*;
		(** потерянное, испорченное и чужое состояние — отказ подписывать, а не подпись с нуля *)
		VAR priv, other: ARRAY 128 OF SHORTCHAR; plen, plen2, res, slen: INTEGER; store, store2: SigState.MemStore;
			s: CryptoLMS.Signer; msg: ARRAY 8 OF SHORTCHAR; sig: ARRAY 4000 OF SHORTCHAR; i: INTEGER;
	BEGIN
		FOR i := 0 TO 7 DO msg[i] := SHORT(CHR(48 + i)) END;
		Key2("000102030405060708090A0B0C0D0E0F", "1F1E1D1C1B1A191817161514131211100F0E0D0C0B0A09080706050403020100",
			5, 4, 5, 4, priv, plen);
		Key2("0F0E0D0C0B0A09080706050403020100", "000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F",
			5, 4, 5, 4, other, plen2);
		(* состояния нет *)
		store := SigState.NewMemStore();
		s := CryptoLMS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoLMS.BadState, res, "без состояния подписывающего нет");
		UnitAssert.True(s = NIL, "подписывающий не создан");
		(* состояние чужого ключа *)
		UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(other, plen2, store), "состояние чужого ключа создано");
		s := CryptoLMS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoLMS.BadState, res, "чужое состояние отвергнуто");
		(* состояние не прочитать *)
		store2 := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, plen, store2), "состояние создано");
		store2.SetFail(FALSE, TRUE);
		s := CryptoLMS.NewSigner(priv, plen, store2, res);
		UnitAssert.EqualInt(CryptoLMS.BadState, res, "нечитаемое состояние отвергнуто");
		store2.SetFail(FALSE, FALSE);
		s := CryptoLMS.NewSigner(priv, plen, store2, res);
		UnitAssert.EqualInt(CryptoLMS.Ok, res, "состояние снова читается");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "подпись выдана");
		store2.SetFail(FALSE, TRUE);
		UnitAssert.EqualInt(CryptoLMS.BadState, s.Sign(msg, 8, "", 0, sig, slen), "состояние пропало — подписи нет");
		store2.SetFail(FALSE, FALSE);
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "после восстановления подпись выдана");
		(* неверный ключ *)
		s := CryptoLMS.NewSigner(priv, plen - 1, store2, res);
		UnitAssert.EqualInt(CryptoLMS.BadKey, res, "обрезанный ключ отвергнут");
		s := CryptoLMS.NewSigner(priv, plen, NIL, res);
		UnitAssert.EqualInt(CryptoLMS.BadArg, res, "без хранилища подписывающего нет")
	END TestStateRefuse;

	PROCEDURE TestRollover*;
		(** переполнение нижнего уровня: новый лист родителя и новое дочернее дерево, подписи проверяются *)
		VAR priv: ARRAY 128 OF SHORTCHAR; plen, pubLen, res, slen, i: INTEGER; store: SigState.MemStore;
			s: CryptoLMS.Signer; pub: ARRAY 60 OF SHORTCHAR; msg: ARRAY 8 OF SHORTCHAR; sig: ARRAY 4000 OF SHORTCHAR;
	BEGIN
		Key2("000102030405060708090A0B0C0D0E0F", "1F1E1D1C1B1A191817161514131211100F0E0D0C0B0A09080706050403020100",
			5, 4, 5, 4, priv, plen);
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, plen, store), "начальное состояние");
		s := CryptoLMS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoLMS.Ok, res, "подписывающий создан");
		UnitAssert.True(s.PublicKey(pub, pubLen), "открытый ключ");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Reserve(30), "сжечь 30 листьев нижнего уровня");
		UnitAssert.EqualInt(0, s.Leaf(0), "верхний лист 0");
		UnitAssert.EqualInt(30, s.Leaf(1), "нижний лист 30");
		FOR i := 0 TO 3 DO
			msg[0] := SHORT(CHR(65 + i)); msg[1] := SHORT(CHR(48 + i));
			UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "подпись через границу дерева");
			UnitAssert.True(CryptoLMS.Verify(pub, 60, msg, 8, sig, slen), "подпись через границу дерева проверяется");
			(* лист в подписи: верхний уровень — 4 байта с начала, нижний — с 4 + 1292 + 56 *)
			UnitAssert.EqualInt(i DIV 2, Rd32(sig, 4), "лист родителя в подписи не повторяется");
			UnitAssert.EqualInt((30 + i) MOD 32, Rd32(sig, 1352), "лист нижнего уровня в подписи");
			IF i = 2 THEN
				UnitAssert.EqualInt(1, s.Leaf(0), "после 32-го листа родитель сдвинут")
			END
		END;
		UnitAssert.EqualInt(1, s.Leaf(0), "верхний лист 1");
		UnitAssert.EqualInt(2, s.Leaf(1), "нижний лист нового дерева 2")
	END TestRollover;

	PROCEDURE TestExhaustion*;
		(** исчерпание ключа: последний лист подписывает, дальше — отказ, состояние не меняется *)
		VAR priv: ARRAY 128 OF SHORTCHAR; plen, res, slen, i: INTEGER; store: SigState.MemStore; s: CryptoLMS.Signer;
			msg: ARRAY 8 OF SHORTCHAR; sig: ARRAY 4000 OF SHORTCHAR; lms, ots: ARRAY 1 OF INTEGER;
			i0, seed: Bytes;
	BEGIN
		lms[0] := 5; ots[0] := 4;
		i0 := Hex("000102030405060708090A0B0C0D0E0F");
		seed := Hex("1F1E1D1C1B1A191817161514131211100F0E0D0C0B0A09080706050403020100");
		UnitAssert.True(CryptoLMS.KeyFromSeed(1, lms, ots, i0^, seed^, priv, plen), "ключ одного уровня");
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, plen, store), "начальное состояние");
		s := CryptoLMS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoLMS.Ok, res, "подписывающий создан");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Reserve(30), "сжечь 30 из 32 листьев");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "лист 30");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "лист 31 — последний");
		UnitAssert.EqualInt(32, s.Leaf(0), "все 32 листа использованы");
		UnitAssert.EqualInt(CryptoLMS.Exhausted, s.Sign(msg, 8, "", 0, sig, slen), "листьев больше нет");
		UnitAssert.EqualInt(32, s.Leaf(0), "состояние не изменилось");
		UnitAssert.EqualInt(CryptoLMS.Exhausted, s.Reserve(1), "резерв при исчерпанном ключе отвергнут");
		FOR i := 0 TO 7 DO msg[i] := SHORT(CHR(48 + i)) END
	END TestExhaustion;

	PROCEDURE ReadFile (IN path: ARRAY OF CHAR; IN name: Files.Name; VAR b: ARRAY OF SHORTCHAR; VAR len: INTEGER): BOOLEAN;
		VAR f: Files.File; r: Files.Reader; n, i: INTEGER; bytes: ARRAY 256 OF BYTE; loc: Files.Locator;
	BEGIN
		len := 0; loc := Files.dir.This(path);
		f := Files.dir.Old(loc, name, Files.shared);
		IF f = NIL THEN RETURN FALSE END;
		n := f.Length();
		IF (n < 1) OR (n > LEN(b)) THEN f.Close; RETURN FALSE END;
		r := f.NewReader(NIL); r.SetPos(0); r.ReadBytes(bytes, 0, n); f.Close;
		FOR i := 0 TO n - 1 DO b[i] := SHORT(CHR(bytes[i])) END;
		len := n;
		RETURN TRUE
	END ReadFile;

	PROCEDURE WriteFile (IN path: ARRAY OF CHAR; IN name: Files.Name; IN b: ARRAY OF SHORTCHAR; len: INTEGER): BOOLEAN;
		VAR f: Files.File; w: Files.Writer; i, res: INTEGER; bytes: ARRAY 256 OF BYTE; loc: Files.Locator;
	BEGIN
		loc := Files.dir.This(path);
		FOR i := 0 TO len - 1 DO bytes[i] := SHORT(ORD(b[i])) END;
		Files.dir.Delete(loc, name);
		f := Files.dir.New(loc, Files.dontAsk);
		IF f = NIL THEN RETURN FALSE END;
		w := f.NewWriter(NIL); w.WriteBytes(bytes, 0, len);
		f.Register(name, "", Files.dontAsk, res);
		RETURN res = 0
	END WriteFile;

	PROCEDURE TestFileStore*;
		(** состояние в файле: перезапуск процесса, оборванная запись под временным именем, порча файла *)
		VAR priv, other: ARRAY 128 OF SHORTCHAR; plen, plen2, res, slen, n, i: INTEGER; path: ARRAY 64 OF CHAR;
			fs, fs2: SigState.FileStore; s: CryptoLMS.Signer; msg: ARRAY 8 OF SHORTCHAR; sig: ARRAY 4000 OF SHORTCHAR;
			blob: ARRAY 256 OF SHORTCHAR; name, tmp: Files.Name;
	BEGIN
		FOR i := 0 TO 7 DO msg[i] := SHORT(CHR(48 + i)) END;
		UnitRunner.TempDir(path);
		name := "lms-state.bin"; tmp := "lms-state.bin~t";
		Key2("000102030405060708090A0B0C0D0E0F", "1F1E1D1C1B1A191817161514131211100F0E0D0C0B0A09080706050403020100",
			5, 4, 5, 4, priv, plen);
		Key2("0F0E0D0C0B0A09080706050403020100", "000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F",
			5, 4, 5, 4, other, plen2);
		fs := SigState.NewFileStore(path, name);
		UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, plen, fs), "состояние в файле создано");
		s := CryptoLMS.NewSigner(priv, plen, fs, res);
		UnitAssert.EqualInt(CryptoLMS.Ok, res, "подписывающий из файла");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "подпись выдана");
		UnitAssert.EqualInt(1, s.Leaf(1), "счётчик в файле 1");
		(* новый процесс: состояние читается из файла, счётчик не откатился *)
		fs2 := SigState.NewFileStore(path, name);
		s := CryptoLMS.NewSigner(priv, plen, fs2, res);
		UnitAssert.EqualInt(CryptoLMS.Ok, res, "подписывающий после перезапуска");
		UnitAssert.EqualInt(1, s.Leaf(1), "счётчик после перезапуска 1");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "подпись после перезапуска");
		UnitAssert.EqualInt(2, s.Leaf(1), "счётчик 2");
		(* оборванная запись под временным именем не мешает: основной файл цел *)
		UnitAssert.True(WriteFile(path, tmp, blob, 20), "обрывок записи под временным именем");
		UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 8, "", 0, sig, slen), "подпись после обрыва записи");
		UnitAssert.EqualInt(3, s.Leaf(1), "счётчик 3");
		(* чужой ключ с тем же файлом состояния *)
		s := CryptoLMS.NewSigner(other, plen2, fs2, res);
		UnitAssert.EqualInt(CryptoLMS.BadState, res, "чужой ключ с этим состоянием отвергнут");
		(* порча файла состояния *)
		UnitAssert.True(ReadFile(path, name, blob, n), "файл состояния прочитан");
		blob[20] := SHORT(CHR((ORD(blob[20]) + 1) MOD 256));
		UnitAssert.True(WriteFile(path, name, blob, n), "файл состояния испорчен");
		s := CryptoLMS.NewSigner(priv, plen, fs2, res);
		UnitAssert.EqualInt(CryptoLMS.BadState, res, "испорченное состояние отвергнуто");
		Files.dir.Delete(Files.dir.This(path), name);
		Files.dir.Delete(Files.dir.This(path), tmp)
	END TestFileStore;

	PROCEDURE TestFileSync*;
		(** FileStore.Save сбрасывает временный файл на диск до переименования (CryptoFileSync); sync := FALSE и порча
			mutNoSync — без сброса; сброс несуществующего файла — отказ *)
		VAR path: ARRAY 64 OF CHAR; fs: SigState.FileStore; blob: ARRAY 64 OF SHORTCHAR; n0, d0, i: INTEGER;
			loc: Files.Locator; name, tmp: Files.Name;
	BEGIN
		UnitRunner.TempDir(path); loc := Files.dir.This(path);
		name := "sync-state.bin"; tmp := "sync-state.bin~t";
		UnitAssert.True(FileSync.hook # NIL, "делегат сброса на этой платформе есть");
		FOR i := 0 TO 47 DO blob[i] := SHORT(CHR(i)) END;
		fs := SigState.NewFileStore(path, name);
		n0 := SigState.syncs; d0 := SigState.dirSyncs;
		UnitAssert.True(fs.Save(blob, 48), "состояние записано");
		UnitAssert.EqualInt(n0 + 1, SigState.syncs, "файл сброшен на диск один раз");
		UnitAssert.EqualInt(d0 + 1, SigState.dirSyncs, "каталог сброшен после переименования");
		UnitAssert.True(fs.Save(blob, 48), "вторая запись");
		UnitAssert.EqualInt(n0 + 2, SigState.syncs, "второй сброс");
		SigState.sync := FALSE;
		UnitAssert.True(fs.Save(blob, 48), "запись без сброса");
		SigState.sync := TRUE;
		UnitAssert.EqualInt(n0 + 2, SigState.syncs, "sync = FALSE не сбрасывает");
		UnitAssert.True(~FileSync.File(loc, "no-such-file.bin"), "сброс несуществующего файла — отказ");
		UnitAssert.True(FileSync.File(loc, name), "сброс существующего файла");
		Files.dir.Delete(loc, name); Files.dir.Delete(loc, tmp)
	END TestFileSync;

	PROCEDURE BenchSave* (IN path: ARRAY OF CHAR);
		(** Замер FileStore.Save в каталоге path (должен быть): 200 записей со сбросом и 200 без, мкс на запись — в Log.
			Команда: Crypto_devLMS.BenchSave('/каталог'). *)
		VAR fs: SigState.FileStore; blob: ARRAY 64 OF SHORTCHAR; i, k, n: INTEGER; t0, t1: LONGINT;
	BEGIN
		FOR i := 0 TO 47 DO blob[i] := SHORT(CHR(i)) END;
		fs := SigState.NewFileStore(path, "bench-state.bin");
		n := 200;
		FOR k := 0 TO 1 DO
			SigState.sync := k = 0;
			t0 := Kernel.Time();
			FOR i := 1 TO n DO IF ~fs.Save(blob, 48) THEN Log.String("bench: Save отказал"); Log.Ln END END;
			t1 := Kernel.Time();
			Log.String("bench sync="); Log.Bool(SigState.sync); Log.String(" us/save="); Log.Int(SHORT((t1 - t0) * 1000 DIV n)); Log.Ln
		END;
		SigState.sync := TRUE;
		Files.dir.Delete(Files.dir.This(path), "bench-state.bin")
	END BenchSave;

	(* ---- наборы SP 800-208 (RFC 9858) ---- *)

	PROCEDURE More (IN seed, i0, pub, msg, sig: ARRAY OF SHORTCHAR; n: INTEGER; sign: BOOLEAN; IN nm: ARRAY OF CHAR);
		(* одноуровневый HSS примера RFC 9858: проверка, порча; при sign — подпись по SEED и I совпадает байт в байт *)
		VAR p, m, s, t, a, b, got: Bytes; plen, ml, sl, i, o, q, res, slen, pl: INTEGER;
			lms, ots: ARRAY 1 OF INTEGER; priv: ARRAY 128 OF SHORTCHAR; store: SigState.MemStore;
			sg: CryptoLMS.Signer; pk: ARRAY 60 OF SHORTCHAR;
	BEGIN
		p := Hex(pub); m := Hex(msg); s := Hex(sig); plen := LEN(p^); ml := StrLen(msg) DIV 2; sl := LEN(s^);
		UnitAssert.EqualInt(28 + n, plen, nm + ": длина ключа HSS");
		UnitAssert.True(CryptoLMS.Verify(p^, plen, m^, ml, s^, sl), nm + ": подпись из RFC годна");
		lms[0] := Rd32(p^, 4); ots[0] := Rd32(p^, 8);
		UnitAssert.EqualInt(sl - 4, CryptoLMS.SigLenOf(lms[0], ots[0]), nm + ": длина подписи LMS по типам");
		FOR i := 0 TO 5 DO
			CASE i OF
				0: o := 7	(* q *)
			| 1: o := 11	(* тип LM-OTS *)
			| 2: o := 12 + n - 1	(* последний байт C *)
			| 3: o := 12 + n + 3	(* y[0] *)
			| 4: o := sl - 1	(* путь *)
			| 5: o := sl - 4 * n - 2	(* перед путём: тип LMS или y *)
			END;
			t := Flip(s, o);
			UnitAssert.True(~CryptoLMS.Verify(p^, plen, m^, ml, t^, sl), nm + ": порча подписи")
		END;
		t := Flip(m, ml - 1);
		UnitAssert.True(~CryptoLMS.Verify(p^, plen, t^, ml, s^, sl), nm + ": порча сообщения");
		t := Flip(p, plen - 1);
		UnitAssert.True(~CryptoLMS.Verify(t^, plen, m^, ml, s^, sl), nm + ": порча последнего байта K");
		UnitAssert.True(~CryptoLMS.Verify(p^, plen - 1, m^, ml, s^, sl), nm + ": ключ короче");
		UnitAssert.True(~CryptoLMS.Verify(p^, plen, m^, ml, s^, sl - 1), nm + ": подпись короче");
		IF sign THEN
			a := Hex(i0); b := Hex(seed); q := Rd32(s^, 4);
			UnitAssert.True(CryptoLMS.KeyFromSeed(1, lms, ots, a^, b^, priv, pl), nm + ": закрытый ключ из SEED и I");
			UnitAssert.EqualInt(sl, CryptoLMS.HssSigLen(priv, pl), nm + ": длина подписи по ключу");
			store := SigState.NewMemStore();
			UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, pl, store), nm + ": состояние");
			sg := CryptoLMS.NewSigner(priv, pl, store, res);
			UnitAssert.EqualInt(CryptoLMS.Ok, res, nm + ": подписывающий");
			UnitAssert.True(sg.PublicKey(pk, i), nm + ": открытый ключ");
			UnitAssert.True(Same(p, pk, i), nm + ": открытый ключ совпадает с RFC");
			UnitAssert.EqualInt(CryptoLMS.Ok, sg.Reserve(q), nm + ": листья до q сожжены");
			NEW(got, sl);
			UnitAssert.EqualInt(CryptoLMS.Ok, sg.Sign(m^, ml, "", 0, got^, slen), nm + ": подпись выдана");
			UnitAssert.True(Same(s, got^, slen), nm + ": подпись совпадает с RFC байт в байт")
		END
	END More;

	PROCEDURE TestRfc9858*;
		(** примеры приложения A RFC 9858; подпись — кроме H20 (2^20 листьев) *)
	BEGIN
		More(M.M1_seed, M.M1_I, M.M1_pub, M.M1_msg, M.M1_sig, 24, TRUE, "SHA-256/192 H5 W8");
		More(M.M2_seed, M.M2_I, M.M2_pub, M.M2_msg, M.M2_sig, 24, TRUE, "SHAKE256/192 H5 W8");
		More(M.M3_seed, M.M3_I, M.M3_pub, M.M3_msg, M.M3_sig, 32, TRUE, "SHAKE256/256 H5 W8");
		More(M.M4_seed, M.M4_I, M.M4_pub, M.M4_msg, M.M4_sig, 24, FALSE, "SHA-256/192 H20 W4")
	END TestRfc9858;

	PROCEDURE TestMoreRoundtrip*;
		(** два уровня SHAKE256/192 (H5 + W4) и SHA-256/192 (H5 + W2): подпись с явной C (n байт на уровень) и с
			выводом, проверка, порча; смешение семейств и длин в ключе — отказ *)
		VAR priv: ARRAY 128 OF SHORTCHAR; plen, pubLen, res, slen, k, i: INTEGER; lms, ots: ARRAY 2 OF INTEGER;
			store: SigState.MemStore; s: CryptoLMS.Signer; pub: ARRAY 60 OF SHORTCHAR; seed, i0: ARRAY 32 OF SHORTCHAR;
			msg: ARRAY 16 OF SHORTCHAR; rnd: ARRAY 64 OF SHORTCHAR; sig, bad: Bytes;
	BEGIN
		FOR i := 0 TO 31 DO seed[i] := SHORT(CHR(i * 5 + 1)); i0[i] := SHORT(CHR(200 - i)) END;
		FOR i := 0 TO 15 DO msg[i] := SHORT(CHR(97 + i)) END;
		FOR i := 0 TO 63 DO rnd[i] := SHORT(CHR((i * 11 + 5) MOD 256)) END;
		FOR k := 0 TO 1 DO
			IF k = 0 THEN lms[0] := 14H; lms[1] := 14H; ots[0] := 0FH; ots[1] := 0FH
			ELSE lms[0] := 0AH; lms[1] := 0AH; ots[0] := 6; ots[1] := 6
			END;
			FOR i := 0 TO LEN(priv) - 1 DO priv[i] := 0FFX END;
			UnitAssert.True(CryptoLMS.KeyFromSeed(2, lms, ots, i0, seed, priv, plen), "ключ из SEED и I");
			FOR i := plen - 8 TO plen - 1 DO UnitAssert.True(priv[i] = 0X, "хвост поля SEED при n = 24 — нули") END;
			store := SigState.NewMemStore();
			UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, plen, store), "состояние");
			s := CryptoLMS.NewSigner(priv, plen, store, res);
			UnitAssert.EqualInt(CryptoLMS.Ok, res, "подписывающий");
			UnitAssert.True(s.PublicKey(pub, pubLen), "открытый ключ");
			UnitAssert.EqualInt(52, pubLen, "ключ HSS с n = 24 — 52 байта");
			NEW(sig, 6000);
			UnitAssert.EqualInt(CryptoLMS.BadArg, s.Sign(msg, 16, rnd, 64, sig^, slen), "C по 32 байта при n = 24 — отказ");
			UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 16, rnd, 48, sig^, slen), "подпись с явной C");
			UnitAssert.EqualInt(CryptoLMS.HssSigLen(priv, plen), slen, "длина подписи");
			UnitAssert.True(CryptoLMS.Verify(pub, pubLen, msg, 16, sig^, slen), "подпись с явной C проверяется");
			UnitAssert.True(sig[12] = rnd[0], "C верхнего уровня — первые n байт случайности");
			UnitAssert.True(sig[4 + CryptoLMS.SigLenOf(lms[0], ots[0]) + 48 + 8] = rnd[24],
				"C нижнего уровня — вторые n байт случайности");
			UnitAssert.EqualInt(CryptoLMS.Ok, s.Sign(msg, 16, "", 0, sig^, slen), "подпись с выводом C");
			UnitAssert.EqualInt(CryptoLMS.HssSigLen(priv, plen), slen, "длина второй подписи");
			UnitAssert.EqualInt(1, Rd32(sig^, 4 + CryptoLMS.SigLenOf(lms[0], ots[0]) + 48), "второй лист нижнего уровня");
			UnitAssert.True(CryptoLMS.Verify(pub, pubLen, msg, 16, sig^, slen), "подпись с выводом C проверяется");
			FOR i := 0 TO slen - 1 BY 97 DO
				bad := Sub(sig, 0, slen); bad[i] := SHORT(CHR((ORD(bad[i]) + 1) MOD 256));
				UnitAssert.True(~CryptoLMS.Verify(pub, pubLen, msg, 16, bad^, slen), "порча подписи не проверяется")
			END
		END;
		lms[0] := 0AH; ots[0] := 4;
		UnitAssert.True(~CryptoLMS.KeyFromSeed(1, lms, ots, i0, seed, priv, plen), "LMS n = 24 с LM-OTS n = 32 — отказ");
		lms[0] := 0FH; ots[0] := 4;
		UnitAssert.True(~CryptoLMS.KeyFromSeed(1, lms, ots, i0, seed, priv, plen), "LMS SHAKE с LM-OTS SHA-256 — отказ");
		lms[0] := 5; ots[0] := 4; lms[1] := 0AH; ots[1] := 5;
		UnitAssert.True(~CryptoLMS.KeyFromSeed(2, lms, ots, i0, seed, priv, plen), "уровни разных семейств — отказ");
		lms[0] := 19H; ots[0] := 11H;
		UnitAssert.True(~CryptoLMS.KeyFromSeed(1, lms, ots, i0, seed, priv, plen), "неизвестные типы — отказ");
		UnitAssert.EqualInt(0, CryptoLMS.SigLenOf(0AH, 4), "длина подписи смешанных типов — 0")
	END TestMoreRoundtrip;

	PROCEDURE TestMixedVerify*;
		(** подпись, где тип LM-OTS в ключе и подписи — из другого семейства, чем тип LMS: отказ проверки *)
		VAR p, m, s: Bytes; ml: INTEGER;
	BEGIN
		p := Hex(M.M1_pub); m := Hex(M.M1_msg); s := Hex(M.M1_sig); ml := StrLen(M.M1_msg) DIV 2;
		p[11] := 4X; s[11] := 4X;	(* LMOTS_SHA256_N32_W8 при LMS_SHA256_M24_H5 *)
		UnitAssert.True(~CryptoLMS.Verify(p^, LEN(p^), m^, ml, s^, LEN(s^)), "смешение n = 24 и n = 32 — отказ")
	END TestMixedVerify;

	PROCEDURE TestCnsa*;
		(** предупреждения: HSS не разрешён в NSS, подпись в ПО, состояние только в памяти *)
		VAR priv: ARRAY 128 OF SHORTCHAR; plen, res: INTEGER; store: SigState.MemStore; s: CryptoLMS.Signer;
			alg: ARRAY 64 OF SHORTCHAR; i, n: INTEGER; seen: BOOLEAN;
	BEGIN
		Cnsa.Reset; Cnsa.SetWarnHook(NIL);
		Key2("000102030405060708090A0B0C0D0E0F", "1F1E1D1C1B1A191817161514131211100F0E0D0C0B0A09080706050403020100",
			5, 4, 5, 4, priv, plen);
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoLMS.Ok, CryptoLMS.InitState(priv, plen, store), "начальное состояние");
		s := CryptoLMS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoLMS.Ok, res, "подписывающий создан");
		UnitAssert.EqualInt(1, Cnsa.Distinct(), "одно замечание CNSA");
		seen := FALSE;
		FOR i := 0 TO Cnsa.Distinct() - 1 DO
			Cnsa.Seen(i, alg);
			IF alg = "HSS" THEN seen := TRUE END
		END;
		UnitAssert.True(seen, "HSS помечен как не-CNSA");
		Cnsa.Reset
	END TestCnsa;

END Crypto_devLMS.

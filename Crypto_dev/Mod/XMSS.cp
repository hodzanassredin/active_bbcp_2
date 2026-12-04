MODULE Crypto_devXMSS;
(** XMSS и XMSS^MT (RFC 8391, SHA2-256, n = 32): параметры наборов и коллизия OID, векторы Botan (SHA2_10_256,
	сгенерированы эталонной реализацией), сертификаты RFC 9802 (приложения B и C), подписи независимой реализации
	xmssref.py для XMSS^MT 20/4, 40/8 и 60/12 на больших индексах, состояние индекса листьев (сохранение до выдачи
	подписи, невозможность повторного использования листа, отказ при потерянном, испорченном и чужом состоянии,
	восстановление после сбоя, смена дерева и слоя, исчерпание ключа), состояние в файле, предупреждения CNSA. *)

	IMPORT CryptoXMSS, CryptoUtils, Cnsa := CryptoCnsa, SigState := CryptoSigState, Files,
		D := Crypto_devXMSSData, UnitAssert, UnitRunner;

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

	PROCEDURE SameBytes (a, b: Bytes): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF LEN(a^) # LEN(b^) THEN RETURN FALSE END;
		i := 0;
		WHILE (i < LEN(a^)) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = LEN(a^)
	END SameBytes;

	PROCEDURE Same (a: Bytes; IN b: ARRAY OF SHORTCHAR; n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF LEN(a^) # n THEN RETURN FALSE END;
		i := 0;
		WHILE (i < n) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = n
	END Same;

	PROCEDURE IdxOf (IN sig: ARRAY OF SHORTCHAR; ib: INTEGER): INTEGER;
		VAR v, i: INTEGER;
	BEGIN
		v := 0;
		FOR i := 0 TO ib - 1 DO v := v * 256 + ORD(sig[i]) END;
		RETURN v
	END IdxOf;

	PROCEDURE Put32 (VAR b: ARRAY OF SHORTCHAR; ofs, v: INTEGER);
	BEGIN
		b[ofs] := SHORT(CHR(ASH(v, -24) MOD 256)); b[ofs + 1] := SHORT(CHR(ASH(v, -16) MOD 256));
		b[ofs + 2] := SHORT(CHR(ASH(v, -8) MOD 256)); b[ofs + 3] := SHORT(CHR(v MOD 256))
	END Put32;

	PROCEDURE Rd32 (IN b: ARRAY OF SHORTCHAR; ofs: INTEGER): INTEGER;
	BEGIN
		RETURN ((ORD(b[ofs]) * 256 + ORD(b[ofs + 1])) * 256 + ORD(b[ofs + 2])) * 256 + ORD(b[ofs + 3])
	END Rd32;

	PROCEDURE PrivFromParts (set: INTEGER; IN seed, prf, pk, root: ARRAY OF SHORTCHAR; VAR priv: ARRAY OF SHORTCHAR;
			VAR plen: INTEGER);
		(* закрытый ключ из частей: набор (4), SK_SEED, SK_PRF, PK_SEED, корень (по 32 байта) *)
		VAR i: INTEGER;
	BEGIN
		plen := 0;
		IF (LEN(priv) < CryptoXMSS.PrivLen) OR (LEN(seed) < 32) OR (LEN(prf) < 32) OR (LEN(pk) < 32) OR (LEN(root) < 32) THEN RETURN END;
		Put32(priv, 0, set);
		FOR i := 0 TO 31 DO
			priv[4 + i] := seed[i]; priv[36 + i] := prf[i]; priv[68 + i] := pk[i]; priv[100 + i] := root[i]
		END;
		plen := CryptoXMSS.PrivLen
	END PrivFromParts;

	(* ---- параметры и коллизия OID ---- *)

	PROCEDURE TestParams*;
		VAR oid, hgt, d, th, ib, sl, i: INTEGER; sets: ARRAY 11 OF INTEGER; pub, sig: Bytes; msg: Bytes;
	BEGIN
		sets[0] := CryptoXMSS.Xmss10; sets[1] := CryptoXMSS.Xmss16; sets[2] := CryptoXMSS.Xmss20;
		sets[3] := CryptoXMSS.XmssMt20_2; sets[4] := CryptoXMSS.XmssMt20_4; sets[5] := CryptoXMSS.XmssMt40_2;
		sets[6] := CryptoXMSS.XmssMt40_4; sets[7] := CryptoXMSS.XmssMt40_8; sets[8] := CryptoXMSS.XmssMt60_3;
		sets[9] := CryptoXMSS.XmssMt60_6; sets[10] := CryptoXMSS.XmssMt60_12;
		FOR i := 0 TO 10 DO
			UnitAssert.True(CryptoXMSS.Params(sets[i], oid, hgt, d, th, ib, sl), "набор известен");
			UnitAssert.EqualInt(hgt DIV d, th, "высота дерева слоя");
			UnitAssert.EqualInt(sl, CryptoXMSS.SigLen(sets[i]), "длина подписи");
			IF d = 1 THEN UnitAssert.EqualInt(4, ib, "индекс XMSS — 4 байта") ELSE UnitAssert.EqualInt((hgt + 7) DIV 8, ib, "индекс XMSS^MT") END
		END;
		UnitAssert.True(~CryptoXMSS.Params(0, oid, hgt, d, th, ib, sl), "неизвестный набор отвергнут");
		UnitAssert.EqualInt(0, CryptoXMSS.SigLen(0), "длина подписи неизвестного набора");
		(* OID 1 — это и XMSS_SHA2_10_256, и XMSSMT_SHA2_20/2_256: набор задаётся явно *)
		pub := Hex(D.C1_pub); msg := Hex(D.C1_tbs); sig := Hex(D.C1_sig);
		UnitAssert.True(CryptoXMSS.Verify(CryptoXMSS.Xmss10, pub^, 68, msg^, LEN(msg^), sig^, LEN(sig^)), "XMSS с OID 1");
		UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.XmssMt20_2, pub^, 68, msg^, LEN(msg^), sig^, LEN(sig^)), "тот же OID 1 как XMSS^MT — отказ");
		UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.Xmss16, pub^, 68, msg^, LEN(msg^), sig^, LEN(sig^)), "чужой OID в ключе — отказ");
		UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.Xmss10, pub^, 68, msg^, LEN(msg^), sig^, LEN(sig^) - 1), "подпись короче — отказ");
		UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.Xmss10, pub^, 67, msg^, LEN(msg^), sig^, LEN(sig^)), "ключ короче — отказ");
		UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.Xmss10, pub^, 68, msg^, LEN(msg^) - 1, sig^, LEN(sig^)), "чужое сообщение — отказ")
	END TestParams;

	(* ---- векторы Botan ---- *)

	PROCEDURE BotanVerify (IN pub, msg, sig: ARRAY OF SHORTCHAR; IN nm: ARRAY OF CHAR);
		VAR p, m, s, t: Bytes; ml, n, i: INTEGER;
	BEGIN
		p := Hex(pub); m := Hex(msg); s := Hex(sig); ml := StrLen(msg) DIV 2; n := LEN(s^);
		UnitAssert.True(CryptoXMSS.Verify(CryptoXMSS.Xmss10, p^, 68, m^, ml, s^, n), nm + ": подпись Botan годна");
		FOR i := 0 TO 4 DO
			CASE i OF
				0: t := Flip(s, 3)		(* индекс *)
			| 1: t := Flip(s, 20)	(* r *)
			| 2: t := Flip(s, 100)	(* элемент WOTS+ *)
			| 3: t := Flip(s, n - 1)	(* путь аутентификации *)
			| 4: t := Flip(p, 40)		(* PK_SEED *)
			END;
			IF i < 4 THEN
				UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.Xmss10, p^, 68, m^, ml, t^, n), nm + ": порча подписи")
			ELSE
				UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.Xmss10, t^, 68, m^, ml, s^, n), nm + ": порча ключа")
			END
		END
	END BotanVerify;

	PROCEDURE TestBotanVerify*;
	BEGIN
		BotanVerify(D.B0_pub, D.B0_msg, D.B0_sig, "Botan 0 (пустое сообщение)");
		BotanVerify(D.B1_pub, D.B1_msg, D.B1_sig, "Botan 1 (устаревший вывод WOTS+)");
		BotanVerify(D.B2_pub, D.B2_msg, D.B2_sig, "Botan 2");
		BotanVerify(D.B3_pub, D.B3_msg, D.B3_sig, "Botan 3 (устаревший вывод WOTS+)");
		BotanVerify(D.B4_pub, D.B4_msg, D.B4_sig, "Botan 4 (1000 байт)");
		BotanVerify(D.B5_pub, D.B5_msg, D.B5_sig, "Botan 5 (устаревший вывод WOTS+)")
	END TestBotanVerify;

	PROCEDURE BotanSign (IN pub, msg, sig, root, prf, seed: ARRAY OF SHORTCHAR; IN nm: ARRAY OF CHAR);
		(* векторы с выводом WOTS+ по NIST: наша подпись на индексе 0 совпадает с подписью Botan байт в байт *)
		VAR priv: ARRAY CryptoXMSS.PrivLen OF SHORTCHAR; plen, res, slen, pubLen, ml, ilen: INTEGER;
			store: SigState.MemStore; s: CryptoXMSS.Signer; pk: ARRAY 68 OF SHORTCHAR; idx: ARRAY 8 OF SHORTCHAR;
			p, m, want: Bytes; out: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		p := Hex(pub); m := Hex(msg); want := Hex(sig); ml := StrLen(msg) DIV 2;
		PrivFromParts(CryptoXMSS.Xmss10, Hex(seed)^, Hex(prf)^, Sub(p, 36, 32)^, Hex(root)^, priv, plen);
		UnitAssert.EqualInt(CryptoXMSS.PrivLen, plen, nm + ": закрытый ключ собран");
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoXMSS.Ok, CryptoXMSS.InitState(priv, plen, store), nm + ": начальное состояние");
		s := CryptoXMSS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoXMSS.Ok, res, nm + ": подписывающий создан");
		UnitAssert.True(s.PublicKey(pk, pubLen), nm + ": открытый ключ");
		UnitAssert.True(Same(p, pk, 68), nm + ": открытый ключ совпадает с Botan");
		NEW(out, LEN(want^));
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(m^, ml, out^, slen), nm + ": подпись выдана");
		UnitAssert.EqualInt(LEN(want^), slen, nm + ": длина подписи");
		UnitAssert.True(SameBytes(want, out), nm + ": подпись совпадает с Botan байт в байт");
		UnitAssert.True(s.Index(idx, ilen) & (ilen = 8) & (ORD(idx[7]) = 1), nm + ": индекс сохранён до выдачи подписи")
	END BotanSign;

	PROCEDURE TestBotanSign*;
	BEGIN
		BotanSign(D.B0_pub, D.B0_msg, D.B0_sig, D.B0_root, D.B0_prf, D.B0_seed, "Botan 0");
		BotanSign(D.B2_pub, D.B2_msg, D.B2_sig, D.B2_root, D.B2_prf, D.B2_seed, "Botan 2");
		BotanSign(D.B4_pub, D.B4_msg, D.B4_sig, D.B4_root, D.B4_prf, D.B4_seed, "Botan 4")
	END TestBotanSign;

	(* ---- сертификаты RFC 9802 ---- *)

	PROCEDURE TestRfc9802*;
		VAR p, m, s, t: Bytes;
	BEGIN
		p := Hex(D.C1_pub); m := Hex(D.C1_tbs); s := Hex(D.C1_sig);
		UnitAssert.EqualInt(2500, LEN(s^), "приложение B: длина подписи XMSS_SHA2_10_256");
		UnitAssert.True(CryptoXMSS.Verify(CryptoXMSS.Xmss10, p^, 68, m^, LEN(m^), s^, LEN(s^)), "приложение B: сертификат XMSS");
		t := Flip(m, 10);
		UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.Xmss10, p^, 68, t^, LEN(m^), s^, LEN(s^)), "приложение B: чужой TBS");
		p := Hex(D.C2_pub); m := Hex(D.C2_tbs); s := Hex(D.C2_sig);
		UnitAssert.EqualInt(4963, LEN(s^), "приложение C: длина подписи XMSSMT_SHA2_20/2_256");
		UnitAssert.True(CryptoXMSS.Verify(CryptoXMSS.XmssMt20_2, p^, 68, m^, LEN(m^), s^, LEN(s^)), "приложение C: сертификат XMSS^MT");
		UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.Xmss10, p^, 68, m^, LEN(m^), s^, LEN(s^)), "приложение C: тот же OID 1 как XMSS — отказ");
		t := Flip(s, 0);
		UnitAssert.True(~CryptoXMSS.Verify(CryptoXMSS.XmssMt20_2, p^, 68, m^, LEN(m^), t^, LEN(s^)), "приложение C: порча индекса")
	END TestRfc9802;

	(* ---- подписи независимой реализации ---- *)

	PROCEDURE Kat (set: INTEGER; IN seed, prf, pk, idx, msg, pub, sig: ARRAY OF SHORTCHAR; IN nm: ARRAY OF CHAR);
		VAR priv: ARRAY CryptoXMSS.PrivLen OF SHORTCHAR; plen, res, slen, pubLen, ml, i: INTEGER;
			store: SigState.MemStore; s: CryptoXMSS.Signer; pkOut: ARRAY 68 OF SHORTCHAR;
			p, m, want, ix: Bytes; out: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		p := Hex(pub); m := Hex(msg); want := Hex(sig); ix := Hex(idx); ml := StrLen(msg) DIV 2;
		UnitAssert.True(CryptoXMSS.KeyFromSeed(set, Hex(seed)^, Hex(prf)^, Hex(pk)^, priv, plen), nm + ": ключ по зёрнам");
		UnitAssert.EqualInt(CryptoXMSS.PrivLen, plen, nm + ": длина закрытого ключа");
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoXMSS.Ok, CryptoXMSS.InitState(priv, plen, store), nm + ": начальное состояние");
		s := CryptoXMSS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoXMSS.Ok, res, nm + ": подписывающий создан");
		UnitAssert.True(s.PublicKey(pkOut, pubLen), nm + ": открытый ключ");
		UnitAssert.True(Same(p, pkOut, 68), nm + ": открытый ключ совпадает с эталоном");
		i := 0;
		WHILE (i < 8) & (ix[i] = 0X) DO INC(i) END;
		IF i < 8 THEN UnitAssert.EqualInt(CryptoXMSS.Ok, s.SkipTo(ix^, 8), nm + ": переход к индексу") END;
		NEW(out, LEN(want^));
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(m^, ml, out^, slen), nm + ": подпись выдана");
		UnitAssert.EqualInt(LEN(want^), slen, nm + ": длина подписи");
		UnitAssert.True(SameBytes(want, out), nm + ": подпись совпадает с эталоном байт в байт");
		UnitAssert.True(CryptoXMSS.Verify(set, p^, 68, m^, ml, out^, slen), nm + ": подпись проверяется")
	END Kat;

	PROCEDURE TestSignKats*;
	BEGIN
		Kat(CryptoXMSS.XmssMt20_4, D.K1_seed, D.K1_prf, D.K1_pk, D.K1_idx, D.K1_msg, D.K1_pub, D.K1_sig, "XMSS^MT 20/4, индекс 0");
		Kat(CryptoXMSS.XmssMt20_4, D.K2_seed, D.K2_prf, D.K2_pk, D.K2_idx, D.K2_msg, D.K2_pub, D.K2_sig, "XMSS^MT 20/4, индекс 1000");
		Kat(CryptoXMSS.XmssMt40_8, D.K3_seed, D.K3_prf, D.K3_pk, D.K3_idx, D.K3_msg, D.K3_pub, D.K3_sig, "XMSS^MT 40/8, индекс 2^33 + 5");
		Kat(CryptoXMSS.XmssMt60_12, D.K4_seed, D.K4_prf, D.K4_pk, D.K4_idx, D.K4_msg, D.K4_pub, D.K4_sig, "XMSS^MT 60/12, индекс 2^59 + 12345")
	END TestSignKats;

	(* ---- состояние ---- *)

	PROCEDURE SmallKey (VAR priv: ARRAY OF SHORTCHAR; VAR plen: INTEGER);
		VAR seed, prf, pk: ARRAY 32 OF SHORTCHAR; i: INTEGER;
	BEGIN
		FOR i := 0 TO 31 DO
			seed[i] := SHORT(CHR((i * 3 + 1) MOD 256)); prf[i] := SHORT(CHR((i * 5 + 2) MOD 256));
			pk[i] := SHORT(CHR((i * 7 + 3) MOD 256))
		END;
		UnitAssert.True(CryptoXMSS.KeyFromSeed(CryptoXMSS.XmssMt20_4, seed, prf, pk, priv, plen), "малый ключ 20/4")
	END SmallKey;

	PROCEDURE TestStateOrder*;
		(** индекс сохраняется ДО выдачи подписи; сбой записи и сбой после записи лист не возвращают *)
		VAR priv: ARRAY CryptoXMSS.PrivLen OF SHORTCHAR; plen, res, slen, i: INTEGER; store: SigState.MemStore;
			s: CryptoXMSS.Signer; msg: ARRAY 8 OF SHORTCHAR; idx: ARRAY 8 OF SHORTCHAR; ilen: INTEGER;
			sig: POINTER TO ARRAY OF SHORTCHAR; small: ARRAY 100 OF SHORTCHAR; prev, cur: Bytes;
	BEGIN
		FOR i := 0 TO 7 DO msg[i] := SHORT(CHR(48 + i)) END;
		SmallKey(priv, plen);
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoXMSS.Ok, CryptoXMSS.InitState(priv, plen, store), "начальное состояние");
		UnitAssert.EqualInt(CryptoXMSS.StateExists, CryptoXMSS.InitState(priv, plen, store), "состояние не пересоздаётся");
		s := CryptoXMSS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoXMSS.Ok, res, "подписывающий создан");
		NEW(sig, CryptoXMSS.SigLen(CryptoXMSS.XmssMt20_4));
		(* отказ записи состояния: подписи нет, индекс не сдвинут *)
		store.SetFail(TRUE, FALSE);
		UnitAssert.EqualInt(CryptoXMSS.StateFailed, s.Sign(msg, 8, sig^, slen), "запись состояния не удалась — подписи нет");
		UnitAssert.EqualInt(0, slen, "подпись не выдана");
		UnitAssert.True(s.Index(idx, ilen) & (ORD(idx[7]) = 0), "индекс не сдвинут");
		store.SetFail(FALSE, FALSE);
		(* сбой после записи состояния: лист сожжён *)
		UnitAssert.EqualInt(CryptoXMSS.BadArg, s.Sign(msg, 8, small, slen), "буфер мал — подписи нет");
		UnitAssert.True(s.Index(idx, ilen) & (ORD(idx[7]) = 1), "лист сожжён: индекс уже сохранён");
		(* подписи на разных листьях различны, индекс растёт *)
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "первая подпись");
		prev := Sub(sig, 0, slen);
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "вторая подпись");
		cur := Sub(sig, 0, slen);
		UnitAssert.True(~SameBytes(prev, cur), "повторное использование листа невозможно");
		UnitAssert.True(s.Index(idx, ilen) & (ORD(idx[7]) = 3), "индекс 3");
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Reserve(5), "сжечь пять листьев");
		UnitAssert.True(s.Index(idx, ilen) & (ORD(idx[7]) = 8), "индекс 8");
		UnitAssert.EqualInt(CryptoXMSS.BadArg, s.Reserve(0), "нулевой резерв отвергнут");
		UnitAssert.EqualInt(CryptoXMSS.BadArg, s.SkipTo(idx, 8), "переход назад отвергнут");
		UnitAssert.EqualInt(CryptoXMSS.BadArg, s.SkipTo(idx, 9), "слишком длинный индекс отвергнут")
	END TestStateOrder;

	PROCEDURE TestStateRefuse*;
		(** потерянное, испорченное и чужое состояние — отказ подписывать, а не подпись с нуля *)
		VAR priv, other: ARRAY CryptoXMSS.PrivLen OF SHORTCHAR; plen, plen2, res, slen, i: INTEGER;
			store, store2: SigState.MemStore; s: CryptoXMSS.Signer; msg: ARRAY 8 OF SHORTCHAR;
			sig: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		FOR i := 0 TO 7 DO msg[i] := SHORT(CHR(48 + i)) END;
		SmallKey(priv, plen);
		SmallKey(other, plen2);
		other[4] := SHORT(CHR(ORD(other[4]) + 1));	(* другой SK_SEED — другой ключ *)
		NEW(sig, CryptoXMSS.SigLen(CryptoXMSS.XmssMt20_4));
		store := SigState.NewMemStore();
		s := CryptoXMSS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoXMSS.BadState, res, "без состояния подписывающего нет");
		UnitAssert.True(s = NIL, "подписывающий не создан");
		UnitAssert.EqualInt(CryptoXMSS.Ok, CryptoXMSS.InitState(other, plen2, store), "состояние чужого ключа создано");
		s := CryptoXMSS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoXMSS.BadState, res, "чужое состояние отвергнуто");
		store2 := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoXMSS.Ok, CryptoXMSS.InitState(priv, plen, store2), "состояние создано");
		store2.SetFail(FALSE, TRUE);
		s := CryptoXMSS.NewSigner(priv, plen, store2, res);
		UnitAssert.EqualInt(CryptoXMSS.BadState, res, "нечитаемое состояние отвергнуто");
		store2.SetFail(FALSE, FALSE);
		s := CryptoXMSS.NewSigner(priv, plen, store2, res);
		UnitAssert.EqualInt(CryptoXMSS.Ok, res, "состояние снова читается");
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "подпись выдана");
		store2.SetFail(FALSE, TRUE);
		UnitAssert.EqualInt(CryptoXMSS.BadState, s.Sign(msg, 8, sig^, slen), "состояние пропало — подписи нет");
		store2.SetFail(FALSE, FALSE);
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "после восстановления подпись выдана");
		s := CryptoXMSS.NewSigner(priv, plen - 1, store2, res);
		UnitAssert.EqualInt(CryptoXMSS.BadKey, res, "обрезанный ключ отвергнут");
		s := CryptoXMSS.NewSigner(priv, plen, NIL, res);
		UnitAssert.EqualInt(CryptoXMSS.BadArg, res, "без хранилища подписывающего нет")
	END TestStateRefuse;

	PROCEDURE TestTreeChange*;
		(** смена дерева нижнего слоя (каждые 32 листа) и смена слоя: подписи проверяются, индексы в подписи растут *)
		VAR priv: ARRAY CryptoXMSS.PrivLen OF SHORTCHAR; plen, res, slen, i, pubLen: INTEGER; store: SigState.MemStore;
			s: CryptoXMSS.Signer; msg: ARRAY 8 OF SHORTCHAR; pub: ARRAY 68 OF SHORTCHAR; target: ARRAY 8 OF SHORTCHAR;
			sig: POINTER TO ARRAY OF SHORTCHAR; prev, cur: Bytes;
	BEGIN
		FOR i := 0 TO 7 DO msg[i] := SHORT(CHR(48 + i)) END;
		SmallKey(priv, plen);
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoXMSS.Ok, CryptoXMSS.InitState(priv, plen, store), "начальное состояние");
		s := CryptoXMSS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoXMSS.Ok, res, "подписывающий создан");
		UnitAssert.True(s.PublicKey(pub, pubLen), "открытый ключ");
		NEW(sig, CryptoXMSS.SigLen(CryptoXMSS.XmssMt20_4));
		(* 30, 31, 32, 33: на 32 сменяется дерево нижнего слоя *)
		FOR i := 0 TO 7 DO target[i] := 0X END;
		target[7] := SHORT(CHR(30));	(* 30 *)
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.SkipTo(target, 8), "переход к индексу 30");
		prev := NIL;
		FOR i := 30 TO 33 DO
			UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "подпись через границу дерева");
			UnitAssert.True(CryptoXMSS.Verify(CryptoXMSS.XmssMt20_4, pub, 68, msg, 8, sig^, slen), "подпись проверяется");
			UnitAssert.EqualInt(i, IdxOf(sig, 3), "индекс в подписи");
			cur := Sub(sig, 0, slen);
			IF prev # NIL THEN UnitAssert.True(~SameBytes(prev, cur), "подписи на разных листьях различны") END;
			prev := cur
		END;
		(* 1023, 1024: сменяется дерево слоя 1 *)
		FOR i := 0 TO 7 DO target[i] := 0X END;
		target[6] := SHORT(CHR(3)); target[7] := SHORT(CHR(255));	(* 1023 *)
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.SkipTo(target, 8), "переход к индексу 1023");
		FOR i := 0 TO 1 DO
			UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "подпись через границу слоя");
			UnitAssert.True(CryptoXMSS.Verify(CryptoXMSS.XmssMt20_4, pub, 68, msg, 8, sig^, slen), "подпись через границу слоя проверяется")
		END
	END TestTreeChange;

	PROCEDURE TestExhaustion*;
		(** исчерпание ключа: последний лист подписывает, дальше — отказ, состояние не меняется *)
		VAR priv: ARRAY CryptoXMSS.PrivLen OF SHORTCHAR; plen, res, slen, i: INTEGER; store: SigState.MemStore;
			s: CryptoXMSS.Signer; msg: ARRAY 8 OF SHORTCHAR; target, idx: ARRAY 8 OF SHORTCHAR; ilen: INTEGER;
			sig: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		FOR i := 0 TO 7 DO msg[i] := SHORT(CHR(48 + i)) END;
		SmallKey(priv, plen);
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoXMSS.Ok, CryptoXMSS.InitState(priv, plen, store), "начальное состояние");
		s := CryptoXMSS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoXMSS.Ok, res, "подписывающий создан");
		NEW(sig, CryptoXMSS.SigLen(CryptoXMSS.XmssMt20_4));
		FOR i := 0 TO 7 DO target[i] := 0X END;
		target[5] := SHORT(CHR(15)); target[6] := SHORT(CHR(255)); target[7] := SHORT(CHR(254));	(* 2^20 - 2 *)
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.SkipTo(target, 8), "переход к 2^20 - 2");
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "лист 2^20 - 2");
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "лист 2^20 - 1 — последний");
		UnitAssert.EqualInt(CryptoXMSS.Exhausted, s.Sign(msg, 8, sig^, slen), "листьев больше нет");
		UnitAssert.True(s.Index(idx, ilen) & (ORD(idx[5]) = 16) & (ORD(idx[6]) = 0) & (ORD(idx[7]) = 0), "индекс 2^20 — ключ исчерпан");
		UnitAssert.EqualInt(CryptoXMSS.Exhausted, s.Reserve(1), "резерв при исчерпанном ключе отвергнут");
		target[5] := SHORT(CHR(16)); target[6] := SHORT(CHR(0)); target[7] := SHORT(CHR(1));	(* 2^20 + 1 — за пределом набора *)
		UnitAssert.EqualInt(CryptoXMSS.Exhausted, s.SkipTo(target, 8), "переход за пределы набора отвергнут")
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
		VAR priv, other: ARRAY CryptoXMSS.PrivLen OF SHORTCHAR; plen, plen2, res, slen, n, i: INTEGER;
			path: ARRAY 64 OF CHAR; fs, fs2: SigState.FileStore; s: CryptoXMSS.Signer; msg: ARRAY 8 OF SHORTCHAR;
			blob: ARRAY 256 OF SHORTCHAR; name, tmp: Files.Name; idx: ARRAY 8 OF SHORTCHAR; ilen: INTEGER;
			sig: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		FOR i := 0 TO 7 DO msg[i] := SHORT(CHR(48 + i)) END;
		UnitRunner.TempDir(path);
		name := "xmss-state.bin"; tmp := "xmss-state.bin~t";
		SmallKey(priv, plen);
		SmallKey(other, plen2);
		other[4] := SHORT(CHR(ORD(other[4]) + 1));
		NEW(sig, CryptoXMSS.SigLen(CryptoXMSS.XmssMt20_4));
		fs := SigState.NewFileStore(path, name);
		UnitAssert.EqualInt(CryptoXMSS.Ok, CryptoXMSS.InitState(priv, plen, fs), "состояние в файле создано");
		s := CryptoXMSS.NewSigner(priv, plen, fs, res);
		UnitAssert.EqualInt(CryptoXMSS.Ok, res, "подписывающий из файла");
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "подпись выдана");
		fs2 := SigState.NewFileStore(path, name);
		s := CryptoXMSS.NewSigner(priv, plen, fs2, res);
		UnitAssert.EqualInt(CryptoXMSS.Ok, res, "подписывающий после перезапуска");
		UnitAssert.True(s.Index(idx, ilen) & (ORD(idx[7]) = 1), "индекс после перезапуска 1");
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "подпись после перезапуска");
		FOR i := 0 TO 19 DO blob[i] := SHORT(CHR(i)) END;
		UnitAssert.True(WriteFile(path, tmp, blob, 20), "обрывок записи под временным именем");
		UnitAssert.EqualInt(CryptoXMSS.Ok, s.Sign(msg, 8, sig^, slen), "подпись после обрыва записи");
		UnitAssert.True(s.Index(idx, ilen) & (ORD(idx[7]) = 3), "индекс 3");
		s := CryptoXMSS.NewSigner(other, plen2, fs2, res);
		UnitAssert.EqualInt(CryptoXMSS.BadState, res, "чужой ключ с этим состоянием отвергнут");
		UnitAssert.True(ReadFile(path, name, blob, n), "файл состояния прочитан");
		blob[20] := SHORT(CHR((ORD(blob[20]) + 1) MOD 256));
		UnitAssert.True(WriteFile(path, name, blob, n), "файл состояния испорчен");
		s := CryptoXMSS.NewSigner(priv, plen, fs2, res);
		UnitAssert.EqualInt(CryptoXMSS.BadState, res, "испорченное состояние отвергнуто");
		Files.dir.Delete(Files.dir.This(path), name);
		Files.dir.Delete(Files.dir.This(path), tmp)
	END TestFileStore;

	PROCEDURE TestCnsa*;
		(** предупреждения: XMSS^MT не разрешён в NSS, подпись в ПО, состояние только в памяти *)
		VAR priv: ARRAY CryptoXMSS.PrivLen OF SHORTCHAR; plen, res, i: INTEGER; store: SigState.MemStore;
			s: CryptoXMSS.Signer; alg: ARRAY 64 OF SHORTCHAR; seen: BOOLEAN;
	BEGIN
		Cnsa.Reset; Cnsa.SetWarnHook(NIL);
		SmallKey(priv, plen);
		store := SigState.NewMemStore();
		UnitAssert.EqualInt(CryptoXMSS.Ok, CryptoXMSS.InitState(priv, plen, store), "начальное состояние");
		s := CryptoXMSS.NewSigner(priv, plen, store, res);
		UnitAssert.EqualInt(CryptoXMSS.Ok, res, "подписывающий создан");
		UnitAssert.EqualInt(1, Cnsa.Distinct(), "одно замечание CNSA");
		seen := FALSE;
		FOR i := 0 TO Cnsa.Distinct() - 1 DO
			Cnsa.Seen(i, alg);
			IF alg = "XMSS^MT" THEN seen := TRUE END
		END;
		UnitAssert.True(seen, "XMSS^MT помечен как не-CNSA");
		Cnsa.Reset
	END TestCnsa;

END Crypto_devXMSS.

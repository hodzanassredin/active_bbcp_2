MODULE Crypto_devSLHDSA;
(** SLH-DSA (FIPS 205): векторы NIST ACVP (KeyGen на все 12 наборов; чистая подпись на все 12; HashSLH-DSA, внутренняя и с
	additionalRandomness на части наборов; негодные подписи), круговой обход со случайными ключами, порча R, FORS-части,
	гипердерева, сообщения и контекста, размеры, плохие аргументы. Номера наборов — как в CryptoSLHDSA. *)

	IMPORT Kernel, Console, Strings, CryptoSLHDSA, CryptoUtils, D := Crypto_devSLHDSAData, UnitAssert;

	TYPE Bytes = POINTER TO ARRAY OF SHORTCHAR;

	PROCEDURE StrLen (IN s: ARRAY OF SHORTCHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END; RETURN i
	END StrLen;

	PROCEDURE Hex (IN s: ARRAY OF SHORTCHAR): Bytes;
		(* точная длина (пустая строка даёт массив из одного байта): проверка подписи различает слишком короткую и слишком длинную *)
		VAR b: Bytes; n: INTEGER;
	BEGIN
		n := StrLen(s) DIV 2; NEW(b, MAX(n, 1)); IF n > 0 THEN CryptoUtils.Hex2Bin(s, 0, b^, 0, n) END; RETURN b
	END Hex;

	PROCEDURE Len (IN s: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		RETURN StrLen(s) DIV 2
	END Len;

	PROCEDURE Copy (IN src: ARRAY OF SHORTCHAR; so: INTEGER; VAR dst: ARRAY OF SHORTCHAR; do, n: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO dst[do + i] := src[so + i] END
	END Copy;

	PROCEDURE Same (a, b: Bytes; n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF (LEN(a^) < n) OR (LEN(b^) < n) THEN RETURN FALSE END;
		i := 0; WHILE (i < n) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = n
	END Same;

	PROCEDURE Name (set: INTEGER; VAR s: ARRAY OF CHAR);
		VAR n: ARRAY 24 OF CHAR;
	BEGIN
		CASE set OF
		  0: n := "SHA2-128s"
		| 1: n := "SHAKE-128s"
		| 2: n := "SHA2-128f"
		| 3: n := "SHAKE-128f"
		| 4: n := "SHA2-192s"
		| 5: n := "SHAKE-192s"
		| 6: n := "SHA2-192f"
		| 7: n := "SHAKE-192f"
		| 8: n := "SHA2-256s"
		| 9: n := "SHAKE-256s"
		| 10: n := "SHA2-256f"
		| 11: n := "SHAKE-256f"
		END;
		s := "SLH-DSA-" + n
	END Name;

	PROCEDURE KeyGen (set: INTEGER; IN skSeed, skPrf, pkSeed, pk, sk: ARRAY OF SHORTCHAR);
		VAR a, b, c, wpk, wsk, gpk, gsk: Bytes; nm: ARRAY 40 OF CHAR;
	BEGIN
		Name(set, nm);
		a := Hex(skSeed); b := Hex(skPrf); c := Hex(pkSeed); wpk := Hex(pk); wsk := Hex(sk);
		NEW(gpk, CryptoSLHDSA.PkSize(set)); NEW(gsk, CryptoSLHDSA.SkSize(set));
		UnitAssert.True(CryptoSLHDSA.KeyGenDet(set, a^, b^, c^, gpk^, gsk^), nm + ": KeyGen выполнен");
		UnitAssert.True(Same(gpk, wpk, CryptoSLHDSA.PkSize(set)), nm + ": открытый ключ как в ACVP");
		UnitAssert.True(Same(gsk, wsk, CryptoSLHDSA.SkSize(set)), nm + ": секретный ключ как в ACVP")
	END KeyGen;

	PROCEDURE TestKeyGen*;
	BEGIN
		KeyGen(0, D.KG0_skSeed, D.KG0_skPrf, D.KG0_pkSeed, D.KG0_pk, D.KG0_sk);
		KeyGen(1, D.KG1_skSeed, D.KG1_skPrf, D.KG1_pkSeed, D.KG1_pk, D.KG1_sk);
		KeyGen(2, D.KG2_skSeed, D.KG2_skPrf, D.KG2_pkSeed, D.KG2_pk, D.KG2_sk);
		KeyGen(3, D.KG3_skSeed, D.KG3_skPrf, D.KG3_pkSeed, D.KG3_pk, D.KG3_sk);
		KeyGen(4, D.KG4_skSeed, D.KG4_skPrf, D.KG4_pkSeed, D.KG4_pk, D.KG4_sk);
		KeyGen(5, D.KG5_skSeed, D.KG5_skPrf, D.KG5_pkSeed, D.KG5_pk, D.KG5_sk);
		KeyGen(6, D.KG6_skSeed, D.KG6_skPrf, D.KG6_pkSeed, D.KG6_pk, D.KG6_sk);
		KeyGen(7, D.KG7_skSeed, D.KG7_skPrf, D.KG7_pkSeed, D.KG7_pk, D.KG7_sk);
		KeyGen(8, D.KG8_skSeed, D.KG8_skPrf, D.KG8_pkSeed, D.KG8_pk, D.KG8_sk);
		KeyGen(9, D.KG9_skSeed, D.KG9_skPrf, D.KG9_pkSeed, D.KG9_pk, D.KG9_sk);
		KeyGen(10, D.KG10_skSeed, D.KG10_skPrf, D.KG10_pkSeed, D.KG10_pk, D.KG10_sk);
		KeyGen(11, D.KG11_skSeed, D.KG11_skPrf, D.KG11_pkSeed, D.KG11_pk, D.KG11_sk);
	END TestKeyGen;

	PROCEDURE SigPure (set: INTEGER; IN sk, ctx, msg, rnd, sig: ARRAY OF SHORTCHAR; hedged: BOOLEAN);
		VAR bsk, bctx, bmsg, brnd, wsig, gsig: Bytes; ok: BOOLEAN; nm: ARRAY 40 OF CHAR;
	BEGIN
		Name(set, nm);
		bsk := Hex(sk); bctx := Hex(ctx); bmsg := Hex(msg); wsig := Hex(sig);
		IF hedged THEN brnd := Hex(rnd) ELSE NEW(brnd, 32); Copy(bsk^, 2 * (CryptoSLHDSA.SkSize(set) DIV 4), brnd^, 0, CryptoSLHDSA.SkSize(set) DIV 4) END;
		NEW(gsig, CryptoSLHDSA.SigSize(set));
		ok := CryptoSLHDSA.Sign(set, bsk^, bctx^, Len(ctx), bmsg^, Len(msg), brnd^, gsig^);
		UnitAssert.True(ok, nm + ": подпись выполнена");
		UnitAssert.True(Same(gsig, wsig, CryptoSLHDSA.SigSize(set)), nm + ": подпись как в ACVP")
	END SigPure;

	PROCEDURE SignP (set: INTEGER);
	BEGIN
		CASE set OF
		  0: SigPure(0, D.SG0P_sk, D.SG0P_context, D.SG0P_message, "", D.SG0P_signature, FALSE)
		| 1: SigPure(1, D.SG1P_sk, D.SG1P_context, D.SG1P_message, "", D.SG1P_signature, FALSE)
		| 2: SigPure(2, D.SG2P_sk, D.SG2P_context, D.SG2P_message, "", D.SG2P_signature, FALSE)
		| 3: SigPure(3, D.SG3P_sk, D.SG3P_context, D.SG3P_message, "", D.SG3P_signature, FALSE)
		| 4: SigPure(4, D.SG4P_sk, D.SG4P_context, D.SG4P_message, "", D.SG4P_signature, FALSE)
		| 5: SigPure(5, D.SG5P_sk, D.SG5P_context, D.SG5P_message, "", D.SG5P_signature, FALSE)
		| 6: SigPure(6, D.SG6P_sk, D.SG6P_context, D.SG6P_message, "", D.SG6P_signature, FALSE)
		| 7: SigPure(7, D.SG7P_sk, D.SG7P_context, D.SG7P_message, "", D.SG7P_signature, FALSE)
		| 8: SigPure(8, D.SG8P_sk, D.SG8P_context, D.SG8P_message, "", D.SG8P_signature, FALSE)
		| 9: SigPure(9, D.SG9P_sk, D.SG9P_context, D.SG9P_message, "", D.SG9P_signature, FALSE)
		| 10: SigPure(10, D.SG10P_sk, D.SG10P_context, D.SG10P_message, "", D.SG10P_signature, FALSE)
		| 11: SigPure(11, D.SG11P_sk, D.SG11P_context, D.SG11P_message, "", D.SG11P_signature, FALSE)
		END
	END SignP;

	PROCEDURE TestSignPureFast*;
		VAR x: INTEGER;
	BEGIN
		FOR x := 0 TO 5 DO SignP(2 + 4 * (x DIV 2) + x MOD 2) END
	END TestSignPureFast;

	PROCEDURE TestSignPureSmall*;
		VAR x: INTEGER;
	BEGIN
		FOR x := 0 TO 5 DO SignP(4 * (x DIV 2) + x MOD 2) END
	END TestSignPureSmall;

	PROCEDURE SigHash (set: INTEGER; IN sk, ctx, oid, ph, sig: ARRAY OF SHORTCHAR);
		VAR bsk, bctx, boid, bph, wsig, gsig, rnd: Bytes; ok: BOOLEAN; nm: ARRAY 40 OF CHAR;
	BEGIN
		Name(set, nm);
		bsk := Hex(sk); bctx := Hex(ctx); boid := Hex(oid); bph := Hex(ph); wsig := Hex(sig);
		NEW(rnd, 32); Copy(bsk^, 2 * (CryptoSLHDSA.SkSize(set) DIV 4), rnd^, 0, CryptoSLHDSA.SkSize(set) DIV 4);
		NEW(gsig, CryptoSLHDSA.SigSize(set));
		ok := CryptoSLHDSA.SignHash(set, bsk^, bctx^, Len(ctx), boid^, Len(oid), bph^, Len(ph), rnd^, gsig^);
		UnitAssert.True(ok, nm + " HashSLH-DSA: подпись выполнена");
		UnitAssert.True(Same(gsig, wsig, CryptoSLHDSA.SigSize(set)), nm + " HashSLH-DSA: подпись как в ACVP");
		bsk := Hex(sk); NEW(rnd, 1);
		UnitAssert.True(~CryptoSLHDSA.VerifyHash(set, bsk^, bctx^, Len(ctx), boid^, Len(oid), bph^, Len(ph), gsig^), nm + ": секретный ключ вместо открытого не годится")
	END SigHash;

	PROCEDURE TestSignHash*;
	BEGIN
		SigHash(2, D.SG2H_sk, D.SG2H_context, D.SG2H_oid, D.SG2H_ph, D.SG2H_signature);
		SigHash(3, D.SG3H_sk, D.SG3H_context, D.SG3H_oid, D.SG3H_ph, D.SG3H_signature);
		SigHash(11, D.SG11H_sk, D.SG11H_context, D.SG11H_oid, D.SG11H_ph, D.SG11H_signature)
	END TestSignHash;

	PROCEDURE SigInternal (set: INTEGER; IN sk, msg, sig: ARRAY OF SHORTCHAR);
		VAR bsk, bmsg, wsig, gsig, rnd: Bytes; ok: BOOLEAN; nm: ARRAY 40 OF CHAR;
	BEGIN
		Name(set, nm);
		bsk := Hex(sk); bmsg := Hex(msg); wsig := Hex(sig);
		NEW(rnd, 32); Copy(bsk^, 2 * (CryptoSLHDSA.SkSize(set) DIV 4), rnd^, 0, CryptoSLHDSA.SkSize(set) DIV 4);
		NEW(gsig, CryptoSLHDSA.SigSize(set));
		ok := CryptoSLHDSA.SignInternal(set, bsk^, bmsg^, Len(msg), rnd^, gsig^);
		UnitAssert.True(ok, nm + " внутренняя: подпись выполнена");
		UnitAssert.True(Same(gsig, wsig, CryptoSLHDSA.SigSize(set)), nm + " внутренняя: подпись как в ACVP")
	END SigInternal;

	PROCEDURE TestSignInternal*;
	BEGIN
		SigInternal(2, D.SG2I_sk, D.SG2I_message, D.SG2I_signature);
		SigInternal(3, D.SG3I_sk, D.SG3I_message, D.SG3I_signature)
	END TestSignInternal;

	PROCEDURE TestSignHedged*;
	BEGIN
		SigPure(2, D.SG2R_sk, D.SG2R_context, D.SG2R_message, D.SG2R_additionalRandomness, D.SG2R_signature, TRUE);
		SigPure(3, D.SG3R_sk, D.SG3R_context, D.SG3R_message, D.SG3R_additionalRandomness, D.SG3R_signature, TRUE);
		SigPure(6, D.SG6R_sk, D.SG6R_context, D.SG6R_message, D.SG6R_additionalRandomness, D.SG6R_signature, TRUE)
	END TestSignHedged;

	PROCEDURE VerPure (set: INTEGER; IN pk, ctx, msg, sig: ARRAY OF SHORTCHAR; want: BOOLEAN; IN what: ARRAY OF CHAR);
		VAR bpk, bctx, bmsg, bsig: Bytes; nm: ARRAY 40 OF CHAR;
	BEGIN
		Name(set, nm);
		bpk := Hex(pk); bctx := Hex(ctx); bmsg := Hex(msg); bsig := Hex(sig);
		UnitAssert.True(CryptoSLHDSA.Verify(set, bpk^, bctx^, Len(ctx), bmsg^, Len(msg), bsig^) = want, nm + ": " + what)
	END VerPure;

	PROCEDURE VerifyP (set: INTEGER);
	BEGIN
		CASE set OF
		  0: VerPure(0, D.SG0P_pk, D.SG0P_context, D.SG0P_message, D.SG0P_signature, TRUE, "годная подпись")
		| 1: VerPure(1, D.SG1P_pk, D.SG1P_context, D.SG1P_message, D.SG1P_signature, TRUE, "годная подпись")
		| 2: VerPure(2, D.SG2P_pk, D.SG2P_context, D.SG2P_message, D.SG2P_signature, TRUE, "годная подпись")
		| 3: VerPure(3, D.SG3P_pk, D.SG3P_context, D.SG3P_message, D.SG3P_signature, TRUE, "годная подпись")
		| 4: VerPure(4, D.SG4P_pk, D.SG4P_context, D.SG4P_message, D.SG4P_signature, TRUE, "годная подпись")
		| 5: VerPure(5, D.SG5P_pk, D.SG5P_context, D.SG5P_message, D.SG5P_signature, TRUE, "годная подпись")
		| 6: VerPure(6, D.SG6P_pk, D.SG6P_context, D.SG6P_message, D.SG6P_signature, TRUE, "годная подпись")
		| 7: VerPure(7, D.SG7P_pk, D.SG7P_context, D.SG7P_message, D.SG7P_signature, TRUE, "годная подпись")
		| 8: VerPure(8, D.SG8P_pk, D.SG8P_context, D.SG8P_message, D.SG8P_signature, TRUE, "годная подпись")
		| 9: VerPure(9, D.SG9P_pk, D.SG9P_context, D.SG9P_message, D.SG9P_signature, TRUE, "годная подпись")
		| 10: VerPure(10, D.SG10P_pk, D.SG10P_context, D.SG10P_message, D.SG10P_signature, TRUE, "годная подпись")
		| 11: VerPure(11, D.SG11P_pk, D.SG11P_context, D.SG11P_message, D.SG11P_signature, TRUE, "годная подпись")
		END
	END VerifyP;

	PROCEDURE TestVerifyAll*;
		VAR x: INTEGER;
	BEGIN
		FOR x := 0 TO 11 DO VerifyP(x) END
	END TestVerifyAll;

	PROCEDURE TestVerifyBad*;
	BEGIN
		VerPure(0, D.SV0R_pk, D.SV0R_context, D.SV0R_message, D.SV0R_signature, FALSE, "ACVP: изменён R");
		VerPure(0, D.SV0F_pk, D.SV0F_context, D.SV0F_message, D.SV0F_signature, FALSE, "ACVP: изменена часть FORS");
		VerPure(0, D.SV0H_pk, D.SV0H_context, D.SV0H_message, D.SV0H_signature, FALSE, "ACVP: изменено гипердерево");
		VerPure(0, D.SV0M_pk, D.SV0M_context, D.SV0M_message, D.SV0M_signature, FALSE, "ACVP: изменено сообщение");
		VerPure(3, D.SV3R_pk, D.SV3R_context, D.SV3R_message, D.SV3R_signature, FALSE, "ACVP: изменён R");
		VerPure(3, D.SV3F_pk, D.SV3F_context, D.SV3F_message, D.SV3F_signature, FALSE, "ACVP: изменена часть FORS");
		VerPure(3, D.SV3H_pk, D.SV3H_context, D.SV3H_message, D.SV3H_signature, FALSE, "ACVP: изменено гипердерево");
		VerPure(3, D.SV3M_pk, D.SV3M_context, D.SV3M_message, D.SV3M_signature, FALSE, "ACVP: изменено сообщение");
	END TestVerifyBad;

	(* Порча валидной подписи набора set в одном байте области: R, FORS, гипердерево; порча сообщения и контекста;
	   подпись короче и длиннее нужной. *)
	PROCEDURE Corrupt (set: INTEGER; IN pk, ctx, msg, sig: ARRAY OF SHORTCHAR);
		VAR bpk, bctx, bmsg, bsig, t, longer: Bytes; n, sz, i, o: INTEGER; nm, x: ARRAY 40 OF CHAR;
	BEGIN
		Name(set, nm);
		bpk := Hex(pk); bctx := Hex(ctx); bmsg := Hex(msg); bsig := Hex(sig);
		n := CryptoSLHDSA.PkSize(set) DIV 2; sz := CryptoSLHDSA.SigSize(set);
		UnitAssert.True(CryptoSLHDSA.Verify(set, bpk^, bctx^, Len(ctx), bmsg^, Len(msg), bsig^), nm + ": исходная подпись годна");
		(* R, начало FORS, середина FORS, начало гипердерева, последний байт *)
		FOR i := 0 TO 4 DO
			CASE i OF
				0: o := 0
			| 1: o := n
			| 2: o := sz DIV 4
			| 3: o := sz - sz DIV 4
			| 4: o := sz - 1
			END;
			NEW(t, sz); Copy(bsig^, 0, t^, 0, sz);
			t[o] := SHORT(CHR((ORD(t[o]) + 1) MOD 256)); Strings.IntToString(o, x);
			UnitAssert.True(~CryptoSLHDSA.Verify(set, bpk^, bctx^, Len(ctx), bmsg^, Len(msg), t^), nm + ": порча подписи, байт " + x)
		END;
		NEW(t, Len(msg)); Copy(bmsg^, 0, t^, 0, Len(msg));
		IF Len(msg) > 0 THEN t[0] := SHORT(CHR((ORD(t[0]) + 1) MOD 256)) END;
		UnitAssert.True(~CryptoSLHDSA.Verify(set, bpk^, bctx^, Len(ctx), t^, Len(msg), bsig^), nm + ": порча сообщения");
		UnitAssert.True(~CryptoSLHDSA.Verify(set, bpk^, bctx^, Len(ctx) - 1, bmsg^, Len(msg), bsig^), nm + ": другой контекст");
		NEW(t, sz - 1); Copy(bsig^, 0, t^, 0, sz - 1);
		UnitAssert.True(~CryptoSLHDSA.Verify(set, bpk^, bctx^, Len(ctx), bmsg^, Len(msg), t^), nm + ": подпись короче");
		NEW(longer, sz + 1); Copy(bsig^, 0, longer^, 0, sz);
		UnitAssert.True(~CryptoSLHDSA.Verify(set, bpk^, bctx^, Len(ctx), bmsg^, Len(msg), longer^), nm + ": подпись длиннее");
		NEW(t, LEN(bpk^)); Copy(bpk^, 0, t^, 0, LEN(bpk^));
		t[n] := SHORT(CHR((ORD(t[n]) + 1) MOD 256));
		UnitAssert.True(~CryptoSLHDSA.Verify(set, t^, bctx^, Len(ctx), bmsg^, Len(msg), bsig^), nm + ": порча корня ключа")
	END Corrupt;

	PROCEDURE TestCorrupt*;
	BEGIN
		Corrupt(0, D.SG0P_pk, D.SG0P_context, D.SG0P_message, D.SG0P_signature);
		Corrupt(2, D.SG2P_pk, D.SG2P_context, D.SG2P_message, D.SG2P_signature);
		Corrupt(3, D.SG3P_pk, D.SG3P_context, D.SG3P_message, D.SG3P_signature);
		Corrupt(10, D.SG10P_pk, D.SG10P_context, D.SG10P_message, D.SG10P_signature)
	END TestCorrupt;

	PROCEDURE TestSizes*;
	BEGIN
		UnitAssert.True((CryptoSLHDSA.PkSize(0) = 32) & (CryptoSLHDSA.SkSize(0) = 64) & (CryptoSLHDSA.SigSize(0) = 7856), "128s");
		UnitAssert.True(CryptoSLHDSA.SigSize(2) = 17088, "128f");
		UnitAssert.True((CryptoSLHDSA.PkSize(4) = 48) & (CryptoSLHDSA.SkSize(4) = 96) & (CryptoSLHDSA.SigSize(4) = 16224), "192s");
		UnitAssert.True(CryptoSLHDSA.SigSize(6) = 35664, "192f");
		UnitAssert.True((CryptoSLHDSA.PkSize(8) = 64) & (CryptoSLHDSA.SkSize(8) = 128) & (CryptoSLHDSA.SigSize(8) = 29792), "256s");
		UnitAssert.True(CryptoSLHDSA.SigSize(10) = 49856, "256f");
		UnitAssert.True((CryptoSLHDSA.SigSize(12) = 0) & (CryptoSLHDSA.PkSize(-1) = 0), "неизвестный набор")
	END TestSizes;

	PROCEDURE TestBadArguments*;
		VAR pk, sk, sig, msg, small: Bytes;
	BEGIN
		NEW(pk, 32); NEW(sk, 64); NEW(sig, 17088); NEW(msg, 10); NEW(small, 10);
		UnitAssert.True(~CryptoSLHDSA.GenerateKey(50, pk^, sk^), "неизвестный набор");
		UnitAssert.True(~CryptoSLHDSA.GenerateKey(2, small^, sk^), "короткий буфер ключа");
		UnitAssert.True(CryptoSLHDSA.GenerateKey(2, pk^, sk^), "ключи 128f");
		UnitAssert.True(~CryptoSLHDSA.SignRandom(2, sk^, msg^, 256, msg^, 10, sig^), "контекст длиннее 255");
		UnitAssert.True(~CryptoSLHDSA.SignRandom(2, sk^, msg^, 0, msg^, 10, small^), "короткий буфер подписи");
		UnitAssert.True(CryptoSLHDSA.SignRandom(2, sk^, msg^, 0, msg^, 10, sig^), "подпись");
		UnitAssert.True(CryptoSLHDSA.Verify(2, pk^, msg^, 0, msg^, 10, sig^), "проверка");
		UnitAssert.True(~CryptoSLHDSA.Verify(2, pk^, msg^, 0, msg^, 10, small^), "короткая подпись");
		UnitAssert.True(~CryptoSLHDSA.Verify(0, pk^, msg^, 0, msg^, 10, sig^), "ключ другого набора")
	END TestBadArguments;

	PROCEDURE RoundTrip (set: INTEGER);
		VAR pk, sk, sig, msg, ctx: Bytes; i: INTEGER; nm: ARRAY 40 OF CHAR;
	BEGIN
		Name(set, nm);
		NEW(pk, CryptoSLHDSA.PkSize(set)); NEW(sk, CryptoSLHDSA.SkSize(set)); NEW(sig, CryptoSLHDSA.SigSize(set));
		NEW(msg, 100); NEW(ctx, 5);
		FOR i := 0 TO 99 DO msg[i] := SHORT(CHR(i * 7 MOD 256)) END;
		FOR i := 0 TO 4 DO ctx[i] := SHORT(CHR(65 + i)) END;
		UnitAssert.True(CryptoSLHDSA.GenerateKey(set, pk^, sk^), nm + ": ключи");
		UnitAssert.True(CryptoSLHDSA.SignRandom(set, sk^, ctx^, 5, msg^, 100, sig^), nm + ": подпись");
		UnitAssert.True(CryptoSLHDSA.Verify(set, pk^, ctx^, 5, msg^, 100, sig^), nm + ": проверка");
		msg[50] := SHORT(CHR((ORD(msg[50]) + 1) MOD 256));
		UnitAssert.True(~CryptoSLHDSA.Verify(set, pk^, ctx^, 5, msg^, 100, sig^), nm + ": другое сообщение")
	END RoundTrip;

	PROCEDURE TestRoundTrip*;
	BEGIN
		RoundTrip(2); RoundTrip(3); RoundTrip(6); RoundTrip(7); RoundTrip(10); RoundTrip(11)
	END TestRoundTrip;

	PROCEDURE TestRoundTripSmall*;
	BEGIN
		RoundTrip(0); RoundTrip(1)
	END TestRoundTripSmall;

	PROCEDURE Msg (IN name: ARRAY OF CHAR; us: LONGINT);
		VAR x: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(SHORT(us DIV 1000), x); Console.WriteStr(name); Console.WriteStr(" "); Console.WriteStr(x); Console.WriteStr(" мс"); Console.WriteLn
	END Msg;

	PROCEDURE Bench*;
		(* время ключа, подписи и проверки на каждом наборе, мс *)
		VAR set, i: INTEGER; pk, sk, sig, msg: Bytes; t0: LONGINT; ok: BOOLEAN; nm: ARRAY 40 OF CHAR;
	BEGIN
		NEW(msg, 32);
		FOR set := 0 TO 11 DO
			Name(set, nm);
			NEW(pk, CryptoSLHDSA.PkSize(set)); NEW(sk, CryptoSLHDSA.SkSize(set)); NEW(sig, CryptoSLHDSA.SigSize(set));
			t0 := Kernel.Time(); ok := CryptoSLHDSA.GenerateKey(set, pk^, sk^); Msg(nm + " ключ", Kernel.Time() - t0);
			t0 := Kernel.Time(); ok := CryptoSLHDSA.SignRandom(set, sk^, msg^, 0, msg^, 32, sig^); Msg(nm + " подпись", Kernel.Time() - t0);
			t0 := Kernel.Time(); ok := CryptoSLHDSA.Verify(set, pk^, msg^, 0, msg^, 32, sig^); Msg(nm + " проверка", Kernel.Time() - t0)
		END
	END Bench;

END Crypto_devSLHDSA.

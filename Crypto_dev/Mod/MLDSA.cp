MODULE Crypto_devMLDSA;
(** ML-DSA (FIPS 204): векторы NIST ACVP (KeyGen; подпись чистая, HashML-DSA, внутренняя, по готовому mu, с rnd; проверка
	годных и негодных подписей), круговой обход со случайными входами, порча подписи, ключа, сообщения и контекста,
	размеры, независимость времени подписи от ключа. *)

	IMPORT Kernel, Console, Strings, CryptoMLDSA, CryptoUtils, CryptoX509, D := Crypto_devMLDSAData, C := Crypto_devMLDSACerts, UnitAssert;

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

	PROCEDURE Len (IN s: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		RETURN StrLen(s) DIV 2
	END Len;

	PROCEDURE Same (a, b: Bytes; n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF (LEN(a^) < n) OR (LEN(b^) < n) THEN RETURN FALSE END;
		i := 0; WHILE (i < n) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = n
	END Same;

	PROCEDURE KeyGen (set: INTEGER; IN seed, pk, sk: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR bs, wpk, wsk, gpk, gsk: Bytes;
	BEGIN
		bs := Hex(seed); wpk := Hex(pk); wsk := Hex(sk);
		NEW(gpk, CryptoMLDSA.PkSize(set)); NEW(gsk, CryptoMLDSA.SkSize(set));
		UnitAssert.True(CryptoMLDSA.KeyGenDet(set, bs^, gpk^, gsk^), what + ": KeyGen выполнен");
		UnitAssert.True(Same(gpk, wpk, CryptoMLDSA.PkSize(set)), what + ": открытый ключ как в ACVP");
		UnitAssert.True(Same(gsk, wsk, CryptoMLDSA.SkSize(set)), what + ": секретный ключ как в ACVP")
	END KeyGen;

	PROCEDURE TestKeyGen*;
	BEGIN
		KeyGen(44, D.KG44_seed, D.KG44_pk, D.KG44_sk, "ML-DSA-44");
		KeyGen(65, D.KG65_seed, D.KG65_pk, D.KG65_sk, "ML-DSA-65");
		KeyGen(87, D.KG87_seed, D.KG87_pk, D.KG87_sk, "ML-DSA-87");
	END TestKeyGen;

	PROCEDURE SigPure (set: INTEGER; IN sk, ctx, msg, rnd, sig: ARRAY OF SHORTCHAR; hedged: BOOLEAN; IN what: ARRAY OF CHAR);
		VAR bsk, bctx, bmsg, brnd, wsig, gsig: Bytes; ok: BOOLEAN;
	BEGIN
		bsk := Hex(sk); bctx := Hex(ctx); bmsg := Hex(msg); wsig := Hex(sig);
		IF hedged THEN brnd := Hex(rnd) ELSE NEW(brnd, 32) END;
		NEW(gsig, CryptoMLDSA.SigSize(set));
		ok := CryptoMLDSA.Sign(set, bsk^, bctx^, Len(ctx), bmsg^, Len(msg), brnd^, gsig^);
		UnitAssert.True(ok, what + ": подпись выполнена");
		UnitAssert.True(Same(gsig, wsig, CryptoMLDSA.SigSize(set)), what + ": подпись как в ACVP")
	END SigPure;

	PROCEDURE TestSignPure*;
	BEGIN
		SigPure(44, D.SG44P_sk, D.SG44P_context, D.SG44P_message, "", D.SG44P_signature, FALSE, "ML-DSA-44 чистая");
		SigPure(65, D.SG65P_sk, D.SG65P_context, D.SG65P_message, "", D.SG65P_signature, FALSE, "ML-DSA-65 чистая");
		SigPure(87, D.SG87P_sk, D.SG87P_context, D.SG87P_message, "", D.SG87P_signature, FALSE, "ML-DSA-87 чистая");
	END TestSignPure;

	PROCEDURE TestSignHedged*;
	BEGIN
		SigPure(44, D.SG44R_sk, D.SG44R_context, D.SG44R_message, D.SG44R_rnd, D.SG44R_signature, TRUE, "ML-DSA-44 с rnd");
		SigPure(65, D.SG65R_sk, D.SG65R_context, D.SG65R_message, D.SG65R_rnd, D.SG65R_signature, TRUE, "ML-DSA-65 с rnd");
		SigPure(87, D.SG87R_sk, D.SG87R_context, D.SG87R_message, D.SG87R_rnd, D.SG87R_signature, TRUE, "ML-DSA-87 с rnd");
	END TestSignHedged;

	PROCEDURE SigHash (set: INTEGER; IN sk, ctx, oid, ph, sig: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR bsk, bctx, boid, bph, wsig, gsig, rnd: Bytes; ok: BOOLEAN;
	BEGIN
		bsk := Hex(sk); bctx := Hex(ctx); boid := Hex(oid); bph := Hex(ph); wsig := Hex(sig);
		NEW(rnd, 32); NEW(gsig, CryptoMLDSA.SigSize(set));
		ok := CryptoMLDSA.SignHash(set, bsk^, bctx^, Len(ctx), boid^, Len(oid), bph^, Len(ph), rnd^, gsig^);
		UnitAssert.True(ok, what + ": подпись выполнена");
		UnitAssert.True(Same(gsig, wsig, CryptoMLDSA.SigSize(set)), what + ": подпись как в ACVP")
	END SigHash;

	PROCEDURE TestSignHash*;
	BEGIN
		SigHash(44, D.SG44H_sk, D.SG44H_context, D.SG44H_oid, D.SG44H_ph, D.SG44H_signature, "ML-DSA-44 HashML-DSA");
		SigHash(65, D.SG65H_sk, D.SG65H_context, D.SG65H_oid, D.SG65H_ph, D.SG65H_signature, "ML-DSA-65 HashML-DSA");
		SigHash(87, D.SG87H_sk, D.SG87H_context, D.SG87H_oid, D.SG87H_ph, D.SG87H_signature, "ML-DSA-87 HashML-DSA");
	END TestSignHash;

	PROCEDURE SigInternal (set: INTEGER; IN sk, msg, sig: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR bsk, bmsg, wsig, gsig, rnd: Bytes; ok: BOOLEAN;
	BEGIN
		bsk := Hex(sk); bmsg := Hex(msg); wsig := Hex(sig);
		NEW(rnd, 32); NEW(gsig, CryptoMLDSA.SigSize(set));
		ok := CryptoMLDSA.SignInternal(set, bsk^, bmsg^, Len(msg), rnd^, gsig^);
		UnitAssert.True(ok, what + ": подпись выполнена");
		UnitAssert.True(Same(gsig, wsig, CryptoMLDSA.SigSize(set)), what + ": подпись как в ACVP")
	END SigInternal;

	PROCEDURE SigMu (set: INTEGER; IN sk, mu, sig: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR bsk, bmu, wsig, gsig, rnd: Bytes; ok: BOOLEAN;
	BEGIN
		bsk := Hex(sk); bmu := Hex(mu); wsig := Hex(sig);
		NEW(rnd, 32); NEW(gsig, CryptoMLDSA.SigSize(set));
		ok := CryptoMLDSA.SignMu(set, bsk^, bmu^, rnd^, gsig^);
		UnitAssert.True(ok, what + ": подпись выполнена");
		UnitAssert.True(Same(gsig, wsig, CryptoMLDSA.SigSize(set)), what + ": подпись как в ACVP")
	END SigMu;

	PROCEDURE TestSignInternal*;
	BEGIN
		SigInternal(44, D.SG44I_sk, D.SG44I_message, D.SG44I_signature, "ML-DSA-44 внутренняя");
		SigMu(44, D.SG44M_sk, D.SG44M_mu, D.SG44M_signature, "ML-DSA-44 по mu");
		SigInternal(65, D.SG65I_sk, D.SG65I_message, D.SG65I_signature, "ML-DSA-65 внутренняя");
		SigMu(65, D.SG65M_sk, D.SG65M_mu, D.SG65M_signature, "ML-DSA-65 по mu");
		SigInternal(87, D.SG87I_sk, D.SG87I_message, D.SG87I_signature, "ML-DSA-87 внутренняя");
		SigMu(87, D.SG87M_sk, D.SG87M_mu, D.SG87M_signature, "ML-DSA-87 по mu");
	END TestSignInternal;

	PROCEDURE VerPure (set: INTEGER; IN pk, ctx, msg, sig: ARRAY OF SHORTCHAR; want: BOOLEAN; IN what: ARRAY OF CHAR);
		VAR bpk, bctx, bmsg, bsig: Bytes;
	BEGIN
		bpk := Hex(pk); bctx := Hex(ctx); bmsg := Hex(msg); bsig := Hex(sig);
		UnitAssert.True(CryptoMLDSA.Verify(set, bpk^, bctx^, Len(ctx), bmsg^, Len(msg), bsig^) = want, what)
	END VerPure;

	PROCEDURE VerInternal (set: INTEGER; IN pk, msg, sig: ARRAY OF SHORTCHAR; want: BOOLEAN; IN what: ARRAY OF CHAR);
		VAR bpk, bmsg, bsig: Bytes;
	BEGIN
		bpk := Hex(pk); bmsg := Hex(msg); bsig := Hex(sig);
		UnitAssert.True(CryptoMLDSA.VerifyInternal(set, bpk^, bmsg^, Len(msg), bsig^) = want, what)
	END VerInternal;

	PROCEDURE TestVerify*;
	BEGIN
		VerPure(44, D.SV44POK_pk, D.SV44POK_context, D.SV44POK_message, D.SV44POK_signature, TRUE, "ML-DSA-44 чистая, OK");
		VerInternal(44, D.SV44IOK_pk, D.SV44IOK_message, D.SV44IOK_signature, TRUE, "ML-DSA-44 внутренняя, OK");
		VerPure(44, D.SV44PBAD_pk, D.SV44PBAD_context, D.SV44PBAD_message, D.SV44PBAD_signature, FALSE, "ML-DSA-44 чистая, BAD");
		VerInternal(44, D.SV44IBAD_pk, D.SV44IBAD_message, D.SV44IBAD_signature, FALSE, "ML-DSA-44 внутренняя, BAD");
		VerPure(65, D.SV65POK_pk, D.SV65POK_context, D.SV65POK_message, D.SV65POK_signature, TRUE, "ML-DSA-65 чистая, OK");
		VerInternal(65, D.SV65IOK_pk, D.SV65IOK_message, D.SV65IOK_signature, TRUE, "ML-DSA-65 внутренняя, OK");
		VerPure(65, D.SV65PBAD_pk, D.SV65PBAD_context, D.SV65PBAD_message, D.SV65PBAD_signature, FALSE, "ML-DSA-65 чистая, BAD");
		VerInternal(65, D.SV65IBAD_pk, D.SV65IBAD_message, D.SV65IBAD_signature, FALSE, "ML-DSA-65 внутренняя, BAD");
		VerPure(87, D.SV87POK_pk, D.SV87POK_context, D.SV87POK_message, D.SV87POK_signature, TRUE, "ML-DSA-87 чистая, OK");
		VerInternal(87, D.SV87IOK_pk, D.SV87IOK_message, D.SV87IOK_signature, TRUE, "ML-DSA-87 внутренняя, OK");
		VerPure(87, D.SV87PBAD_pk, D.SV87PBAD_context, D.SV87PBAD_message, D.SV87PBAD_signature, FALSE, "ML-DSA-87 чистая, BAD");
		VerInternal(87, D.SV87IBAD_pk, D.SV87IBAD_message, D.SV87IBAD_signature, FALSE, "ML-DSA-87 внутренняя, BAD");
	END TestVerify;

	PROCEDURE Cert (IN hex: ARRAY OF SHORTCHAR): CryptoX509.Certificate;
		VAR b: Bytes; res: INTEGER;
	BEGIN
		b := Hex(hex);
		RETURN CryptoX509.ReadCert(b^, 0, StrLen(hex) DIV 2, res)
	END Cert;

	PROCEDURE TestCertChain*;
		(* корень ML-DSA-65 подписывает лист EC P-256, корень ML-DSA-87 — лист с ключом ML-DSA-44; цепочки проверяются через
		   VerifyChain, подмена байта подписи или чужой корень отвергаются *)
		VAR ca65, ca87, leafEc, leafDsa, bad: CryptoX509.Certificate; err: INTEGER; ok: BOOLEAN;
	BEGIN
		ca65 := Cert(C.CA65); ca87 := Cert(C.CA87); leafEc := Cert(C.LeafEC); leafDsa := Cert(C.LeafMlDsa);
		UnitAssert.True((ca65 # NIL) & (ca87 # NIL) & (leafEc # NIL) & (leafDsa # NIL), "сертификаты разобраны");
		UnitAssert.True((ca65.keyType = CryptoX509.KeyMlDsa) & (ca65.mldsaSet = 65), "ключ корня ML-DSA-65");
		UnitAssert.True((leafDsa.keyType = CryptoX509.KeyMlDsa) & (leafDsa.mldsaSet = 44), "ключ листа ML-DSA-44");
		UnitAssert.True(leafEc.sigType = CryptoX509.SigMlDsa, "подпись листа — ML-DSA");
		UnitAssert.True(CryptoX509.CheckSignature(ca65, ca65), "корень ML-DSA-65 подписан сам собой");
		UnitAssert.True(CryptoX509.CheckSignature(ca87, ca87), "корень ML-DSA-87 подписан сам собой");
		UnitAssert.True(CryptoX509.CheckSignature(leafEc, ca65), "лист EC подписан корнем ML-DSA-65");
		UnitAssert.True(CryptoX509.CheckSignature(leafDsa, ca87), "лист ML-DSA-44 подписан корнем ML-DSA-87");
		UnitAssert.True(~CryptoX509.CheckSignature(leafEc, ca87), "чужой корень (другой набор) отвергнут");
		UnitAssert.True(~CryptoX509.CheckSignature(leafDsa, ca65), "лист другого корня отвергнут");
		CryptoX509.AddTrusted(ca65);
		ok := CryptoX509.VerifyChain(leafEc, NIL, CryptoX509.TrustedRoots(), "localhost", {}, err);
		UnitAssert.True(ok, "цепочка лист EC - корень ML-DSA-65 принята");
		bad := Cert(C.LeafEC);
		bad.signature[100] := SHORT(CHR((ORD(bad.signature[100]) + 1) MOD 256));
		UnitAssert.True(~CryptoX509.CheckSignature(bad, ca65), "испорченная подпись сертификата отвергнута")
	END TestCertChain;

	PROCEDURE Fill (b: Bytes; seed: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO LEN(b^) - 1 DO b[i] := SHORT(CHR((i * 7 + seed) MOD 256)) END
	END Fill;

	PROCEDURE RoundTrip (set: INTEGER; IN what: ARRAY OF CHAR);
		VAR pk, sk, sig, msg, ctx, bad: Bytes; ok: BOOLEAN; i: INTEGER;
	BEGIN
		NEW(pk, CryptoMLDSA.PkSize(set)); NEW(sk, CryptoMLDSA.SkSize(set)); NEW(sig, CryptoMLDSA.SigSize(set));
		NEW(msg, 1000); NEW(ctx, 20); Fill(msg, 3); Fill(ctx, 9);
		UnitAssert.True(CryptoMLDSA.GenerateKey(set, pk^, sk^), what + ": ключи созданы");
		UnitAssert.True(CryptoMLDSA.SignRandom(set, sk^, ctx^, 20, msg^, 1000, sig^), what + ": подписано");
		UnitAssert.True(CryptoMLDSA.Verify(set, pk^, ctx^, 20, msg^, 1000, sig^), what + ": подпись верна");
		(* порча сообщения, контекста, подписи (c~, z, подсказки), ключа *)
		msg[500] := SHORT(CHR((ORD(msg[500]) + 1) MOD 256));
		UnitAssert.True(~CryptoMLDSA.Verify(set, pk^, ctx^, 20, msg^, 1000, sig^), what + ": другое сообщение отвергнуто");
		msg[500] := SHORT(CHR((ORD(msg[500]) + 255) MOD 256));
		UnitAssert.True(~CryptoMLDSA.Verify(set, pk^, ctx^, 19, msg^, 1000, sig^), what + ": другой контекст отвергнут");
		NEW(bad, LEN(sig^));
		FOR i := 0 TO LEN(sig^) - 1 DO bad[i] := sig[i] END;
		bad[0] := SHORT(CHR((ORD(bad[0]) + 1) MOD 256));
		UnitAssert.True(~CryptoMLDSA.Verify(set, pk^, ctx^, 20, msg^, 1000, bad^), what + ": порча c~ отвергнута");
		bad[0] := sig[0]; bad[64] := SHORT(CHR((ORD(bad[64]) + 1) MOD 256));
		UnitAssert.True(~CryptoMLDSA.Verify(set, pk^, ctx^, 20, msg^, 1000, bad^), what + ": порча z отвергнута");
		bad[64] := sig[64]; bad[LEN(sig^) - 1] := SHORT(CHR((ORD(bad[LEN(sig^) - 1]) + 1) MOD 256));
		UnitAssert.True(~CryptoMLDSA.Verify(set, pk^, ctx^, 20, msg^, 1000, bad^), what + ": порча подсказок отвергнута");
		NEW(bad, LEN(pk^));
		FOR i := 0 TO LEN(pk^) - 1 DO bad[i] := pk[i] END;
		bad[40] := SHORT(CHR((ORD(bad[40]) + 1) MOD 256));
		UnitAssert.True(~CryptoMLDSA.Verify(set, bad^, ctx^, 20, msg^, 1000, sig^), what + ": другой ключ отвергнут")
	END RoundTrip;

	PROCEDURE TestRoundTrip*;
	BEGIN
		RoundTrip(44, "ML-DSA-44"); RoundTrip(65, "ML-DSA-65"); RoundTrip(87, "ML-DSA-87")
	END TestRoundTrip;

	PROCEDURE TestSizes*;
	BEGIN
		UnitAssert.EqualInt(1312, CryptoMLDSA.PkSize(44), "pk 44"); UnitAssert.EqualInt(2560, CryptoMLDSA.SkSize(44), "sk 44");
		UnitAssert.EqualInt(2420, CryptoMLDSA.SigSize(44), "sig 44");
		UnitAssert.EqualInt(1952, CryptoMLDSA.PkSize(65), "pk 65"); UnitAssert.EqualInt(4032, CryptoMLDSA.SkSize(65), "sk 65");
		UnitAssert.EqualInt(3309, CryptoMLDSA.SigSize(65), "sig 65");
		UnitAssert.EqualInt(2592, CryptoMLDSA.PkSize(87), "pk 87"); UnitAssert.EqualInt(4896, CryptoMLDSA.SkSize(87), "sk 87");
		UnitAssert.EqualInt(4627, CryptoMLDSA.SigSize(87), "sig 87");
		UnitAssert.EqualInt(0, CryptoMLDSA.PkSize(50), "неизвестный набор")
	END TestSizes;

	PROCEDURE TestBadArguments*;
		VAR pk, sk, sig, msg, small: Bytes;
	BEGIN
		NEW(pk, 1312); NEW(sk, 2560); NEW(sig, 2420); NEW(msg, 10); NEW(small, 10);
		UnitAssert.True(~CryptoMLDSA.GenerateKey(50, pk^, sk^), "неизвестный набор");
		UnitAssert.True(~CryptoMLDSA.GenerateKey(44, small^, sk^), "короткий буфер ключа");
		UnitAssert.True(CryptoMLDSA.GenerateKey(44, pk^, sk^), "ключи 44");
		UnitAssert.True(~CryptoMLDSA.SignRandom(44, sk^, msg^, 256, msg^, 10, sig^), "контекст длиннее 255");
		UnitAssert.True(~CryptoMLDSA.SignRandom(44, sk^, msg^, 0, msg^, 10, small^), "короткий буфер подписи");
		UnitAssert.True(CryptoMLDSA.SignRandom(44, sk^, msg^, 0, msg^, 10, sig^), "подпись");
		UnitAssert.True(~CryptoMLDSA.Verify(44, pk^, msg^, 0, msg^, 10, small^), "короткая подпись");
		UnitAssert.True(~CryptoMLDSA.Verify(65, pk^, msg^, 0, msg^, 10, sig^), "ключ другого набора")
	END TestBadArguments;

	(* Время подписи при ключах с разным числом единичных бит не зависит от значений ключа (допуск 40 %: подпись
	   с отбраковкой даёт разброс по числу попыток, поэтому ключи подписывают одно и то же и берётся минимум серий).
	   Ветвления по секрету ищет tools/ct-scan.py по исходнику. *)
	PROCEDURE TestTimingIndependence*;
		VAR pk1, sk1, pk2, sk2, sig, msg, rnd, seed: Bytes; s, j, i: INTEGER; t0, t1, t2, d: LONGINT; ok: BOOLEAN;
	BEGIN
		NEW(pk1, 1312); NEW(sk1, 2560); NEW(pk2, 1312); NEW(sk2, 2560); NEW(sig, 2420); NEW(msg, 32); NEW(rnd, 32);
		NEW(seed, 32);
		ok := CryptoMLDSA.KeyGenDet(44, seed^, pk1^, sk1^);
		FOR i := 0 TO 31 DO seed[i] := 0FFX END;
		ok := CryptoMLDSA.KeyGenDet(44, seed^, pk2^, sk2^);
		t1 := MAX(LONGINT); t2 := MAX(LONGINT);
		FOR s := 1 TO 5 DO
			t0 := Kernel.Time();
			FOR j := 1 TO 20 DO rnd[0] := SHORT(CHR(j)); ok := CryptoMLDSA.SignInternal(44, sk1^, msg^, 32, rnd^, sig^) END;
			d := Kernel.Time() - t0; IF d < t1 THEN t1 := d END;
			t0 := Kernel.Time();
			FOR j := 1 TO 20 DO rnd[0] := SHORT(CHR(j)); ok := CryptoMLDSA.SignInternal(44, sk2^, msg^, 32, rnd^, sig^) END;
			d := Kernel.Time() - t0; IF d < t2 THEN t2 := d END
		END;
		UnitAssert.True((t1 * 10 >= t2 * 6) & (t2 * 10 >= t1 * 6), "время подписи не зависит от значений ключа")
	END TestTimingIndependence;

	PROCEDURE Msg (IN name: ARRAY OF CHAR; us: LONGINT);
		VAR x: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(SHORT(us), x); Console.WriteStr(name); Console.WriteStr(" "); Console.WriteStr(x); Console.WriteStr(" мкс"); Console.WriteLn
	END Msg;

	PROCEDURE Bench*;
	(** Не тест: время операций, мкс (лучшая из серий). Команда Crypto_devMLDSA.Bench. *)
		VAR set, s, j, i: INTEGER; pk, sk, sig, msg: Bytes; t0, tk, ts, tv, d: LONGINT; ok: BOOLEAN; nm: ARRAY 24 OF CHAR;
	BEGIN
		NEW(msg, 100);
		FOR i := 0 TO 2 DO
			IF i = 0 THEN set := 44 ELSIF i = 1 THEN set := 65 ELSE set := 87 END;
			NEW(pk, CryptoMLDSA.PkSize(set)); NEW(sk, CryptoMLDSA.SkSize(set)); NEW(sig, CryptoMLDSA.SigSize(set));
			tk := MAX(LONGINT); ts := MAX(LONGINT); tv := MAX(LONGINT);
			FOR s := 1 TO 5 DO
				t0 := Kernel.Time(); FOR j := 1 TO 10 DO ok := CryptoMLDSA.GenerateKey(set, pk^, sk^) END;
				d := (Kernel.Time() - t0) * 100; IF d < tk THEN tk := d END;
				t0 := Kernel.Time(); FOR j := 1 TO 10 DO ok := CryptoMLDSA.SignRandom(set, sk^, msg^, 0, msg^, 100, sig^) END;
				d := (Kernel.Time() - t0) * 100; IF d < ts THEN ts := d END;
				t0 := Kernel.Time(); FOR j := 1 TO 10 DO ok := CryptoMLDSA.Verify(set, pk^, msg^, 0, msg^, 100, sig^) END;
				d := (Kernel.Time() - t0) * 100; IF d < tv THEN tv := d END
			END;
			Strings.IntToString(set, nm);
			Msg("ML-DSA-" + nm + " keygen", tk); Msg("ML-DSA-" + nm + " sign", ts); Msg("ML-DSA-" + nm + " verify", tv)
		END
	END Bench;

END Crypto_devMLDSA.

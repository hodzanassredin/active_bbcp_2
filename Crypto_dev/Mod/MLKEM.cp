MODULE Crypto_devMLKEM;
(** ML-KEM (FIPS 203): векторы NIST ACVP (KeyGen, Encaps, Decaps с неявным отказом, проверки ключей), круговой обход
	со случайными входами, порча шифртекста, размеры, независимость времени расшифрования от того, цел ли шифртекст. *)

	IMPORT Kernel, Console, Strings, CryptoMLKEM, CryptoUtils, D := Crypto_devMLKEMData, UnitAssert;

	TYPE Bytes = POINTER TO ARRAY OF SHORTCHAR;

	PROCEDURE StrLen (IN s: ARRAY OF SHORTCHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END; RETURN i
	END StrLen;

	PROCEDURE Hex (IN s: ARRAY OF SHORTCHAR): Bytes;
		VAR b: Bytes; n: INTEGER;
	BEGIN
		n := StrLen(s) DIV 2; NEW(b, n); CryptoUtils.Hex2Bin(s, 0, b^, 0, n); RETURN b
	END Hex;

	PROCEDURE Same (a, b: Bytes): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF LEN(a^) # LEN(b^) THEN RETURN FALSE END;
		i := 0; WHILE (i < LEN(a^)) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = LEN(a^)
	END Same;

	PROCEDURE Copy (a, b: Bytes);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO LEN(a^) - 1 DO b[i] := a[i] END
	END Copy;

	PROCEDURE KeyGen (set: INTEGER; IN d, z, ek, dk: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR bd, bz, wek, wdk, gek, gdk: Bytes;
	BEGIN
		bd := Hex(d); bz := Hex(z); wek := Hex(ek); wdk := Hex(dk);
		NEW(gek, CryptoMLKEM.EkSize(set)); NEW(gdk, CryptoMLKEM.DkSize(set));
		UnitAssert.True(CryptoMLKEM.KeyGenDet(set, bd^, bz^, gek^, gdk^), what + ": KeyGen выполнен");
		UnitAssert.True(Same(gek, wek), what + ": открытый ключ как в ACVP");
		UnitAssert.True(Same(gdk, wdk), what + ": секретный ключ как в ACVP")
	END KeyGen;

	PROCEDURE Encaps (set: INTEGER; IN ek, m, c, k: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR bek, bm, wc, wk, gc, gk: Bytes;
	BEGIN
		bek := Hex(ek); bm := Hex(m); wc := Hex(c); wk := Hex(k);
		NEW(gc, CryptoMLKEM.CtSize(set)); NEW(gk, 32);
		UnitAssert.True(CryptoMLKEM.EncapsDet(set, bek^, bm^, gk^, gc^), what + ": Encaps выполнен");
		UnitAssert.True(Same(gc, wc), what + ": шифртекст как в ACVP");
		UnitAssert.True(Same(gk, wk), what + ": общий секрет как в ACVP")
	END Encaps;

	PROCEDURE Decaps (set: INTEGER; IN dk, c, k: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR bdk, bc, wk, gk: Bytes;
	BEGIN
		bdk := Hex(dk); bc := Hex(c); wk := Hex(k); NEW(gk, 32);
		UnitAssert.True(CryptoMLKEM.Decaps(set, bdk^, bc^, gk^), what + ": Decaps выполнен");
		UnitAssert.True(Same(gk, wk), what + ": общий секрет как в ACVP")
	END Decaps;

	PROCEDURE KeyChecks (set: INTEGER; IN ekOk, ekBad, dkOk, dkBad: ARRAY OF SHORTCHAR; IN what: ARRAY OF CHAR);
		VAR a, b, c, d: Bytes;
	BEGIN
		a := Hex(ekOk); b := Hex(ekBad); c := Hex(dkOk); d := Hex(dkBad);
		UnitAssert.True(CryptoMLKEM.CheckEncapsKey(set, a^), what + ": годный открытый ключ принят");
		UnitAssert.True(~CryptoMLKEM.CheckEncapsKey(set, b^), what + ": ключ с коэффициентом >= q отвергнут");
		UnitAssert.True(CryptoMLKEM.CheckDecapsKey(set, c^), what + ": годный секретный ключ принят");
		UnitAssert.True(~CryptoMLKEM.CheckDecapsKey(set, d^), what + ": секретный ключ с испорченным хешем отвергнут")
	END KeyChecks;

	PROCEDURE TestKeyGen*;
	BEGIN
		KeyGen(512, D.KG512_d, D.KG512_z, D.KG512_ek, D.KG512_dk, "ML-KEM-512");
		KeyGen(768, D.KG768_d, D.KG768_z, D.KG768_ek, D.KG768_dk, "ML-KEM-768");
		KeyGen(1024, D.KG1024_d, D.KG1024_z, D.KG1024_ek, D.KG1024_dk, "ML-KEM-1024")
	END TestKeyGen;

	PROCEDURE TestEncaps*;
	BEGIN
		Encaps(512, D.EN512_ek, D.EN512_m, D.EN512_c, D.EN512_k, "ML-KEM-512");
		Encaps(768, D.EN768_ek, D.EN768_m, D.EN768_c, D.EN768_k, "ML-KEM-768");
		Encaps(1024, D.EN1024_ek, D.EN1024_m, D.EN1024_c, D.EN1024_k, "ML-KEM-1024")
	END TestEncaps;

	PROCEDURE TestDecaps*;
	BEGIN
		Decaps(512, D.DC512OK_dk, D.DC512OK_c, D.DC512OK_k, "ML-KEM-512 обычный");
		Decaps(512, D.DC512BAD_dk, D.DC512BAD_c, D.DC512BAD_k, "ML-KEM-512 испорченный шифртекст");
		Decaps(768, D.DC768OK_dk, D.DC768OK_c, D.DC768OK_k, "ML-KEM-768 обычный");
		Decaps(768, D.DC768BAD_dk, D.DC768BAD_c, D.DC768BAD_k, "ML-KEM-768 испорченный шифртекст");
		Decaps(1024, D.DC1024OK_dk, D.DC1024OK_c, D.DC1024OK_k, "ML-KEM-1024 обычный");
		Decaps(1024, D.DC1024BAD_dk, D.DC1024BAD_c, D.DC1024BAD_k, "ML-KEM-1024 испорченный шифртекст")
	END TestDecaps;

	PROCEDURE TestKeyChecks*;
	BEGIN
		KeyChecks(512, D.EC512OK_ek, D.EC512BAD_ek, D.DK512OK_dk, D.DK512BAD_dk, "ML-KEM-512");
		KeyChecks(768, D.EC768OK_ek, D.EC768BAD_ek, D.DK768OK_dk, D.DK768BAD_dk, "ML-KEM-768");
		KeyChecks(1024, D.EC1024OK_ek, D.EC1024BAD_ek, D.DK1024OK_dk, D.DK1024BAD_dk, "ML-KEM-1024")
	END TestKeyChecks;

	PROCEDURE RoundTrip (set: INTEGER; rounds: INTEGER; IN what: ARRAY OF CHAR);
		VAR ek, dk, c, k1, k2, k3, c2: Bytes; i: INTEGER; ok, okRej, okSame, okDiff: BOOLEAN;
	BEGIN
		NEW(ek, CryptoMLKEM.EkSize(set)); NEW(dk, CryptoMLKEM.DkSize(set)); NEW(c, CryptoMLKEM.CtSize(set));
		NEW(c2, LEN(c^)); NEW(k1, 32); NEW(k2, 32); NEW(k3, 32);
		ok := TRUE; okRej := TRUE; okSame := TRUE; okDiff := TRUE;
		FOR i := 1 TO rounds DO
			IF ~CryptoMLKEM.GenerateKey(set, ek^, dk^) THEN ok := FALSE END;
			IF ~CryptoMLKEM.Encapsulate(set, ek^, k1^, c^) THEN ok := FALSE END;
			IF ~CryptoMLKEM.Decaps(set, dk^, c^, k2^) THEN ok := FALSE END;
			IF ~Same(k1, k2) THEN ok := FALSE END;
			(* порча одного байта: ключ другой, но одинаковый при повторе (неявный отказ), и не равен настоящему *)
			Copy(c, c2); c2[i * 7 MOD LEN(c2^)] := SHORT(CHR((ORD(c2[i * 7 MOD LEN(c2^)]) + 1) MOD 256));
			IF ~CryptoMLKEM.Decaps(set, dk^, c2^, k2^) THEN okRej := FALSE END;
			IF ~CryptoMLKEM.Decaps(set, dk^, c2^, k3^) THEN okRej := FALSE END;
			IF ~Same(k2, k3) THEN okSame := FALSE END;
			IF Same(k1, k2) THEN okDiff := FALSE END
		END;
		UnitAssert.True(ok, what + ": ключ, инкапсуляция и расшифрование совпадают");
		UnitAssert.True(okRej, what + ": расшифрование испорченного шифртекста выполнено");
		UnitAssert.True(okSame, what + ": неявный отказ детерминирован");
		UnitAssert.True(okDiff, what + ": неявный отказ не равен настоящему ключу")
	END RoundTrip;

	PROCEDURE TestRoundTrip*;
	BEGIN
		RoundTrip(512, 10, "ML-KEM-512"); RoundTrip(768, 10, "ML-KEM-768"); RoundTrip(1024, 10, "ML-KEM-1024")
	END TestRoundTrip;

	PROCEDURE TestSizes*;
		VAR ek, dk, c, k, m: Bytes; small: ARRAY 8 OF SHORTCHAR;
	BEGIN
		UnitAssert.EqualInt(800, CryptoMLKEM.EkSize(512), "ek 512"); UnitAssert.EqualInt(1184, CryptoMLKEM.EkSize(768), "ek 768");
		UnitAssert.EqualInt(1568, CryptoMLKEM.EkSize(1024), "ek 1024");
		UnitAssert.EqualInt(1632, CryptoMLKEM.DkSize(512), "dk 512"); UnitAssert.EqualInt(2400, CryptoMLKEM.DkSize(768), "dk 768");
		UnitAssert.EqualInt(3168, CryptoMLKEM.DkSize(1024), "dk 1024");
		UnitAssert.EqualInt(768, CryptoMLKEM.CtSize(512), "c 512"); UnitAssert.EqualInt(1088, CryptoMLKEM.CtSize(768), "c 768");
		UnitAssert.EqualInt(1568, CryptoMLKEM.CtSize(1024), "c 1024");
		UnitAssert.EqualInt(0, CryptoMLKEM.EkSize(640), "неизвестный набор");
		NEW(ek, 800); NEW(dk, 1632);
		UnitAssert.True(~CryptoMLKEM.GenerateKey(640, ek^, dk^), "неизвестный набор отвергнут");
		UnitAssert.True(~CryptoMLKEM.GenerateKey(768, ek^, dk^), "малые массивы отвергнуты");
		NEW(c, 768); NEW(k, 32); NEW(m, 32);
		UnitAssert.True(~CryptoMLKEM.EncapsDet(768, ek^, m^, k^, c^), "ключ не того размера отвергнут");
		UnitAssert.True(~CryptoMLKEM.Decaps(512, small, c^, k^), "секретный ключ не того размера отвергнут")
	END TestSizes;

	(* Время расшифрования не зависит от того, цел ли шифртекст (минимум из серий, допуск 30 %). Сами ветвления по
	   секрету ищет tools/ct-scan.py по исходнику. *)
	PROCEDURE TestTimingIndependence*;
		VAR ek, dk, c, bad, k: Bytes; i, s, j: INTEGER; t0, tg, tb, d: LONGINT; ok: BOOLEAN;
	BEGIN
		NEW(ek, 1184); NEW(dk, 2400); NEW(c, 1088); NEW(bad, 1088); NEW(k, 32);
		ok := CryptoMLKEM.GenerateKey(768, ek^, dk^); ok := CryptoMLKEM.Encapsulate(768, ek^, k^, c^);
		Copy(c, bad); bad[0] := SHORT(CHR((ORD(bad[0]) + 1) MOD 256));
		tg := MAX(LONGINT); tb := MAX(LONGINT);
		FOR s := 1 TO 5 DO
			t0 := Kernel.Time();
			FOR j := 1 TO 30 DO ok := CryptoMLKEM.Decaps(768, dk^, c^, k^) END;
			d := Kernel.Time() - t0; IF d < tg THEN tg := d END;
			t0 := Kernel.Time();
			FOR j := 1 TO 30 DO ok := CryptoMLKEM.Decaps(768, dk^, bad^, k^) END;
			d := Kernel.Time() - t0; IF d < tb THEN tb := d END
		END;
		UnitAssert.True((tg * 10 >= tb * 7) & (tb * 10 >= tg * 7), "время Decaps не зависит от целости шифртекста")
	END TestTimingIndependence;

	PROCEDURE Msg (IN name: ARRAY OF CHAR; us: LONGINT);
		VAR x: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(SHORT(us), x); Console.WriteStr(name); Console.WriteStr(" "); Console.WriteStr(x); Console.WriteStr(" мкс"); Console.WriteLn
	END Msg;

	PROCEDURE Bench*;
	(** Не тест: время операций, мкс (лучшая из серий по 20 вызовов). Команда Crypto_devMLKEM.Bench. *)
		VAR set, s, j, i: INTEGER; ek, dk, c, k: Bytes; t0, tk, te, td, d: LONGINT; ok: BOOLEAN; nm: ARRAY 24 OF CHAR;
	BEGIN
		FOR i := 0 TO 2 DO
			IF i = 0 THEN set := 512 ELSIF i = 1 THEN set := 768 ELSE set := 1024 END;
			NEW(ek, CryptoMLKEM.EkSize(set)); NEW(dk, CryptoMLKEM.DkSize(set)); NEW(c, CryptoMLKEM.CtSize(set)); NEW(k, 32);
			tk := MAX(LONGINT); te := MAX(LONGINT); td := MAX(LONGINT);
			FOR s := 1 TO 5 DO
				t0 := Kernel.Time(); FOR j := 1 TO 20 DO ok := CryptoMLKEM.GenerateKey(set, ek^, dk^) END;
				d := (Kernel.Time() - t0) * 50; IF d < tk THEN tk := d END;
				t0 := Kernel.Time(); FOR j := 1 TO 20 DO ok := CryptoMLKEM.Encapsulate(set, ek^, k^, c^) END;
				d := (Kernel.Time() - t0) * 50; IF d < te THEN te := d END;
				t0 := Kernel.Time(); FOR j := 1 TO 20 DO ok := CryptoMLKEM.Decaps(set, dk^, c^, k^) END;
				d := (Kernel.Time() - t0) * 50; IF d < td THEN td := d END
			END;
			Strings.IntToString(set, nm);
			Msg("ML-KEM-" + nm + " keygen", tk); Msg("ML-KEM-" + nm + " encaps", te); Msg("ML-KEM-" + nm + " decaps", td)
		END
	END Bench;

END Crypto_devMLKEM.

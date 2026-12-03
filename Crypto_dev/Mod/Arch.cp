MODULE Crypto_devArch;
(** Тесты машинной части CryptoArch: широкое умножение и ядро Монтгомери.

	Одни и те же векторы проходят на amd64 (Crypto/Mod64/Arch.cp) и на
	i386 (Crypto/Mod/Arch.cp). Эталон для случайных пар — умножение
	по разрядам в 16 бит, без LONGINT-умножения с переполнением. *)

	IMPORT SYSTEM, CryptoArch, MontAsm := CryptoMontAsm, UnitAssert;

	TYPE Words = ARRAY 2 OF INTEGER;

	VAR seed: INTEGER;

	PROCEDURE Next (): INTEGER;
	BEGIN	(* LCG по модулю 2^32, заворот INTEGER *)
		seed := seed * 1664525 + 1013904223;
		RETURN seed
	END Next;

	PROCEDURE Make (hi, lo: INTEGER): LONGINT;
		VAR w: Words;
	BEGIN w[0] := lo; w[1] := hi; RETURN SYSTEM.VAL(LONGINT, w)
	END Make;

	(* Эталон: младшие 64 бита x*y по разрядам в 16 бит. Произведения
	   разрядов < 2^32 и их суммы < 2^35 — LONGINT без переполнения. *)
	PROCEDURE RefMul64 (x, y: LONGINT): LONGINT;
		VAR wx, wy: Words; xs, ys: ARRAY 4 OF INTEGER; r: ARRAY 4 OF LONGINT; i, j: INTEGER;
	BEGIN
		wx := SYSTEM.VAL(Words, x); wy := SYSTEM.VAL(Words, y);
		FOR i := 0 TO 1 DO
			xs[2 * i] := ORD(BITS(wx[i]) * {0..15}); xs[2 * i + 1] := SYSTEM.LSH(wx[i], -16);
			ys[2 * i] := ORD(BITS(wy[i]) * {0..15}); ys[2 * i + 1] := SYSTEM.LSH(wy[i], -16)
		END;
		FOR i := 0 TO 3 DO r[i] := 0 END;
		FOR i := 0 TO 3 DO
			FOR j := 0 TO 3 - i DO
				r[i + j] := r[i + j] + LONG(xs[i]) * ys[j]
			END
		END;
		FOR i := 0 TO 2 DO
			r[i + 1] := r[i + 1] + r[i] DIV 10000H;
			r[i] := r[i] MOD 10000H
		END;
		r[3] := r[3] MOD 10000H;
		RETURN Make(SHORT(r[2]) + SYSTEM.LSH(SHORT(r[3]), 16), SHORT(r[0]) + SYSTEM.LSH(SHORT(r[1]), 16))
	END RefMul64;

	PROCEDURE TestMulAddVectors*;
		VAR lo, hi: INTEGER;
	BEGIN
		CryptoArch.MulAdd(-1, -1, -1, -1, lo, hi);	(* (2^32-1)^2 + 2(2^32-1) = 2^64-1 *)
		UnitAssert.EqualInt(-1, lo, "max lo"); UnitAssert.EqualInt(-1, hi, "max hi");
		CryptoArch.MulAdd(-1, 2, 0, 0, lo, hi);
		UnitAssert.EqualInt(-2, lo, "x2 lo"); UnitAssert.EqualInt(1, hi, "x2 hi");
		CryptoArch.MulAdd(12345678H, 9ABCDEF0H, 0DEADBEEFH, 0CAFEBABEH, lo, hi);
		UnitAssert.EqualInt(0CDD99A2DH, lo, "mix lo"); UnitAssert.EqualInt(0B00EA4FH, hi, "mix hi");
		CryptoArch.MulAdd(0, 0, -1, 1, lo, hi);
		UnitAssert.EqualInt(0, lo, "carry lo"); UnitAssert.EqualInt(1, hi, "carry hi")
	END TestMulAddVectors;

	PROCEDURE TestMul64Vectors*;
	BEGIN
		UnitAssert.EqualInt(Make(2236D88FH, 0E5618CF0H),
			CryptoArch.Mul64(Make(01234567H, 89ABCDEFH), Make(0FEDCBA98H, 76543210H)), "full");
		UnitAssert.EqualInt(1, CryptoArch.Mul64(-1, -1), "-1*-1");
		UnitAssert.EqualInt(Make(7FFFFFFFH, 0FFFFFFFDH), CryptoArch.Mul64(MAX(LONGINT), 3), "max*3");
		UnitAssert.EqualInt(0, CryptoArch.Mul64(Make(1, 0), Make(1, 0)), "2^64")
	END TestMul64Vectors;

	PROCEDURE TestRandom*;
		VAR i, lo, hi, a, b: INTEGER; x, y, ref: LONGINT; w: Words;
	BEGIN
		seed := 20261127;
		FOR i := 1 TO 2000 DO
			x := Make(Next(), Next()); y := Make(Next(), Next());
			ref := RefMul64(x, y);
			UnitAssert.EqualInt(ref, CryptoArch.Mul64(x, y), "Mul64 случайная пара");
			a := Next(); b := Next();
			CryptoArch.MulAdd(a, b, 0, 0, lo, hi);
			w[0] := a; w[1] := 0; x := SYSTEM.VAL(LONGINT, w);
			w[0] := b; w[1] := 0; y := SYSTEM.VAL(LONGINT, w);
			ref := RefMul64(x, y);	(* < 2^64: младшие 64 бита — всё произведение *)
			UnitAssert.EqualInt(ref, Make(hi, lo), "MulAdd случайная пара")
		END
	END TestRandom;

	(* Сложение и вычитание по модулю p (P-256): тождества и крайние значения; сверка с Python — tools/crypto-ni/tmod.py. *)
	PROCEDURE TestModAddSub*;
		VAR p, a, b, s, d, z, one, t: ARRAY 8 OF INTEGER; i, k: INTEGER; ok: BOOLEAN;
	BEGIN
		p[0] := -1; p[1] := -1; p[2] := -1; p[3] := 0; p[4] := 0; p[5] := 0; p[6] := 1; p[7] := -1;
		FOR i := 0 TO 7 DO z[i] := 0; one[i] := 0 END;
		one[0] := 1;
		seed := 12345;
		ok := TRUE;
		FOR k := 1 TO 200 DO
			FOR i := 0 TO 7 DO a[i] := Next(); b[i] := Next() END;
			a[7] := ORD(BITS(a[7]) * BITS(07FFFFFFFH)); b[7] := ORD(BITS(b[7]) * BITS(07FFFFFFFH));
			MontAsm.ModAdd(8, p, a, b, s);
			MontAsm.ModSub(8, p, s, b, d);
			FOR i := 0 TO 7 DO IF d[i] # a[i] THEN ok := FALSE END END;
			MontAsm.ModAdd(8, p, b, a, t);
			FOR i := 0 TO 7 DO IF t[i] # s[i] THEN ok := FALSE END END;
			MontAsm.ModSub(8, p, z, a, t);
			MontAsm.ModAdd(8, p, a, t, d);
			FOR i := 0 TO 7 DO IF d[i] # 0 THEN ok := FALSE END END
		END;
		UnitAssert.True(ok, "ModAdd/ModSub identities hold");
		(* (p-1) + 1 = 0; 0 - 1 = p - 1 *)
		MontAsm.ModSub(8, p, z, one, a);
		MontAsm.ModAdd(8, p, a, one, d);
		ok := TRUE;
		FOR i := 0 TO 7 DO IF d[i] # 0 THEN ok := FALSE END END;
		UnitAssert.True(ok, "(p-1)+1 = 0");
		UnitAssert.True((a[0] = -2) & (a[7] = -1) & (a[6] = 1), "0-1 = p-1")
	END TestModAddSub;

	PROCEDURE TestMontCoreAsm*;
		(* машинное ядро Монтгомери и образец на Паскале дают одно и то же, n = 1..12, случайные и краевые входы *)
		VAR n, i, r, k, n0: INTEGER; a, b, p, t1, t2: ARRAY 12 OF INTEGER; u1, u2: ARRAY 25 OF INTEGER; same: BOOLEAN;
	BEGIN
		seed := 777; same := TRUE;
		FOR n := 1 TO 12 DO
			FOR r := 0 TO 60 DO
				FOR i := 0 TO n - 1 DO
					a[i] := Next(); b[i] := Next(); p[i] := Next();
					IF r MOD 7 = 3 THEN a[i] := -1; b[i] := -1 END;
					IF r MOD 11 = 5 THEN a[i] := 0 END
				END;
				IF ~ODD(p[0]) THEN INC(p[0]) END;	(* нечётный модуль *)
				n0 := Next();
				CryptoArch.MontCore(n, n0, a, b, p, u1);
				CryptoArch.MontCorePas(n, n0, a, b, p, u2);
				FOR k := 0 TO 2 * n DO IF u1[k] # u2[k] THEN same := FALSE END END
			END
		END;
		UnitAssert.True(same, "MontCore (машинный код) = MontCorePas")
	END TestMontCoreAsm;

END Crypto_devArch.

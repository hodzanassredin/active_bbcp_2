MODULE CryptoMLKEM;
(**
	ML-KEM (FIPS 203): механизм инкапсуляции ключа на решётках, наборы ML-KEM-512, ML-KEM-768 и ML-KEM-1024.

	Постоянное время по секретам: арифметика по модулю q = 3329 — умножением и сдвигами (без делений и таблиц по
	значениям), условное вычитание — маской; сжатие и разжатие — умножением; сравнение шифртекста при
	расшифровании и выбор ключа (неявный отказ) — масками. Ветвления и индексы массивов зависят только от
	номеров циклов и от открытых данных (rho, шифртекст, открытый ключ). Секретные рабочие массивы после
	вызова затираются.

	Размеры в байтах: открытый ключ ek 800/1184/1568, секретный dk 1632/2400/3168, шифртекст c 768/1088/1568,
	общий секрет 32. Набор задаётся числом 512, 768 или 1024.

	Внутренние процедуры с явными случайными входами (KeyGenDet, EncapsDet) — для проверки по векторам NIST ACVP;
	боевые (GenerateKey, Encapsulate) берут случайность из CryptoFortunaRng. *)

	IMPORT Sponge := CryptoKeccakSponge, Rng := CryptoFortunaRng;

	CONST
		q = 3329;
		N = 256;
		SharedSize* = 32;
		MaxBuf = 1568;
		RateSHAKE128 = 1344; RateSHAKE256 = 1088; RateSHA3256 = 1088; RateSHA3512 = 576;
		KSha3256 = 0; KSha3512 = 1; KShake128 = 2; KShake256 = 3;

	TYPE
		Poly = ARRAY 256 OF INTEGER;

		Work = POINTER TO RECORD
			sp: Sponge.Instance;
			a, t, u: Poly;
			s, e: ARRAY 4 OF Poly;
			acc: Poly;
			buf: ARRAY 200 OF SHORTCHAR;
			blk: ARRAY 168 OF SHORTCHAR;
			rho: ARRAY 32 OF SHORTCHAR
		END;

	VAR
		zeta: ARRAY 128 OF INTEGER;	(* 17^BitRev7(i) mod q *)
		gamma: ARRAY 128 OF INTEGER;	(* 17^(2 BitRev7(i) + 1) mod q *)

	(* ---------- размеры и параметры ---------- *)

	PROCEDURE Params (set: INTEGER; OUT k, eta1, du, dv: INTEGER): BOOLEAN;
	BEGIN
		IF set = 512 THEN k := 2; eta1 := 3; du := 10; dv := 4; RETURN TRUE
		ELSIF set = 768 THEN k := 3; eta1 := 2; du := 10; dv := 4; RETURN TRUE
		ELSIF set = 1024 THEN k := 4; eta1 := 2; du := 11; dv := 5; RETURN TRUE
		END;
		k := 0; eta1 := 0; du := 0; dv := 0;
		RETURN FALSE
	END Params;

	PROCEDURE EkSize* (set: INTEGER): INTEGER;
		VAR k, e, du, dv: INTEGER;
	BEGIN
		IF Params(set, k, e, du, dv) THEN RETURN 384 * k + 32 END;
		RETURN 0
	END EkSize;

	PROCEDURE DkSize* (set: INTEGER): INTEGER;
		VAR k, e, du, dv: INTEGER;
	BEGIN
		IF Params(set, k, e, du, dv) THEN RETURN 768 * k + 96 END;
		RETURN 0
	END DkSize;

	PROCEDURE CtSize* (set: INTEGER): INTEGER;
		VAR k, e, du, dv: INTEGER;
	BEGIN
		IF Params(set, k, e, du, dv) THEN RETURN 32 * (du * k + dv) END;
		RETURN 0
	END CtSize;

	(* ---------- арифметика по модулю q ---------- *)

	PROCEDURE Red (x: INTEGER): INTEGER;
		(* x mod q для 0 <= x < 2^27: оценка частного умножением на floor(2^32 / q), поправка маской *)
		VAR t, r: INTEGER;
	BEGIN
		t := SHORT(ASH(LONG(x) * 1290167, -32));
		r := x - t * q - q;
		RETURN r - ASH(r, -31) * q
	END Red;

	PROCEDURE AddQ (a, b: INTEGER): INTEGER;
		VAR r: INTEGER;
	BEGIN
		r := a + b - q;
		RETURN r - ASH(r, -31) * q
	END AddQ;

	PROCEDURE SubQ (a, b: INTEGER): INTEGER;
		VAR r: INTEGER;
	BEGIN
		r := a - b;
		RETURN r - ASH(r, -31) * q
	END SubQ;

	PROCEDURE Compress (d, x: INTEGER): INTEGER;
		(* round(2^d x / q) mod 2^d умножением на ceil(2^40 / q) *)
		VAR t: LONGINT;
	BEGIN
		t := (LONG(ASH(x, d)) + 1664) * 330282857;
		RETURN SHORT(ASH(t, -40)) MOD ASH(1, d)
	END Compress;

	PROCEDURE Decompress (d, y: INTEGER): INTEGER;
	BEGIN
		RETURN ASH(y * q + ASH(1, d - 1), -d)
	END Decompress;

	(* ---------- NTT ---------- *)

	PROCEDURE NTT (VAR f: Poly);
		VAR i, l, s, j, t: INTEGER; z: INTEGER;
	BEGIN
		i := 1; l := 128;
		WHILE l >= 2 DO
			s := 0;
			WHILE s < 256 DO
				z := zeta[i]; INC(i);
				FOR j := s TO s + l - 1 DO
					t := Red(z * f[j + l]);
					f[j + l] := SubQ(f[j], t);
					f[j] := AddQ(f[j], t)
				END;
				INC(s, 2 * l)
			END;
			l := l DIV 2
		END
	END NTT;

	PROCEDURE INTT (VAR f: Poly);
		VAR i, l, s, j, t: INTEGER; z: INTEGER;
	BEGIN
		i := 127; l := 2;
		WHILE l <= 128 DO
			s := 0;
			WHILE s < 256 DO
				z := zeta[i]; DEC(i);
				FOR j := s TO s + l - 1 DO
					t := f[j];
					f[j] := AddQ(t, f[j + l]);
					f[j + l] := Red(z * SubQ(f[j + l], t))
				END;
				INC(s, 2 * l)
			END;
			l := l * 2
		END;
		FOR j := 0 TO 255 DO f[j] := Red(f[j] * 3303) END
	END INTT;

	PROCEDURE MulAcc (VAR acc: Poly; IN a, b: Poly);
		(* acc := acc + a∘b (умножение в T_q: 128 пар по модулю X^2 - gamma) *)
		VAR i, a0, a1, b0, b1, t: INTEGER;
	BEGIN
		FOR i := 0 TO 127 DO
			a0 := a[2 * i]; a1 := a[2 * i + 1]; b0 := b[2 * i]; b1 := b[2 * i + 1];
			t := Red(a1 * b1);
			acc[2 * i] := AddQ(acc[2 * i], Red(a0 * b0 + t * gamma[i]));
			acc[2 * i + 1] := AddQ(acc[2 * i + 1], Red(a0 * b1 + a1 * b0))
		END
	END MulAcc;

	PROCEDURE PolyAdd (VAR a: Poly; IN b: Poly);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 255 DO a[i] := AddQ(a[i], b[i]) END
	END PolyAdd;

	PROCEDURE Wipe (VAR p: Poly);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 255 DO p[i] := 0 END
	END Wipe;

	(* ---------- хеши и XOF на губке Keccak ---------- *)

	PROCEDURE Begin (w: Work; kind: INTEGER);
	BEGIN
		IF kind = KSha3256 THEN w.sp.Initialize(RateSHA3256, 1600 - RateSHA3256)
		ELSIF kind = KSha3512 THEN w.sp.Initialize(RateSHA3512, 1600 - RateSHA3512)
		ELSIF kind = KShake128 THEN w.sp.Initialize(RateSHAKE128, 1600 - RateSHAKE128)
		ELSE w.sp.Initialize(RateSHAKE256, 1600 - RateSHAKE256)
		END
	END Begin;

	PROCEDURE Finish (w: Work; kind: INTEGER);
		(* конец ввода; дальше Squeeze *)
	BEGIN
		IF (kind = KSha3256) OR (kind = KSha3512) THEN w.sp.AbsorbLastFewBits(06X)
		ELSE w.sp.AbsorbLastFewBits(1FX)
		END
	END Finish;

	PROCEDURE HashH (w: Work; IN data: ARRAY OF SHORTCHAR; ofs, len: INTEGER; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		(* H = SHA3-256 *)
	BEGIN
		Begin(w, KSha3256); w.sp.Absorb(data, ofs, len); Finish(w, KSha3256);
		w.sp.Squeeze(out, oofs, 32)
	END HashH;

	PROCEDURE HashG (w: Work; IN a: ARRAY OF SHORTCHAR; aofs, alen: INTEGER; IN b: ARRAY OF SHORTCHAR; bofs, blen: INTEGER;
			VAR out: ARRAY OF SHORTCHAR);
		(* G = SHA3-512 от a || b, 64 байта *)
	BEGIN
		Begin(w, KSha3512); w.sp.Absorb(a, aofs, alen);
		IF blen > 0 THEN w.sp.Absorb(b, bofs, blen) END;
		Finish(w, KSha3512); w.sp.Squeeze(out, 0, 64)
	END HashG;

	PROCEDURE Prf (w: Work; eta: INTEGER; IN s: ARRAY OF SHORTCHAR; sofs, b: INTEGER; VAR out: ARRAY OF SHORTCHAR);
		(* PRF_eta(s, b) = SHAKE256(s || b), 64 * eta байт *)
		VAR bb: ARRAY 1 OF SHORTCHAR;
	BEGIN
		bb[0] := SHORT(CHR(b));
		Begin(w, KShake256); w.sp.Absorb(s, sofs, 32); w.sp.Absorb(bb, 0, 1);
		Finish(w, KShake256); w.sp.Squeeze(out, 0, 64 * eta)
	END Prf;

	(* ---------- выборка, сжатие, кодирование ---------- *)

	PROCEDURE SampleNTT (w: Work; IN rho: ARRAY OF SHORTCHAR; col, row: INTEGER; VAR a: Poly);
		(* A[row][col]: SHAKE128(rho || col || row), отбраковка 12-битных чисел >= q; вход открытый *)
		VAR p, d1, d2, cnt: INTEGER; ij: ARRAY 2 OF SHORTCHAR;
	BEGIN
		ij[0] := SHORT(CHR(col)); ij[1] := SHORT(CHR(row));
		Begin(w, KShake128); w.sp.Absorb(rho, 0, 32); w.sp.Absorb(ij, 0, 2); Finish(w, KShake128);
		cnt := 0; p := 168;
		WHILE cnt < 256 DO
			IF p + 3 > 168 THEN w.sp.Squeeze(w.blk, 0, 168); p := 0 END;
			d1 := ORD(w.blk[p]) + 256 * (ORD(w.blk[p + 1]) MOD 16);
			d2 := ORD(w.blk[p + 1]) DIV 16 + 16 * ORD(w.blk[p + 2]);
			INC(p, 3);
			IF d1 < q THEN a[cnt] := d1; INC(cnt) END;
			IF (d2 < q) & (cnt < 256) THEN a[cnt] := d2; INC(cnt) END
		END
	END SampleNTT;

	PROCEDURE Cbd (IN b: ARRAY OF SHORTCHAR; eta: INTEGER; VAR f: Poly);
		(* центрированное биномиальное распределение: сумма eta битов минус сумма следующих eta *)
		VAR i, j, x, y, pos: INTEGER;
	BEGIN
		FOR i := 0 TO 255 DO
			x := 0; y := 0;
			FOR j := 0 TO eta - 1 DO
				pos := 2 * i * eta + j;
				INC(x, ASH(ORD(b[pos DIV 8]), -(pos MOD 8)) MOD 2);
				pos := pos + eta;
				INC(y, ASH(ORD(b[pos DIV 8]), -(pos MOD 8)) MOD 2)
			END;
			f[i] := SubQ(x, y)	(* x - y в [-3, 3] -> [0, q) *)
		END
	END Cbd;

	PROCEDURE ByteEncode (d: INTEGER; IN f: Poly; VAR out: ARRAY OF SHORTCHAR; ofs: INTEGER);
		VAR i, acc, nb: INTEGER;
	BEGIN
		acc := 0; nb := 0;
		FOR i := 0 TO 255 DO
			acc := acc + ASH(f[i], nb); INC(nb, d);
			WHILE nb >= 8 DO
				out[ofs] := SHORT(CHR(acc MOD 256)); INC(ofs);
				acc := ASH(acc, -8); DEC(nb, 8)
			END
		END
	END ByteEncode;

	PROCEDURE ByteDecode (d: INTEGER; IN b: ARRAY OF SHORTCHAR; ofs: INTEGER; VAR f: Poly);
		(* для d = 12 значения не приводятся по модулю q: ModulusOk проверяет отдельно *)
		VAR i, acc, nb, m: INTEGER;
	BEGIN
		acc := 0; nb := 0; m := ASH(1, d);
		FOR i := 0 TO 255 DO
			WHILE nb < d DO acc := acc + ASH(ORD(b[ofs]), nb); INC(ofs); INC(nb, 8) END;
			f[i] := acc MOD m;
			acc := ASH(acc, -d); DEC(nb, d)
		END
	END ByteDecode;

	(* ---------- K-PKE ---------- *)

	PROCEDURE NewWork (): Work;
		VAR w: Work;
	BEGIN
		NEW(w); NEW(w.sp); w.sp.Init();
		RETURN w
	END NewWork;

	PROCEDURE WipeWork (w: Work);
		VAR i, j: INTEGER;
	BEGIN
		FOR i := 0 TO 3 DO Wipe(w.s[i]); Wipe(w.e[i]) END;
		Wipe(w.a); Wipe(w.t); Wipe(w.u); Wipe(w.acc);
		FOR j := 0 TO 199 DO w.buf[j] := 0X END
	END WipeWork;

	PROCEDURE KpkeKeyGen (w: Work; k, eta1: INTEGER; IN d: ARRAY OF SHORTCHAR;
			VAR ek: ARRAY OF SHORTCHAR; VAR dkp: ARRAY OF SHORTCHAR);
		(* ek: 384k + 32 байт, dkp: 384k байт *)
		VAR i, j, nn: INTEGER; kb: ARRAY 1 OF SHORTCHAR; g: ARRAY 64 OF SHORTCHAR; sigma: ARRAY 32 OF SHORTCHAR;
	BEGIN
		kb[0] := SHORT(CHR(k));
		HashG(w, d, 0, 32, kb, 0, 1, g);
		FOR j := 0 TO 31 DO w.rho[j] := g[j]; sigma[j] := g[32 + j] END;
		nn := 0;
		FOR i := 0 TO k - 1 DO Prf(w, eta1, sigma, 0, nn, w.buf); INC(nn); Cbd(w.buf, eta1, w.s[i]) END;
		FOR i := 0 TO k - 1 DO Prf(w, eta1, sigma, 0, nn, w.buf); INC(nn); Cbd(w.buf, eta1, w.e[i]) END;
		FOR i := 0 TO k - 1 DO NTT(w.s[i]); NTT(w.e[i]) END;
		FOR i := 0 TO k - 1 DO
			Wipe(w.acc);
			FOR j := 0 TO k - 1 DO
				SampleNTT(w, w.rho, j, i, w.a);
				MulAcc(w.acc, w.a, w.s[j])
			END;
			PolyAdd(w.acc, w.e[i]);
			ByteEncode(12, w.acc, ek, 384 * i);
			ByteEncode(12, w.s[i], dkp, 384 * i)
		END;
		FOR j := 0 TO 31 DO ek[384 * k + j] := w.rho[j] END;
		FOR j := 0 TO 63 DO g[j] := 0X END;
		FOR j := 0 TO 31 DO sigma[j] := 0X END
	END KpkeKeyGen;

	PROCEDURE KpkeEncrypt (w: Work; k, eta1, du, dv: INTEGER; IN ek: ARRAY OF SHORTCHAR; ekOfs: INTEGER;
			IN m: ARRAY OF SHORTCHAR; IN r: ARRAY OF SHORTCHAR; rOfs: INTEGER; VAR c: ARRAY OF SHORTCHAR);
		(* c: 32 (du k + dv) байт. Секретны m и r; ek открыт. *)
		VAR i, j, nn, b: INTEGER; mask: INTEGER;
	BEGIN
		FOR j := 0 TO 31 DO w.rho[j] := ek[ekOfs + 384 * k + j] END;
		nn := 0;
		FOR i := 0 TO k - 1 DO Prf(w, eta1, r, rOfs, nn, w.buf); INC(nn); Cbd(w.buf, eta1, w.s[i]); NTT(w.s[i]) END;	(* y *)
		FOR i := 0 TO k - 1 DO Prf(w, 2, r, rOfs, nn, w.buf); INC(nn); Cbd(w.buf, 2, w.e[i]) END;	(* e1 *)
		FOR i := 0 TO k - 1 DO
			Wipe(w.acc);
			FOR j := 0 TO k - 1 DO
				SampleNTT(w, w.rho, i, j, w.a);	(* A[j][i] *)
				MulAcc(w.acc, w.a, w.s[j])
			END;
			INTT(w.acc); PolyAdd(w.acc, w.e[i]);
			FOR j := 0 TO 255 DO w.acc[j] := Compress(du, w.acc[j]) END;
			ByteEncode(du, w.acc, c, 32 * du * i)
		END;
		Prf(w, 2, r, rOfs, nn, w.buf);
		Cbd(w.buf, 2, w.u);	(* e2 *)
		Wipe(w.acc);
		FOR j := 0 TO k - 1 DO
			ByteDecode(12, ek, ekOfs + 384 * j, w.t);
			MulAcc(w.acc, w.t, w.s[j])
		END;
		INTT(w.acc); PolyAdd(w.acc, w.u);
		FOR j := 0 TO 255 DO	(* mu: бит сообщения -> 0 или (q+1)/2 = 1665 *)
			b := ASH(ORD(m[j DIV 8]), -(j MOD 8)) MOD 2;
			w.acc[j] := AddQ(w.acc[j], b * 1665)
		END;
		FOR j := 0 TO 255 DO w.acc[j] := Compress(dv, w.acc[j]) END;
		ByteEncode(dv, w.acc, c, 32 * du * k)
	END KpkeEncrypt;

	PROCEDURE KpkeDecrypt (w: Work; k, du, dv: INTEGER; IN dkp: ARRAY OF SHORTCHAR; IN c: ARRAY OF SHORTCHAR;
			VAR m: ARRAY OF SHORTCHAR);
		VAR i, j, b: INTEGER;
	BEGIN
		Wipe(w.acc);
		FOR i := 0 TO k - 1 DO
			ByteDecode(du, c, 32 * du * i, w.u);
			FOR j := 0 TO 255 DO w.u[j] := Decompress(du, w.u[j]) END;
			NTT(w.u);
			ByteDecode(12, dkp, 384 * i, w.t);
			MulAcc(w.acc, w.t, w.u)
		END;
		INTT(w.acc);
		ByteDecode(dv, c, 32 * du * k, w.u);
		FOR j := 0 TO 255 DO w.u[j] := Decompress(dv, w.u[j]) END;
		FOR j := 0 TO 31 DO m[j] := 0X END;
		FOR j := 0 TO 255 DO
			b := Compress(1, SubQ(w.u[j], w.acc[j]));
			m[j DIV 8] := SHORT(CHR(ORD(m[j DIV 8]) + ASH(b, j MOD 8)))
		END
	END KpkeDecrypt;

	(* ---------- проверки ключей ---------- *)

	PROCEDURE ModulusOkAt (k: INTEGER; IN b: ARRAY OF SHORTCHAR; ofs: INTEGER): BOOLEAN;
		VAR i, j: INTEGER; p: Poly;
	BEGIN
		FOR i := 0 TO k - 1 DO
			ByteDecode(12, b, ofs + 384 * i, p);
			FOR j := 0 TO 255 DO IF p[j] >= q THEN RETURN FALSE END END
		END;
		RETURN TRUE
	END ModulusOkAt;

	PROCEDURE ModulusOk (k: INTEGER; IN ek: ARRAY OF SHORTCHAR): BOOLEAN;
		(* каждое из 256 k 12-битных чисел открытого ключа меньше q (проверка типа, FIPS 203, 7.2) *)
	BEGIN
		RETURN ModulusOkAt(k, ek, 0)
	END ModulusOk;

	PROCEDURE CheckEncapsKey* (set: INTEGER; IN ek: ARRAY OF SHORTCHAR): BOOLEAN;
	(** Открытый ключ: длина набора и все коэффициенты меньше q. *)
		VAR k, e, du, dv: INTEGER;
	BEGIN
		IF ~Params(set, k, e, du, dv) THEN RETURN FALSE END;
		IF LEN(ek) < 384 * k + 32 THEN RETURN FALSE END;
		RETURN ModulusOk(k, ek)
	END CheckEncapsKey;

	PROCEDURE CheckDecapsKey* (set: INTEGER; IN dk: ARRAY OF SHORTCHAR): BOOLEAN;
	(** Секретный ключ: длина набора, коэффициенты вшитого открытого ключа меньше q, вшитый хеш открытого ключа верен. *)
		VAR k, e, du, dv, i, diff: INTEGER; w: Work; h: ARRAY 32 OF SHORTCHAR;
	BEGIN
		IF ~Params(set, k, e, du, dv) THEN RETURN FALSE END;
		IF LEN(dk) < 768 * k + 96 THEN RETURN FALSE END;
		w := NewWork();
		HashH(w, dk, 384 * k, 384 * k + 32, h, 0);
		diff := 0;
		FOR i := 0 TO 31 DO diff := diff + ABS(ORD(h[i]) - ORD(dk[768 * k + 32 + i])) END;
		RETURN (diff = 0) & ModulusOkAt(k, dk, 384 * k)
	END CheckDecapsKey;

	(* ---------- ML-KEM ---------- *)

	PROCEDURE KeyGenDet* (set: INTEGER; IN d, z: ARRAY OF SHORTCHAR; VAR ek, dk: ARRAY OF SHORTCHAR): BOOLEAN;
	(** ML-KEM.KeyGen_internal(d, z): d и z — по 32 байта. FALSE — набор неизвестен или массивы малы. *)
		VAR k, eta1, du, dv, j: INTEGER; w: Work;
	BEGIN
		IF ~Params(set, k, eta1, du, dv) THEN RETURN FALSE END;
		IF (LEN(ek) < 384 * k + 32) OR (LEN(dk) < 768 * k + 96) OR (LEN(d) < 32) OR (LEN(z) < 32) THEN RETURN FALSE END;
		w := NewWork();
		KpkeKeyGen(w, k, eta1, d, ek, dk);	(* dk[0 .. 384k): s *)
		FOR j := 0 TO 384 * k + 31 DO dk[384 * k + j] := ek[j] END;
		HashH(w, ek, 0, 384 * k + 32, dk, 768 * k + 32);
		FOR j := 0 TO 31 DO dk[768 * k + 64 + j] := z[j] END;
		WipeWork(w);
		RETURN TRUE
	END KeyGenDet;

	PROCEDURE EncapsDet* (set: INTEGER; IN ek, m: ARRAY OF SHORTCHAR; VAR key, c: ARRAY OF SHORTCHAR): BOOLEAN;
	(** ML-KEM.Encaps_internal(ek, m): m — 32 байта; общий секрет key — 32 байта, шифртекст c. FALSE — ключ не прошёл проверку. *)
		VAR k, eta1, du, dv, j: INTEGER; w: Work; hek: ARRAY 32 OF SHORTCHAR; g: ARRAY 64 OF SHORTCHAR;
	BEGIN
		IF ~Params(set, k, eta1, du, dv) THEN RETURN FALSE END;
		IF (LEN(ek) < 384 * k + 32) OR (LEN(m) < 32) OR (LEN(key) < 32) OR (LEN(c) < 32 * (du * k + dv)) THEN RETURN FALSE END;
		IF ~ModulusOk(k, ek) THEN RETURN FALSE END;
		w := NewWork();
		HashH(w, ek, 0, 384 * k + 32, hek, 0);
		HashG(w, m, 0, 32, hek, 0, 32, g);
		KpkeEncrypt(w, k, eta1, du, dv, ek, 0, m, g, 32, c);
		FOR j := 0 TO 31 DO key[j] := g[j] END;
		WipeWork(w);
		FOR j := 0 TO 63 DO g[j] := 0X END;
		RETURN TRUE
	END EncapsDet;

	PROCEDURE Decaps* (set: INTEGER; IN dk, c: ARRAY OF SHORTCHAR; VAR key: ARRAY OF SHORTCHAR): BOOLEAN;
	(** ML-KEM.Decaps: общий секрет из шифртекста; при чужом или испорченном шифртексте — неявный отказ (ключ
		выводится из z и c, ответ не отличается по времени и по виду). FALSE — только неверные размеры. *)
		VAR k, eta1, du, dv, j, diff, nm: INTEGER; w: Work; m: ARRAY 32 OF SHORTCHAR;
			g: ARRAY 64 OF SHORTCHAR; kbar: ARRAY 32 OF SHORTCHAR; c2: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		IF ~Params(set, k, eta1, du, dv) THEN RETURN FALSE END;
		IF (LEN(dk) < 768 * k + 96) OR (LEN(c) < 32 * (du * k + dv)) OR (LEN(key) < 32) THEN RETURN FALSE END;
		w := NewWork();
		KpkeDecrypt(w, k, du, dv, dk, c, m);
		HashG(w, m, 0, 32, dk, 768 * k + 32, 32, g);
		(* Kbar = J(z || c) = SHAKE256(z || c, 32) *)
		Begin(w, KShake256); w.sp.Absorb(dk, 768 * k + 64, 32); w.sp.Absorb(c, 0, 32 * (du * k + dv));
		Finish(w, KShake256); w.sp.Squeeze(kbar, 0, 32);
		NEW(c2, 32 * (du * k + dv));
		KpkeEncrypt(w, k, eta1, du, dv, dk, 384 * k, m, g, 32, c2^);
		diff := 0;
		FOR j := 0 TO 32 * (du * k + dv) - 1 DO diff := ORD(BITS(diff) + (BITS(ORD(c[j])) / BITS(ORD(c2[j])))) END;
		nm := ASH(diff + 255, -8);	(* 0 — шифртексты равны, 1 — различаются; без ветвления *)
		FOR j := 0 TO 31 DO key[j] := SHORT(CHR(ORD(g[j]) * (1 - nm) + ORD(kbar[j]) * nm)) END;
		FOR j := 0 TO 31 DO m[j] := 0X; kbar[j] := 0X END;
		FOR j := 0 TO 63 DO g[j] := 0X END;
		WipeWork(w);
		RETURN TRUE
	END Decaps;

	PROCEDURE GenerateKey* (set: INTEGER; VAR ek, dk: ARRAY OF SHORTCHAR): BOOLEAN;
	(** ML-KEM.KeyGen: d и z — случайные байты CryptoFortunaRng. *)
		VAR d, z: ARRAY 32 OF SHORTCHAR; ok: BOOLEAN; j: INTEGER;
	BEGIN
		Rng.Generate(d, 0, 32); Rng.Generate(z, 0, 32);
		ok := KeyGenDet(set, d, z, ek, dk);
		FOR j := 0 TO 31 DO d[j] := 0X; z[j] := 0X END;
		RETURN ok
	END GenerateKey;

	PROCEDURE Encapsulate* (set: INTEGER; IN ek: ARRAY OF SHORTCHAR; VAR key, c: ARRAY OF SHORTCHAR): BOOLEAN;
	(** ML-KEM.Encaps: m — случайные 32 байта CryptoFortunaRng. *)
		VAR m: ARRAY 32 OF SHORTCHAR; ok: BOOLEAN; j: INTEGER;
	BEGIN
		Rng.Generate(m, 0, 32);
		ok := EncapsDet(set, ek, m, key, c);
		FOR j := 0 TO 31 DO m[j] := 0X END;
		RETURN ok
	END Encapsulate;

	PROCEDURE BitRev7 (x: INTEGER): INTEGER;
		VAR i, r: INTEGER;
	BEGIN
		r := 0;
		FOR i := 0 TO 6 DO r := r * 2 + ASH(x, -i) MOD 2 END;
		RETURN r
	END BitRev7;

	PROCEDURE Pow17 (e: INTEGER): INTEGER;
		VAR r, i: INTEGER;
	BEGIN
		r := 1;
		FOR i := 1 TO e DO r := r * 17 MOD q END;
		RETURN r
	END Pow17;

	PROCEDURE InitTables;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 127 DO
			zeta[i] := Pow17(BitRev7(i));
			gamma[i] := Pow17(2 * BitRev7(i) + 1)
		END
	END InitTables;

BEGIN
	InitTables
END CryptoMLKEM.

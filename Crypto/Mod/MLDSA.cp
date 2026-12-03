MODULE CryptoMLDSA;
(**
	ML-DSA (FIPS 204): подпись на решётках, наборы ML-DSA-44, ML-DSA-65 и ML-DSA-87 (число 44, 65 или 87).

	Постоянное время по секретам: арифметика по модулю q = 8380417 — сдвигами и умножением на 8191 = 2^23 mod q (без
	делений), условные поправки и знак — масками, округление и разложение — умножением. Ветвления и индексы зависят
	только от номеров циклов и от открытых данных (rho, c~, открытый ключ, подпись, подсказки); отбраковка
	(ExpandS, цикл подписи) ветвится по значениям, не раскрывающим секрет, как в описании стандарта. Секретные рабочие
	массивы после вызова затираются.

	Размеры в байтах: открытый ключ 1312/1952/2592, секретный 2560/4032/4896, подпись 2420/3309/4627, seed 32,
	rnd 32, mu 64.

	Внутренние процедуры с явным rnd (SignInternal, SignMu, KeyGenDet) — для проверки по векторам NIST ACVP; внешний
	интерфейс: Sign и Verify (чистая подпись с контекстом), SignHash и VerifyHash (HashML-DSA: вызывающий даёт OID хеша
	и дайджест сообщения). Боевые SignRandom и GenerateKey берут случайность из CryptoFortunaRng. *)

	IMPORT Sponge := CryptoKeccakSponge, Rng := CryptoFortunaRng, Cnsa := CryptoCnsa;

	CONST
		q = 8380417;
		d = 13;
		MaxK = 8; MaxL = 7; MaxPolys = 56;
		RateSHAKE128 = 1344; RateSHAKE256 = 1088;
		SeedSize* = 32; RndSize* = 32; MuSize* = 64;
		MaxIter = 1000;

	TYPE
		Poly = ARRAY 256 OF INTEGER;

		Par = RECORD
			k, l, eta, tau, beta, gamma1, gamma2, omega, lam, pkSize, skSize, sigSize, w1Bits, zBits: INTEGER
		END;

		Work = POINTER TO RECORD
			sp: Sponge.Instance;
			par: Par;
			a: ARRAY MaxPolys OF Poly;	(* A в NTT, a[r * l + s] *)
			s1, y, z: ARRAY MaxL OF Poly;
			s2, t0, t1, w, w1, cs2, ct0, h: ARRAY MaxK OF Poly;
			yh: ARRAY MaxL OF Poly;
			c, ch, tmp: Poly;
			blk: ARRAY 200 OF SHORTCHAR;
			pos, rate: INTEGER;
			rho: ARRAY 32 OF SHORTCHAR;
			rhoPrime, rhoPP: ARRAY 64 OF SHORTCHAR;
			kk: ARRAY 32 OF SHORTCHAR;
			tr, mu: ARRAY 64 OF SHORTCHAR;
			ct: ARRAY 64 OF SHORTCHAR;
			buf: ARRAY 1100 OF SHORTCHAR
		END;

	VAR
		zeta: ARRAY 256 OF INTEGER;	(* 1753^BitRev8(i) mod q *)

	(* ---------- параметры ---------- *)

	PROCEDURE Params (set: INTEGER; VAR p: Par): BOOLEAN;
	BEGIN
		IF set = 44 THEN
			p.k := 4; p.l := 4; p.eta := 2; p.tau := 39; p.beta := 78; p.gamma1 := 131072; p.gamma2 := (q - 1) DIV 88;
			p.omega := 80; p.lam := 128; p.w1Bits := 6; p.zBits := 18
		ELSIF set = 65 THEN
			p.k := 6; p.l := 5; p.eta := 4; p.tau := 49; p.beta := 196; p.gamma1 := 524288; p.gamma2 := (q - 1) DIV 32;
			p.omega := 55; p.lam := 192; p.w1Bits := 4; p.zBits := 20
		ELSIF set = 87 THEN
			p.k := 8; p.l := 7; p.eta := 2; p.tau := 60; p.beta := 120; p.gamma1 := 524288; p.gamma2 := (q - 1) DIV 32;
			p.omega := 75; p.lam := 256; p.w1Bits := 4; p.zBits := 20
		ELSE
			RETURN FALSE
		END;
		p.pkSize := 32 + 320 * p.k;
		IF p.eta = 2 THEN p.skSize := 128 + 96 * (p.k + p.l) + 416 * p.k
		ELSE p.skSize := 128 + 128 * (p.k + p.l) + 416 * p.k END;
		p.sigSize := p.lam DIV 4 + 32 * p.zBits * p.l + p.omega + p.k;
		RETURN TRUE
	END Params;

	PROCEDURE PkSize* (set: INTEGER): INTEGER;
		VAR p: Par;
	BEGIN
		IF Params(set, p) THEN RETURN p.pkSize END;
		RETURN 0
	END PkSize;

	PROCEDURE SkSize* (set: INTEGER): INTEGER;
		VAR p: Par;
	BEGIN
		IF Params(set, p) THEN RETURN p.skSize END;
		RETURN 0
	END SkSize;

	PROCEDURE SigSize* (set: INTEGER): INTEGER;
		VAR p: Par;
	BEGIN
		IF Params(set, p) THEN RETURN p.sigSize END;
		RETURN 0
	END SigSize;

	(* ---------- арифметика по модулю q ---------- *)

	PROCEDURE Red (x: LONGINT): INTEGER;
		(* x mod q для 0 <= x < 2^47: 2^23 = q + 8191, три свёртки и условное вычитание маской *)
		VAR hi: LONGINT; r: INTEGER;
	BEGIN
		hi := ASH(x, -23); x := hi * 8191 + (x - ASH(hi, 23));
		hi := ASH(x, -23); x := hi * 8191 + (x - ASH(hi, 23));
		hi := ASH(x, -23); x := hi * 8191 + (x - ASH(hi, 23));
		r := SHORT(x) - q;
		RETURN r - ASH(r, -31) * q
	END Red;

	PROCEDURE Mul (a, b: INTEGER): INTEGER;
	BEGIN
		RETURN Red(LONG(a) * LONG(b))
	END Mul;

	PROCEDURE Add (a, b: INTEGER): INTEGER;
		VAR r: INTEGER;
	BEGIN
		r := a + b - q;
		RETURN r - ASH(r, -31) * q
	END Add;

	PROCEDURE Sub (a, b: INTEGER): INTEGER;
		VAR r: INTEGER;
	BEGIN
		r := a - b;
		RETURN r - ASH(r, -31) * q
	END Sub;

	PROCEDURE Rep (x: INTEGER): INTEGER;
		(* представитель в [0, q) числа x, |x| < q *)
	BEGIN
		RETURN x - ASH(x, -31) * q
	END Rep;

	PROCEDURE Center (x: INTEGER): INTEGER;
		(* представитель в (-q/2, q/2] числа x из [0, q) *)
	BEGIN
		RETURN x + ASH((q - 1) DIV 2 - x, -31) * q
	END Center;

	PROCEDURE Abs (x: INTEGER): INTEGER;
	BEGIN
		RETURN x + 2 * ASH(x, -31) * x
	END Abs;

	PROCEDURE Over (x, bound: INTEGER): INTEGER;
		(* 1, если |x| >= bound, иначе 0 *)
	BEGIN
		RETURN -ASH(bound - 1 - Abs(x), -31)
	END Over;

	PROCEDURE Decompose (r, g2: INTEGER; VAR r1, r0: INTEGER);
		(* r в [0, q): r = r1 * 2 g2 + r0, r0 в (-g2, g2], край q - 1 уходит в r1 = 0 *)
		VAR a1, a0: INTEGER;
	BEGIN
		a1 := ASH(r + 127, -7);
		IF g2 = (q - 1) DIV 32 THEN
			a1 := ASH(a1 * 1025 + ASH(1, 21), -22);
			a1 := a1 MOD 16
		ELSE
			a1 := ASH(a1 * 11275 + ASH(1, 23), -24);
			a1 := a1 + ASH(43 - a1, -31) * a1
		END;
		a0 := r - a1 * 2 * g2;
		a0 := a0 + ASH((q - 1) DIV 2 - a0, -31) * q;
		r1 := a1; r0 := a0
	END Decompose;

	PROCEDURE HighBits (r, g2: INTEGER): INTEGER;
		VAR r1, r0: INTEGER;
	BEGIN
		Decompose(r, g2, r1, r0);
		RETURN r1
	END HighBits;

	PROCEDURE UseHint (h, r, g2: INTEGER): INTEGER;
		(* вход открытый (проверка подписи) *)
		VAR r1, r0, m: INTEGER;
	BEGIN
		Decompose(r, g2, r1, r0);
		IF h = 0 THEN RETURN r1 END;
		m := (q - 1) DIV (2 * g2);
		IF r0 > 0 THEN
			IF r1 + 1 = m THEN RETURN 0 END;
			RETURN r1 + 1
		END;
		IF r1 = 0 THEN RETURN m - 1 END;
		RETURN r1 - 1
	END UseHint;

	(* ---------- NTT ---------- *)

	PROCEDURE NTT (VAR f: Poly);
		VAR m, l, s, j, t, z: INTEGER;
	BEGIN
		m := 0; l := 128;
		WHILE l >= 1 DO
			s := 0;
			WHILE s < 256 DO
				INC(m); z := zeta[m];
				FOR j := s TO s + l - 1 DO
					t := Mul(z, f[j + l]);
					f[j + l] := Sub(f[j], t);
					f[j] := Add(f[j], t)
				END;
				INC(s, 2 * l)
			END;
			l := l DIV 2
		END
	END NTT;

	PROCEDURE INTT (VAR f: Poly);
		VAR m, l, s, j, t, z, i: INTEGER;
	BEGIN
		m := 256; l := 1;
		WHILE l < 256 DO
			s := 0;
			WHILE s < 256 DO
				DEC(m); z := q - zeta[m];
				FOR j := s TO s + l - 1 DO
					t := f[j];
					f[j] := Add(t, f[j + l]);
					f[j + l] := Mul(z, Sub(t, f[j + l]))
				END;
				INC(s, 2 * l)
			END;
			l := l * 2
		END;
		FOR i := 0 TO 255 DO f[i] := Mul(8347681, f[i]) END
	END INTT;

	PROCEDURE Wipe (VAR p: Poly);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 255 DO p[i] := 0 END
	END Wipe;

	(* ---------- губка Keccak ---------- *)

	PROCEDURE Begin (w: Work; rate: INTEGER);
	BEGIN
		w.sp.Initialize(rate, 1600 - rate);
		w.rate := rate DIV 8; w.pos := w.rate
	END Begin;

	PROCEDURE Finish (w: Work);
	BEGIN
		w.sp.AbsorbLastFewBits(1FX)
	END Finish;

	PROCEDURE NextByte (w: Work): INTEGER;
		(* следующий байт потока SHAKE; блоки по rate байт *)
		VAR b: INTEGER;
	BEGIN
		IF w.pos >= w.rate THEN w.sp.Squeeze(w.blk, 0, w.rate); w.pos := 0 END;
		b := ORD(w.blk[w.pos]); INC(w.pos);
		RETURN b
	END NextByte;

	PROCEDURE ClearSecret (w: Work);
		VAR i, j: INTEGER;
	BEGIN
		FOR i := 0 TO MaxL - 1 DO Wipe(w.s1[i]); Wipe(w.y[i]); Wipe(w.z[i]); Wipe(w.yh[i]) END;
		FOR i := 0 TO MaxK - 1 DO Wipe(w.s2[i]); Wipe(w.t0[i]); Wipe(w.cs2[i]); Wipe(w.ct0[i]); Wipe(w.w[i]) END;
		Wipe(w.c); Wipe(w.ch); Wipe(w.tmp);
		FOR j := 0 TO 31 DO w.kk[j] := 0X END;
		FOR j := 0 TO 63 DO w.rhoPrime[j] := 0X; w.rhoPP[j] := 0X END;
		FOR j := 0 TO LEN(w.buf) - 1 DO w.buf[j] := 0X END;
		FOR j := 0 TO LEN(w.blk) - 1 DO w.blk[j] := 0X END
	END ClearSecret;

	PROCEDURE NewWork (): Work;
		VAR w: Work;
	BEGIN
		NEW(w); NEW(w.sp); w.sp.Init();
		RETURN w
	END NewWork;

	(* ---------- упаковка битов ---------- *)

	PROCEDURE PackBits (IN v: Poly; bits: INTEGER; VAR out: ARRAY OF SHORTCHAR; ofs: INTEGER): INTEGER;
		(* значения v[i] в [0, 2^bits), little-endian; возвращает следующее смещение *)
		VAR i, acc, nb: INTEGER;
	BEGIN
		acc := 0; nb := 0;
		FOR i := 0 TO 255 DO
			acc := acc + ASH(v[i], nb); nb := nb + bits;
			WHILE nb >= 8 DO out[ofs] := SHORT(CHR(acc MOD 256)); INC(ofs); acc := ASH(acc, -8); nb := nb - 8 END
		END;
		RETURN ofs
	END PackBits;

	PROCEDURE UnpackBits (IN in: ARRAY OF SHORTCHAR; ofs, bits: INTEGER; VAR v: Poly): INTEGER;
		VAR i, acc, nb: INTEGER;
	BEGIN
		acc := 0; nb := 0;
		FOR i := 0 TO 255 DO
			WHILE nb < bits DO acc := acc + ASH(ORD(in[ofs]), nb); INC(ofs); nb := nb + 8 END;
			v[i] := acc MOD ASH(1, bits);
			acc := ASH(acc, -bits); nb := nb - bits
		END;
		RETURN ofs
	END UnpackBits;

	(* ---------- отбор многочленов ---------- *)

	PROCEDURE ExpandA (w: Work; IN rho: ARRAY OF SHORTCHAR);
		(* A[r][s] из SHAKE128(rho || s || r); вход открытый *)
		VAR r, s, cnt, z, p: INTEGER; ij: ARRAY 2 OF SHORTCHAR;
	BEGIN
		p := w.par.k * w.par.l;
		FOR r := 0 TO w.par.k - 1 DO
			FOR s := 0 TO w.par.l - 1 DO
				ij[0] := SHORT(CHR(s)); ij[1] := SHORT(CHR(r));
				Begin(w, RateSHAKE128); w.sp.Absorb(rho, 0, 32); w.sp.Absorb(ij, 0, 2); Finish(w);
				cnt := 0;
				WHILE cnt < 256 DO
					z := NextByte(w);
					z := z + 256 * NextByte(w);
					z := z + 65536 * (NextByte(w) MOD 128);
					IF z < q THEN w.a[r * w.par.l + s][cnt] := z; INC(cnt) END
				END
			END
		END
	END ExpandA;

	PROCEDURE ExpandS (w: Work);
		(* s1 (l многочленов) и s2 (k) из SHAKE256(rho' || r), коэффициенты в [-eta, eta] как остатки по q *)
		VAR r, cnt, z, h, c, i, h5: INTEGER; ij: ARRAY 2 OF SHORTCHAR;
	BEGIN
		FOR r := 0 TO w.par.l + w.par.k - 1 DO
			ij[0] := SHORT(CHR(r MOD 256)); ij[1] := SHORT(CHR(r DIV 256));
			Begin(w, RateSHAKE256); w.sp.Absorb(w.rhoPrime, 0, 64); w.sp.Absorb(ij, 0, 2); Finish(w);
			cnt := 0;
			WHILE cnt < 256 DO
				z := NextByte(w);
				FOR i := 0 TO 1 DO
					IF i = 0 THEN h := z MOD 16 ELSE h := z DIV 16 END;
					c := 99;
					IF w.par.eta = 2 THEN
						IF h < 15 THEN
							h5 := h - 5 * ASH(h * 13, -6);
							c := 2 - h5
						END
					ELSIF h < 9 THEN
						c := 4 - h
					END;
					IF (c # 99) & (cnt < 256) THEN
						IF r < w.par.l THEN w.s1[r][cnt] := Rep(c) ELSE w.s2[r - w.par.l][cnt] := Rep(c) END;
						INC(cnt)
					END
				END
			END
		END
	END ExpandS;

	PROCEDURE ExpandMask (w: Work; kappa: INTEGER);
		(* y[r] из SHAKE256(rho'' || (kappa + r)): gamma1 - значение из zBits бит *)
		VAR r, i, n: INTEGER; ij: ARRAY 2 OF SHORTCHAR; v: Poly;
	BEGIN
		FOR r := 0 TO w.par.l - 1 DO
			n := kappa + r;
			ij[0] := SHORT(CHR(n MOD 256)); ij[1] := SHORT(CHR(n DIV 256));
			Begin(w, RateSHAKE256); w.sp.Absorb(w.rhoPP, 0, 64); w.sp.Absorb(ij, 0, 2); Finish(w);
			w.sp.Squeeze(w.buf, 0, 32 * w.par.zBits);
			i := UnpackBits(w.buf, 0, w.par.zBits, v);
			FOR i := 0 TO 255 DO w.y[r][i] := Rep(w.par.gamma1 - v[i]) END
		END;
		Wipe(v)
	END ExpandMask;

	PROCEDURE SampleInBall (w: Work; IN seed: ARRAY OF SHORTCHAR; len: INTEGER);
		(* c с tau коэффициентами +-1 из SHAKE256(c~); вход открытый; результат в w.c как остатки по q *)
		VAR i, j, k, jj, t: INTEGER; sb: ARRAY 8 OF INTEGER;
	BEGIN
		Begin(w, RateSHAKE256); w.sp.Absorb(seed, 0, len); Finish(w);
		FOR i := 0 TO 255 DO w.c[i] := 0 END;
		FOR k := 0 TO 7 DO sb[k] := NextByte(w) END;
		t := 0;
		FOR i := 256 - w.par.tau TO 255 DO
			jj := NextByte(w);
			WHILE jj > i DO jj := NextByte(w) END;
			w.c[i] := w.c[jj];
			IF ASH(sb[t DIV 8], -(t MOD 8)) MOD 2 = 0 THEN w.c[jj] := 1 ELSE w.c[jj] := q - 1 END;
			INC(t)
		END
	END SampleInBall;

	(* ---------- кодирование ---------- *)

	PROCEDURE W1Hash (w: Work; OUT ct: ARRAY OF SHORTCHAR);
		(* c~ = SHAKE256(mu || w1Encode(w1), lam / 4) *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0;
		FOR i := 0 TO w.par.k - 1 DO n := PackBits(w.w1[i], w.par.w1Bits, w.buf, n) END;
		Begin(w, RateSHAKE256); w.sp.Absorb(w.mu, 0, 64); w.sp.Absorb(w.buf, 0, n); Finish(w);
		w.sp.Squeeze(ct, 0, w.par.lam DIV 4)
	END W1Hash;

	PROCEDURE PackHint (w: Work; VAR out: ARRAY OF SHORTCHAR; ofs: INTEGER);
		VAR i, j, idx: INTEGER;
	BEGIN
		FOR i := 0 TO w.par.omega + w.par.k - 1 DO out[ofs + i] := 0X END;
		idx := 0;
		FOR i := 0 TO w.par.k - 1 DO
			FOR j := 0 TO 255 DO
				IF w.h[i][j] # 0 THEN out[ofs + idx] := SHORT(CHR(j)); INC(idx) END
			END;
			out[ofs + w.par.omega + i] := SHORT(CHR(idx))
		END
	END PackHint;

	PROCEDURE UnpackHint (w: Work; IN in: ARRAY OF SHORTCHAR; ofs: INTEGER): BOOLEAN;
		VAR i, j, idx, first, lim: INTEGER;
	BEGIN
		FOR i := 0 TO w.par.k - 1 DO FOR j := 0 TO 255 DO w.h[i][j] := 0 END END;
		idx := 0;
		FOR i := 0 TO w.par.k - 1 DO
			lim := ORD(in[ofs + w.par.omega + i]);
			IF (lim < idx) OR (lim > w.par.omega) THEN RETURN FALSE END;
			first := idx;
			WHILE idx < lim DO
				IF (idx > first) & (ORD(in[ofs + idx - 1]) >= ORD(in[ofs + idx])) THEN RETURN FALSE END;
				w.h[i][ORD(in[ofs + idx])] := 1; INC(idx)
			END
		END;
		FOR j := idx TO w.par.omega - 1 DO
			IF in[ofs + j] # 0X THEN RETURN FALSE END
		END;
		RETURN TRUE
	END UnpackHint;

	PROCEDURE PackSk (w: Work; VAR sk: ARRAY OF SHORTCHAR);
		VAR i, j, o, bits: INTEGER; v: Poly;
	BEGIN
		FOR i := 0 TO 31 DO sk[i] := w.rho[i]; sk[32 + i] := w.kk[i] END;
		FOR i := 0 TO 63 DO sk[64 + i] := w.tr[i] END;
		o := 128; bits := 3;
		IF w.par.eta = 4 THEN bits := 4 END;
		FOR i := 0 TO w.par.l - 1 DO
			FOR j := 0 TO 255 DO v[j] := w.par.eta - Center(w.s1[i][j]) END;
			o := PackBits(v, bits, sk, o)
		END;
		FOR i := 0 TO w.par.k - 1 DO
			FOR j := 0 TO 255 DO v[j] := w.par.eta - Center(w.s2[i][j]) END;
			o := PackBits(v, bits, sk, o)
		END;
		FOR i := 0 TO w.par.k - 1 DO
			FOR j := 0 TO 255 DO v[j] := 4096 - Center(w.t0[i][j]) END;
			o := PackBits(v, 13, sk, o)
		END;
		Wipe(v)
	END PackSk;

	PROCEDURE UnpackSk (w: Work; IN sk: ARRAY OF SHORTCHAR);
		(* s1, s2 и t0 в нормальной форме; t0 после этого переводится в NTT вызывающим *)
		VAR i, j, o, bits: INTEGER; v: Poly;
	BEGIN
		FOR i := 0 TO 31 DO w.rho[i] := sk[i]; w.kk[i] := sk[32 + i] END;
		FOR i := 0 TO 63 DO w.tr[i] := sk[64 + i] END;
		o := 128; bits := 3;
		IF w.par.eta = 4 THEN bits := 4 END;
		FOR i := 0 TO w.par.l - 1 DO
			o := UnpackBits(sk, o, bits, v);
			FOR j := 0 TO 255 DO w.s1[i][j] := Rep(w.par.eta - v[j]) END
		END;
		FOR i := 0 TO w.par.k - 1 DO
			o := UnpackBits(sk, o, bits, v);
			FOR j := 0 TO 255 DO w.s2[i][j] := Rep(w.par.eta - v[j]) END
		END;
		FOR i := 0 TO w.par.k - 1 DO
			o := UnpackBits(sk, o, 13, v);
			FOR j := 0 TO 255 DO w.t0[i][j] := Rep(4096 - v[j]) END
		END;
		Wipe(v)
	END UnpackSk;

	(* ---------- векторы ---------- *)

	PROCEDURE MatVec (w: Work; IN x: ARRAY OF Poly; VAR r: ARRAY OF Poly);
		(* r = A x в NTT; x в NTT *)
		VAR i, j, c: INTEGER;
	BEGIN
		FOR i := 0 TO w.par.k - 1 DO
			FOR c := 0 TO 255 DO r[i][c] := 0 END;
			FOR j := 0 TO w.par.l - 1 DO
				FOR c := 0 TO 255 DO r[i][c] := Add(r[i][c], Mul(w.a[i * w.par.l + j][c], x[j][c])) END
			END
		END
	END MatVec;

	(* ---------- ключи ---------- *)

	PROCEDURE KeyGenW (w: Work; IN seed: ARRAY OF SHORTCHAR; VAR pk, sk: ARRAY OF SHORTCHAR);
		VAR i, j, o, r1, r0, t: INTEGER; kl: ARRAY 2 OF SHORTCHAR; v: Poly;
	BEGIN
		kl[0] := SHORT(CHR(w.par.k)); kl[1] := SHORT(CHR(w.par.l));
		Begin(w, RateSHAKE256); w.sp.Absorb(seed, 0, 32); w.sp.Absorb(kl, 0, 2); Finish(w);
		w.sp.Squeeze(w.buf, 0, 128);
		FOR i := 0 TO 31 DO w.rho[i] := w.buf[i]; w.kk[i] := w.buf[96 + i] END;
		FOR i := 0 TO 63 DO w.rhoPrime[i] := w.buf[32 + i] END;
		ExpandA(w, w.rho); ExpandS(w);
		FOR i := 0 TO w.par.l - 1 DO FOR j := 0 TO 255 DO w.yh[i][j] := w.s1[i][j] END; NTT(w.yh[i]) END;
		MatVec(w, w.yh, w.w);
		FOR i := 0 TO w.par.k - 1 DO
			INTT(w.w[i]);
			FOR j := 0 TO 255 DO
				t := Add(w.w[i][j], w.s2[i][j]);
				r1 := ASH(t + 4095, -13); r0 := t - ASH(r1, 13);
				w.t1[i][j] := r1; w.t0[i][j] := Rep(r0)
			END
		END;
		FOR i := 0 TO 31 DO pk[i] := w.rho[i] END;
		o := 32;
		FOR i := 0 TO w.par.k - 1 DO o := PackBits(w.t1[i], 10, pk, o) END;
		Begin(w, RateSHAKE256); w.sp.Absorb(pk, 0, w.par.pkSize); Finish(w);
		w.sp.Squeeze(w.tr, 0, 64);
		PackSk(w, sk);
		Wipe(v)
	END KeyGenW;

	PROCEDURE KeyGenDet* (set: INTEGER; IN seed: ARRAY OF SHORTCHAR; VAR pk, sk: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR w: Work;
	BEGIN
		NEW(w);
		IF ~Params(set, w.par) THEN RETURN FALSE END;
		IF set # 87 THEN Cnsa.NoteNum("ML-DSA", set) END;
		IF (LEN(seed) < 32) OR (LEN(pk) < w.par.pkSize) OR (LEN(sk) < w.par.skSize) THEN RETURN FALSE END;
		NEW(w.sp); w.sp.Init();
		KeyGenW(w, seed, pk, sk);
		ClearSecret(w);
		RETURN TRUE
	END KeyGenDet;

	PROCEDURE GenerateKey* (set: INTEGER; VAR pk, sk: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR seed: ARRAY 32 OF SHORTCHAR; i: INTEGER; ok: BOOLEAN;
	BEGIN
		Rng.Generate(seed, 0, 32);
		ok := KeyGenDet(set, seed, pk, sk);
		FOR i := 0 TO 31 DO seed[i] := 0X END;
		RETURN ok
	END GenerateKey;

	(* ---------- mu ---------- *)

	PROCEDURE MuOf (w: Work; IN tr: ARRAY OF SHORTCHAR; flag: INTEGER; IN ctx: ARRAY OF SHORTCHAR; clen: INTEGER;
			IN a: ARRAY OF SHORTCHAR; alen: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER);
		(* mu = SHAKE256(tr || M', 64); M' = flag || clen || ctx || a || msg (flag < 0 — M' = msg как есть) *)
		VAR hd: ARRAY 2 OF SHORTCHAR;
	BEGIN
		Begin(w, RateSHAKE256); w.sp.Absorb(tr, 0, 64);
		IF flag >= 0 THEN
			hd[0] := SHORT(CHR(flag)); hd[1] := SHORT(CHR(clen));
			w.sp.Absorb(hd, 0, 2);
			IF clen > 0 THEN w.sp.Absorb(ctx, 0, clen) END;
			IF alen > 0 THEN w.sp.Absorb(a, 0, alen) END
		END;
		IF mlen > 0 THEN w.sp.Absorb(msg, 0, mlen) END;
		Finish(w); w.sp.Squeeze(w.mu, 0, 64)
	END MuOf;

	(* ---------- подпись ---------- *)

	PROCEDURE SignW (w: Work; IN rnd: ARRAY OF SHORTCHAR; VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		(* w.mu и ключ (rho, kk, tr, s1, s2, t0 в нормальной форме) готовы *)
		VAR i, j, c, kappa, iter, bad, o, cnt, r1, r0, t, a1, a2: INTEGER; ok: BOOLEAN;
			g1, g2, beta: INTEGER;
	BEGIN
		g1 := w.par.gamma1; g2 := w.par.gamma2; beta := w.par.beta;
		FOR i := 0 TO w.par.l - 1 DO NTT(w.s1[i]) END;
		FOR i := 0 TO w.par.k - 1 DO NTT(w.s2[i]); NTT(w.t0[i]) END;
		ExpandA(w, w.rho);
		Begin(w, RateSHAKE256); w.sp.Absorb(w.kk, 0, 32); w.sp.Absorb(rnd, 0, 32); w.sp.Absorb(w.mu, 0, 64); Finish(w);
		w.sp.Squeeze(w.rhoPP, 0, 64);
		kappa := 0; iter := 0; ok := FALSE;
		WHILE ~ok & (iter < MaxIter) DO
			INC(iter);
			ExpandMask(w, kappa); INC(kappa, w.par.l);
			FOR i := 0 TO w.par.l - 1 DO
				FOR j := 0 TO 255 DO w.yh[i][j] := w.y[i][j] END; NTT(w.yh[i])
			END;
			MatVec(w, w.yh, w.w);
			FOR i := 0 TO w.par.k - 1 DO
				INTT(w.w[i]);
				FOR j := 0 TO 255 DO w.w1[i][j] := HighBits(w.w[i][j], g2) END
			END;
			W1Hash(w, w.ct);
			SampleInBall(w, w.ct, w.par.lam DIV 4);
			FOR j := 0 TO 255 DO w.ch[j] := w.c[j] END; NTT(w.ch);
			bad := 0;
			FOR i := 0 TO w.par.l - 1 DO
				FOR j := 0 TO 255 DO w.tmp[j] := Mul(w.ch[j], w.s1[i][j]) END;
				INTT(w.tmp);
				FOR j := 0 TO 255 DO
					w.z[i][j] := Add(w.y[i][j], w.tmp[j]);
					bad := bad + Over(Center(w.z[i][j]), g1 - beta)
				END
			END;
			FOR i := 0 TO w.par.k - 1 DO
				FOR j := 0 TO 255 DO w.tmp[j] := Mul(w.ch[j], w.s2[i][j]) END;
				INTT(w.tmp);
				FOR j := 0 TO 255 DO
					w.cs2[i][j] := w.tmp[j];
					Decompose(Sub(w.w[i][j], w.tmp[j]), g2, r1, r0);
					bad := bad + Over(r0, g2 - beta)
				END
			END;
			IF bad = 0 THEN
				cnt := 0;
				FOR i := 0 TO w.par.k - 1 DO
					FOR j := 0 TO 255 DO w.tmp[j] := Mul(w.ch[j], w.t0[i][j]) END;
					INTT(w.tmp);
					FOR j := 0 TO 255 DO
						w.ct0[i][j] := w.tmp[j];
						bad := bad + Over(Center(w.tmp[j]), g2);
						(* h = HighBits(w - cs2 + ct0) # HighBits(w - cs2) *)
						t := Sub(w.w[i][j], w.cs2[i][j]);
						a1 := HighBits(t, g2); a2 := HighBits(Add(t, w.tmp[j]), g2);
						c := -ASH(-((a1 - a2) * (a1 - a2)), -31);
						w.h[i][j] := c; cnt := cnt + c
					END
				END;
				IF (bad = 0) & (cnt <= w.par.omega) THEN
					FOR i := 0 TO w.par.lam DIV 4 - 1 DO sig[i] := w.ct[i] END;
					o := w.par.lam DIV 4;
					FOR i := 0 TO w.par.l - 1 DO
						FOR j := 0 TO 255 DO w.tmp[j] := g1 - Center(w.z[i][j]) END;
						o := PackBits(w.tmp, w.par.zBits, sig, o)
					END;
					PackHint(w, sig, o);
					ok := TRUE
				END
			END
		END;
		RETURN ok
	END SignW;

	PROCEDURE SignMu* (set: INTEGER; IN sk, mu, rnd: ARRAY OF SHORTCHAR; VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		(* подпись по готовому mu (64 байта) *)
		VAR w: Work; ok: BOOLEAN; i: INTEGER;
	BEGIN
		NEW(w);
		IF ~Params(set, w.par) THEN RETURN FALSE END;
		IF set # 87 THEN Cnsa.NoteNum("ML-DSA", set) END;
		IF (LEN(sk) < w.par.skSize) OR (LEN(mu) < 64) OR (LEN(rnd) < 32) OR (LEN(sig) < w.par.sigSize) THEN RETURN FALSE END;
		NEW(w.sp); w.sp.Init();
		UnpackSk(w, sk);
		FOR i := 0 TO 63 DO w.mu[i] := mu[i] END;
		ok := SignW(w, rnd, sig);
		ClearSecret(w);
		RETURN ok
	END SignMu;

	PROCEDURE SignWith (set, flag: INTEGER; IN sk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN a: ARRAY OF SHORTCHAR; alen: INTEGER;
			IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER; IN rnd: ARRAY OF SHORTCHAR; VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR w: Work; ok: BOOLEAN;
	BEGIN
		NEW(w);
		IF ~Params(set, w.par) THEN RETURN FALSE END;
		IF set # 87 THEN Cnsa.NoteNum("ML-DSA", set) END;
		IF (LEN(sk) < w.par.skSize) OR (LEN(rnd) < 32) OR (LEN(sig) < w.par.sigSize) OR (clen < 0) OR (clen > 255)
				OR (clen > LEN(ctx)) OR (alen > LEN(a)) OR (mlen > LEN(msg)) THEN RETURN FALSE END;
		NEW(w.sp); w.sp.Init();
		UnpackSk(w, sk);
		MuOf(w, w.tr, flag, ctx, clen, a, alen, msg, mlen);
		ok := SignW(w, rnd, sig);
		ClearSecret(w);
		RETURN ok
	END SignWith;

	PROCEDURE SignInternal* (set: INTEGER; IN sk, mp: ARRAY OF SHORTCHAR; mplen: INTEGER; IN rnd: ARRAY OF SHORTCHAR;
			VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		(* подпись сообщения M' как есть (внутренний интерфейс) *)
	BEGIN
		RETURN SignWith(set, -1, sk, mp, 0, mp, 0, mp, mplen, rnd, sig)
	END SignInternal;

	PROCEDURE Sign* (set: INTEGER; IN sk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			IN rnd: ARRAY OF SHORTCHAR; VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		(* чистая подпись ML-DSA с контекстом ctx (до 255 байт) *)
	BEGIN
		RETURN SignWith(set, 0, sk, ctx, clen, ctx, 0, msg, mlen, rnd, sig)
	END Sign;

	PROCEDURE SignHash* (set: INTEGER; IN sk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN oid: ARRAY OF SHORTCHAR; olen: INTEGER;
			IN ph: ARRAY OF SHORTCHAR; plen: INTEGER; IN rnd: ARRAY OF SHORTCHAR; VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		(* HashML-DSA: oid — DER-кодировка OID хеша с тегом и длиной, ph — дайджест сообщения *)
	BEGIN
		RETURN SignWith(set, 1, sk, ctx, clen, oid, olen, ph, plen, rnd, sig)
	END SignHash;

	PROCEDURE SignRandom* (set: INTEGER; IN sk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR rnd: ARRAY 32 OF SHORTCHAR; i: INTEGER; ok: BOOLEAN;
	BEGIN
		Rng.Generate(rnd, 0, 32);
		ok := Sign(set, sk, ctx, clen, msg, mlen, rnd, sig);
		FOR i := 0 TO 31 DO rnd[i] := 0X END;
		RETURN ok
	END SignRandom;

	(* ---------- проверка ---------- *)

	PROCEDURE VerifyW (w: Work; IN pk, sig: ARRAY OF SHORTCHAR): BOOLEAN;
		(* w.mu готов; всё открытое *)
		VAR i, j, o, lam4, bad: INTEGER; g1, g2: INTEGER; v: Poly; ok: BOOLEAN; ct2: ARRAY 64 OF SHORTCHAR;
	BEGIN
		g1 := w.par.gamma1; g2 := w.par.gamma2; lam4 := w.par.lam DIV 4;
		FOR i := 0 TO 31 DO w.rho[i] := pk[i] END;
		o := 32;
		FOR i := 0 TO w.par.k - 1 DO o := UnpackBits(pk, o, 10, w.t1[i]) END;
		o := lam4; bad := 0;
		FOR i := 0 TO w.par.l - 1 DO
			o := UnpackBits(sig, o, w.par.zBits, v);
			FOR j := 0 TO 255 DO
				w.z[i][j] := Rep(g1 - v[j]);
				bad := bad + Over(g1 - v[j], g1 - w.par.beta)
			END
		END;
		IF bad # 0 THEN RETURN FALSE END;
		IF ~UnpackHint(w, sig, o) THEN RETURN FALSE END;
		FOR i := 0 TO lam4 - 1 DO w.ct[i] := sig[i] END;
		ExpandA(w, w.rho);
		SampleInBall(w, w.ct, lam4);
		FOR j := 0 TO 255 DO w.ch[j] := w.c[j] END; NTT(w.ch);
		FOR i := 0 TO w.par.l - 1 DO FOR j := 0 TO 255 DO w.yh[i][j] := w.z[i][j] END; NTT(w.yh[i]) END;
		MatVec(w, w.yh, w.w);
		FOR i := 0 TO w.par.k - 1 DO
			FOR j := 0 TO 255 DO w.tmp[j] := w.t1[i][j] * 8192 END;
			NTT(w.tmp);
			FOR j := 0 TO 255 DO w.w[i][j] := Sub(w.w[i][j], Mul(w.ch[j], w.tmp[j])) END;
			INTT(w.w[i]);
			FOR j := 0 TO 255 DO w.w1[i][j] := UseHint(w.h[i][j], w.w[i][j], g2) END
		END;
		W1Hash(w, ct2);
		ok := TRUE;
		FOR i := 0 TO lam4 - 1 DO IF ct2[i] # w.ct[i] THEN ok := FALSE END END;
		RETURN ok
	END VerifyW;

	PROCEDURE NewVerify (set: INTEGER; IN pk, sig: ARRAY OF SHORTCHAR; VAR w: Work): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		NEW(w);
		IF ~Params(set, w.par) THEN RETURN FALSE END;
		IF set # 87 THEN Cnsa.NoteNum("ML-DSA", set) END;
		IF (LEN(pk) < w.par.pkSize) OR (LEN(sig) < w.par.sigSize) THEN RETURN FALSE END;
		NEW(w.sp); w.sp.Init();
		RETURN TRUE
	END NewVerify;

	PROCEDURE VerifyMu* (set: INTEGER; IN pk, mu, sig: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR w: Work; i: INTEGER;
	BEGIN
		IF ~NewVerify(set, pk, sig, w) OR (LEN(mu) < 64) THEN RETURN FALSE END;
		FOR i := 0 TO 63 DO w.mu[i] := mu[i] END;
		RETURN VerifyW(w, pk, sig)
	END VerifyMu;

	PROCEDURE VerifyWith (set, flag: INTEGER; IN pk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN a: ARRAY OF SHORTCHAR; alen: INTEGER;
			IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER; IN sig: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR w: Work;
	BEGIN
		IF ~NewVerify(set, pk, sig, w) THEN RETURN FALSE END;
		IF (clen < 0) OR (clen > 255) OR (clen > LEN(ctx)) OR (alen > LEN(a)) OR (mlen > LEN(msg)) THEN RETURN FALSE END;
		Begin(w, RateSHAKE256); w.sp.Absorb(pk, 0, w.par.pkSize); Finish(w);
		w.sp.Squeeze(w.tr, 0, 64);
		MuOf(w, w.tr, flag, ctx, clen, a, alen, msg, mlen);
		RETURN VerifyW(w, pk, sig)
	END VerifyWith;

	PROCEDURE VerifyInternal* (set: INTEGER; IN pk, mp: ARRAY OF SHORTCHAR; mplen: INTEGER; IN sig: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		RETURN VerifyWith(set, -1, pk, mp, 0, mp, 0, mp, mplen, sig)
	END VerifyInternal;

	PROCEDURE Verify* (set: INTEGER; IN pk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			IN sig: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		RETURN VerifyWith(set, 0, pk, ctx, clen, ctx, 0, msg, mlen, sig)
	END Verify;

	PROCEDURE VerifyHash* (set: INTEGER; IN pk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN oid: ARRAY OF SHORTCHAR; olen: INTEGER;
			IN ph: ARRAY OF SHORTCHAR; plen: INTEGER; IN sig: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		RETURN VerifyWith(set, 1, pk, ctx, clen, oid, olen, ph, plen, sig)
	END VerifyHash;

	PROCEDURE InitTables;
		VAR i, j, x, e, r: INTEGER;
	BEGIN
		FOR i := 0 TO 255 DO
			(* BitRev8(i) *)
			r := 0; e := i;
			FOR j := 0 TO 7 DO r := r * 2 + e MOD 2; e := e DIV 2 END;
			(* 1753^r mod q *)
			x := 1;
			FOR j := 1 TO r DO x := Mul(x, 1753) END;
			zeta[i] := x
		END
	END InitTables;

BEGIN
	InitTables
END CryptoMLDSA.

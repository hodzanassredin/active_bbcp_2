MODULE CryptoModExp;
(** Возведение в степень по нечётному модулю на массивах фиксированной длины, без ветвлений и индексов по секрету:
	умножение Монтгомери (CryptoMontAsm.Core), окно 4 бита, запись таблицы выбирается сканированием всех 16 записей,
	умножение на каждом окне (в том числе на нулевом). Время зависит от длины модуля и числа разрядов показателя,
	не от значений. Заменяет CryptoAosBigNumbers.ModExp для секретных показателей RSA (скользящее окно с ветвлением по
	битам и выделением BigNumber на каждом умножении). Модуль больше 2048 бит (64 разряда) и чётный модуль
	отдаются прежней реализации. *)

	IMPORT S := SYSTEM, B := CryptoAosBigNumbers, MontAsm := CryptoMontAsm, U := CryptoUtils;

	CONST
		Max = MontAsm.MaxMont;

	TYPE
		Limbs = ARRAY Max OF INTEGER;
		Words = ARRAY 2 OF INTEGER;

	(* Выбор без ветвления: mask = 0 или -1. *)
	PROCEDURE Sel (x, y, mask: INTEGER): INTEGER;
	BEGIN
		RETURN ORD(BITS(x) * BITS(-1 - mask)) + ORD(BITS(y) * BITS(mask))
	END Sel;

	(* -1, если a = b (малые неотрицательные числа), иначе 0. *)
	PROCEDURE MaskEqSmall (a, b: INTEGER): INTEGER;
		VAR z: INTEGER;
	BEGIN
		z := a - b;
		RETURN -1 - ASH(ORD(BITS(z) + BITS(-z)), -31)
	END MaskEqSmall;

	(* r := t - p, если t >= p или есть перенос hi; иначе r := t. t — разряды 0..n-1, hi — 0 или 1. *)
	PROCEDURE CondSub (n: INTEGER; IN t: ARRAY OF INTEGER; ofs, hi: INTEGER; IN p: Limbs; VAR r: Limbs);
		VAR d: Limbs; w: Words; i, borrow, mask: INTEGER; acc: LONGINT;
	BEGIN
		borrow := 0;
		FOR i := 0 TO n - 1 DO
			w[0] := t[ofs + i]; w[1] := 0; acc := S.VAL(LONGINT, w);
			w[0] := p[i]; w[1] := 0; acc := acc - S.VAL(LONGINT, w) - LONG(borrow);
			w := S.VAL(Words, acc);
			d[i] := w[0];
			borrow := -ASH(w[1], -31)
		END;
		(* вычитаем, если перенос (hi = 1) или заёма не было *)
		mask := ORD(BITS(-hi) + BITS(-1 - (-borrow)));
		FOR i := 0 TO n - 1 DO
			r[i] := Sel(t[ofs + i], d[i], mask)
		END
	END CondSub;

	PROCEDURE MontMul (n, n0: INTEGER; IN p, a, b: Limbs; VAR r: Limbs);
		VAR t: ARRAY 2 * Max + 1 OF INTEGER;
	BEGIN
		MontAsm.Core(n, n0, a, b, p, t);
		CondSub(n, t, n, t[2 * n], p, r)
	END MontMul;

	(* x := 2x mod p, x < p. *)
	PROCEDURE Dbl (n: INTEGER; IN p: Limbs; VAR x: Limbs);
		VAR s: ARRAY Max + 1 OF INTEGER; i, c: INTEGER;
	BEGIN
		c := 0;
		FOR i := 0 TO n - 1 DO
			s[i] := ORD(BITS(S.LSH(x[i], 1)) + BITS(c));
			c := S.LSH(x[i], -31)
		END;
		CondSub(n, s, 0, c, p, x)
	END Dbl;

	PROCEDURE BitLen (x: INTEGER): INTEGER;
		VAR n: INTEGER;
	BEGIN
		n := 0;
		WHILE x # 0 DO INC(n); x := S.LSH(x, -1) END;
		RETURN n
	END BitLen;

	(** a^e mod m для нечётного m > 1. Секретными считаются e и a; m — значение, длина которого открыта. *)
	PROCEDURE ModExp* (a, e, m: B.BigNumber): B.BigNumber;
		VAR
			p, am, one, r2, y, acc, sel: Limbs;
			tab: POINTER TO ARRAY OF INTEGER;
			buf: ARRAY 4 * Max OF SHORTCHAR;
			res, ar: B.BigNumber;
			n, n0, i, j, k, w, x, bits, top, ebits, doublings, tmp: INTEGER;
	BEGIN
		ASSERT((a # NIL) & (e # NIL) & (m # NIL));
		n := SHORT(m.len);
		IF (n < 1) OR (n > Max) OR m.neg OR ~ODD(m.d[0]) OR (e.len < 1) OR (m.len = 1) & (m.d[0] = 1) THEN
			RETURN B.ModExp(a, e, m)
		END;
		FOR i := 0 TO Max - 1 DO p[i] := 0; am[i] := 0 END;
		FOR i := 0 TO n - 1 DO p[i] := m.d[i] END;
		IF p[n - 1] = 0 THEN RETURN B.ModExp(a, e, m) END;
		(* n0 = -p^-1 mod 2^32: итерация Ньютона, каждая удваивает число верных бит *)
		x := p[0];
		FOR i := 1 TO 5 DO x := x * (2 - p[0] * x) END;
		n0 := -x;
		(* R mod m: старт с 2^(bits-1) < m, затем удвоения до 2^(32n) *)
		bits := 32 * (n - 1) + BitLen(p[n - 1]);
		FOR i := 0 TO Max - 1 DO one[i] := 0 END;
		one[(bits - 1) DIV 32] := ORD({(bits - 1) MOD 32});
		doublings := 32 * n - (bits - 1);
		FOR i := 1 TO doublings DO Dbl(n, p, one) END;
		(* R^2 mod m = представление 2^(32n): квадраты и удвоения по битам 32n *)
		FOR i := 0 TO Max - 1 DO y[i] := one[i] END;
		ebits := 32 * n;
		top := 0; k := ebits;
		WHILE k > 1 DO INC(top); k := k DIV 2 END;   (* top = индекс старшего бита ebits *)
		Dbl(n, p, y);
		FOR j := top - 1 TO 0 BY -1 DO
			MontMul(n, n0, p, y, y, y);
			IF ODD(S.LSH(ebits, -j)) THEN Dbl(n, p, y) END
		END;
		FOR i := 0 TO Max - 1 DO r2[i] := y[i] END;
		(* a mod m в разрядах *)
		ar := a;
		IF a.neg OR (B.Cmp(a, m) >= 0) THEN ar := B.Mod(a, m) END;
		FOR i := 0 TO Max - 1 DO am[i] := 0 END;
		FOR i := 0 TO SHORT(ar.len) - 1 DO IF i < n THEN am[i] := ar.d[i] END END;
		MontMul(n, n0, p, am, r2, am);
		(* таблица a^0 .. a^15 в представлении Монтгомери *)
		NEW(tab, 16 * n);
		FOR i := 0 TO n - 1 DO tab[i] := one[i]; tab[n + i] := am[i]; acc[i] := am[i] END;
		FOR j := 2 TO 15 DO
			MontMul(n, n0, p, acc, am, acc);
			FOR i := 0 TO n - 1 DO tab[j * n + i] := acc[i] END
		END;
		(* окна по 4 бита от старшего; на каждом — выбор сканированием и умножение *)
		FOR i := 0 TO Max - 1 DO acc[i] := one[i] END;
		FOR k := SHORT(e.len) * 8 - 1 TO 0 BY -1 DO
			w := ORD(BITS(S.LSH(e.d[k DIV 8], -(4 * (k MOD 8)))) * BITS(15));
			FOR j := 1 TO 4 DO MontMul(n, n0, p, acc, acc, acc) END;
			FOR i := 0 TO n - 1 DO sel[i] := 0 END;
			FOR j := 0 TO 15 DO
				tmp := MaskEqSmall(j, w);
				FOR i := 0 TO n - 1 DO
					sel[i] := ORD(BITS(sel[i]) + (BITS(tab[j * n + i]) * BITS(tmp)))
				END
			END;
			MontMul(n, n0, p, acc, sel, acc)
		END;
		FOR i := 0 TO Max - 1 DO sel[i] := 0 END;
		sel[0] := 1;
		MontMul(n, n0, p, acc, sel, acc);
		FOR i := 0 TO n - 1 DO U.IntToBufferBE(acc[n - 1 - i], buf, 4 * i) END;
		B.AssignBin(res, buf, 0, 4 * n);
		RETURN res
	END ModExp;

END CryptoModExp.

MODULE CryptoSLHDSA;
(**
	SLH-DSA (FIPS 205): подпись на хешах без состояния, 12 наборов. Набор — число 0..11: 0 SHA2-128s, 1 SHAKE-128s,
	2 SHA2-128f, 3 SHAKE-128f, 4 SHA2-192s, 5 SHAKE-192s, 6 SHA2-192f, 7 SHAKE-192f, 8 SHA2-256s, 9 SHAKE-256s,
	10 SHA2-256f, 11 SHAKE-256f (чётные — SHA-2, нечётные — SHAKE).

	Секрет (sk_seed, sk_prf) входит только в хеши (PRF, PRFmsg); ветвления и индексы зависят от открытых данных: цифры
	WOTS+ и индексы FORS берутся из дайджеста сообщения, который входит в подпись через R, индексы листьев — из
	открытой части подписи. Секретные массивы после вызова затираются.

	Размеры в байтах (n = 16, 24, 32): открытый ключ 2n, секретный 4n (sk_seed, sk_prf, pk_seed, pk_root), подпись
	(1 + k (1 + a) + h + d len) n: 7856 (128s), 17088 (128f), 16224 (192s), 35664 (192f), 29792 (256s), 49856 (256f).

	Внутренние процедуры с явным opt_rand (SignInternal, KeyGenDet) — для векторов NIST ACVP; внешний интерфейс: Sign и
	Verify (чистая подпись с контекстом), SignHash и VerifyHash (HashSLH-DSA: вызывающий даёт DER-кодировку OID хеша и
	дайджест); боевые GenerateKey и SignRandom берут случайность из CryptoFortunaRng. opt_rand = pk_seed даёт
	детерминированную подпись. *)

	IMPORT Sponge := CryptoKeccakSponge, Hashes := CryptoHashes, SHA256 := CryptoSHA256, SHA512 := CryptoSHA512,
		Rng := CryptoFortunaRng, BIT := CryptoAosBIT;

	CONST
		RateSHAKE256 = 1088;
		WotsHash = 0; WotsPk = 1; TreeT = 2; ForsTree = 3; ForsRoots = 4; WotsPrf = 5; ForsPrf = 6;
		MaxN = 32; MaxLen = 67;

	TYPE
		Bytes = POINTER TO ARRAY OF SHORTCHAR;
		Node = ARRAY MaxN OF SHORTCHAR;
		Adrs = ARRAY 32 OF SHORTCHAR;

		Par = RECORD
			n, h, d, hp, a, k, m, len, pkSize, skSize, sigSize: INTEGER;
			shake: BOOLEAN
		END;

		Work = POINTER TO RECORD
			sp: Sponge.Instance;
			par: Par;
			h256, h512: Hashes.Hash;
			pkSeed, skSeed, skPrf, pkRoot: Node;
			blk: ARRAY 200 OF SHORTCHAR;
			wbuf: ARRAY MaxLen * MaxN OF SHORTCHAR;	(* цепочки WOTS+ перед T_l *)
			fbuf: ARRAY 40 * MaxN OF SHORTCHAR	(* корни деревьев FORS перед T_l *)
		END;

	VAR
		zeros: ARRAY 128 OF SHORTCHAR;

	(* ---------- параметры ---------- *)

	PROCEDURE Params (set: INTEGER; VAR p: Par): BOOLEAN;
	BEGIN
		IF (set < 0) OR (set > 11) THEN RETURN FALSE END;
		p.shake := ODD(set);
		CASE set DIV 2 OF
			0: p.n := 16; p.h := 63; p.d := 7; p.hp := 9; p.a := 12; p.k := 14; p.m := 30
		| 1: p.n := 16; p.h := 66; p.d := 22; p.hp := 3; p.a := 6; p.k := 33; p.m := 34
		| 2: p.n := 24; p.h := 63; p.d := 7; p.hp := 9; p.a := 14; p.k := 17; p.m := 39
		| 3: p.n := 24; p.h := 66; p.d := 22; p.hp := 3; p.a := 8; p.k := 33; p.m := 42
		| 4: p.n := 32; p.h := 64; p.d := 8; p.hp := 8; p.a := 14; p.k := 22; p.m := 47
		| 5: p.n := 32; p.h := 68; p.d := 17; p.hp := 4; p.a := 9; p.k := 35; p.m := 49
		END;
		p.len := 2 * p.n + 3;
		p.pkSize := 2 * p.n; p.skSize := 4 * p.n;
		p.sigSize := (1 + p.k * (1 + p.a) + p.h + p.d * p.len) * p.n;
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

	PROCEDURE NewWork (set: INTEGER): Work;
		VAR w: Work;
	BEGIN
		NEW(w);
		IF ~Params(set, w.par) THEN RETURN NIL END;
		NEW(w.sp); w.sp.Init();
		w.h256 := SHA256.NewHash(); w.h512 := SHA512.NewHash();
		RETURN w
	END NewWork;

	PROCEDURE Wipe (w: Work);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO MaxN - 1 DO w.skSeed[i] := 0X; w.skPrf[i] := 0X END;
		FOR i := 0 TO LEN(w.blk) - 1 DO w.blk[i] := 0X END;
		FOR i := 0 TO LEN(w.wbuf) - 1 DO w.wbuf[i] := 0X END
	END Wipe;

	(* ---------- ADRS ---------- *)

	PROCEDURE Put4 (VAR a: Adrs; ofs, v: INTEGER);
	BEGIN
		a[ofs] := SHORT(CHR(ASH(v, -24) MOD 256)); a[ofs + 1] := SHORT(CHR(ASH(v, -16) MOD 256));
		a[ofs + 2] := SHORT(CHR(ASH(v, -8) MOD 256)); a[ofs + 3] := SHORT(CHR(v MOD 256))
	END Put4;

	PROCEDURE Get4 (IN a: Adrs; ofs: INTEGER): INTEGER;
	BEGIN
		RETURN ((ORD(a[ofs]) * 256 + ORD(a[ofs + 1])) * 256 + ORD(a[ofs + 2])) * 256 + ORD(a[ofs + 3])
	END Get4;

	PROCEDURE SetLayer (VAR a: Adrs; v: INTEGER); BEGIN Put4(a, 0, v) END SetLayer;

	PROCEDURE SetType (VAR a: Adrs; t: INTEGER);
		VAR i: INTEGER;
	BEGIN
		Put4(a, 16, t);
		FOR i := 20 TO 31 DO a[i] := 0X END
	END SetType;

	PROCEDURE SetKp (VAR a: Adrs; v: INTEGER); BEGIN Put4(a, 20, v) END SetKp;
	PROCEDURE SetChain (VAR a: Adrs; v: INTEGER); BEGIN Put4(a, 24, v) END SetChain;
	PROCEDURE SetHash (VAR a: Adrs; v: INTEGER); BEGIN Put4(a, 28, v) END SetHash;
	PROCEDURE GetKp (IN a: Adrs): INTEGER; BEGIN RETURN Get4(a, 20) END GetKp;
	PROCEDURE GetIndex (IN a: Adrs): INTEGER; BEGIN RETURN Get4(a, 28) END GetIndex;

	PROCEDURE TreeLow (IN a: Adrs; bits: INTEGER): INTEGER;
		(* младшие bits (<= 16) бит адреса дерева (байты 4..15, старший первым) *)
	BEGIN
		RETURN (ORD(a[14]) * 256 + ORD(a[15])) MOD ASH(1, bits)
	END TreeLow;

	PROCEDURE TreeShift (VAR a: Adrs; bits: INTEGER);
		(* адрес дерева >>= bits *)
		VAR i, carry, v: INTEGER;
	BEGIN
		IF bits > 8 THEN TreeShift(a, 8); TreeShift(a, bits - 8); RETURN END;
		carry := 0;
		FOR i := 4 TO 15 DO
			v := ORD(a[i]);
			a[i] := SHORT(CHR(ASH(v, -bits) + carry));
			carry := ASH(v MOD ASH(1, bits), 8 - bits)
		END
	END TreeShift;

	(* ---------- хеши ---------- *)

	PROCEDURE Thash (w: Work; IN a: Adrs; IN m: ARRAY OF SHORTCHAR; mofs, mlen: INTEGER; wide: BOOLEAN;
			VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		(* F, H, T_l, PRF; wide — SHA-512 вместо SHA-256 (H и T_l при n > 16); для SHAKE безразлично *)
		VAR c: Adrs; i, n, pad: INTEGER; h: Hashes.Hash;
	BEGIN
		n := w.par.n;
		IF w.par.shake THEN
			w.sp.Initialize(RateSHAKE256, 1600 - RateSHAKE256);
			w.sp.Absorb(w.pkSeed, 0, n); w.sp.Absorb(a, 0, 32); w.sp.Absorb(m, mofs, mlen);
			w.sp.AbsorbLastFewBits(1FX);
			w.sp.Squeeze(out, oofs, n)
		ELSE
			(* сжатый ADRS: слой (1 байт), адрес дерева (8), тип (1), три слова (12) *)
			c[0] := a[3];
			FOR i := 0 TO 7 DO c[1 + i] := a[8 + i] END;
			c[9] := a[19];
			FOR i := 0 TO 11 DO c[10 + i] := a[20 + i] END;
			IF wide THEN h := w.h512; pad := 128 - n ELSE h := w.h256; pad := 64 - n END;
			h.Initialize;
			h.Update(w.pkSeed, 0, n); h.Update(zeros, 0, pad); h.Update(c, 0, 22); h.Update(m, mofs, mlen);
			h.GetHash(w.blk, 0);
			FOR i := 0 TO n - 1 DO out[oofs + i] := w.blk[i] END
		END
	END Thash;

	PROCEDURE F (w: Work; IN a: Adrs; IN m: ARRAY OF SHORTCHAR; mofs: INTEGER; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
	BEGIN
		Thash(w, a, m, mofs, w.par.n, FALSE, out, oofs)
	END F;

	PROCEDURE H2 (w: Work; IN a: Adrs; IN m: ARRAY OF SHORTCHAR; mofs: INTEGER; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
	BEGIN
		Thash(w, a, m, mofs, 2 * w.par.n, w.par.n > 16, out, oofs)
	END H2;

	PROCEDURE Tl (w: Work; IN a: Adrs; IN m: ARRAY OF SHORTCHAR; mofs, mlen: INTEGER; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
	BEGIN
		Thash(w, a, m, mofs, mlen, w.par.n > 16, out, oofs)
	END Tl;

	PROCEDURE Prf (w: Work; IN a: Adrs; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
	BEGIN
		Thash(w, a, w.skSeed, 0, w.par.n, FALSE, out, oofs)
	END Prf;

	PROCEDURE Hmac (h: Hashes.Hash; block, hl: INTEGER; IN key: ARRAY OF SHORTCHAR; klen: INTEGER;
			IN opt: ARRAY OF SHORTCHAR; olen: INTEGER; IN m: ARRAY OF SHORTCHAR; mlen: INTEGER;
			VAR out: ARRAY OF SHORTCHAR);
		(* HMAC(key, opt || m) на хеше h с блоком block; ключ не длиннее блока *)
		VAR pad: ARRAY 128 OF SHORTCHAR; inner: ARRAY 64 OF SHORTCHAR; i: INTEGER;
	BEGIN
		FOR i := 0 TO block - 1 DO
			IF i < klen THEN pad[i] := BIT.CXOR(key[i], 36X) ELSE pad[i] := 36X END
		END;
		h.Initialize; h.Update(pad, 0, block); h.Update(opt, 0, olen); h.Update(m, 0, mlen); h.GetHash(inner, 0);
		FOR i := 0 TO block - 1 DO
			IF i < klen THEN pad[i] := BIT.CXOR(key[i], 5CX) ELSE pad[i] := 5CX END
		END;
		h.Initialize; h.Update(pad, 0, block); h.Update(inner, 0, hl); h.GetHash(out, 0);
		FOR i := 0 TO 127 DO pad[i] := 0X END
	END Hmac;

	PROCEDURE PrfMsg (w: Work; IN opt: ARRAY OF SHORTCHAR; IN m: ARRAY OF SHORTCHAR; mlen: INTEGER;
			VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		VAR n, i: INTEGER; t: ARRAY 64 OF SHORTCHAR;
	BEGIN
		n := w.par.n;
		IF w.par.shake THEN
			w.sp.Initialize(RateSHAKE256, 1600 - RateSHAKE256);
			w.sp.Absorb(w.skPrf, 0, n); w.sp.Absorb(opt, 0, n); w.sp.Absorb(m, 0, mlen);
			w.sp.AbsorbLastFewBits(1FX);
			w.sp.Squeeze(out, oofs, n)
		ELSIF n = 16 THEN
			Hmac(w.h256, 64, 32, w.skPrf, n, opt, n, m, mlen, t);
			FOR i := 0 TO n - 1 DO out[oofs + i] := t[i] END
		ELSE
			Hmac(w.h512, 128, 64, w.skPrf, n, opt, n, m, mlen, t);
			FOR i := 0 TO n - 1 DO out[oofs + i] := t[i] END
		END;
		FOR i := 0 TO 63 DO t[i] := 0X END
	END PrfMsg;

	PROCEDURE HMsg (w: Work; IN r: ARRAY OF SHORTCHAR; rofs: INTEGER; IN m: ARRAY OF SHORTCHAR; mlen: INTEGER;
			VAR out: ARRAY OF SHORTCHAR);
		(* H_msg: m_bytes байт из R || pk_seed || pk_root || m (SHAKE256 либо MGF1 на SHA-256 или SHA-512) *)
		VAR n, hl, i, c, o, l: INTEGER; h: Hashes.Hash; sb: ARRAY 140 OF SHORTCHAR; ctr: ARRAY 4 OF SHORTCHAR;
	BEGIN
		n := w.par.n;
		IF w.par.shake THEN
			w.sp.Initialize(RateSHAKE256, 1600 - RateSHAKE256);
			w.sp.Absorb(r, rofs, n); w.sp.Absorb(w.pkSeed, 0, n); w.sp.Absorb(w.pkRoot, 0, n); w.sp.Absorb(m, 0, mlen);
			w.sp.AbsorbLastFewBits(1FX);
			w.sp.Squeeze(out, 0, w.par.m)
		ELSE
			IF n = 16 THEN h := w.h256; hl := 32 ELSE h := w.h512; hl := 64 END;
			h.Initialize;
			h.Update(r, rofs, n); h.Update(w.pkSeed, 0, n); h.Update(w.pkRoot, 0, n); h.Update(m, 0, mlen);
			h.GetHash(w.blk, 0);
			FOR i := 0 TO n - 1 DO sb[i] := r[rofs + i]; sb[n + i] := w.pkSeed[i] END;
			FOR i := 0 TO hl - 1 DO sb[2 * n + i] := w.blk[i] END;
			l := 2 * n + hl; o := 0; c := 0;
			WHILE o < w.par.m DO
				ctr[0] := 0X; ctr[1] := 0X; ctr[2] := SHORT(CHR(c DIV 256)); ctr[3] := SHORT(CHR(c MOD 256));
				h.Initialize; h.Update(sb, 0, l); h.Update(ctr, 0, 4); h.GetHash(w.blk, 0);
				i := 0;
				WHILE (i < hl) & (o < w.par.m) DO out[o] := w.blk[i]; INC(o); INC(i) END;
				INC(c)
			END
		END
	END HMsg;

	(* ---------- WOTS+ ---------- *)

	PROCEDURE Chain (w: Work; IN x: ARRAY OF SHORTCHAR; xofs, i, s: INTEGER; VAR adrs: Adrs;
			VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		VAR j, q, n: INTEGER; t1, t2: Node;
	BEGIN
		n := w.par.n;
		FOR q := 0 TO n - 1 DO t1[q] := x[xofs + q] END;
		FOR j := i TO i + s - 1 DO
			SetHash(adrs, j); F(w, adrs, t1, 0, t2, 0); t1 := t2
		END;
		FOR q := 0 TO n - 1 DO out[oofs + q] := t1[q] END
	END Chain;

	PROCEDURE Digits (n: INTEGER; IN m: ARRAY OF SHORTCHAR; mofs: INTEGER; VAR d: ARRAY OF INTEGER);
		(* base_2^4 от сообщения и контрольной суммы *)
		VAR i, cs: INTEGER;
	BEGIN
		cs := 0;
		FOR i := 0 TO n - 1 DO
			d[2 * i] := ORD(m[mofs + i]) DIV 16; d[2 * i + 1] := ORD(m[mofs + i]) MOD 16;
			cs := cs + 30 - d[2 * i] - d[2 * i + 1]
		END;
		d[2 * n] := (cs DIV 256) MOD 16; d[2 * n + 1] := (cs DIV 16) MOD 16; d[2 * n + 2] := cs MOD 16
	END Digits;

	PROCEDURE WotsPkGen (w: Work; VAR adrs: Adrs; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		VAR i: INTEGER; skadrs, pkadrs: Adrs; sk: Node;
	BEGIN
		skadrs := adrs; SetType(skadrs, WotsPrf); SetKp(skadrs, GetKp(adrs));
		FOR i := 0 TO w.par.len - 1 DO
			SetChain(skadrs, i); Prf(w, skadrs, sk, 0);
			SetChain(adrs, i); Chain(w, sk, 0, 0, 15, adrs, w.wbuf, i * w.par.n)
		END;
		pkadrs := adrs; SetType(pkadrs, WotsPk); SetKp(pkadrs, GetKp(adrs));
		Tl(w, pkadrs, w.wbuf, 0, w.par.len * w.par.n, out, oofs);
		FOR i := 0 TO MaxN - 1 DO sk[i] := 0X END
	END WotsPkGen;

	PROCEDURE WotsSign (w: Work; IN m: ARRAY OF SHORTCHAR; mofs: INTEGER; VAR adrs: Adrs;
			VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		VAR i: INTEGER; skadrs: Adrs; sk: Node; d: ARRAY MaxLen OF INTEGER;
	BEGIN
		Digits(w.par.n, m, mofs, d);
		skadrs := adrs; SetType(skadrs, WotsPrf); SetKp(skadrs, GetKp(adrs));
		FOR i := 0 TO w.par.len - 1 DO
			SetChain(skadrs, i); Prf(w, skadrs, sk, 0);
			SetChain(adrs, i); Chain(w, sk, 0, 0, d[i], adrs, out, oofs + i * w.par.n)
		END;
		FOR i := 0 TO MaxN - 1 DO sk[i] := 0X END
	END WotsSign;

	PROCEDURE WotsPkFromSig (w: Work; IN sig: ARRAY OF SHORTCHAR; sofs: INTEGER; IN m: ARRAY OF SHORTCHAR; mofs: INTEGER;
			VAR adrs: Adrs; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		VAR i: INTEGER; pkadrs: Adrs; d: ARRAY MaxLen OF INTEGER;
	BEGIN
		Digits(w.par.n, m, mofs, d);
		FOR i := 0 TO w.par.len - 1 DO
			SetChain(adrs, i); Chain(w, sig, sofs + i * w.par.n, d[i], 15 - d[i], adrs, w.wbuf, i * w.par.n)
		END;
		pkadrs := adrs; SetType(pkadrs, WotsPk); SetKp(pkadrs, GetKp(adrs));
		Tl(w, pkadrs, w.wbuf, 0, w.par.len * w.par.n, out, oofs)
	END WotsPkFromSig;

	(* ---------- XMSS и гипердерево ---------- *)

	PROCEDURE XmssNode (w: Work; i, z: INTEGER; VAR adrs: Adrs; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		VAR lr: ARRAY 2 * MaxN OF SHORTCHAR;
	BEGIN
		IF z = 0 THEN
			SetType(adrs, WotsHash); SetKp(adrs, i); WotsPkGen(w, adrs, out, oofs)
		ELSE
			XmssNode(w, 2 * i, z - 1, adrs, lr, 0); XmssNode(w, 2 * i + 1, z - 1, adrs, lr, w.par.n);
			SetType(adrs, TreeT); Put4(adrs, 24, z); SetHash(adrs, i);
			H2(w, adrs, lr, 0, out, oofs)
		END
	END XmssNode;

	PROCEDURE Sibling (idx, j: INTEGER): INTEGER;
		(* номер брата узла на высоте j: (idx >> j) xor 1 *)
		VAR k: INTEGER;
	BEGIN
		k := idx DIV ASH(1, j);
		IF ODD(k) THEN RETURN k - 1 END;
		RETURN k + 1
	END Sibling;

	PROCEDURE XmssSign (w: Work; IN m: ARRAY OF SHORTCHAR; mofs, idx: INTEGER; VAR adrs: Adrs;
			VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		VAR j: INTEGER;
	BEGIN
		FOR j := 0 TO w.par.hp - 1 DO
			XmssNode(w, Sibling(idx, j), j, adrs, out, oofs + w.par.len * w.par.n + j * w.par.n)
		END;
		SetType(adrs, WotsHash); SetKp(adrs, idx);
		WotsSign(w, m, mofs, adrs, out, oofs)
	END XmssSign;

	PROCEDURE ClimbStep (w: Work; ind: INTEGER; VAR adrs: Adrs; VAR node: Node; IN auth: ARRAY OF SHORTCHAR; aofs: INTEGER);
		(* один шаг подъёма: ind — младший бит номера на этой высоте (чётный: узел слева); высота уже в adrs *)
		VAR lr: ARRAY 2 * MaxN OF SHORTCHAR; q, n: INTEGER;
	BEGIN
		n := w.par.n;
		IF ~ODD(ind) THEN
			SetHash(adrs, GetIndex(adrs) DIV 2);
			FOR q := 0 TO n - 1 DO lr[q] := node[q]; lr[n + q] := auth[aofs + q] END
		ELSE
			SetHash(adrs, (GetIndex(adrs) - 1) DIV 2);
			FOR q := 0 TO n - 1 DO lr[q] := auth[aofs + q]; lr[n + q] := node[q] END
		END;
		H2(w, adrs, lr, 0, node, 0)
	END ClimbStep;

	PROCEDURE XmssPkFromSig (w: Work; idx: INTEGER; IN sig: ARRAY OF SHORTCHAR; sofs: INTEGER;
			IN m: ARRAY OF SHORTCHAR; mofs: INTEGER; VAR adrs: Adrs; VAR node: Node);
		VAR k: INTEGER;
	BEGIN
		SetType(adrs, WotsHash); SetKp(adrs, idx);
		WotsPkFromSig(w, sig, sofs, m, mofs, adrs, node, 0);
		SetType(adrs, TreeT); SetHash(adrs, idx);
		FOR k := 0 TO w.par.hp - 1 DO
			Put4(adrs, 24, k + 1);
			ClimbStep(w, idx DIV ASH(1, k), adrs, node, sig, sofs + w.par.len * w.par.n + k * w.par.n)
		END
	END XmssPkFromSig;

	PROCEDURE HtSign (w: Work; IN m: Node; IN ta: Adrs; idxLeaf: INTEGER; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		(* ta — адрес с деревом самого нижнего слоя, остальное нули *)
		VAR j, l, leaf: INTEGER; adrs: Adrs; root, root2: Node;
	BEGIN
		l := (w.par.hp + w.par.len) * w.par.n; leaf := idxLeaf;
		adrs := ta;
		XmssSign(w, m, 0, leaf, adrs, out, oofs);
		XmssPkFromSig(w, leaf, out, oofs, m, 0, adrs, root);
		FOR j := 1 TO w.par.d - 1 DO
			leaf := TreeLow(adrs, w.par.hp); TreeShift(adrs, w.par.hp); SetLayer(adrs, j);
			XmssSign(w, root, 0, leaf, adrs, out, oofs + j * l);
			IF j < w.par.d - 1 THEN
				XmssPkFromSig(w, leaf, out, oofs + j * l, root, 0, adrs, root2); root := root2
			END
		END
	END HtSign;

	(* ---------- FORS ---------- *)

	PROCEDURE ForsIdx (IN md: ARRAY OF SHORTCHAR; a, i: INTEGER): INTEGER;
		(* i-я группа из a бит (старший бит первым) *)
		VAR j, pos, v: INTEGER;
	BEGIN
		pos := i * a; v := 0;
		FOR j := 0 TO a - 1 DO
			v := v * 2 + (ORD(md[(pos + j) DIV 8]) DIV ASH(1, 7 - (pos + j) MOD 8)) MOD 2
		END;
		RETURN v
	END ForsIdx;

	PROCEDURE ForsNode (w: Work; i, z: INTEGER; VAR adrs: Adrs; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		VAR lr: ARRAY 2 * MaxN OF SHORTCHAR; skadrs: Adrs; sk: Node;
	BEGIN
		IF z = 0 THEN
			skadrs := adrs; SetType(skadrs, ForsPrf); SetKp(skadrs, GetKp(adrs)); SetHash(skadrs, i);
			Prf(w, skadrs, sk, 0);
			Put4(adrs, 24, 0); SetHash(adrs, i);
			F(w, adrs, sk, 0, out, oofs)
		ELSE
			ForsNode(w, 2 * i, z - 1, adrs, lr, 0); ForsNode(w, 2 * i + 1, z - 1, adrs, lr, w.par.n);
			Put4(adrs, 24, z); SetHash(adrs, i);
			H2(w, adrs, lr, 0, out, oofs)
		END
	END ForsNode;

	PROCEDURE ForsSign (w: Work; IN md: ARRAY OF SHORTCHAR; VAR adrs: Adrs; VAR out: ARRAY OF SHORTCHAR; oofs: INTEGER);
		VAR i, j, o, ind, n, a: INTEGER; skadrs: Adrs;
	BEGIN
		n := w.par.n; a := w.par.a; o := oofs;
		FOR i := 0 TO w.par.k - 1 DO
			ind := ForsIdx(md, a, i);
			skadrs := adrs; SetType(skadrs, ForsPrf); SetKp(skadrs, GetKp(adrs)); SetHash(skadrs, i * ASH(1, a) + ind);
			Prf(w, skadrs, out, o); INC(o, n);
			FOR j := 0 TO a - 1 DO
				ForsNode(w, i * ASH(1, a - j) + Sibling(ind, j), j, adrs, out, o); INC(o, n)
			END
		END
	END ForsSign;

	PROCEDURE ForsPkFromSig (w: Work; IN sig: ARRAY OF SHORTCHAR; sofs: INTEGER; IN md: ARRAY OF SHORTCHAR;
			VAR adrs: Adrs; VAR out: Node);
		VAR i, j, o, ind, n, a: INTEGER; pkadrs: Adrs; node: Node;
	BEGIN
		n := w.par.n; a := w.par.a; o := sofs;
		FOR i := 0 TO w.par.k - 1 DO
			ind := ForsIdx(md, a, i);
			Put4(adrs, 24, 0); SetHash(adrs, i * ASH(1, a) + ind);
			F(w, adrs, sig, o, node, 0); INC(o, n);
			FOR j := 0 TO a - 1 DO
				Put4(adrs, 24, j + 1);
				ClimbStep(w, ind DIV ASH(1, j), adrs, node, sig, o + j * n)
			END;
			INC(o, a * n);
			FOR j := 0 TO n - 1 DO w.fbuf[i * n + j] := node[j] END
		END;
		pkadrs := adrs; SetType(pkadrs, ForsRoots); SetKp(pkadrs, GetKp(adrs));
		Tl(w, pkadrs, w.fbuf, 0, w.par.k * n, out, 0)
	END ForsPkFromSig;

	(* ---------- ключи ---------- *)

	PROCEDURE KeyGenW (w: Work; VAR pk, sk: ARRAY OF SHORTCHAR);
		VAR n, i: INTEGER; adrs: Adrs;
	BEGIN
		n := w.par.n;
		FOR i := 0 TO 31 DO adrs[i] := 0X END;
		SetLayer(adrs, w.par.d - 1);
		XmssNode(w, 0, w.par.hp, adrs, w.pkRoot, 0);
		FOR i := 0 TO n - 1 DO
			sk[i] := w.skSeed[i]; sk[n + i] := w.skPrf[i]; sk[2 * n + i] := w.pkSeed[i]; sk[3 * n + i] := w.pkRoot[i];
			pk[i] := w.pkSeed[i]; pk[n + i] := w.pkRoot[i]
		END
	END KeyGenW;

	PROCEDURE KeyGenDet* (set: INTEGER; IN skSeed, skPrf, pkSeed: ARRAY OF SHORTCHAR; VAR pk, sk: ARRAY OF SHORTCHAR): BOOLEAN;
		(* три затравки по n байт *)
		VAR w: Work; i: INTEGER;
	BEGIN
		w := NewWork(set);
		IF w = NIL THEN RETURN FALSE END;
		IF (LEN(skSeed) < w.par.n) OR (LEN(skPrf) < w.par.n) OR (LEN(pkSeed) < w.par.n)
				OR (LEN(pk) < w.par.pkSize) OR (LEN(sk) < w.par.skSize) THEN RETURN FALSE END;
		FOR i := 0 TO w.par.n - 1 DO w.skSeed[i] := skSeed[i]; w.skPrf[i] := skPrf[i]; w.pkSeed[i] := pkSeed[i] END;
		KeyGenW(w, pk, sk);
		Wipe(w);
		RETURN TRUE
	END KeyGenDet;

	PROCEDURE GenerateKey* (set: INTEGER; VAR pk, sk: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR r: ARRAY 96 OF SHORTCHAR; a, b, c: ARRAY MaxN OF SHORTCHAR; i, n: INTEGER; ok: BOOLEAN;
	BEGIN
		n := PkSize(set) DIV 2;
		IF n = 0 THEN RETURN FALSE END;
		Rng.Generate(r, 0, 3 * n);
		FOR i := 0 TO n - 1 DO a[i] := r[i]; b[i] := r[n + i]; c[i] := r[2 * n + i] END;
		ok := KeyGenDet(set, a, b, c, pk, sk);
		FOR i := 0 TO 95 DO r[i] := 0X END;
		FOR i := 0 TO MaxN - 1 DO a[i] := 0X; b[i] := 0X; c[i] := 0X END;
		RETURN ok
	END GenerateKey;

	(* ---------- подпись ---------- *)

	PROCEDURE Split (w: Work; IN dg: ARRAY OF SHORTCHAR; VAR ta: Adrs; VAR leaf: INTEGER);
		(* md = dg[0..a); дерево и лист из следующих байт; ta — адрес с деревом *)
		VAR a, b, c, i, r, tbits: INTEGER;
	BEGIN
		a := (w.par.k * w.par.a + 7) DIV 8; tbits := w.par.h - w.par.hp;
		b := (tbits + 7) DIV 8; c := (w.par.hp + 7) DIV 8;
		FOR i := 0 TO 31 DO ta[i] := 0X END;
		FOR i := 0 TO b - 1 DO ta[16 - b + i] := dg[a + i] END;
		r := tbits - 8 * (b - 1);
		ta[16 - b] := SHORT(CHR(ORD(ta[16 - b]) MOD ASH(1, r)));
		leaf := 0;
		FOR i := 0 TO c - 1 DO leaf := leaf * 256 + ORD(dg[a + b + i]) END;
		leaf := leaf MOD ASH(1, w.par.hp)
	END Split;

	PROCEDURE SignInternal* (set: INTEGER; IN sk, mp: ARRAY OF SHORTCHAR; mplen: INTEGER; IN opt: ARRAY OF SHORTCHAR;
			VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		(* sk, mp = M', opt = opt_rand (n байт); результат — подпись SigSize байт *)
		VAR w: Work; n, i, leaf, fo: INTEGER; ta, adrs: Adrs; dg: ARRAY 64 OF SHORTCHAR; pkf: Node;
	BEGIN
		w := NewWork(set);
		IF w = NIL THEN RETURN FALSE END;
		n := w.par.n;
		IF (LEN(sk) < w.par.skSize) OR (LEN(opt) < n) OR (LEN(sig) < w.par.sigSize) OR (LEN(mp) < mplen) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO
			w.skSeed[i] := sk[i]; w.skPrf[i] := sk[n + i]; w.pkSeed[i] := sk[2 * n + i]; w.pkRoot[i] := sk[3 * n + i]
		END;
		PrfMsg(w, opt, mp, mplen, sig, 0);
		HMsg(w, sig, 0, mp, mplen, dg);
		Split(w, dg, ta, leaf);
		adrs := ta; SetType(adrs, ForsTree); SetKp(adrs, leaf);
		fo := n;
		ForsSign(w, dg, adrs, sig, fo);
		ForsPkFromSig(w, sig, fo, dg, adrs, pkf);
		HtSign(w, pkf, ta, leaf, sig, fo + w.par.k * (1 + w.par.a) * n);
		Wipe(w);
		RETURN TRUE
	END SignInternal;

	PROCEDURE VerifyInternal* (set: INTEGER; IN pk, mp: ARRAY OF SHORTCHAR; mplen: INTEGER; IN sig: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR w: Work; n, i, leaf, j, fo, ho, l, lf: INTEGER; ta, adrs: Adrs; dg: ARRAY 64 OF SHORTCHAR; node, nx: Node; ok: BOOLEAN;
	BEGIN
		w := NewWork(set);
		IF w = NIL THEN RETURN FALSE END;
		n := w.par.n;
		IF (LEN(pk) < w.par.pkSize) OR (LEN(sig) # w.par.sigSize) OR (LEN(mp) < mplen) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO w.pkSeed[i] := pk[i]; w.pkRoot[i] := pk[n + i] END;
		HMsg(w, sig, 0, mp, mplen, dg);
		Split(w, dg, ta, leaf);
		adrs := ta; SetType(adrs, ForsTree); SetKp(adrs, leaf);
		fo := n;
		ForsPkFromSig(w, sig, fo, dg, adrs, node);
		ho := fo + w.par.k * (1 + w.par.a) * n;
		l := (w.par.hp + w.par.len) * n;
		adrs := ta;
		XmssPkFromSig(w, leaf, sig, ho, node, 0, adrs, nx); node := nx;
		FOR j := 1 TO w.par.d - 1 DO
			lf := TreeLow(adrs, w.par.hp); TreeShift(adrs, w.par.hp); SetLayer(adrs, j);
			XmssPkFromSig(w, lf, sig, ho + j * l, node, 0, adrs, nx); node := nx
		END;
		i := 0;
		WHILE (i < n) & (node[i] = w.pkRoot[i]) DO INC(i) END;
		ok := i = n;
		RETURN ok
	END VerifyInternal;

	PROCEDURE Build (flag: INTEGER; IN ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN a: ARRAY OF SHORTCHAR; alen: INTEGER;
			IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER): Bytes;
		(* M' = flag || clen || ctx || a || msg; nil при контексте длиннее 255 байт *)
		VAR b: Bytes; i, o: INTEGER;
	BEGIN
		IF (clen < 0) OR (clen > 255) OR (LEN(ctx) < clen) OR (LEN(a) < alen) OR (LEN(msg) < mlen) THEN RETURN NIL END;
		NEW(b, 2 + clen + alen + mlen);
		b[0] := SHORT(CHR(flag)); b[1] := SHORT(CHR(clen)); o := 2;
		FOR i := 0 TO clen - 1 DO b[o] := ctx[i]; INC(o) END;
		FOR i := 0 TO alen - 1 DO b[o] := a[i]; INC(o) END;
		FOR i := 0 TO mlen - 1 DO b[o] := msg[i]; INC(o) END;
		RETURN b
	END Build;

	PROCEDURE Sign* (set: INTEGER; IN sk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			IN opt: ARRAY OF SHORTCHAR; VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		(* чистая подпись SLH-DSA с контекстом ctx (до 255 байт) *)
		VAR b: Bytes;
	BEGIN
		b := Build(0, ctx, clen, ctx, 0, msg, mlen);
		IF b = NIL THEN RETURN FALSE END;
		RETURN SignInternal(set, sk, b^, LEN(b^), opt, sig)
	END Sign;

	PROCEDURE SignHash* (set: INTEGER; IN sk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN oid: ARRAY OF SHORTCHAR; olen: INTEGER;
			IN ph: ARRAY OF SHORTCHAR; plen: INTEGER; IN opt: ARRAY OF SHORTCHAR; VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		(* HashSLH-DSA: oid — DER-кодировка OID хеша с тегом и длиной, ph — дайджест сообщения *)
		VAR b: Bytes;
	BEGIN
		b := Build(1, ctx, clen, oid, olen, ph, plen);
		IF b = NIL THEN RETURN FALSE END;
		RETURN SignInternal(set, sk, b^, LEN(b^), opt, sig)
	END SignHash;

	PROCEDURE SignRandom* (set: INTEGER; IN sk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			VAR sig: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR r: ARRAY MaxN OF SHORTCHAR; i: INTEGER; ok: BOOLEAN;
	BEGIN
		Rng.Generate(r, 0, MaxN);
		ok := Sign(set, sk, ctx, clen, msg, mlen, r, sig);
		FOR i := 0 TO MaxN - 1 DO r[i] := 0X END;
		RETURN ok
	END SignRandom;

	PROCEDURE Verify* (set: INTEGER; IN pk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			IN sig: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR b: Bytes;
	BEGIN
		b := Build(0, ctx, clen, ctx, 0, msg, mlen);
		IF b = NIL THEN RETURN FALSE END;
		RETURN VerifyInternal(set, pk, b^, LEN(b^), sig)
	END Verify;

	PROCEDURE VerifyHash* (set: INTEGER; IN pk, ctx: ARRAY OF SHORTCHAR; clen: INTEGER; IN oid: ARRAY OF SHORTCHAR; olen: INTEGER;
			IN ph: ARRAY OF SHORTCHAR; plen: INTEGER; IN sig: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR b: Bytes;
	BEGIN
		b := Build(1, ctx, clen, oid, olen, ph, plen);
		IF b = NIL THEN RETURN FALSE END;
		RETURN VerifyInternal(set, pk, b^, LEN(b^), sig)
	END VerifyHash;

	PROCEDURE InitTables;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 127 DO zeros[i] := 0X END
	END InitTables;

BEGIN
	InitTables
END CryptoSLHDSA.

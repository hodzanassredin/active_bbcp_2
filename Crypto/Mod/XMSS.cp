MODULE CryptoXMSS;
(**
	XMSS и XMSS^MT (RFC 8391, NIST SP 800-208): проверка и подпись на хешах с состоянием, SHA2-256, n = 32, w = 16.

	Наборы: XMSS h = 10, 16, 20 (OID 1..3) и XMSS^MT 20/2, 20/4, 40/2, 40/4, 40/8, 60/3, 60/6, 60/12 (OID 1..8).
	У XMSS и XMSS^MT свои реестры OID с пересекающимися значениями (OID 1 — это и XMSS_SHA2_10_256, и
	XMSSMT_SHA2_20/2_256), поэтому набор задаётся явно (`Xmss10`, `XmssMt20_2`, …), а OID в открытом ключе
	проверяется на соответствие набору: подмена набора не проходит.

	Форматы по RFC 8391: открытый ключ — OID (4), корень (32), PK_SEED (32) = 68 байт; подпись XMSS — индекс (4),
	r (32), подпись WOTS+ (67·32) и путь аутентификации (h·32); подпись XMSS^MT — индекс (ceil(h/8) байт), r (32)
	и d сокращённых подписей, начиная с нижнего слоя (слой 0) и заканчивая верхним (слой d−1).

	Подпись — `Signer` поверх хранилища состояния `CryptoSigState`. Индекс листа читается из хранилища при каждом
	`Sign`, увеличивается и записывается туда ДО вычисления подписи: подпись, не дошедшая до получателя, лист не
	возвращает. Состояние создаётся один раз (`InitState`) и только вперёд (`Reserve`, `SkipTo`): потерянное,
	испорченное или чужое состояние означает отказ подписывать, а не подпись с нуля. r подписи выводится
	детерминированно: r = PRF(SK_PRF, toByte(idx, 32)) (Алгоритм 12 RFC 8391).

	Закрытый ключ (свой формат, в RFC не определён): набор (4), SK_SEED (32), SK_PRF (32), PK_SEED (32), корень (32).
	Элементы закрытых ключей WOTS+ выводятся из SK_SEED и PK_SEED по методу текущей эталонной реализации и
	NIST SP 800-208: prf_keygen = SHA256(toByte(4, 32) || SK_SEED || PK_SEED || ADRS).

	Всё открытое: ветвления и размеры зависят только от набора, открытого ключа, сообщения и подписи. *)

	IMPORT Hashes := CryptoHashes, SHA256 := CryptoSHA256, BIT := CryptoAosBIT, Cnsa := CryptoCnsa,
		SigState := CryptoSigState, OsRandom := CryptoOsRandom;

	CONST
		N = 32; W = 16; Len1 = 64; Len2 = 3; Len = 67;
		PubLen* = 68;
		PrivLen* = 132;
		MaxSig* = 28000;
		MaxTh = 25;
		Xmss10* = 1; Xmss16* = 2; Xmss20* = 3;
		XmssMt20_2* = 11; XmssMt20_4* = 12; XmssMt40_2* = 13; XmssMt40_4* = 14; XmssMt40_8* = 15;
		XmssMt60_3* = 16; XmssMt60_6* = 17; XmssMt60_12* = 18;
		Ok* = 0; BadSet* = 1; BadKey* = 2; BadState* = 3; StateFailed* = 4; Exhausted* = 5; BadArg* = 6; StateExists* = 7;

	TYPE
		Idx = ARRAY 8 OF SHORTCHAR;	(* 64-битный индекс, старший байт первым *)
		Work = POINTER TO RECORD
			h: Hashes.Hash;
			b: ARRAY 160 OF SHORTCHAR;
			dig: ARRAY Len OF SHORTCHAR;
			pk: ARRAY Len * N OF SHORTCHAR;
			cur: ARRAY N OF SHORTCHAR;
			node: ARRAY N OF SHORTCHAR;
			tmpL: ARRAY N OF SHORTCHAR;
			tmpR: ARRAY N OF SHORTCHAR;
			stackV: ARRAY (MaxTh + 1) * N OF SHORTCHAR;
			stackH: ARRAY MaxTh + 1 OF INTEGER;
			stackS: ARRAY MaxTh + 1 OF INTEGER
		END;
		Signer* = POINTER TO RECORD
			wk: Work;
			set, oid, hgt, d, th, ib, sigLen: INTEGER;
			skSeed, skPrf, pkSeed, root: ARRAY N OF SHORTCHAR;
			tag: ARRAY N OF SHORTCHAR;
			store: SigState.Store
		END;

	PROCEDURE Put32 (VAR b: ARRAY OF SHORTCHAR; ofs, v: INTEGER);
	BEGIN
		b[ofs] := SHORT(CHR(ASH(v, -24) MOD 256)); b[ofs + 1] := SHORT(CHR(ASH(v, -16) MOD 256));
		b[ofs + 2] := SHORT(CHR(ASH(v, -8) MOD 256)); b[ofs + 3] := SHORT(CHR(v MOD 256))
	END Put32;

	PROCEDURE Rd32 (IN b: ARRAY OF SHORTCHAR; ofs: INTEGER): INTEGER;
	BEGIN
		IF ORD(b[ofs]) >= 128 THEN RETURN -1 END;
		RETURN ((ORD(b[ofs]) * 256 + ORD(b[ofs + 1])) * 256 + ORD(b[ofs + 2])) * 256 + ORD(b[ofs + 3])
	END Rd32;

	PROCEDURE Params* (setId: INTEGER; VAR oid, hgt, d, th, ib, sigLen: INTEGER): BOOLEAN;
		(* параметры набора: OID, высота, число слоёв, высота дерева слоя, размер индекса в подписи, длина подписи *)
	BEGIN
		CASE setId OF
			Xmss10: oid := 1; hgt := 10; d := 1
		| Xmss16: oid := 2; hgt := 16; d := 1
		| Xmss20: oid := 3; hgt := 20; d := 1
		| XmssMt20_2: oid := 1; hgt := 20; d := 2
		| XmssMt20_4: oid := 2; hgt := 20; d := 4
		| XmssMt40_2: oid := 3; hgt := 40; d := 2
		| XmssMt40_4: oid := 4; hgt := 40; d := 4
		| XmssMt40_8: oid := 5; hgt := 40; d := 8
		| XmssMt60_3: oid := 6; hgt := 60; d := 3
		| XmssMt60_6: oid := 7; hgt := 60; d := 6
		| XmssMt60_12: oid := 8; hgt := 60; d := 12
		ELSE RETURN FALSE
		END;
		th := hgt DIV d;
		IF d = 1 THEN ib := 4 ELSE ib := (hgt + 7) DIV 8 END;
		sigLen := ib + N + d * (Len + th) * N;
		RETURN TRUE
	END Params;

	PROCEDURE SigLen* (setId: INTEGER): INTEGER;
		VAR oid, hgt, d, th, ib, sl: INTEGER;
	BEGIN
		IF ~Params(setId, oid, hgt, d, th, ib, sl) THEN RETURN 0 END;
		RETURN sl
	END SigLen;

	(* ---- 64-битный индекс ---- *)

	PROCEDURE IdxZero (VAR a: Idx);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 7 DO a[i] := 0X END
	END IdxZero;

	PROCEDURE IdxShr (VAR a: Idx; bits: INTEGER);
		(* сдвиг вправо на bits ≤ 64; массив — старший байт первым *)
		VAR i, s, r: INTEGER;
	BEGIN
		IF bits >= 64 THEN IdxZero(a); RETURN END;
		s := bits DIV 8; r := bits MOD 8;
		(* целые байты: младшие байты получают старшие, сверху — нули; идём от младшего байта к старшему *)
		FOR i := 7 TO 0 BY -1 DO
			IF i - s >= 0 THEN a[i] := a[i - s] ELSE a[i] := 0X END
		END;
		IF r > 0 THEN
			(* оставшиеся биты: младшие r бит байта i - 1 входят в старшие биты байта i; снова от младшего к старшему *)
			FOR i := 7 TO 1 BY -1 DO
				a[i] := SHORT(CHR((ORD(a[i]) DIV ASH(1, r)) + (ORD(a[i - 1]) MOD ASH(1, r)) * ASH(1, 8 - r)))
			END;
			a[0] := SHORT(CHR(ORD(a[0]) DIV ASH(1, r)))
		END
	END IdxShr;

	PROCEDURE IdxLow (IN a: Idx; bits: INTEGER): INTEGER;
		(* младшие bits ≤ 31 бит индекса *)
		VAR v, i, nb: INTEGER;
	BEGIN
		IF bits <= 0 THEN RETURN 0 END;
		nb := (bits + 7) DIV 8;
		v := ORD(a[8 - nb]) MOD ASH(1, bits - 8 * (nb - 1));	(* в старшем байте — только младшие биты *)
		FOR i := 8 - nb + 1 TO 7 DO v := v * 256 + ORD(a[i]) END;
		RETURN v
	END IdxLow;

	PROCEDURE IdxPow2 (VAR a: Idx; bits: INTEGER);
		(* 2^bits *)
	BEGIN
		IdxZero(a);
		IF bits < 64 THEN a[7 - bits DIV 8] := SHORT(CHR(ASH(1, bits MOD 8))) END
	END IdxPow2;

	PROCEDURE IdxInc (VAR a: Idx): BOOLEAN;
		(* +1; FALSE при переполнении 64 бит *)
		VAR i: INTEGER;
	BEGIN
		i := 7;
		WHILE i >= 0 DO
			IF ORD(a[i]) < 255 THEN a[i] := SHORT(CHR(ORD(a[i]) + 1)); RETURN TRUE END;
			a[i] := 0X; DEC(i)
		END;
		RETURN FALSE
	END IdxInc;

	PROCEDURE IdxCmp (IN a, b: Idx): INTEGER;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 7 DO
			IF ORD(a[i]) < ORD(b[i]) THEN RETURN -1 ELSIF ORD(a[i]) > ORD(b[i]) THEN RETURN 1 END
		END;
		RETURN 0
	END IdxCmp;

	PROCEDURE IdxFits (IN a: Idx; bits: INTEGER): BOOLEAN;
		(* a < 2^bits *)
		VAR i, b: INTEGER;
	BEGIN
		IF bits >= 64 THEN RETURN TRUE END;
		FOR i := 0 TO 7 DO
			b := 8 * (7 - i);
			IF b >= bits THEN
				IF ORD(a[i]) # 0 THEN RETURN FALSE END
			ELSIF b + 8 > bits THEN
				IF ORD(a[i]) >= ASH(1, b + 8 - bits) THEN RETURN FALSE END
			END
		END;
		RETURN TRUE
	END IdxFits;

	PROCEDURE IdxBeyond (IN a: Idx; bits: INTEGER): BOOLEAN;
		(* a > 2^bits *)
		VAR lim: Idx;
	BEGIN
		IdxPow2(lim, bits);
		RETURN IdxCmp(a, lim) > 0
	END IdxBeyond;

	PROCEDURE IdxFromBytes (IN b: ARRAY OF SHORTCHAR; ofs, len: INTEGER; VAR a: Idx);
		VAR i: INTEGER;
	BEGIN
		IdxZero(a);
		FOR i := 0 TO len - 1 DO a[8 - len + i] := b[ofs + i] END
	END IdxFromBytes;

	PROCEDURE IdxToBytes (IN a: Idx; VAR b: ARRAY OF SHORTCHAR; ofs, len: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO len - 1 DO b[ofs + i] := a[8 - len + i] END
	END IdxToBytes;

	(* ---- хеши RFC 8391 ---- *)

	PROCEDURE NewWork (): Work;
		VAR wk: Work;
	BEGIN
		NEW(wk); wk.h := SHA256.NewHash();
		RETURN wk
	END NewWork;

	PROCEDURE AdrsInit (VAR a: ARRAY OF SHORTCHAR; layer: INTEGER; IN tree: Idx; typ: INTEGER);
		(* ADRS: слой (4), дерево (8), тип (4), затем четыре слова по 4 байта *)
		VAR i: INTEGER;
	BEGIN
		Put32(a, 0, layer);
		FOR i := 0 TO 7 DO a[4 + i] := tree[i] END;
		Put32(a, 12, typ); Put32(a, 16, 0); Put32(a, 20, 0); Put32(a, 24, 0); Put32(a, 28, 0)
	END AdrsInit;

	PROCEDURE Prf (wk: Work; IN seed: ARRAY OF SHORTCHAR; IN adrs: ARRAY OF SHORTCHAR; km: INTEGER;
			VAR out: ARRAY OF SHORTCHAR);
		(* PRF(SEED, ADRS) = SHA256(toByte(3, 32) || SEED || ADRS с keyAndMask = km) *)
		VAR hh: Hashes.Hash; i: INTEGER;
	BEGIN
		hh := wk.h;
		FOR i := 0 TO 31 DO wk.b[i] := 0X END;
		wk.b[31] := SHORT(CHR(3));
		FOR i := 0 TO 31 DO wk.b[32 + i] := seed[i] END;
		FOR i := 0 TO 27 DO wk.b[64 + i] := adrs[i] END;
		Put32(wk.b, 92, km);
		hh.Initialize; hh.Update(wk.b, 0, 96); hh.GetHash(out, 0)
	END Prf;

	PROCEDURE PrfKeygen (wk: Work; IN skSeed, pkSeed, adrs: ARRAY OF SHORTCHAR; VAR out: ARRAY OF SHORTCHAR);
		(* prf_keygen = SHA256(toByte(4, 32) || SK_SEED || PK_SEED || ADRS) — элемент закрытого ключа WOTS+ *)
		VAR hh: Hashes.Hash; i: INTEGER;
	BEGIN
		hh := wk.h;
		FOR i := 0 TO 31 DO wk.b[i] := 0X END;
		wk.b[31] := SHORT(CHR(4));
		FOR i := 0 TO 31 DO wk.b[32 + i] := skSeed[i]; wk.b[64 + i] := pkSeed[i] END;
		FOR i := 0 TO 31 DO wk.b[96 + i] := adrs[i] END;
		hh.Initialize; hh.Update(wk.b, 0, 128); hh.GetHash(out, 0)
	END PrfKeygen;

	PROCEDURE ChainStep (wk: Work; IN seed, adrs: ARRAY OF SHORTCHAR; j: INTEGER; VAR x: ARRAY OF SHORTCHAR);
		(* шаг j цепочки WOTS+: F(KEY, X XOR BM), KEY = PRF(ADRS, 0), BM = PRF(ADRS, 1), ADRS.hash = j *)
		VAR key, bm, a: ARRAY N OF SHORTCHAR; hh: Hashes.Hash; i: INTEGER;
	BEGIN
		FOR i := 0 TO 31 DO a[i] := adrs[i] END;
		Put32(a, 24, j);
		Prf(wk, seed, a, 0, key); Prf(wk, seed, a, 1, bm);
		hh := wk.h;
		FOR i := 0 TO 31 DO wk.b[i] := 0X END;
		wk.b[31] := SHORT(CHR(0));
		FOR i := 0 TO 31 DO wk.b[32 + i] := key[i]; wk.b[64 + i] := BIT.CXOR(x[i], bm[i]) END;
		hh.Initialize; hh.Update(wk.b, 0, 96); hh.GetHash(x, 0)
	END ChainStep;

	PROCEDURE RandHash (wk: Work; IN seed, adrs, left, right: ARRAY OF SHORTCHAR; VAR out: ARRAY OF SHORTCHAR);
		(* H(KEY, L XOR BM0 || R XOR BM1) — узел дерева или L-tree *)
		VAR key, bm0, bm1: ARRAY N OF SHORTCHAR; hh: Hashes.Hash; i: INTEGER;
	BEGIN
		Prf(wk, seed, adrs, 0, key); Prf(wk, seed, adrs, 1, bm0); Prf(wk, seed, adrs, 2, bm1);
		hh := wk.h;
		FOR i := 0 TO 31 DO wk.b[i] := 0X END;
		wk.b[31] := SHORT(CHR(1));
		FOR i := 0 TO 31 DO
			wk.b[32 + i] := key[i]; wk.b[64 + i] := BIT.CXOR(left[i], bm0[i]); wk.b[96 + i] := BIT.CXOR(right[i], bm1[i])
		END;
		hh.Initialize; hh.Update(wk.b, 0, 128); hh.GetHash(out, 0)
	END RandHash;

	PROCEDURE HMsg (wk: Work; IN r: ARRAY OF SHORTCHAR; rofs: INTEGER; IN root: ARRAY OF SHORTCHAR; rtofs: INTEGER;
			IN idx: Idx; IN msg: ARRAY OF SHORTCHAR; mofs, mlen: INTEGER; VAR out: ARRAY OF SHORTCHAR);
		(* H_msg(r, root, idx, M) = SHA256(toByte(2, 32) || r || root || toByte(idx, 32) || M) *)
		VAR hh: Hashes.Hash; i: INTEGER;
	BEGIN
		hh := wk.h;
		FOR i := 0 TO 31 DO wk.b[i] := 0X END;
		wk.b[31] := SHORT(CHR(2));
		FOR i := 0 TO 31 DO wk.b[32 + i] := r[rofs + i]; wk.b[64 + i] := root[rtofs + i] END;
		FOR i := 0 TO 23 DO wk.b[96 + i] := 0X END;
		FOR i := 0 TO 7 DO wk.b[120 + i] := idx[i] END;
		hh.Initialize; hh.Update(wk.b, 0, 128); hh.Update(msg, mofs, mlen); hh.GetHash(out, 0)
	END HMsg;

	PROCEDURE PrfMsg (wk: Work; IN skPrf: ARRAY OF SHORTCHAR; IN idx: Idx; VAR out: ARRAY OF SHORTCHAR);
		(* r = PRF(SK_PRF, toByte(idx, 32)) = SHA256(toByte(3, 32) || SK_PRF || toByte(idx, 32)) *)
		VAR hh: Hashes.Hash; i: INTEGER;
	BEGIN
		hh := wk.h;
		FOR i := 0 TO 31 DO wk.b[i] := 0X END;
		wk.b[31] := SHORT(CHR(3));
		FOR i := 0 TO 31 DO wk.b[32 + i] := skPrf[i] END;
		FOR i := 0 TO 23 DO wk.b[64 + i] := 0X END;
		FOR i := 0 TO 7 DO wk.b[88 + i] := idx[i] END;	(* toByte(idx, 32) — младшие 8 байт в конце *)
		hh.Initialize; hh.Update(wk.b, 0, 96); hh.GetHash(out, 0)
	END PrfMsg;

	(* ---- WOTS+ и деревья ---- *)

	PROCEDURE WotsCoef (IN m: ARRAY OF SHORTCHAR; i: INTEGER): INTEGER;
	BEGIN
		IF i MOD 2 = 0 THEN RETURN ORD(m[i DIV 2]) DIV 16 ELSE RETURN ORD(m[i DIV 2]) MOD 16 END
	END WotsCoef;

	PROCEDURE WotsDigits (wk: Work; IN m: ARRAY OF SHORTCHAR);
		(* цифры WOTS+ сообщения m (32 байта): 64 цифры base_w и 3 цифры контрольной суммы *)
		VAR cs, i, v: INTEGER;
	BEGIN
		cs := 0;
		FOR i := 0 TO Len1 - 1 DO
			v := WotsCoef(m, i);
			wk.dig[i] := SHORT(CHR(v));
			cs := cs + (W - 1) - v
		END;
		FOR i := 0 TO Len2 - 1 DO wk.dig[Len1 + i] := SHORT(CHR((cs DIV ASH(1, 4 * (Len2 - 1 - i))) MOD 16)) END
	END WotsDigits;

	PROCEDURE WotsLeaf (wk: Work; IN skSeed, pkSeed: ARRAY OF SHORTCHAR; layer: INTEGER; IN tree: Idx; r: INTEGER;
			wantSig: BOOLEAN; VAR sig: ARRAY OF SHORTCHAR; sofs: INTEGER);
		(* открытый ключ WOTS+ листа r — в wk.pk; при wantSig элементы подписи — в sig[sofs..) *)
		VAR a: ARRAY 32 OF SHORTCHAR; i, j, t, d: INTEGER;
	BEGIN
		AdrsInit(a, layer, tree, 0);
		Put32(a, 16, r);
		FOR i := 0 TO Len - 1 DO
			Put32(a, 20, i); Put32(a, 24, 0); Put32(a, 28, 0);
			PrfKeygen(wk, skSeed, pkSeed, a, wk.cur);
			d := ORD(wk.dig[i]);
			FOR j := 0 TO W - 2 DO
				IF wantSig & (j = d) THEN FOR t := 0 TO N - 1 DO sig[sofs + i * N + t] := wk.cur[t] END END;
				ChainStep(wk, pkSeed, a, j, wk.cur)
			END;
			IF wantSig & (d = W - 1) THEN FOR t := 0 TO N - 1 DO sig[sofs + i * N + t] := wk.cur[t] END END;
			FOR t := 0 TO N - 1 DO wk.pk[i * N + t] := wk.cur[t] END
		END
	END WotsLeaf;

	PROCEDURE LTree (wk: Work; IN seed: ARRAY OF SHORTCHAR; layer: INTEGER; IN tree: Idx; r: INTEGER;
			VAR node: ARRAY OF SHORTCHAR);
		(* L-tree: открытый ключ WOTS+ (wk.pk) сводится к узлу листа r *)
		VAR a: ARRAY 32 OF SHORTCHAR; l, t, i, j: INTEGER;
	BEGIN
		AdrsInit(a, layer, tree, 1);
		Put32(a, 16, r);
		l := Len; t := 0;
		WHILE l > 1 DO
			FOR i := 0 TO l DIV 2 - 1 DO
				Put32(a, 20, t); Put32(a, 24, i);
				FOR j := 0 TO N - 1 DO
					wk.tmpL[j] := wk.pk[2 * i * N + j]; wk.tmpR[j] := wk.pk[(2 * i + 1) * N + j]
				END;
				RandHash(wk, seed, a, wk.tmpL, wk.tmpR, wk.node);
				FOR j := 0 TO N - 1 DO wk.pk[i * N + j] := wk.node[j] END
			END;
			IF l MOD 2 = 1 THEN
				FOR j := 0 TO N - 1 DO wk.pk[(l DIV 2) * N + j] := wk.pk[(l - 1) * N + j] END
			END;
			l := (l + 1) DIV 2; INC(t)
		END;
		FOR j := 0 TO N - 1 DO node[j] := wk.pk[j] END
	END LTree;

	PROCEDURE TreePass (wk: Work; IN skSeed, pkSeed: ARRAY OF SHORTCHAR; layer: INTEGER; IN tree: Idx; leaf, th: INTEGER;
			wantSig: BOOLEAN; VAR sig: ARRAY OF SHORTCHAR; sofs: INTEGER; VAR root: ARRAY OF SHORTCHAR);
		(* один проход по дереву слоя снизу вверх: корень, а при wantSig — подпись WOTS+ и путь аутентификации
			листа leaf в sig[sofs..) (подпись WOTS+ — Len·N байт, затем путь th·N байт) *)
		VAR a: ARRAY 32 OF SHORTCHAR; n, r, sp, t, s, i, j: INTEGER;
	BEGIN
		n := ASH(1, th); sp := 0;
		FOR r := 0 TO n - 1 DO
			WotsLeaf(wk, skSeed, pkSeed, layer, tree, r, wantSig & (r = leaf), sig, sofs);
			LTree(wk, pkSeed, layer, tree, r, wk.node);
			wk.stackH[sp] := 0; wk.stackS[sp] := r;
			FOR i := 0 TO N - 1 DO wk.stackV[sp * N + i] := wk.node[i] END;
			INC(sp);
			(* путь аутентификации на высоте 0: лист, соседний с leaf *)
			IF wantSig & ((r DIV 2) = (leaf DIV 2)) & ((r MOD 2) = 1 - (leaf MOD 2)) THEN
				FOR i := 0 TO N - 1 DO sig[sofs + Len * N + i] := wk.node[i] END
			END;
			WHILE (sp >= 2) & (wk.stackH[sp - 1] = wk.stackH[sp - 2]) DO
				t := wk.stackH[sp - 1] + 1;	(* высота нового узла *)
				s := wk.stackS[sp - 2];	(* первый лист, покрытый новым узлом *)
				AdrsInit(a, layer, tree, 2);
				Put32(a, 20, t - 1);	(* высота детей *)
				Put32(a, 24, s DIV ASH(1, t));	(* индекс нового узла *)
				FOR j := 0 TO N - 1 DO
					wk.tmpL[j] := wk.stackV[(sp - 2) * N + j]; wk.tmpR[j] := wk.stackV[(sp - 1) * N + j]
				END;
				RandHash(wk, pkSeed, a, wk.tmpL, wk.tmpR, wk.node);
				sp := sp - 2;
				FOR i := 0 TO N - 1 DO wk.stackV[sp * N + i] := wk.node[i] END;
				wk.stackH[sp] := t; wk.stackS[sp] := s; INC(sp);
				(* путь аутентификации: узел высоты t с индексом (leaf DIV 2^t) с перевёрнутым младшим битом *)
				IF wantSig & (t < th) & ((s DIV ASH(1, t)) DIV 2 = leaf DIV ASH(1, t + 1))
						& (((s DIV ASH(1, t)) MOD 2) = 1 - ((leaf DIV ASH(1, t)) MOD 2)) THEN
					FOR i := 0 TO N - 1 DO sig[sofs + Len * N + t * N + i] := wk.node[i] END
				END
			END
		END;
		FOR i := 0 TO N - 1 DO root[i] := wk.stackV[i] END
	END TreePass;

	PROCEDURE RootFromSig (wk: Work; IN seed: ARRAY OF SHORTCHAR; sdofs: INTEGER; layer: INTEGER; IN tree: Idx;
			leaf, th: INTEGER; IN sig: ARRAY OF SHORTCHAR; sofs: INTEGER; IN msg: ARRAY OF SHORTCHAR;
			VAR node: ARRAY OF SHORTCHAR);
		(* корень дерева слоя по сокращённой подписи (Алгоритм 13 RFC 8391); msg — 32 байта *)
		VAR a: ARRAY 32 OF SHORTCHAR; sd: ARRAY N OF SHORTCHAR; i, j, k, d: INTEGER;
	BEGIN
		FOR i := 0 TO N - 1 DO sd[i] := seed[sdofs + i] END;
		WotsDigits(wk, msg);
		AdrsInit(a, layer, tree, 0);
		Put32(a, 16, leaf);
		FOR i := 0 TO Len - 1 DO
			d := ORD(wk.dig[i]);
			FOR j := 0 TO N - 1 DO wk.cur[j] := sig[sofs + i * N + j] END;
			Put32(a, 20, i);
			FOR k := d TO W - 2 DO ChainStep(wk, sd, a, k, wk.cur) END;
			FOR j := 0 TO N - 1 DO wk.pk[i * N + j] := wk.cur[j] END
		END;
		LTree(wk, sd, layer, tree, leaf, node);
		FOR k := 0 TO th - 1 DO
			AdrsInit(a, layer, tree, 2);
			Put32(a, 20, k); Put32(a, 24, leaf DIV ASH(1, k + 1));
			FOR j := 0 TO N - 1 DO wk.tmpR[j] := sig[sofs + Len * N + k * N + j] END;
			IF (leaf DIV ASH(1, k)) MOD 2 = 0 THEN
				RandHash(wk, sd, a, node, wk.tmpR, wk.node)
			ELSE
				RandHash(wk, sd, a, wk.tmpR, node, wk.node)
			END;
			FOR j := 0 TO N - 1 DO node[j] := wk.node[j] END
		END
	END RootFromSig;

	(* ---- проверка ---- *)

	PROCEDURE Verify* (setId: INTEGER; IN pub: ARRAY OF SHORTCHAR; plen: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			IN sig: ARRAY OF SHORTCHAR; slen: INTEGER): BOOLEAN;
		(* подпись XMSS/XMSS^MT набора set; pub — 68 байт, sig — ровно SigLen(set) байт *)
		VAR wk: Work; oid, hgt, d, th, ib, sigLen, j, o, part, leaf, i: INTEGER;
			idx, itree: Idx; node, cur: ARRAY N OF SHORTCHAR;
	BEGIN
		IF ~Params(setId, oid, hgt, d, th, ib, sigLen) THEN RETURN FALSE END;
		IF (plen # PubLen) OR (LEN(pub) < plen) OR (mlen < 0) OR (LEN(msg) < mlen) THEN RETURN FALSE END;
		IF (slen # sigLen) OR (LEN(sig) < slen) THEN RETURN FALSE END;
		IF Rd32(pub, 0) # oid THEN RETURN FALSE END;
		IdxFromBytes(sig, 0, ib, idx);
		IF ~IdxFits(idx, hgt) THEN RETURN FALSE END;
		wk := NewWork();
		HMsg(wk, sig, ib, pub, 4, idx, msg, 0, mlen, cur);
		itree := idx; IdxShr(itree, th);
		leaf := IdxLow(idx, th);
		o := ib + N; part := (Len + th) * N;
		FOR j := 0 TO d - 1 DO
			IF j > 0 THEN leaf := IdxLow(itree, th); IdxShr(itree, th) END;
			RootFromSig(wk, pub, 36, j, itree, leaf, th, sig, o, cur, node);
			FOR i := 0 TO N - 1 DO cur[i] := node[i] END;
			o := o + part
		END;
		(* pub[36..68) — PK_SEED; сравнение корня по всем 32 байтам *)
		FOR i := 0 TO N - 1 DO
			IF node[i] # pub[4 + i] THEN RETURN FALSE END
		END;
		RETURN TRUE
	END Verify;

	(* ---- ключ и состояние ---- *)

	PROCEDURE TopRoot (wk: Work; setId: INTEGER; IN skSeed, pkSeed: ARRAY OF SHORTCHAR; VAR root: ARRAY OF SHORTCHAR);
		VAR oid, hgt, d, th, ib, sl: INTEGER; tree: Idx; dummy: ARRAY 1 OF SHORTCHAR;
	BEGIN
		IF ~Params(setId, oid, hgt, d, th, ib, sl) THEN RETURN END;
		IdxZero(tree);
		TreePass(wk, skSeed, pkSeed, d - 1, tree, 0, th, FALSE, dummy, 0, root)
	END TopRoot;

	PROCEDURE KeyFromSeed* (setId: INTEGER; IN skSeed, skPrf, pkSeed: ARRAY OF SHORTCHAR; VAR priv: ARRAY OF SHORTCHAR;
			VAR plen: INTEGER): BOOLEAN;
		(* закрытый ключ: набор (4), SK_SEED, SK_PRF, PK_SEED, корень верхнего дерева (по 32 байта) *)
		VAR wk: Work; oid, hgt, d, th, ib, sl, i: INTEGER; root: ARRAY N OF SHORTCHAR;
	BEGIN
		plen := 0;
		IF ~Params(setId, oid, hgt, d, th, ib, sl) THEN RETURN FALSE END;
		IF (LEN(skSeed) < N) OR (LEN(skPrf) < N) OR (LEN(pkSeed) < N) OR (LEN(priv) < PrivLen) THEN RETURN FALSE END;
		wk := NewWork();
		TopRoot(wk, setId, skSeed, pkSeed, root);
		Put32(priv, 0, setId);
		FOR i := 0 TO N - 1 DO
			priv[4 + i] := skSeed[i]; priv[36 + i] := skPrf[i]; priv[68 + i] := pkSeed[i]; priv[100 + i] := root[i]
		END;
		plen := PrivLen;
		RETURN TRUE
	END KeyFromSeed;

	PROCEDURE RandomKey* (setId: INTEGER; VAR priv: ARRAY OF SHORTCHAR; VAR plen: INTEGER): BOOLEAN;
		(* SK_SEED, SK_PRF и PK_SEED — из системного источника случайности (CryptoOsRandom) *)
		VAR skSeed, skPrf, pkSeed: ARRAY N OF SHORTCHAR;
	BEGIN
		plen := 0;
		IF ~OsRandom.Fill(skSeed, 0, N) THEN RETURN FALSE END;
		IF ~OsRandom.Fill(skPrf, 0, N) THEN RETURN FALSE END;
		IF ~OsRandom.Fill(pkSeed, 0, N) THEN RETURN FALSE END;
		RETURN KeyFromSeed(setId, skSeed, skPrf, pkSeed, priv, plen)
	END RandomKey;

	PROCEDURE PublicKeyOf* (IN priv: ARRAY OF SHORTCHAR; plen: INTEGER; VAR pub: ARRAY OF SHORTCHAR; VAR pubLen: INTEGER): BOOLEAN;
		(* открытый ключ (68 байт) по закрытому *)
		VAR oid, hgt, d, th, ib, sl, i: INTEGER;
	BEGIN
		pubLen := 0;
		IF (plen # PrivLen) OR (LEN(priv) < plen) OR (LEN(pub) < PubLen) THEN RETURN FALSE END;
		IF ~Params(Rd32(priv, 0), oid, hgt, d, th, ib, sl) THEN RETURN FALSE END;
		Put32(pub, 0, oid);
		FOR i := 0 TO N - 1 DO pub[4 + i] := priv[100 + i]; pub[36 + i] := priv[68 + i] END;
		pubLen := PubLen;
		RETURN TRUE
	END PublicKeyOf;

	PROCEDURE ParseKey (VAR s: Signer; IN priv: ARRAY OF SHORTCHAR; plen: INTEGER): BOOLEAN;
		VAR i: INTEGER; hh: Hashes.Hash;
	BEGIN
		s := NIL;
		IF (plen # PrivLen) OR (LEN(priv) < plen) THEN RETURN FALSE END;
		NEW(s); s.wk := NewWork(); s.store := NIL;
		s.set := Rd32(priv, 0);
		IF ~Params(s.set, s.oid, s.hgt, s.d, s.th, s.ib, s.sigLen) THEN s := NIL; RETURN FALSE END;
		FOR i := 0 TO N - 1 DO
			s.skSeed[i] := priv[4 + i]; s.skPrf[i] := priv[36 + i]; s.pkSeed[i] := priv[68 + i]; s.root[i] := priv[100 + i]
		END;
		hh := s.wk.h; hh.Initialize; hh.Update(priv, 0, plen); hh.GetHash(s.tag, 0);
		RETURN TRUE
	END ParseKey;

	PROCEDURE LoadState (s: Signer; VAR idx: Idx): INTEGER;
		(* индекс из хранилища; чужое, испорченное или отсутствующее состояние — BadState *)
		VAR blob: ARRAY SigState.MaxBlob OF SHORTCHAR; body: ARRAY 64 OF SHORTCHAR; len, blen, i: INTEGER; lim: Idx;
	BEGIN
		IdxZero(idx);
		IF s.store = NIL THEN RETURN BadState END;
		IF s.store.Load(blob, len) # SigState.Ok THEN RETURN BadState END;
		blen := SigState.Open(SigState.KindXmss, blob, len, body);
		IF blen # 40 THEN RETURN BadState END;
		FOR i := 0 TO N - 1 DO
			IF body[i] # s.tag[i] THEN RETURN BadState END
		END;
		FOR i := 0 TO 7 DO idx[i] := body[32 + i] END;
		IdxPow2(lim, s.hgt);
		IF IdxCmp(idx, lim) > 0 THEN RETURN BadState END;	(* допустимо и «всё израсходовано»: idx = 2^h *)
		RETURN Ok
	END LoadState;

	PROCEDURE SaveState (s: Signer; IN idx: Idx): BOOLEAN;
		VAR body: ARRAY 64 OF SHORTCHAR; blob: ARRAY SigState.MaxBlob OF SHORTCHAR; len, i: INTEGER;
	BEGIN
		IF s.store = NIL THEN RETURN FALSE END;
		FOR i := 0 TO N - 1 DO body[i] := s.tag[i] END;
		FOR i := 0 TO 7 DO body[32 + i] := idx[i] END;
		IF ~SigState.Seal(SigState.KindXmss, body, 40, blob, len) THEN RETURN FALSE END;
		RETURN s.store.Save(blob, len)
	END SaveState;

	PROCEDURE InitState* (IN priv: ARRAY OF SHORTCHAR; plen: INTEGER; store: SigState.Store): INTEGER;
		(* начальное состояние (индекс 0) — только если состояния ещё нет: существующее не трогаем *)
		VAR s: Signer; idx: Idx; blob: ARRAY SigState.MaxBlob OF SHORTCHAR; len: INTEGER;
	BEGIN
		IF store = NIL THEN RETURN BadArg END;
		IF ~ParseKey(s, priv, plen) THEN RETURN BadKey END;
		s.store := store;
		IdxZero(idx);
		IF store.Load(blob, len) = SigState.Ok THEN RETURN StateExists END;
		IF store.Load(blob, len) = SigState.Failed THEN RETURN BadState END;
		IF ~SaveState(s, idx) THEN RETURN StateFailed END;
		RETURN Ok
	END InitState;

	PROCEDURE NewSigner* (IN priv: ARRAY OF SHORTCHAR; plen: INTEGER; store: SigState.Store; OUT res: INTEGER): Signer;
		(* подписывающий с существующим состоянием; без состояния не создаётся *)
		VAR s: Signer; idx: Idx;
	BEGIN
		res := BadKey;
		IF store = NIL THEN res := BadArg; RETURN NIL END;
		IF ~ParseKey(s, priv, plen) THEN RETURN NIL END;
		s.store := store;
		res := LoadState(s, idx);
		IF res # Ok THEN RETURN NIL END;
		IF s.d > 1 THEN Cnsa.Note("XMSS^MT") END;
		IF store IS SigState.MemStore THEN Cnsa.Warn("stateful signature key state is kept in memory only") END;
		Cnsa.Warn("XMSS signing in software: CNSA 2.0 requires a CMVP-validated module");
		RETURN s
	END NewSigner;

	PROCEDURE (s: Signer) PublicKey* (VAR pub: ARRAY OF SHORTCHAR; VAR pubLen: INTEGER): BOOLEAN, NEW;
		(* открытый ключ (68 байт): OID, корень, PK_SEED *)
		VAR i: INTEGER;
	BEGIN
		pubLen := 0;
		IF LEN(pub) < PubLen THEN RETURN FALSE END;
		Put32(pub, 0, s.oid);
		FOR i := 0 TO N - 1 DO pub[4 + i] := s.root[i]; pub[36 + i] := s.pkSeed[i] END;
		pubLen := PubLen;
		RETURN TRUE
	END PublicKey;

	PROCEDURE (s: Signer) Index* (VAR idx: ARRAY OF SHORTCHAR; VAR ilen: INTEGER): BOOLEAN, NEW;
		(* текущий индекс листа (8 байт, старший первым) *)
		VAR a: Idx;
	BEGIN
		ilen := 0;
		IF LEN(idx) < 8 THEN RETURN FALSE END;
		IF LoadState(s, a) # Ok THEN RETURN FALSE END;
		IdxToBytes(a, idx, 0, 8);
		ilen := 8;
		RETURN TRUE
	END Index;

	PROCEDURE (s: Signer) Reserve* (n: INTEGER): INTEGER, NEW;
		(* сжечь n листьев без подписи: индекс сохраняется до возврата *)
		VAR a, b: Idx; i: INTEGER; res: INTEGER;
	BEGIN
		IF n < 1 THEN RETURN BadArg END;
		res := LoadState(s, a);
		IF res # Ok THEN RETURN res END;
		b := a;
		FOR i := 1 TO n DO
			IF ~IdxFits(b, s.hgt) THEN RETURN Exhausted END;
			IF ~IdxInc(b) THEN RETURN Exhausted END;
			IF IdxBeyond(b, s.hgt) THEN RETURN Exhausted END
		END;
		IF ~SaveState(s, b) THEN RETURN StateFailed END;
		RETURN Ok
	END Reserve;

	PROCEDURE (s: Signer) SkipTo* (IN target: ARRAY OF SHORTCHAR; tlen: INTEGER): INTEGER, NEW;
		(* перейти к индексу target (старший байт первым), только вперёд: назад — BadArg *)
		VAR a, b: Idx; res: INTEGER;
	BEGIN
		IF (tlen < 1) OR (tlen > 8) OR (LEN(target) < tlen) THEN RETURN BadArg END;
		res := LoadState(s, a);
		IF res # Ok THEN RETURN res END;
		IdxFromBytes(target, 0, tlen, b);
		IF IdxCmp(b, a) <= 0 THEN RETURN BadArg END;
		IF IdxBeyond(b, s.hgt) THEN RETURN Exhausted END;
		IF ~SaveState(s, b) THEN RETURN StateFailed END;
		RETURN Ok
	END SkipTo;

	PROCEDURE (s: Signer) Sign* (IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER; VAR sig: ARRAY OF SHORTCHAR;
			VAR slen: INTEGER): INTEGER, NEW;
		(* подпись XMSS/XMSS^MT. Индекс листа сохраняется в хранилище до вычисления подписи. *)
		VAR idx, nidx, itree: Idx; res, j, o, part, leaf, i: INTEGER; r, m2, root: ARRAY N OF SHORTCHAR;
	BEGIN
		slen := 0;
		IF (mlen < 0) OR (LEN(msg) < mlen) THEN RETURN BadArg END;
		res := LoadState(s, idx);
		IF res # Ok THEN RETURN res END;
		IF ~IdxFits(idx, s.hgt) THEN RETURN Exhausted END;	(* индекс 2^h — листьев больше нет *)
		nidx := idx;
		IF ~IdxInc(nidx) THEN RETURN Exhausted END;
		IF IdxBeyond(nidx, s.hgt) THEN RETURN Exhausted END;
		IF ~SaveState(s, nidx) THEN RETURN StateFailed END;
		(* состояние сохранено: с этого места сбой только сжигает лист, но не возвращает его *)
		IF LEN(sig) < s.sigLen THEN RETURN BadArg END;
		IdxToBytes(idx, sig, 0, s.ib);
		PrfMsg(s.wk, s.skPrf, idx, r);
		FOR i := 0 TO N - 1 DO sig[s.ib + i] := r[i] END;
		HMsg(s.wk, r, 0, s.root, 0, idx, msg, 0, mlen, m2);
		itree := idx; IdxShr(itree, s.th);
		leaf := IdxLow(idx, s.th);
		o := s.ib + N; part := (Len + s.th) * N;
		FOR j := 0 TO s.d - 1 DO
			IF j > 0 THEN
				leaf := IdxLow(itree, s.th); IdxShr(itree, s.th);
				FOR i := 0 TO N - 1 DO m2[i] := root[i] END	(* сообщение слоя — корень дерева слоя ниже *)
			END;
			WotsDigits(s.wk, m2);
			TreePass(s.wk, s.skSeed, s.pkSeed, j, itree, leaf, s.th, TRUE, sig, o, root);
			o := o + part
		END;
		slen := s.sigLen;
		RETURN Ok
	END Sign;

END CryptoXMSS.

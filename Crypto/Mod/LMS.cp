MODULE CryptoLMS;
(**
	LMS и HSS (RFC 8554, NIST SP 800-208): проверка и подпись на хешах с состоянием, для подписи кода и пакетов.

	Поддержаны наборы с SHA-256 и n = 32 (CNSA 2.0): LMS_SHA256_M32_H5, H10, H15, H20, H25 (типы 5..9) и
	LMOTS_SHA256_N32_W1, W2, W4, W8 (типы 1..4). Наборы SHA-256/192 и SHAKE из SP 800-208 не поддержаны:
	проверка и подпись отвергают их тип как неизвестный.

	Проверка открыта целиком: ветвления и размеры зависят только от открытого ключа, сообщения и подписи;
	сравнение корня — по всем 32 байтам.

	Подпись — `Signer` поверх хранилища состояния `CryptoSigState`. Счётчик листьев каждого уровня читается из
	хранилища при каждом `Sign`, увеличивается и записывается туда ДО вычисления подписи: подпись, не дошедшая
	до получателя (сбой, обрыв), лист не возвращает. Состояние создаётся один раз (`InitState`) и только вперёд:
	потерянное, испорченное или чужое состояние означает отказ подписывать, а не подпись с нуля. `Reserve`
	продвигает счётчик без подписи (сжигает листья).

	Форматы по RFC 8554: открытый ключ LMS — тип LMS (4), тип LM-OTS (4), I (16), K (32) = 56 байт; открытый ключ HSS —
	число уровней (4) и ключ LMS верхнего уровня = 60 байт; подпись HSS — Nspk (4), затем Nspk пар (подпись LMS, ключ LMS
	следующего уровня) и подпись LMS последнего уровня.

	Закрытый ключ подписи (свой формат, в RFC не определён): число уровней (4), затем на каждый уровень тип LMS (4)
	и тип LM-OTS (4), затем I (16) и SEED (32) верхнего дерева. Ключи нижних уровней не хранятся, а выводятся из
	родителя по Приложению A RFC 8554: SEED_i = H(I || u32str(q) || u16str(0xFFFE) || 0xff || SEED), I_i — первые
	16 байт того же хеша с 0xFFFF, где q — лист родителя, которым подписан ключ потомка; C подписи без явной
	случайности — H(I || u32str(q) || u16str(0xFFFD) || 0xff || SEED). Этим выводом воспроизводятся закрытые данные
	примера 2 RFC 8554 (проверено в Crypto_devLMS). Случайность C можно задать явно: 32 байта на уровень. *)

	IMPORT Hashes := CryptoHashes, SHA256 := CryptoSHA256, Cnsa := CryptoCnsa, SigState := CryptoSigState,
		OsRandom := CryptoOsRandom;

	CONST
		PubLms* = 56; PubHss* = 60;
		MaxLevels* = 8;
		MaxSig* = 75000;
		PrivHead* = 4; PrivTail* = 48;
		DPbl = 8080H; DMesg = 8181H; DLeaf = 8282H; DIntr = 8383H;
		JC = 0FFFDH; JChildSeed = 0FFFEH; JChildI = 0FFFFH;
		MaxP = 265;
		MaxStack = 26;
		Ok* = 0; BadKey* = 1; BadState* = 2; StateFailed* = 3; Exhausted* = 4; BadArg* = 5; StateExists* = 6;

	TYPE
		Work = POINTER TO RECORD
			h: Hashes.Hash;
			b: ARRAY 96 OF SHORTCHAR;
			qc: ARRAY 34 OF SHORTCHAR;
			z: ARRAY MaxP * 32 OF SHORTCHAR;
			ys: ARRAY MaxP * 32 OF SHORTCHAR;
			k: ARRAY 32 OF SHORTCHAR;
			leaf: ARRAY 32 OF SHORTCHAR;
			stackV: ARRAY MaxStack * 32 OF SHORTCHAR;
			stackN: ARRAY MaxStack OF INTEGER;
			stackH: ARRAY MaxStack OF INTEGER
		END;
		Signer* = POINTER TO RECORD
			wk: Work;
			levels: INTEGER;
			lms: ARRAY MaxLevels OF INTEGER;
			ots: ARRAY MaxLevels OF INTEGER;
			i0: ARRAY 16 OF SHORTCHAR;
			seed: ARRAY 32 OF SHORTCHAR;
			tag: ARRAY 32 OF SHORTCHAR;
			store: SigState.Store
		END;

	PROCEDURE Rd32 (IN b: ARRAY OF SHORTCHAR; ofs: INTEGER): INTEGER;
		(* число из 4 байт; -1, если не помещается в положительное INTEGER *)
	BEGIN
		IF ORD(b[ofs]) >= 128 THEN RETURN -1 END;
		RETURN ((ORD(b[ofs]) * 256 + ORD(b[ofs + 1])) * 256 + ORD(b[ofs + 2])) * 256 + ORD(b[ofs + 3])
	END Rd32;

	PROCEDURE Put32 (VAR b: ARRAY OF SHORTCHAR; ofs, v: INTEGER);
	BEGIN
		b[ofs] := SHORT(CHR(ASH(v, -24) MOD 256)); b[ofs + 1] := SHORT(CHR(ASH(v, -16) MOD 256));
		b[ofs + 2] := SHORT(CHR(ASH(v, -8) MOD 256)); b[ofs + 3] := SHORT(CHR(v MOD 256))
	END Put32;

	PROCEDURE Put16 (VAR b: ARRAY OF SHORTCHAR; ofs, v: INTEGER);
	BEGIN
		b[ofs] := SHORT(CHR(ASH(v, -8) MOD 256)); b[ofs + 1] := SHORT(CHR(v MOD 256))
	END Put16;

	PROCEDURE OtsParams (typ: INTEGER; VAR w, p, ls: INTEGER): BOOLEAN;
	BEGIN
		CASE typ OF
			1: w := 1; p := 265; ls := 7
		| 2: w := 2; p := 133; ls := 6
		| 3: w := 4; p := 67; ls := 4
		| 4: w := 8; p := 34; ls := 0
		ELSE RETURN FALSE
		END;
		RETURN TRUE
	END OtsParams;

	PROCEDURE LmsHeight (typ: INTEGER): INTEGER;
		(* высота дерева; 0 для неизвестного типа *)
	BEGIN
		CASE typ OF
			5: RETURN 5
		| 6: RETURN 10
		| 7: RETURN 15
		| 8: RETURN 20
		| 9: RETURN 25
		ELSE RETURN 0
		END
	END LmsHeight;

	PROCEDURE Coef (IN s: ARRAY OF SHORTCHAR; i, w: INTEGER): INTEGER;
		VAR per: INTEGER;
	BEGIN
		per := 8 DIV w;
		RETURN (ORD(s[i DIV per]) DIV ASH(1, 8 - (w * (i MOD per) + w))) MOD ASH(1, w)
	END Coef;

	PROCEDURE OtsLen (typ: INTEGER): INTEGER;
		(* длина подписи LM-OTS: тип, C и p значений; 0 для неизвестного типа *)
		VAR w, p, ls: INTEGER;
	BEGIN
		IF OtsParams(typ, w, p, ls) THEN RETURN 4 + 32 + 32 * p END;
		RETURN 0
	END OtsLen;

	PROCEDURE SigLenOf* (lmsType, otsType: INTEGER): INTEGER;
		(* длина подписи LMS по типам; 0 для неизвестных типов *)
		VAR h, ol: INTEGER;
	BEGIN
		h := LmsHeight(lmsType); ol := OtsLen(otsType);
		IF (h = 0) OR (ol = 0) THEN RETURN 0 END;
		RETURN 4 + ol + 4 + 32 * h
	END SigLenOf;

	PROCEDURE NewWork (): Work;
		VAR wk: Work;
	BEGIN
		NEW(wk); wk.h := SHA256.NewHash();
		RETURN wk
	END NewWork;

	(* ---- подпись ---- *)

	PROCEDURE Derive (wk: Work; IN I: ARRAY OF SHORTCHAR; IN seed: ARRAY OF SHORTCHAR; q, j: INTEGER;
			VAR out: ARRAY OF SHORTCHAR);
		(* Приложение A RFC 8554: H(I || u32str(q) || u16str(j) || 0xff || SEED). j = i — элемент x_q[i]; *)
		(* j = 0FFFDH — C подписи, 0FFFEH — SEED дочернего дерева, 0FFFFH — I дочернего дерева. *)
		VAR hh: Hashes.Hash; i: INTEGER;
	BEGIN
		hh := wk.h;
		FOR i := 0 TO 15 DO wk.b[i] := I[i] END;
		Put32(wk.b, 16, q); Put16(wk.b, 20, j); wk.b[22] := SHORT(CHR(255));
		FOR i := 0 TO 31 DO wk.b[23 + i] := seed[i] END;
		hh.Initialize; hh.Update(wk.b, 0, 55); hh.GetHash(out, 0)
	END Derive;

	PROCEDURE OtsElement (wk: Work; IN I: ARRAY OF SHORTCHAR; IN seed: ARRAY OF SHORTCHAR; q, i, w: INTEGER;
			IN qc: ARRAY OF SHORTCHAR; wantSig: BOOLEAN; VAR z: ARRAY OF SHORTCHAR; zofs: INTEGER;
			VAR y: ARRAY OF SHORTCHAR; yofs: INTEGER);
		(* цепочка элемента i листа q из x_q[i] до шага 2^w - 2; при wantSig в y — значение на шаге a_i *)
		VAR a, j, t: INTEGER; hh: Hashes.Hash; cur: ARRAY 32 OF SHORTCHAR;
	BEGIN
		hh := wk.h;
		Derive(wk, I, seed, q, i, cur);
		a := Coef(qc, i, w);
		FOR j := 0 TO ASH(1, w) - 2 DO
			IF wantSig & (j = a) THEN FOR t := 0 TO 31 DO y[yofs + t] := cur[t] END END;
			FOR t := 0 TO 15 DO wk.b[t] := I[t] END;
			Put32(wk.b, 16, q); Put16(wk.b, 20, i); wk.b[22] := SHORT(CHR(j));
			FOR t := 0 TO 31 DO wk.b[23 + t] := cur[t] END;
			hh.Initialize; hh.Update(wk.b, 0, 55); hh.GetHash(cur, 0)
		END;
		IF wantSig & (a = ASH(1, w) - 1) THEN FOR t := 0 TO 31 DO y[yofs + t] := cur[t] END END;
		FOR t := 0 TO 31 DO z[zofs + t] := cur[t] END
	END OtsElement;

	PROCEDURE LeafNode (wk: Work; IN I: ARRAY OF SHORTCHAR; IN seed: ARRAY OF SHORTCHAR; h, r, q, w, p: INTEGER;
			IN qc: ARRAY OF SHORTCHAR; wantSig: BOOLEAN; VAR node: ARRAY OF SHORTCHAR);
		(* узел-лист r дерева высоты h; при wantSig и r = q элементы подписи LM-OTS — в wk.ys *)
		VAR i, j: INTEGER; hh: Hashes.Hash;
	BEGIN
		hh := wk.h;
		FOR i := 0 TO p - 1 DO
			OtsElement(wk, I, seed, r, i, w, qc, wantSig & (r = q), wk.z, 32 * i, wk.ys, 32 * i)
		END;
		FOR j := 0 TO 15 DO wk.b[j] := I[j] END;
		Put32(wk.b, 16, r); Put16(wk.b, 20, DPbl);
		hh.Initialize; hh.Update(wk.b, 0, 22); hh.Update(wk.z, 0, 32 * p); hh.GetHash(wk.k, 0);
		Put32(wk.b, 16, ASH(1, h) + r); Put16(wk.b, 20, DLeaf);
		FOR j := 0 TO 31 DO wk.b[22 + j] := wk.k[j] END;
		hh.Initialize; hh.Update(wk.b, 0, 54); hh.GetHash(node, 0)
	END LeafNode;

	PROCEDURE TreePass (wk: Work; IN I: ARRAY OF SHORTCHAR; IN seed: ARRAY OF SHORTCHAR; lmsType, otsType, q: INTEGER;
			IN qc: ARRAY OF SHORTCHAR; wantSig: BOOLEAN; VAR auth: ARRAY OF SHORTCHAR; aofs: INTEGER;
			VAR root: ARRAY OF SHORTCHAR);
		(* один проход по дереву снизу вверх: корень и путь аутентификации листа q; элементы подписи LM-OTS — в wk.ys *)
		VAR w, p, ls, h, n, r, sp, t, num, idx, i, j: INTEGER; hh: Hashes.Hash;
	BEGIN
		hh := wk.h;
		IF ~OtsParams(otsType, w, p, ls) THEN RETURN END;
		h := LmsHeight(lmsType); n := ASH(1, h); sp := 0;
		FOR r := 0 TO n - 1 DO
			LeafNode(wk, I, seed, h, r, q, w, p, qc, wantSig, wk.leaf);
			wk.stackN[sp] := ASH(1, h) + r; wk.stackH[sp] := 0;
			FOR i := 0 TO 31 DO wk.stackV[32 * sp + i] := wk.leaf[i] END;
			INC(sp);
			(* путь аутентификации на высоте 0: лист, соседний с q *)
			IF wantSig & ((r DIV 2) = (q DIV 2)) & ((r MOD 2) = 1 - (q MOD 2)) THEN
				FOR i := 0 TO 31 DO auth[aofs + i] := wk.leaf[i] END
			END;
			WHILE (sp >= 2) & (wk.stackH[sp - 1] = wk.stackH[sp - 2]) DO
				t := wk.stackH[sp - 1] + 1;	(* высота нового узла *)
				num := wk.stackN[sp - 2] DIV 2;
				FOR j := 0 TO 15 DO wk.b[j] := I[j] END;
				Put32(wk.b, 16, num); Put16(wk.b, 20, DIntr);
				FOR j := 0 TO 31 DO
					wk.b[22 + j] := wk.stackV[32 * (sp - 2) + j]; wk.b[54 + j] := wk.stackV[32 * (sp - 1) + j]
				END;
				hh.Initialize; hh.Update(wk.b, 0, 86); hh.GetHash(wk.leaf, 0);
				sp := sp - 2;
				FOR i := 0 TO 31 DO wk.stackV[32 * sp + i] := wk.leaf[i] END;
				wk.stackN[sp] := num; wk.stackH[sp] := t; INC(sp);
				(* путь аутентификации листа q: узел высоты t с индексом (q DIV 2^t) с перевёрнутым младшим битом *)
				idx := num - ASH(1, h - t);
				IF (t < h) & (idx DIV 2 = q DIV ASH(1, t + 1)) & (idx MOD 2 = 1 - ((q DIV ASH(1, t)) MOD 2)) THEN
					FOR i := 0 TO 31 DO auth[aofs + 32 * t + i] := wk.leaf[i] END
				END
			END
		END;
		FOR i := 0 TO 31 DO root[i] := wk.stackV[i] END
	END TreePass;

	PROCEDURE MsgQ (wk: Work; IN I: ARRAY OF SHORTCHAR; q, otsType: INTEGER; IN C: ARRAY OF SHORTCHAR;
			IN msg: ARRAY OF SHORTCHAR; mofs, mlen: INTEGER);
		(* qc = H(I || u32str(q) || u16str(D_MESG) || C || msg) || контрольная сумма LM-OTS *)
		VAR w, p, ls, cs, i: INTEGER; hh: Hashes.Hash;
	BEGIN
		hh := wk.h;
		IF ~OtsParams(otsType, w, p, ls) THEN RETURN END;
		FOR i := 0 TO 15 DO wk.b[i] := I[i] END;
		Put32(wk.b, 16, q); Put16(wk.b, 20, DMesg);
		hh.Initialize; hh.Update(wk.b, 0, 22); hh.Update(C, 0, 32); hh.Update(msg, mofs, mlen);
		hh.GetHash(wk.qc, 0);
		cs := 0;
		FOR i := 0 TO 32 * 8 DIV w - 1 DO cs := cs + ASH(1, w) - 1 - Coef(wk.qc, i, w) END;
		cs := (cs * ASH(1, ls)) MOD 65536;
		Put16(wk.qc, 32, cs)
	END MsgQ;

	PROCEDURE SignLevel (wk: Work; lmsType, otsType, q: INTEGER; IN I: ARRAY OF SHORTCHAR; IN seed: ARRAY OF SHORTCHAR;
			IN C: ARRAY OF SHORTCHAR; IN msg: ARRAY OF SHORTCHAR; mofs, mlen: INTEGER;
			VAR sig: ARRAY OF SHORTCHAR; sofs: INTEGER; VAR root: ARRAY OF SHORTCHAR);
		(* подпись LMS одного уровня в sig[sofs..); root — корень дерева этого уровня *)
		VAR w, p, ls, i: INTEGER;
	BEGIN
		IF ~OtsParams(otsType, w, p, ls) THEN RETURN END;
		MsgQ(wk, I, q, otsType, C, msg, mofs, mlen);
		Put32(sig, sofs, q); Put32(sig, sofs + 4, otsType);
		FOR i := 0 TO 31 DO sig[sofs + 8 + i] := C[i] END;
		TreePass(wk, I, seed, lmsType, otsType, q, wk.qc, TRUE, sig, sofs + 44 + 32 * p, root);
		FOR i := 0 TO 32 * p - 1 DO sig[sofs + 40 + i] := wk.ys[i] END;
		Put32(sig, sofs + 40 + 32 * p, lmsType)
	END SignLevel;

	(* ---- ключ и состояние ---- *)

	PROCEDURE KeyFromSeed* (levels: INTEGER; IN lms, ots: ARRAY OF INTEGER; IN I: ARRAY OF SHORTCHAR;
			IN seed: ARRAY OF SHORTCHAR; VAR priv: ARRAY OF SHORTCHAR; VAR plen: INTEGER): BOOLEAN;
		(* закрытый ключ: уровни (4), на уровень тип LMS (4) и тип LM-OTS (4), I (16), SEED (32) *)
		VAR i: INTEGER;
	BEGIN
		plen := 0;
		IF (levels < 1) OR (levels > MaxLevels) OR (LEN(lms) < levels) OR (LEN(ots) < levels) THEN RETURN FALSE END;
		IF (LEN(I) < 16) OR (LEN(seed) < 32) OR (LEN(priv) < PrivHead + 8 * levels + PrivTail) THEN RETURN FALSE END;
		FOR i := 0 TO levels - 1 DO
			IF (LmsHeight(lms[i]) = 0) OR (OtsLen(ots[i]) = 0) THEN RETURN FALSE END
		END;
		Put32(priv, 0, levels);
		FOR i := 0 TO levels - 1 DO Put32(priv, 4 + 8 * i, lms[i]); Put32(priv, 8 + 8 * i, ots[i]) END;
		FOR i := 0 TO 15 DO priv[PrivHead + 8 * levels + i] := I[i] END;
		FOR i := 0 TO 31 DO priv[PrivHead + 8 * levels + 16 + i] := seed[i] END;
		plen := PrivHead + 8 * levels + PrivTail;
		RETURN TRUE
	END KeyFromSeed;

	PROCEDURE RandomKey* (levels: INTEGER; IN lms, ots: ARRAY OF INTEGER; VAR priv: ARRAY OF SHORTCHAR;
			VAR plen: INTEGER): BOOLEAN;
		(* I и SEED верхнего дерева — из системного источника случайности (CryptoOsRandom) *)
		VAR I: ARRAY 16 OF SHORTCHAR; seed: ARRAY 32 OF SHORTCHAR;
	BEGIN
		plen := 0;
		IF ~OsRandom.Fill(I, 0, 16) THEN RETURN FALSE END;
		IF ~OsRandom.Fill(seed, 0, 32) THEN RETURN FALSE END;
		RETURN KeyFromSeed(levels, lms, ots, I, seed, priv, plen)
	END RandomKey;

	PROCEDURE PrivLen* (levels: INTEGER): INTEGER;
	BEGIN RETURN PrivHead + 8 * levels + PrivTail END PrivLen;

	PROCEDURE HssSigLen* (IN priv: ARRAY OF SHORTCHAR; plen: INTEGER): INTEGER;
		(* длина подписи HSS по закрытому ключу; 0, если ключ не разобран *)
		VAR levels, i, total: INTEGER;
	BEGIN
		IF (plen < PrivHead + PrivTail + 8) OR (LEN(priv) < plen) THEN RETURN 0 END;
		levels := Rd32(priv, 0);
		IF (levels < 1) OR (levels > MaxLevels) OR (plen # PrivHead + 8 * levels + PrivTail) THEN RETURN 0 END;
		total := 4;
		FOR i := 0 TO levels - 1 DO
			total := total + SigLenOf(Rd32(priv, 4 + 8 * i), Rd32(priv, 8 + 8 * i));
			IF i < levels - 1 THEN total := total + PubLms END
		END;
		RETURN total
	END HssSigLen;

	PROCEDURE ParseKey (VAR s: Signer; IN priv: ARRAY OF SHORTCHAR; plen: INTEGER): BOOLEAN;
		VAR i, lv: INTEGER; hh: Hashes.Hash;
	BEGIN
		s := NIL;
		IF (plen < PrivHead + PrivTail + 8) OR (LEN(priv) < plen) THEN RETURN FALSE END;
		lv := Rd32(priv, 0);
		IF (lv < 1) OR (lv > MaxLevels) OR (plen # PrivHead + 8 * lv + PrivTail) THEN RETURN FALSE END;
		NEW(s); s.wk := NewWork(); s.levels := lv; s.store := NIL;
		FOR i := 0 TO lv - 1 DO
			s.lms[i] := Rd32(priv, 4 + 8 * i); s.ots[i] := Rd32(priv, 8 + 8 * i);
			IF (LmsHeight(s.lms[i]) = 0) OR (OtsLen(s.ots[i]) = 0) THEN s := NIL; RETURN FALSE END
		END;
		FOR i := 0 TO 15 DO s.i0[i] := priv[PrivHead + 8 * lv + i] END;
		FOR i := 0 TO 31 DO s.seed[i] := priv[PrivHead + 8 * lv + 16 + i] END;
		hh := s.wk.h; hh.Initialize; hh.Update(priv, 0, plen); hh.GetHash(s.tag, 0);
		RETURN TRUE
	END ParseKey;

	PROCEDURE LoadState (s: Signer; VAR q: ARRAY OF INTEGER): INTEGER;
		(* счётчики листьев из хранилища; чужое, испорченное или отсутствующее состояние — BadState *)
		VAR blob: ARRAY SigState.MaxBlob OF SHORTCHAR; body: ARRAY 96 OF SHORTCHAR; len, blen, i: INTEGER;
	BEGIN
		FOR i := 0 TO MaxLevels - 1 DO q[i] := 0 END;
		IF s.store = NIL THEN RETURN BadState END;
		IF s.store.Load(blob, len) # SigState.Ok THEN RETURN BadState END;
		blen := SigState.Open(SigState.KindLms, blob, len, body);
		IF blen # 36 + 4 * s.levels THEN RETURN BadState END;
		FOR i := 0 TO 31 DO
			IF body[i] # s.tag[i] THEN RETURN BadState END
		END;
		IF Rd32(body, 32) # s.levels THEN RETURN BadState END;
		FOR i := 0 TO s.levels - 1 DO
			q[i] := Rd32(body, 36 + 4 * i);
			(* нижний уровень: q = 2^h — все листья использованы; верхние: q — лист, которым подписан текущий потомок *)
			IF (q[i] < 0) OR (q[i] > ASH(1, LmsHeight(s.lms[i]))) THEN RETURN BadState END
		END;
		RETURN Ok
	END LoadState;

	PROCEDURE SaveState (s: Signer; IN q: ARRAY OF INTEGER): BOOLEAN;
		VAR body: ARRAY 96 OF SHORTCHAR; blob: ARRAY SigState.MaxBlob OF SHORTCHAR; len, i: INTEGER;
	BEGIN
		IF s.store = NIL THEN RETURN FALSE END;
		FOR i := 0 TO 31 DO body[i] := s.tag[i] END;
		Put32(body, 32, s.levels);
		FOR i := 0 TO s.levels - 1 DO Put32(body, 36 + 4 * i, q[i]) END;
		IF ~SigState.Seal(SigState.KindLms, body, 36 + 4 * s.levels, blob, len) THEN RETURN FALSE END;
		RETURN s.store.Save(blob, len)
	END SaveState;

	PROCEDURE Advance (s: Signer; VAR q: ARRAY OF INTEGER; VAR used: ARRAY OF INTEGER): BOOLEAN;
		(* Одна подпись: q — состояние до неё, used — листья, которые она расходует, q — состояние после.
			Нижний уровень расходует свой текущий лист. Когда нижний уровень полон (q = 2^h), его дерево
			заменяется новым (лист 0), а родитель расходует СЛЕДУЮЩИЙ лист — им он подписывает ключ нового
			дерева; повторно использовать лист родителя нельзя. Каскад — вверх. FALSE — ключ исчерпан, q не менялось. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO MaxLevels - 1 DO used[i] := q[i] END;
		i := s.levels - 1;
		LOOP
			IF i = s.levels - 1 THEN
				IF q[i] < ASH(1, LmsHeight(s.lms[i])) THEN used[i] := q[i]; INC(q[i]); RETURN TRUE END
			ELSE
				IF q[i] + 1 < ASH(1, LmsHeight(s.lms[i])) THEN INC(q[i]); used[i] := q[i]; RETURN TRUE END
			END;
			IF i = 0 THEN RETURN FALSE END;
			(* новое дерево уровня i: лист 0 расходуется этой же подписью, следующий — 1 *)
			q[i] := 1; used[i] := 0; DEC(i)
		END
	END Advance;

	PROCEDURE LevelParams (s: Signer; level: INTEGER; IN q: ARRAY OF INTEGER; VAR li: ARRAY OF SHORTCHAR;
			VAR ls: ARRAY OF SHORTCHAR);
		(* I и SEED уровня: верхний — из ключа, нижние — выводом из родителя по листу q[level - 1], которым
			подписан ключ этого уровня *)
		VAR i, j: INTEGER; ns: ARRAY 32 OF SHORTCHAR; ni: ARRAY 32 OF SHORTCHAR;
	BEGIN
		FOR i := 0 TO 15 DO li[i] := s.i0[i] END;
		FOR i := 0 TO 31 DO ls[i] := s.seed[i] END;
		FOR i := 1 TO level DO
			Derive(s.wk, li, ls, q[i - 1], JChildSeed, ns);
			Derive(s.wk, li, ls, q[i - 1], JChildI, ni);
			FOR j := 0 TO 15 DO li[j] := ni[j] END;
			FOR j := 0 TO 31 DO ls[j] := ns[j] END
		END
	END LevelParams;

	PROCEDURE RootOf (s: Signer; level: INTEGER; IN q: ARRAY OF INTEGER; VAR root: ARRAY OF SHORTCHAR);
		(* корень дерева уровня; q — листья, которыми подписаны ключи нижних уровней *)
		VAR auth: ARRAY 32 * 25 OF SHORTCHAR; li: ARRAY 16 OF SHORTCHAR; ls: ARRAY 32 OF SHORTCHAR; i: INTEGER;
	BEGIN
		LevelParams(s, level, q, li, ls);
		FOR i := 0 TO 33 DO s.wk.qc[i] := 0X END;
		TreePass(s.wk, li, ls, s.lms[level], s.ots[level], 0, s.wk.qc, FALSE, auth, 0, root)
	END RootOf;

	PROCEDURE InitState* (IN priv: ARRAY OF SHORTCHAR; plen: INTEGER; store: SigState.Store): INTEGER;
		(* начальное состояние (все счётчики 0) — только если состояния ещё нет: существующее не трогаем *)
		VAR s: Signer; q: ARRAY MaxLevels OF INTEGER; blob: ARRAY SigState.MaxBlob OF SHORTCHAR; len, i: INTEGER;
	BEGIN
		IF store = NIL THEN RETURN BadArg END;
		IF ~ParseKey(s, priv, plen) THEN RETURN BadKey END;
		s.store := store;
		FOR i := 0 TO MaxLevels - 1 DO q[i] := 0 END;
		IF store.Load(blob, len) = SigState.Ok THEN RETURN StateExists END;
		IF store.Load(blob, len) = SigState.Failed THEN RETURN BadState END;
		IF ~SaveState(s, q) THEN RETURN StateFailed END;
		RETURN Ok
	END InitState;

	PROCEDURE NewSigner* (IN priv: ARRAY OF SHORTCHAR; plen: INTEGER; store: SigState.Store; OUT res: INTEGER): Signer;
		(* подписывающий с существующим состоянием; без состояния не создаётся *)
		VAR s: Signer; q: ARRAY MaxLevels OF INTEGER;
	BEGIN
		res := BadKey;
		IF store = NIL THEN res := BadArg; RETURN NIL END;
		IF ~ParseKey(s, priv, plen) THEN RETURN NIL END;
		s.store := store;
		res := LoadState(s, q);
		IF res # Ok THEN RETURN NIL END;
		IF s.levels > 1 THEN Cnsa.Note("HSS") END;
		IF store IS SigState.MemStore THEN Cnsa.Warn("stateful signature key state is kept in memory only") END;
		Cnsa.Warn("LMS signing in software: CNSA 2.0 requires a CMVP-validated module");
		RETURN s
	END NewSigner;

	PROCEDURE (s: Signer) PublicKey* (VAR pub: ARRAY OF SHORTCHAR; VAR plen: INTEGER): BOOLEAN, NEW;
		(* открытый ключ HSS (60 байт) *)
		VAR root: ARRAY 32 OF SHORTCHAR; q: ARRAY MaxLevels OF INTEGER; i: INTEGER;
	BEGIN
		plen := 0;
		IF LEN(pub) < PubHss THEN RETURN FALSE END;
		FOR i := 0 TO MaxLevels - 1 DO q[i] := 0 END;
		Put32(pub, 0, s.levels); Put32(pub, 4, s.lms[0]); Put32(pub, 8, s.ots[0]);
		FOR i := 0 TO 15 DO pub[12 + i] := s.i0[i] END;
		RootOf(s, 0, q, root);
		FOR i := 0 TO 31 DO pub[28 + i] := root[i] END;
		plen := PubHss;
		RETURN TRUE
	END PublicKey;

	PROCEDURE (s: Signer) Leaf* (level: INTEGER): INTEGER, NEW;
		(* следующий лист уровня; -1 при ошибке состояния *)
		VAR q: ARRAY MaxLevels OF INTEGER;
	BEGIN
		IF (level < 0) OR (level >= s.levels) THEN RETURN -1 END;
		IF LoadState(s, q) # Ok THEN RETURN -1 END;
		RETURN q[level]
	END Leaf;

	PROCEDURE (s: Signer) Reserve* (n: INTEGER): INTEGER, NEW;
		(* сжечь n листьев без подписи: счётчик сохраняется до возврата *)
		VAR q, nq, used: ARRAY MaxLevels OF INTEGER; i: INTEGER; res: INTEGER;
	BEGIN
		IF n < 1 THEN RETURN BadArg END;
		res := LoadState(s, q);
		IF res # Ok THEN RETURN res END;
		FOR i := 0 TO MaxLevels - 1 DO nq[i] := q[i] END;
		FOR i := 1 TO n DO
			IF ~Advance(s, nq, used) THEN RETURN Exhausted END
		END;
		IF ~SaveState(s, nq) THEN RETURN StateFailed END;
		RETURN Ok
	END Reserve;

	PROCEDURE (s: Signer) Sign* (IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER; IN rnd: ARRAY OF SHORTCHAR; rlen: INTEGER;
			VAR sig: ARRAY OF SHORTCHAR; VAR slen: INTEGER): INTEGER, NEW;
		(* подпись HSS. rnd — случайность C: 32 байта на уровень; rlen = 0 — вывод C из закрытого ключа. *)
		(* Счётчик листьев сохраняется в хранилище до вычисления подписи. *)
		VAR q, nq, used: ARRAY MaxLevels OF INTEGER; off, len: ARRAY MaxLevels OF INTEGER;
			li: ARRAY MaxLevels OF ARRAY 16 OF SHORTCHAR; ls: ARRAY MaxLevels OF ARRAY 32 OF SHORTCHAR;
			c: ARRAY 32 OF SHORTCHAR; root: ARRAY 32 OF SHORTCHAR; total, i, j, res: INTEGER;
	BEGIN
		slen := 0;
		IF (mlen < 0) OR (LEN(msg) < mlen) THEN RETURN BadArg END;
		IF (rlen # 0) & (rlen # 32 * s.levels) THEN RETURN BadArg END;
		res := LoadState(s, q);
		IF res # Ok THEN RETURN res END;
		FOR i := 0 TO MaxLevels - 1 DO nq[i] := q[i] END;
		IF ~Advance(s, nq, used) THEN RETURN Exhausted END;
		IF ~SaveState(s, nq) THEN RETURN StateFailed END;
		(* состояние сохранено: с этого места сбой только сжигает лист, но не возвращает его *)
		off[0] := 4;
		FOR i := 0 TO s.levels - 1 DO
			len[i] := SigLenOf(s.lms[i], s.ots[i]);
			IF i < s.levels - 1 THEN off[i + 1] := off[i] + len[i] + PubLms END
		END;
		total := off[s.levels - 1] + len[s.levels - 1];
		IF LEN(sig) < total THEN RETURN BadArg END;
		Put32(sig, 0, s.levels - 1);
		FOR i := 0 TO s.levels - 1 DO LevelParams(s, i, used, li[i], ls[i]) END;
		FOR i := s.levels - 1 TO 0 BY -1 DO
			IF rlen = 32 * s.levels THEN
				FOR j := 0 TO 31 DO c[j] := rnd[32 * i + j] END
			ELSE
				Derive(s.wk, li[i], ls[i], used[i], JC, c)
			END;
			IF i = s.levels - 1 THEN
				SignLevel(s.wk, s.lms[i], s.ots[i], used[i], li[i], ls[i], c, msg, 0, mlen, sig, off[i], root)
			ELSE
				(* сообщение уровня — ключ потомка, уже записанный в подпись *)
				SignLevel(s.wk, s.lms[i], s.ots[i], used[i], li[i], ls[i], c, sig, off[i] + len[i], PubLms, sig, off[i], root)
			END;
			IF i > 0 THEN
				Put32(sig, off[i] - PubLms, s.lms[i]); Put32(sig, off[i] - PubLms + 4, s.ots[i]);
				FOR j := 0 TO 15 DO sig[off[i] - PubLms + 8 + j] := li[i][j] END;
				FOR j := 0 TO 31 DO sig[off[i] - PubLms + 24 + j] := root[j] END
			END
		END;
		slen := total;
		RETURN Ok
	END Sign;

	(* ---- проверка ---- *)

	PROCEDURE OtsCandidate (wk: Work; typ: INTEGER; IN pub: ARRAY OF SHORTCHAR; pofs: INTEGER; q: INTEGER;
			IN sig: ARRAY OF SHORTCHAR; sofs: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER);
		(* Алгоритм 4b: кандидат открытого ключа LM-OTS в wk.k; I — pub[pofs..pofs+16), подпись LM-OTS — sig[sofs..) *)
		VAR w, p, ls, i, j, a, cs, n, q0: INTEGER; h: Hashes.Hash;
	BEGIN
		IF ~OtsParams(typ, w, p, ls) THEN RETURN END;
		h := wk.h; n := 32;
		Put32(wk.b, 0, q); Put16(wk.b, 4, DMesg);
		h.Initialize; h.Update(pub, pofs, 16); h.Update(wk.b, 0, 6); h.Update(sig, sofs + 4, 32); h.Update(msg, 0, mlen);
		h.GetHash(wk.qc, 0);
		cs := 0;
		FOR i := 0 TO n * 8 DIV w - 1 DO cs := cs + ASH(1, w) - 1 - Coef(wk.qc, i, w) END;
		cs := (cs * ASH(1, ls)) MOD 65536;
		Put16(wk.qc, 32, cs);
		FOR j := 0 TO 15 DO wk.b[j] := pub[pofs + j] END;
		Put32(wk.b, 16, q);
		FOR i := 0 TO p - 1 DO
			a := Coef(wk.qc, i, w);
			FOR j := 0 TO 31 DO wk.k[j] := sig[sofs + 36 + 32 * i + j] END;
			Put16(wk.b, 20, i);
			FOR q0 := a TO ASH(1, w) - 2 DO
				wk.b[22] := SHORT(CHR(q0));
				FOR j := 0 TO 31 DO wk.b[23 + j] := wk.k[j] END;
				h.Initialize; h.Update(wk.b, 0, 55); h.GetHash(wk.k, 0)
			END;
			FOR j := 0 TO 31 DO wk.z[32 * i + j] := wk.k[j] END
		END;
		FOR j := 0 TO 15 DO wk.b[j] := pub[pofs + j] END;
		Put32(wk.b, 16, q); Put16(wk.b, 20, DPbl);
		h.Initialize; h.Update(wk.b, 0, 22); h.Update(wk.z, 0, 32 * p); h.GetHash(wk.k, 0)
	END OtsCandidate;

	PROCEDURE LmsVerifyAt (wk: Work; IN pub: ARRAY OF SHORTCHAR; pofs: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			IN sig: ARRAY OF SHORTCHAR; sofs, slen: INTEGER; VAR used: INTEGER): BOOLEAN;
		(* проверка подписи LMS по ключу pub[pofs..pofs+56); used — сколько байт подписи заняла *)
		VAR lt, ot, h, q, ol, i, j, node, total: INTEGER; hh: Hashes.Hash;
	BEGIN
		used := 0;
		lt := Rd32(pub, pofs); ot := Rd32(pub, pofs + 4);
		h := LmsHeight(lt); ol := OtsLen(ot);
		IF (h = 0) OR (ol = 0) THEN RETURN FALSE END;
		total := 4 + ol + 4 + 32 * h;
		IF (slen < total) OR (LEN(sig) < sofs + total) THEN RETURN FALSE END;
		q := Rd32(sig, sofs);
		IF (q < 0) OR (q >= ASH(1, h)) THEN RETURN FALSE END;
		IF (Rd32(sig, sofs + 4) # ot) OR (Rd32(sig, sofs + 4 + ol) # lt) THEN RETURN FALSE END;
		OtsCandidate(wk, ot, pub, pofs + 8, q, sig, sofs + 4, msg, mlen);
		hh := wk.h; node := ASH(1, h) + q;
		FOR j := 0 TO 15 DO wk.b[j] := pub[pofs + 8 + j] END;
		Put32(wk.b, 16, node); Put16(wk.b, 20, DLeaf);
		FOR j := 0 TO 31 DO wk.b[22 + j] := wk.k[j] END;
		hh.Initialize; hh.Update(wk.b, 0, 54); hh.GetHash(wk.k, 0);
		i := 0;
		WHILE node > 1 DO
			Put32(wk.b, 16, node DIV 2); Put16(wk.b, 20, DIntr);
			IF ODD(node) THEN
				FOR j := 0 TO 31 DO wk.b[22 + j] := sig[sofs + 8 + ol + 32 * i + j]; wk.b[54 + j] := wk.k[j] END
			ELSE
				FOR j := 0 TO 31 DO wk.b[22 + j] := wk.k[j]; wk.b[54 + j] := sig[sofs + 8 + ol + 32 * i + j] END
			END;
			hh.Initialize; hh.Update(wk.b, 0, 86); hh.GetHash(wk.k, 0);
			node := node DIV 2; INC(i)
		END;
		j := 0;
		WHILE (j < 32) & (wk.k[j] = pub[pofs + 24 + j]) DO INC(j) END;
		used := total;
		RETURN j = 32
	END LmsVerifyAt;

	PROCEDURE VerifyLms* (IN pub: ARRAY OF SHORTCHAR; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			IN sig: ARRAY OF SHORTCHAR; slen: INTEGER): BOOLEAN;
		(* одна подпись LMS: pub — 56 байт, sig — slen байт, занятых целиком *)
		VAR wk: Work; used: INTEGER;
	BEGIN
		IF (LEN(pub) < PubLms) OR (LEN(msg) < mlen) OR (mlen < 0) THEN RETURN FALSE END;
		wk := NewWork();
		RETURN LmsVerifyAt(wk, pub, 0, msg, mlen, sig, 0, slen, used) & (used = slen)
	END VerifyLms;

	PROCEDURE SigLenFor (IN pub: ARRAY OF SHORTCHAR; pofs: INTEGER): INTEGER;
		(* длина подписи LMS по типам ключа; 0 для неизвестных типов *)
		VAR h, ol: INTEGER;
	BEGIN
		h := LmsHeight(Rd32(pub, pofs)); ol := OtsLen(Rd32(pub, pofs + 4));
		IF (h = 0) OR (ol = 0) THEN RETURN 0 END;
		RETURN 4 + ol + 4 + 32 * h
	END SigLenFor;

	PROCEDURE Verify* (IN pub: ARRAY OF SHORTCHAR; plen: INTEGER; IN msg: ARRAY OF SHORTCHAR; mlen: INTEGER;
			IN sig: ARRAY OF SHORTCHAR; slen: INTEGER): BOOLEAN;
		(* подпись HSS: pub — открытый ключ HSS (60 байт), sig — подпись HSS (slen байт, занятых целиком) *)
		VAR wk: Work; levels, nspk, i, o, used, sl, j: INTEGER; key, next: ARRAY 56 OF SHORTCHAR;
	BEGIN
		IF (plen # PubHss) OR (LEN(pub) < plen) OR (LEN(msg) < mlen) OR (mlen < 0) OR (slen < 4) OR (LEN(sig) < slen) THEN RETURN FALSE END;
		levels := Rd32(pub, 0); nspk := Rd32(sig, 0);
		IF (levels < 1) OR (levels > 8) OR (nspk # levels - 1) THEN RETURN FALSE END;
		wk := NewWork();
		FOR j := 0 TO 55 DO key[j] := pub[4 + j] END;
		o := 4;
		FOR i := 1 TO nspk DO
			(* подпись уровня i-1 удостоверяет ключ уровня i, лежащий сразу за ней *)
			sl := SigLenFor(key, 0);
			IF (sl = 0) OR (slen < o + sl + PubLms) THEN RETURN FALSE END;
			FOR j := 0 TO 55 DO next[j] := sig[o + sl + j] END;
			IF ~LmsVerifyAt(wk, key, 0, next, PubLms, sig, o, slen - o, used) THEN RETURN FALSE END;
			key := next; o := o + sl + PubLms
		END;
		RETURN LmsVerifyAt(wk, key, 0, msg, mlen, sig, o, slen - o, used) & (o + used = slen)
	END Verify;

END CryptoLMS.

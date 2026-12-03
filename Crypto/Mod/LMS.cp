MODULE CryptoLMS;
(**
	LMS и HSS (RFC 8554, NIST SP 800-208): проверка подписи на хешах с состоянием, для подписи кода и пакетов.
	Только проверка: подпись требует состояния (счётчика одноразовых ключей) и делается вне процесса, на подписывающей
	стороне (аппаратный модуль или инструмент выпуска).

	Поддержаны наборы с SHA-256 и n = 32 (CNSA 2.0): LMS_SHA256_M32_H5, H10, H15, H20, H25 (типы 5..9) и
	LMOTS_SHA256_N32_W1, W2, W4, W8 (типы 1..4). Наборы SHA-256/192 и SHAKE из SP 800-208 не поддержаны: проверка
	отвергает их тип как неизвестный.

	Всё открытое: ветвления и размеры зависят только от открытого ключа, сообщения и подписи; сравнение корня — по всем
	32 байтам.

	Форматы по RFC 8554: открытый ключ LMS — тип LMS (4), тип LM-OTS (4), I (16), K (32) = 56 байт; открытый ключ HSS —
	число уровней (4) и ключ LMS верхнего уровня = 60 байт; подпись HSS — Nspk (4), затем Nspk пар (подпись LMS, ключ LMS
	следующего уровня) и подпись LMS последнего уровня. *)

	IMPORT Hashes := CryptoHashes, SHA256 := CryptoSHA256;

	CONST
		PubLms* = 56; PubHss* = 60;
		DPbl = 8080H; DMesg = 8181H; DLeaf = 8282H; DIntr = 8383H;
		MaxP = 265;

	TYPE
		Work = POINTER TO RECORD
			h: Hashes.Hash;
			b: ARRAY 96 OF SHORTCHAR;
			qc: ARRAY 34 OF SHORTCHAR;
			z: ARRAY MaxP * 32 OF SHORTCHAR;
			k: ARRAY 32 OF SHORTCHAR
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

	PROCEDURE NewWork (): Work;
		VAR wk: Work;
	BEGIN
		NEW(wk); wk.h := SHA256.NewHash();
		RETURN wk
	END NewWork;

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

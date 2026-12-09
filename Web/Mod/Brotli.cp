MODULE WebBrotli;
(** Сжатие brotli (RFC 7932) для Content-Encoding: br. Чистый код над массивами байт, без соединений.

	Decoder — полная распаковка: окно 10..24 бит, метаблоки сжатые, несжатые и с метаданными, простые и сложные
	префиксные коды, типы и счётчики блоков трёх категорий, режимы контекста литералов (LSB6, MSB6, UTF8, Signed) и
	карты контекстов (RLE нулей, обратный move-to-front), NPOSTFIX и NDIRECT, кольцо последних расстояний и короткие
	коды, статический словарь со 121 преобразованием (WebBrotliDict). Вывод растёт внутри (out), предел maxOut
	защищает от «бомбы». Деревья всех кодов метаблока — в одном пуле (растёт до размера самого большого метаблока).

	Encoder — простейший допустимый: LZ с одной хеш-таблицей (как WebZstd), один тип блока на категорию, одно дерево
	литералов и одно дерево расстояний (без контекстного моделирования), NPOSTFIX = NDIRECT = 0, код расстояния 0 для
	повтора последнего расстояния; метаблок, который не стал меньше, уходит несжатым. Статический словарь не
	используется.

	После NewDecoder и NewEncoder (и первого роста буферов) работа идёт без выделений. Записи не потокобезопасны:
	одна на нить. *)

	IMPORT S := SYSTEM, WebDeflate, D := WebBrotliDict;

	CONST
		ok* = WebDeflate.ok; errData* = WebDeflate.errData; errTruncated* = WebDeflate.errTruncated;
		errTooBig* = WebDeflate.errTooBig;

		cmdSyms = 704;
		maxLit = 256;
		treeHead = 16 + 256;		(* пул: 16 счётчиков длин (0 — признак единственного символа), 256 быстрых, символы *)

		(* упаковщик *)
		mbMax = 262144;			(* сырых байт метаблока *)
		maxCmd = mbMax DIV 4 + 2;
		hashN = 65536;
		lgwin = 22;
		maxDist = 4194304 - 16;
		maxCopy = 16777215;

		(** порчи — только для тестов (mutations) *)
		mutNoLimit* = 0;			(** распаковщик не ограничивает размер вывода *)
		mutNoTransform* = 1;		(** слово словаря без преобразования (только тело слова) *)
		mutNoRingPush* = 2;		(** явное расстояние не попадает в кольцо последних *)
		mutNoUncompressed* = 3;	(** упаковщик не переходит на несжатый метаблок, когда сжатие не помогло *)

	TYPE
		Bytes* = WebDeflate.Bytes;
		Ints = POINTER TO ARRAY OF INTEGER;

		Decoder* = POINTER TO RECORD
			out-: Bytes;						(** вывод: out[0, outLen) *)
			outLen-: INTEGER;
			maxOut: INTEGER;
			acc: LONGINT; nb, pos, end, pad: INTEGER;
			pool: Ints; poolLen: INTEGER;
			lens: ARRAY cmdSyms OF INTEGER;
			cl: ARRAY 18 OF INTEGER;
			syms: ARRAY 4 OF INTEGER;
			mtf: ARRAY 256 OF INTEGER;
			cmapL: ARRAY 256 * 64 OF BYTE;
			cmapD: ARRAY 256 * 4 OF BYTE;
			treeL, treeI, treeD: ARRAY 256 OF INTEGER;
			cmodes: ARRAY 256 OF INTEGER;
			nbt, btype, bprev, bcount, ttree, ctree: ARRAY 3 OF INTEGER;	(* категории: 0 L, 1 I, 2 D *)
			dist: ARRAY 4 OF INTEGER; dp: INTEGER;
			npostfix, ndirect: INTEGER;
			maxBack: INTEGER
		END;

		Encoder* = POINTER TO RECORD
			out-: Bytes;						(** сжатые байты: out[0, outLen) *)
			outLen-: INTEGER;
			acc: LONGINT; nacc: INTEGER;
			hash: ARRAY hashN OF INTEGER;
			epoch: INTEGER;
			nCmd: INTEGER;
			cIns, cCopy, cDist, cSym: ARRAY maxCmd OF INTEGER;	(* cDist: 0 — код расстояния 0 (последнее) *)
			last: INTEGER;
			fL, lL, kL: ARRAY 256 OF INTEGER;
			fC, lC, kC: ARRAY cmdSyms OF INTEGER;
			fD, lD, kD: ARRAY 64 OF INTEGER;
			fq, ln: ARRAY cmdSyms OF INTEGER;
			nw, par: ARRAY 2 * cmdSyms OF INTEGER;
			rl, rx: ARRAY cmdSyms + 32 OF INTEGER;			(* RLE длин: символ 0..17 и доп. биты *)
			nrl: INTEGER;
			cf, cll, ccd: ARRAY 18 OF INTEGER
		END;

	VAR
		clOrder: ARRAY 18 OF INTEGER;
		clLen, clVal: ARRAY 16 OF INTEGER;
		bcBase, bcBits: ARRAY 26 OF INTEGER;
		insBase, insBits, cpBase, cpBits: ARRAY 24 OF INTEGER;
		cellIns, cellCopy: ARRAY 11 OF INTEGER;
		mutations*: SET;

	PROCEDURE Rev (code, len: INTEGER): INTEGER;
		VAR r, i: INTEGER;
	BEGIN
		r := 0; FOR i := 1 TO len DO r := r * 2 + code MOD 2; code := code DIV 2 END;
		RETURN r
	END Rev;

	(* --- битовый поток распаковщика ---------------------------------------------------------------- *)

	PROCEDURE (d: Decoder) Fill (IN src: ARRAY OF BYTE), NEW;
	BEGIN
		WHILE d.nb <= 48 DO
			IF d.pos < d.end THEN d.acc := d.acc + ASH(LONG(src[d.pos] MOD 256), d.nb); INC(d.pos)
			ELSE INC(d.pad) END;
			INC(d.nb, 8)
		END
	END Fill;

	PROCEDURE (d: Decoder) Bits (IN src: ARRAY OF BYTE; n: INTEGER): INTEGER, NEW;
		VAR v: INTEGER;
	BEGIN
		IF n = 0 THEN RETURN 0 END;
		IF d.nb < n THEN d.Fill(src) END;
		v := SHORT(d.acc MOD ASH(LONG(1), n));
		d.acc := ASH(d.acc, -n); DEC(d.nb, n);
		RETURN v
	END Bits;

	PROCEDURE (d: Decoder) Over (): BOOLEAN, NEW;
	BEGIN
		RETURN d.pad * 8 > d.nb
	END Over;

	(* --- выход -------------------------------------------------------------------------------------- *)

	PROCEDURE (d: Decoder) Ensure (need: INTEGER): BOOLEAN, NEW;
		VAR nb: Bytes; n: INTEGER;
	BEGIN
		IF (need > d.maxOut) & ~(mutNoLimit IN mutations) THEN RETURN FALSE END;
		IF need <= LEN(d.out^) THEN RETURN TRUE END;
		n := 2 * LEN(d.out^);
		WHILE n < need DO n := 2 * n END;
		IF (n > d.maxOut) & (d.maxOut >= need) THEN n := d.maxOut END;
		NEW(nb, n);
		IF d.outLen > 0 THEN S.MOVE(S.ADR(d.out[0]), S.ADR(nb[0]), d.outLen) END;
		d.out := nb;
		RETURN TRUE
	END Ensure;

	PROCEDURE NewDecoder* (): Decoder;
		VAR d: Decoder;
	BEGIN
		NEW(d); NEW(d.out, 4096); NEW(d.pool, 65536);
		RETURN d
	END NewDecoder;

	(* --- префиксные коды ---------------------------------------------------------------------------- *)

	PROCEDURE (d: Decoder) Room (n: INTEGER), NEW;
		VAR np: Ints; m, i: INTEGER;
	BEGIN
		IF d.poolLen + n > LEN(d.pool^) THEN
			m := 2 * LEN(d.pool^); WHILE m < d.poolLen + n DO m := 2 * m END;
			NEW(np, m);
			FOR i := 0 TO d.poolLen - 1 DO np[i] := d.pool[i] END;
			d.pool := np
		END
	END Room;

	PROCEDURE (d: Decoder) Build (IN lens: ARRAY OF INTEGER; n: INTEGER): INTEGER, NEW;
		(* дерево в пул по длинам lens[0, n): результат — смещение; -1 — код неполон или переполнен *)
		VAR t, i, len, left, code, k, r, step: INTEGER; offs: ARRAY 17 OF INTEGER;
	BEGIN
		d.Room(treeHead + n);
		t := d.poolLen;
		FOR i := 0 TO 15 DO d.pool[t + i] := 0 END;
		FOR i := 0 TO n - 1 DO INC(d.pool[t + lens[i]]) END;
		left := 1;
		FOR len := 1 TO 15 DO
			left := left * 2 - d.pool[t + len];
			IF left < 0 THEN RETURN -1 END
		END;
		IF left # 0 THEN RETURN -1 END;
		d.pool[t] := 0;
		offs[1] := 0; FOR len := 1 TO 15 DO offs[len + 1] := offs[len] + d.pool[t + len] END;
		FOR i := 0 TO n - 1 DO
			IF lens[i] # 0 THEN d.pool[t + treeHead + offs[lens[i]]] := i; INC(offs[lens[i]]) END
		END;
		(* быстрая таблица на 8 бит *)
		FOR i := 0 TO 255 DO d.pool[t + 16 + i] := 0 END;
		code := 0; k := 0;
		FOR len := 1 TO 8 DO
			FOR i := 1 TO d.pool[t + len] DO
				r := Rev(code, len); step := ASH(1, len);
				WHILE r < 256 DO d.pool[t + 16 + r] := d.pool[t + treeHead + k] * 16 + len; INC(r, step) END;
				INC(code); INC(k)
			END;
			code := code * 2
		END;
		d.poolLen := t + treeHead + n;
		RETURN t
	END Build;

	PROCEDURE (d: Decoder) Single (sym: INTEGER): INTEGER, NEW;
		(* дерево из одного символа: ноль бит *)
		VAR t: INTEGER;
	BEGIN
		d.Room(treeHead);
		t := d.poolLen; d.pool[t] := -1 - sym;
		d.poolLen := t + treeHead;
		RETURN t
	END Single;

	PROCEDURE (d: Decoder) Sym (IN src: ARRAY OF BYTE; t: INTEGER): INTEGER, NEW;
		VAR e, code, first, index, len, count: INTEGER;
	BEGIN
		IF d.pool[t] < 0 THEN RETURN -1 - d.pool[t] END;
		IF d.nb < 15 THEN d.Fill(src) END;
		e := d.pool[t + 16 + SHORT(d.acc MOD 256)];
		IF e > 0 THEN
			d.acc := ASH(d.acc, -(e MOD 16)); DEC(d.nb, e MOD 16);
			RETURN e DIV 16
		END;
		code := 0; first := 0; index := 0;
		FOR len := 1 TO 15 DO
			code := code + SHORT(d.acc MOD 2); d.acc := ASH(d.acc, -1); DEC(d.nb);
			count := d.pool[t + len];
			IF code - count < first THEN RETURN d.pool[t + treeHead + index + code - first] END;
			INC(index, count); INC(first, count);
			first := first * 2; code := code * 2
		END;
		RETURN 0		(* полный код сюда не доходит *)
	END Sym;

	PROCEDURE (d: Decoder) Code (IN src: ARRAY OF BYTE; alpha: INTEGER; OUT t: INTEGER): BOOLEAN, NEW;
		(* префиксный код алфавита alpha (RFC 7932, 3.4–3.5) *)
		VAR hskip, nsym, abits, i, j, space, num, v, len, clt, sym, prev, rep, repLen, old, delta, extra, newLen: INTEGER;
	BEGIN
		t := -1;
		hskip := d.Bits(src, 2);
		IF hskip = 1 THEN
			nsym := d.Bits(src, 2) + 1;
			abits := 0; WHILE ASH(1, abits) < alpha DO INC(abits) END;
			FOR i := 0 TO nsym - 1 DO
				d.syms[i] := d.Bits(src, abits);
				IF d.syms[i] >= alpha THEN RETURN FALSE END;
				FOR j := 0 TO i - 1 DO IF d.syms[j] = d.syms[i] THEN RETURN FALSE END END
			END;
			IF nsym = 1 THEN t := d.Single(d.syms[0]); RETURN TRUE END;
			FOR i := 0 TO alpha - 1 DO d.lens[i] := 0 END;
			IF nsym = 2 THEN d.lens[d.syms[0]] := 1; d.lens[d.syms[1]] := 1
			ELSIF nsym = 3 THEN d.lens[d.syms[0]] := 1; d.lens[d.syms[1]] := 2; d.lens[d.syms[2]] := 2
			ELSIF d.Bits(src, 1) = 0 THEN FOR i := 0 TO 3 DO d.lens[d.syms[i]] := 2 END
			ELSE d.lens[d.syms[0]] := 1; d.lens[d.syms[1]] := 2; d.lens[d.syms[2]] := 3; d.lens[d.syms[3]] := 3 END;
			t := d.Build(d.lens, alpha);
			RETURN t >= 0
		END;
		(* сложный код: длины кода длин *)
		FOR i := 0 TO 17 DO d.cl[i] := 0 END;
		space := 32; num := 0; i := hskip;
		WHILE (i < 18) & (space > 0) DO
			IF d.nb < 4 THEN d.Fill(src) END;
			v := SHORT(d.acc MOD 16);
			len := clLen[v]; d.acc := ASH(d.acc, -len); DEC(d.nb, len);
			v := clVal[v];
			d.cl[clOrder[i]] := v;
			IF v # 0 THEN DEC(space, ASH(32, -v)); INC(num) END;
			INC(i)
		END;
		IF (num # 1) & (space # 0) THEN RETURN FALSE END;
		IF num = 1 THEN
			i := 0; WHILE d.cl[i] = 0 DO INC(i) END;
			clt := d.Single(i)
		ELSE
			clt := d.Build(d.cl, 18);
			IF clt < 0 THEN RETURN FALSE END
		END;
		FOR i := 0 TO alpha - 1 DO d.lens[i] := 0 END;
		prev := 8; rep := 0; repLen := 0; space := 32768; sym := 0;
		WHILE (sym < alpha) & (space > 0) DO
			IF d.Over() THEN RETURN FALSE END;
			len := d.Sym(src, clt);
			IF len < 16 THEN
				rep := 0; d.lens[sym] := len; INC(sym);
				IF len # 0 THEN prev := len; DEC(space, ASH(32768, -len)) END
			ELSE
				IF len = 16 THEN extra := 2; newLen := prev ELSE extra := 3; newLen := 0 END;
				IF repLen # newLen THEN rep := 0; repLen := newLen END;
				old := rep;
				IF rep > 0 THEN rep := ASH(rep - 2, extra) END;
				rep := rep + d.Bits(src, extra) + 3;
				delta := rep - old;
				IF sym + delta > alpha THEN RETURN FALSE END;
				FOR j := 0 TO delta - 1 DO d.lens[sym + j] := repLen END;
				INC(sym, delta);
				IF repLen # 0 THEN DEC(space, ASH(delta, 15 - repLen)) END
			END
		END;
		IF space # 0 THEN RETURN FALSE END;
		d.poolLen := clt;		(* дерево длин больше не нужно *)
		t := d.Build(d.lens, alpha);
		RETURN t >= 0
	END Code;

	PROCEDURE (d: Decoder) VarU8 (IN src: ARRAY OF BYTE): INTEGER, NEW;
		VAR n: INTEGER;
	BEGIN
		IF d.Bits(src, 1) = 0 THEN RETURN 0 END;
		n := d.Bits(src, 3);
		IF n = 0 THEN RETURN 1 END;
		RETURN ASH(1, n) + d.Bits(src, n)
	END VarU8;

	PROCEDURE (d: Decoder) Count (IN src: ARRAY OF BYTE; t: INTEGER): INTEGER, NEW;
		VAR c: INTEGER;
	BEGIN
		c := d.Sym(src, t);
		RETURN bcBase[c] + d.Bits(src, bcBits[c])
	END Count;

	PROCEDURE (d: Decoder) Switch (IN src: ARRAY OF BYTE; k: INTEGER), NEW;
		(* новый блок категории k *)
		VAR c, t: INTEGER;
	BEGIN
		c := d.Sym(src, d.ttree[k]);
		IF c = 0 THEN t := d.bprev[k]
		ELSIF c = 1 THEN t := d.btype[k] + 1; IF t >= d.nbt[k] THEN DEC(t, d.nbt[k]) END
		ELSE t := c - 2 END;
		IF t >= d.nbt[k] THEN t := 0 END;		(* код вне алфавита сюда не попадает: алфавит nbt + 2 *)
		d.bprev[k] := d.btype[k]; d.btype[k] := t;
		d.bcount[k] := d.Count(src, d.ctree[k])
	END Switch;

	PROCEDURE (d: Decoder) Map (IN src: ARRAY OF BYTE; VAR map: ARRAY OF BYTE; size: INTEGER; OUT ntrees: INTEGER): BOOLEAN, NEW;
		VAR rlemax, t, i, sym, reps, k, v: INTEGER;
	BEGIN
		ntrees := d.VarU8(src) + 1;
		IF ntrees < 2 THEN FOR i := 0 TO size - 1 DO map[i] := 0 END; RETURN TRUE END;
		IF d.Bits(src, 1) = 1 THEN rlemax := d.Bits(src, 4) + 1 ELSE rlemax := 0 END;
		IF ~d.Code(src, ntrees + rlemax, t) THEN RETURN FALSE END;
		i := 0;
		WHILE i < size DO
			IF d.Over() THEN RETURN FALSE END;
			sym := d.Sym(src, t);
			IF sym = 0 THEN map[i] := 0; INC(i)
			ELSIF sym <= rlemax THEN
				reps := ASH(1, sym) + d.Bits(src, sym);
				IF i + reps > size THEN RETURN FALSE END;
				FOR k := 1 TO reps DO map[i] := 0; INC(i) END
			ELSE map[i] := SHORT(SHORT(sym - rlemax)); INC(i) END
		END;
		IF d.Bits(src, 1) = 1 THEN
			FOR i := 0 TO 255 DO d.mtf[i] := i END;
			FOR i := 0 TO size - 1 DO
				k := map[i] MOD 256; v := d.mtf[k];
				map[i] := SHORT(SHORT(v));
				WHILE k > 0 DO d.mtf[k] := d.mtf[k - 1]; DEC(k) END;
				d.mtf[0] := v
			END
		END;
		FOR i := 0 TO size - 1 DO IF map[i] MOD 256 >= ntrees THEN RETURN FALSE END END;
		RETURN TRUE
	END Map;

	(* --- словарь ------------------------------------------------------------------------------------ *)

	PROCEDURE (d: Decoder) Word (len, wordId: INTEGER): INTEGER, NEW;
		VAR nd, idx, tr, off, k, p, q, n, from, cut, step, v: INTEGER;
	BEGIN
		IF (len < 4) OR (len > 24) THEN RETURN errData END;
		nd := D.ndBits[len];
		idx := wordId MOD ASH(1, nd); tr := wordId DIV ASH(1, nd);
		IF tr >= D.nTransforms THEN RETURN errData END;
		off := D.offset[len] + idx * len;
		IF mutNoTransform IN mutations THEN tr := 0 END;
		k := D.kind[tr]; from := 0; n := len;
		IF (k >= 1) & (k <= 9) THEN cut := k; IF cut > n THEN cut := n END; DEC(n, cut)
		ELSIF k >= 12 THEN cut := k - 11; IF cut > n THEN cut := n END; from := cut; DEC(n, cut) END;
		IF ~d.Ensure(d.outLen + D.prefix[tr, 0] + n + D.suffix[tr, 0]) THEN RETURN errTooBig END;
		p := d.outLen;
		FOR q := 1 TO D.prefix[tr, 0] DO d.out[p] := D.prefix[tr, q]; INC(p) END;
		q := p;
		IF n > 0 THEN S.MOVE(S.ADR(D.data[off + from]), S.ADR(d.out[p]), n); INC(p, n) END;
		IF (k = 10) OR (k = 11) THEN
			WHILE q < p DO
				v := d.out[q] MOD 256;
				IF v < 0C0H THEN
					IF (v >= 97) & (v <= 122) THEN d.out[q] := SHORT(SHORT(v - 32)) END;
					step := 1
				ELSIF v < 0E0H THEN
					IF q + 1 < p THEN d.out[q + 1] := SHORT(SHORT(ORD(BITS(d.out[q + 1] MOD 256) / {5}))) END;
					step := 2
				ELSE
					IF q + 2 < p THEN d.out[q + 2] := SHORT(SHORT(ORD(BITS(d.out[q + 2] MOD 256) / {0, 2}))) END;
					step := 3
				END;
				IF k = 10 THEN q := p ELSE INC(q, step) END
			END
		END;
		FOR q := 1 TO D.suffix[tr, 0] DO d.out[p] := D.suffix[tr, q]; INC(p) END;
		d.outLen := p;
		RETURN ok
	END Word;

	(* --- метаблок ----------------------------------------------------------------------------------- *)

	PROCEDURE (d: Decoder) Header (IN src: ARRAY OF BYTE; k: INTEGER): BOOLEAN, NEW;
	BEGIN
		d.nbt[k] := d.VarU8(src) + 1; d.btype[k] := 0; d.bprev[k] := 1;
		IF d.nbt[k] >= 2 THEN
			IF ~d.Code(src, d.nbt[k] + 2, d.ttree[k]) OR ~d.Code(src, 26, d.ctree[k]) THEN RETURN FALSE END;
			d.bcount[k] := d.Count(src, d.ctree[k])
		ELSE d.bcount[k] := MAX(INTEGER) END;
		RETURN TRUE
	END Header;

	PROCEDURE (d: Decoder) Meta (IN src: ARRAY OF BYTE; mlen: INTEGER): INTEGER, NEW;
		VAR i, ntl, ntd, alpha, endOut, cmd, cell, ins, cpy, ic, cc, lit, p1, p2, ctx, mode, dc, dist, dctx, maxD, k,
			hcode, nbits, offset, o: INTEGER; implicit: BOOLEAN; res: INTEGER;
	BEGIN
		d.poolLen := 0;
		FOR k := 0 TO 2 DO IF ~d.Header(src, k) THEN RETURN errData END END;
		d.npostfix := d.Bits(src, 2); d.ndirect := ASH(d.Bits(src, 4), d.npostfix);
		FOR i := 0 TO d.nbt[0] - 1 DO d.cmodes[i] := d.Bits(src, 2) END;
		IF ~d.Map(src, d.cmapL, 64 * d.nbt[0], ntl) OR ~d.Map(src, d.cmapD, 4 * d.nbt[2], ntd) THEN RETURN errData END;
		FOR i := 0 TO ntl - 1 DO IF ~d.Code(src, maxLit, d.treeL[i]) THEN RETURN errData END END;
		FOR i := 0 TO d.nbt[1] - 1 DO IF ~d.Code(src, cmdSyms, d.treeI[i]) THEN RETURN errData END END;
		alpha := 16 + d.ndirect + ASH(48, d.npostfix);
		FOR i := 0 TO ntd - 1 DO IF ~d.Code(src, alpha, d.treeD[i]) THEN RETURN errData END END;
		IF d.Over() THEN RETURN errTruncated END;
		endOut := d.outLen + mlen;
		IF ~d.Ensure(endOut) THEN RETURN errTooBig END;
		WHILE d.outLen < endOut DO
			IF d.Over() THEN RETURN errTruncated END;
			IF d.bcount[1] = 0 THEN d.Switch(src, 1) END;
			DEC(d.bcount[1]);
			cmd := d.Sym(src, d.treeI[d.btype[1]]);
			cell := cmd DIV 64;
			ic := cellIns[cell] + cmd DIV 8 MOD 8; cc := cellCopy[cell] + cmd MOD 8;
			implicit := cell < 2;
			ins := insBase[ic] + d.Bits(src, insBits[ic]);
			cpy := cpBase[cc] + d.Bits(src, cpBits[cc]);
			IF d.outLen + ins > endOut THEN RETURN errData END;
			IF ins > 0 THEN
				IF d.outLen > 0 THEN p1 := d.out[d.outLen - 1] MOD 256 ELSE p1 := 0 END;
				IF d.outLen > 1 THEN p2 := d.out[d.outLen - 2] MOD 256 ELSE p2 := 0 END;
				FOR i := 1 TO ins DO
					IF d.bcount[0] = 0 THEN d.Switch(src, 0) END;
					DEC(d.bcount[0]);
					mode := d.cmodes[d.btype[0]] * 512;
					ctx := ORD(BITS(D.ctx[mode + p1] MOD 256) + BITS(D.ctx[mode + 256 + p2] MOD 256));
					lit := d.Sym(src, d.treeL[d.cmapL[d.btype[0] * 64 + ctx] MOD 256]);
					d.out[d.outLen] := SHORT(SHORT(lit)); INC(d.outLen);
					p2 := p1; p1 := lit
				END;
				IF d.Over() THEN RETURN errTruncated END
			END;
			IF d.outLen >= endOut THEN RETURN ok END;
			IF implicit THEN dist := d.dist[d.dp MOD 4]; dc := 0
			ELSE
				IF d.bcount[2] = 0 THEN d.Switch(src, 2) END;
				DEC(d.bcount[2]);
				IF cpy > 4 THEN dctx := 3 ELSE dctx := cpy - 2 END;
				dc := d.Sym(src, d.treeD[d.cmapD[d.btype[2] * 4 + dctx] MOD 256]);
				IF dc < 16 THEN
					o := d.dp;		(* d.dist[o MOD 4] — последнее *)
					CASE dc OF
					| 0: dist := d.dist[o MOD 4]
					| 1: dist := d.dist[(o + 3) MOD 4]
					| 2: dist := d.dist[(o + 2) MOD 4]
					| 3: dist := d.dist[(o + 1) MOD 4]
					| 4: dist := d.dist[o MOD 4] - 1
					| 5: dist := d.dist[o MOD 4] + 1
					| 6: dist := d.dist[o MOD 4] - 2
					| 7: dist := d.dist[o MOD 4] + 2
					| 8: dist := d.dist[o MOD 4] - 3
					| 9: dist := d.dist[o MOD 4] + 3
					| 10: dist := d.dist[(o + 3) MOD 4] - 1
					| 11: dist := d.dist[(o + 3) MOD 4] + 1
					| 12: dist := d.dist[(o + 3) MOD 4] - 2
					| 13: dist := d.dist[(o + 3) MOD 4] + 2
					| 14: dist := d.dist[(o + 3) MOD 4] - 3
					| 15: dist := d.dist[(o + 3) MOD 4] + 3
					END;
					IF dist <= 0 THEN RETURN errData END
				ELSIF dc < 16 + d.ndirect THEN dist := dc - 15
				ELSE
					k := dc - d.ndirect - 16;
					nbits := 1 + ASH(k, -(d.npostfix + 1));
					hcode := ASH(k, -d.npostfix);
					offset := ASH(2 + hcode MOD 2, nbits) - 4;
					dist := ASH(offset + d.Bits(src, nbits), d.npostfix) + k MOD ASH(1, d.npostfix) + d.ndirect + 1
				END
			END;
			maxD := d.outLen; IF maxD > d.maxBack THEN maxD := d.maxBack END;
			IF dist > maxD THEN
				(* статический словарь; в кольцо не попадает *)
				res := d.Word(cpy, dist - maxD - 1);
				IF res # ok THEN RETURN res END;
				IF d.outLen > endOut THEN RETURN errData END
			ELSE
				IF (dc # 0) & ~(mutNoRingPush IN mutations) THEN d.dp := (d.dp + 1) MOD 4; d.dist[d.dp] := dist END;
				IF d.outLen + cpy > endOut THEN RETURN errData END;
				o := d.outLen - dist;
				IF dist >= cpy THEN S.MOVE(S.ADR(d.out[o]), S.ADR(d.out[d.outLen]), cpy)
				ELSE FOR i := 0 TO cpy - 1 DO d.out[d.outLen + i] := d.out[o + i] END END;
				INC(d.outLen, cpy)
			END
		END;
		RETURN ok
	END Meta;

	PROCEDURE (d: Decoder) Decode* (IN src: ARRAY OF BYTE; beg, len, maxOut: INTEGER): INTEGER, NEW;
		(** Распаковать поток brotli src[beg, beg+len). Результат — out[0, outLen). maxOut — наибольший размер вывода. *)
		VAR wbits, n, last, mn, mlen, i, skip, res, v: INTEGER;
	BEGIN
		d.outLen := 0; d.maxOut := maxOut;
		d.acc := 0; d.nb := 0; d.pos := beg; d.end := beg + len; d.pad := 0;
		IF len = 0 THEN RETURN errTruncated END;
		(* WBITS *)
		IF d.Bits(src, 1) = 0 THEN wbits := 16
		ELSE
			n := d.Bits(src, 3);
			IF n # 0 THEN wbits := 17 + n
			ELSE
				n := d.Bits(src, 3);
				IF n = 1 THEN RETURN errData ELSIF n = 0 THEN wbits := 17 ELSE wbits := 8 + n END
			END
		END;
		d.maxBack := ASH(1, wbits) - 16;
		d.dist[0] := 16; d.dist[1] := 15; d.dist[2] := 11; d.dist[3] := 4; d.dp := 3;
		LOOP
			last := d.Bits(src, 1);
			IF (last = 1) & (d.Bits(src, 1) = 1) THEN EXIT END;
			mn := d.Bits(src, 2);
			IF mn = 3 THEN
				(* метаданные *)
				IF d.Bits(src, 1) # 0 THEN RETURN errData END;
				n := d.Bits(src, 2); skip := 0;
				FOR i := 0 TO n - 1 DO
					v := d.Bits(src, 8);
					IF (i + 1 = n) & (n > 1) & (v = 0) THEN RETURN errData END;
					INC(skip, ASH(v, 8 * i))
				END;
				IF n > 0 THEN INC(skip) END;
				IF d.Bits(src, d.nb MOD 8) # 0 THEN RETURN errData END;
				(* непрочитанные целые байты аккумулятора вернуть входу *)
				IF d.Over() THEN RETURN errTruncated END;
				d.pos := d.pos - (d.nb DIV 8 - d.pad); d.acc := 0; d.nb := 0; d.pad := 0;
				IF d.pos + skip > d.end THEN RETURN errTruncated END;
				INC(d.pos, skip);
				IF last = 1 THEN EXIT END
			ELSE
				n := mn + 4; mlen := 0;
				FOR i := 0 TO n - 1 DO
					v := d.Bits(src, 4);
					IF (i + 1 = n) & (n > 4) & (v = 0) THEN RETURN errData END;
					INC(mlen, ASH(v, 4 * i))
				END;
				INC(mlen);
				IF (last = 0) & (d.Bits(src, 1) = 1) THEN
					(* несжатый *)
					IF d.Bits(src, d.nb MOD 8) # 0 THEN RETURN errData END;
					IF d.Over() THEN RETURN errTruncated END;
					d.pos := d.pos - (d.nb DIV 8 - d.pad); d.acc := 0; d.nb := 0; d.pad := 0;
					IF d.pos + mlen > d.end THEN RETURN errTruncated END;
					IF ~d.Ensure(d.outLen + mlen) THEN RETURN errTooBig END;
					S.MOVE(S.ADR(src[d.pos]), S.ADR(d.out[d.outLen]), mlen);
					INC(d.outLen, mlen); INC(d.pos, mlen)
				ELSE
					res := d.Meta(src, mlen);
					IF res # ok THEN RETURN res END;
					IF last = 1 THEN EXIT END
				END
			END;
			IF d.Over() THEN RETURN errTruncated END
		END;
		IF d.Over() THEN RETURN errTruncated END;
		(* хвост последнего байта — нули, за потоком данных нет *)
		IF d.Bits(src, d.nb MOD 8) # 0 THEN RETURN errData END;
		IF d.pos - (d.nb DIV 8 - d.pad) # d.end THEN RETURN errData END;
		RETURN ok
	END Decode;

	(* --- упаковщик ---------------------------------------------------------------------------------- *)

	PROCEDURE NewEncoder* (): Encoder;
		VAR e: Encoder;
	BEGIN
		NEW(e); NEW(e.out, 16384); e.epoch := 1;
		RETURN e
	END NewEncoder;

	PROCEDURE (e: Encoder) Reserve (n: INTEGER), NEW;
		VAR nb: Bytes; m: INTEGER;
	BEGIN
		IF e.outLen + n > LEN(e.out^) THEN
			m := 2 * LEN(e.out^);
			WHILE m < e.outLen + n DO m := 2 * m END;
			NEW(nb, m);
			IF e.outLen > 0 THEN S.MOVE(S.ADR(e.out[0]), S.ADR(nb[0]), e.outLen) END;
			e.out := nb
		END
	END Reserve;

	PROCEDURE (e: Encoder) Bits (v, n: INTEGER), NEW;
	BEGIN
		IF n = 0 THEN RETURN END;
		e.acc := e.acc + ASH(LONG(v) MOD ASH(LONG(1), n), e.nacc); INC(e.nacc, n);
		WHILE e.nacc >= 8 DO
			e.out[e.outLen] := SHORT(SHORT(SHORT(e.acc MOD 256))); INC(e.outLen);
			e.acc := ASH(e.acc, -8); DEC(e.nacc, 8)
		END
	END Bits;

	PROCEDURE (e: Encoder) Align, NEW;
	BEGIN
		IF e.nacc > 0 THEN e.Bits(0, 8 - e.nacc) END
	END Align;

	PROCEDURE (e: Encoder) Lens (VAR freq, lens: ARRAY OF INTEGER; n, limit: INTEGER), NEW;
		(* длины кода Хаффмана по частотам, не длиннее limit; символов с частотой > 0 не меньше двух *)
		VAR i, k, cnt, a, b, node, l, maxL: INTEGER;
	BEGIN
		LOOP
			cnt := 0;
			FOR i := 0 TO n - 1 DO
				IF freq[i] > 0 THEN e.nw[i] := freq[i]; INC(cnt) ELSE e.nw[i] := -1 END;
				e.par[i] := -1
			END;
			node := n;
			WHILE cnt > 1 DO
				a := -1; b := -1;
				FOR k := 0 TO node - 1 DO
					IF e.nw[k] >= 0 THEN
						IF (a < 0) OR (e.nw[k] < e.nw[a]) THEN b := a; a := k
						ELSIF (b < 0) OR (e.nw[k] < e.nw[b]) THEN b := k END
					END
				END;
				e.nw[node] := e.nw[a] + e.nw[b]; e.par[node] := -1;
				e.par[a] := node; e.par[b] := node; e.nw[a] := -1; e.nw[b] := -1;
				INC(node); DEC(cnt)
			END;
			maxL := 0;
			FOR i := 0 TO n - 1 DO
				IF freq[i] > 0 THEN
					l := 0; k := i; WHILE e.par[k] >= 0 DO k := e.par[k]; INC(l) END;
					lens[i] := l; IF l > maxL THEN maxL := l END
				ELSE lens[i] := 0 END
			END;
			IF maxL <= limit THEN EXIT END;
			FOR i := 0 TO n - 1 DO IF freq[i] > 0 THEN freq[i] := freq[i] DIV 2 + 1 END END
		END
	END Lens;

	PROCEDURE Codes (IN lens: ARRAY OF INTEGER; n: INTEGER; VAR codes: ARRAY OF INTEGER);
		(* канонические коды, развёрнутые для записи младшим битом вперёд *)
		VAR cnt, next: ARRAY 17 OF INTEGER; i, code, len: INTEGER;
	BEGIN
		FOR i := 0 TO 16 DO cnt[i] := 0 END;
		FOR i := 0 TO n - 1 DO INC(cnt[lens[i]]) END;
		cnt[0] := 0; code := 0;
		FOR len := 1 TO 16 DO code := (code + cnt[len - 1]) * 2; next[len] := code END;
		FOR i := 0 TO n - 1 DO
			IF lens[i] > 0 THEN codes[i] := Rev(next[lens[i]], lens[i]); INC(next[lens[i]]) END
		END
	END Codes;

	PROCEDURE (e: Encoder) Zeros (reps: INTEGER), NEW;
		(* серия нулевых длин (как brotli: код 17 цепочкой) *)
		VAR start, i, t: INTEGER;
	BEGIN
		IF reps = 11 THEN e.rl[e.nrl] := 0; e.rx[e.nrl] := 0; INC(e.nrl); DEC(reps) END;
		IF reps < 3 THEN
			FOR i := 1 TO reps DO e.rl[e.nrl] := 0; e.rx[e.nrl] := 0; INC(e.nrl) END
		ELSE
			DEC(reps, 3); start := e.nrl;
			LOOP
				e.rl[e.nrl] := 17; e.rx[e.nrl] := reps MOD 8; INC(e.nrl);
				reps := reps DIV 8;
				IF reps = 0 THEN EXIT END;
				DEC(reps)
			END;
			i := start; t := e.nrl - 1;
			WHILE i < t DO
				reps := e.rx[i]; e.rx[i] := e.rx[t]; e.rx[t] := reps;
				INC(i); DEC(t)
			END
		END
	END Zeros;

	PROCEDURE (e: Encoder) Tree (VAR freq, lens, codes: ARRAY OF INTEGER; n: INTEGER), NEW;
		(* префиксный код алфавита n по частотам: длины, коды и его запись *)
		VAR i, k, used, s0, abits, z, last, num, space: INTEGER;
	BEGIN
		used := 0; s0 := 0;
		FOR i := 0 TO n - 1 DO IF freq[i] > 0 THEN INC(used); IF used = 1 THEN s0 := i END END END;
		IF used <= 1 THEN
			(* простой код из одного символа: ноль бит *)
			abits := 0; WHILE ASH(1, abits) < n DO INC(abits) END;
			e.Bits(1, 2); e.Bits(0, 2); e.Bits(s0, abits);
			FOR i := 0 TO n - 1 DO lens[i] := 0; codes[i] := 0 END;
			RETURN
		END;
		FOR i := 0 TO n - 1 DO e.fq[i] := freq[i] END;
		e.Lens(e.fq, lens, n, 15);
		Codes(lens, n, codes);
		(* длины: RLE нулей, хвостовые нули не пишутся *)
		last := n - 1; WHILE lens[last] = 0 DO DEC(last) END;
		e.nrl := 0; i := 0;
		WHILE i <= last DO
			IF lens[i] = 0 THEN
				z := 0; WHILE lens[i + z] = 0 DO INC(z) END;
				e.Zeros(z); INC(i, z)
			ELSE e.rl[e.nrl] := lens[i]; e.rx[e.nrl] := 0; INC(e.nrl); INC(i) END
		END;
		FOR i := 0 TO 17 DO e.cf[i] := 0 END;
		FOR i := 0 TO e.nrl - 1 DO INC(e.cf[e.rl[i]]) END;
		num := 0; FOR i := 0 TO 17 DO IF e.cf[i] > 0 THEN INC(num) END END;
		IF num = 1 THEN
			FOR i := 0 TO 17 DO e.cll[i] := 0 END;
			FOR i := 0 TO 17 DO IF e.cf[i] > 0 THEN e.cll[i] := 1 END END;
			FOR i := 0 TO 17 DO e.ccd[i] := 0 END
		ELSE
			e.Lens(e.cf, e.cll, 18, 5);
			Codes(e.cll, 18, e.ccd)
		END;
		e.Bits(0, 2);		(* HSKIP 0 *)
		space := 32; k := 0;
		WHILE (k < 18) & ((space > 0) OR (num = 1)) DO
			i := e.cll[clOrder[k]];
			CASE i OF
			| 0: e.Bits(0, 2) | 1: e.Bits(7, 4) | 2: e.Bits(3, 3) | 3: e.Bits(2, 2) | 4: e.Bits(1, 2) | 5: e.Bits(15, 4)
			END;
			IF i # 0 THEN DEC(space, ASH(32, -i)) END;
			INC(k)
		END;
		FOR i := 0 TO e.nrl - 1 DO
			IF num > 1 THEN e.Bits(e.ccd[e.rl[i]], e.cll[e.rl[i]]) END;
			IF e.rl[i] = 17 THEN e.Bits(e.rx[i], 3) END
		END
	END Tree;

	PROCEDURE InsCode (n: INTEGER): INTEGER;
		VAR c: INTEGER;
	BEGIN
		c := 23; WHILE insBase[c] > n DO DEC(c) END; RETURN c
	END InsCode;

	PROCEDURE CopyCode (n: INTEGER): INTEGER;
		VAR c: INTEGER;
	BEGIN
		c := 23; WHILE cpBase[c] > n DO DEC(c) END; RETURN c
	END CopyCode;

	PROCEDURE CmdSym (ic, cc: INTEGER; implicit: BOOLEAN): INTEGER;
		VAR base: INTEGER;
	BEGIN
		IF implicit & (ic < 8) & (cc < 16) THEN
			IF cc < 8 THEN base := 0 ELSE base := 64 END
		ELSIF ic < 8 THEN
			IF cc < 8 THEN base := 128 ELSIF cc < 16 THEN base := 192 ELSE base := 384 END
		ELSIF ic < 16 THEN
			IF cc < 8 THEN base := 256 ELSIF cc < 16 THEN base := 320 ELSE base := 512 END
		ELSE
			IF cc < 8 THEN base := 448 ELSIF cc < 16 THEN base := 576 ELSE base := 640 END
		END;
		RETURN base + (ic MOD 8) * 8 + cc MOD 8
	END CmdSym;

	PROCEDURE DistCode (dist: INTEGER; OUT code, nbits, extra: INTEGER);
		(* NPOSTFIX = NDIRECT = 0 *)
		VAR x, hb, pre: INTEGER;
	BEGIN
		x := dist + 3; hb := 0; WHILE ASH(x, -(hb + 1)) > 0 DO INC(hb) END;
		nbits := hb - 1; pre := ASH(x, -nbits) MOD 2;
		code := 16 + 2 * (nbits - 1) + pre;
		extra := x - ASH(2 + pre, nbits)
	END DistCode;

	PROCEDURE (e: Encoder) Header (mlen: INTEGER; uncompressed: BOOLEAN), NEW;
		VAR n, i: INTEGER;
	BEGIN
		e.Bits(0, 1);		(* ISLAST = 0: поток кончает пустой последний метаблок *)
		n := 4; WHILE (n < 6) & (mlen - 1 >= ASH(1, 4 * n)) DO INC(n) END;
		e.Bits(n - 4, 2);
		FOR i := 0 TO n - 1 DO e.Bits(ASH(mlen - 1, -4 * i) MOD 16, 4) END;
		IF uncompressed THEN e.Bits(1, 1) ELSE e.Bits(0, 1) END
	END Header;

	PROCEDURE (e: Encoder) Meta (IN src: ARRAY OF BYTE; beg, bs, be: INTEGER), NEW;
		(* метаблок src[bs, be); ссылки — не раньше beg *)
		VAR i, anchor, lim, h, v, w, cand, m, hp, k, ic, cc, dc, nbits, extra, p, n, saveLen, saveN: INTEGER;
			saveAcc: LONGINT; dist, saveLast: INTEGER;
	BEGIN
		e.nCmd := 0; saveLast := e.last;
		FOR i := 0 TO 255 DO e.fL[i] := 0 END;
		FOR i := 0 TO cmdSyms - 1 DO e.fC[i] := 0 END;
		FOR i := 0 TO 63 DO e.fD[i] := 0 END;
		i := bs; anchor := bs; lim := be - 4;
		WHILE i < lim DO
			S.MOVE(S.ADR(src[i]), S.ADR(v), 4);
			h := ORD(BITS(v * 9E3779B1H)) DIV 65536 MOD hashN;
			cand := e.hash[h] - e.epoch + beg; e.hash[h] := i - beg + e.epoch;
			IF (cand >= beg) & (cand < i) & (i - cand <= maxDist) THEN S.MOVE(S.ADR(src[cand]), S.ADR(w), 4) ELSE w := v + 1 END;
			IF w = v THEN
				m := 4;
				WHILE (i + m < be) & (m < maxCopy) & (src[cand + m] = src[i + m]) DO INC(m) END;
				WHILE (i > anchor) & (cand > beg) & (src[i - 1] = src[cand - 1]) DO DEC(i); DEC(cand); INC(m) END;
				dist := i - cand;
				e.cIns[e.nCmd] := i - anchor; e.cCopy[e.nCmd] := m;
				IF dist = e.last THEN e.cDist[e.nCmd] := 0 ELSE e.cDist[e.nCmd] := dist; e.last := dist END;
				FOR k := anchor TO i - 1 DO INC(e.fL[src[k] MOD 256]) END;
				INC(e.nCmd);
				INC(i, m); anchor := i;
				IF i - 2 < lim THEN
					hp := i - 2; S.MOVE(S.ADR(src[hp]), S.ADR(v), 4);
					e.hash[ORD(BITS(v * 9E3779B1H)) DIV 65536 MOD hashN] := hp - beg + e.epoch
				END
			ELSE INC(i, 1 + (i - anchor) DIV 128) END
		END;
		IF anchor < be THEN
			e.cIns[e.nCmd] := be - anchor; e.cCopy[e.nCmd] := 2; e.cDist[e.nCmd] := -1;
			FOR k := anchor TO be - 1 DO INC(e.fL[src[k] MOD 256]) END;
			INC(e.nCmd)
		END;
		(* символы команд и расстояний *)
		FOR k := 0 TO e.nCmd - 1 DO
			ic := InsCode(e.cIns[k]); cc := CopyCode(e.cCopy[k]);
			e.cSym[k] := CmdSym(ic, cc, e.cDist[k] <= 0);
			INC(e.fC[e.cSym[k]]);
			IF (e.cSym[k] >= 128) & (e.cDist[k] >= 0) THEN
				IF e.cDist[k] = 0 THEN INC(e.fD[0]) ELSE DistCode(e.cDist[k], dc, nbits, extra); INC(e.fD[dc]) END
			END
		END;
		n := be - bs;
		e.Reserve(4 * n + 8192);
		saveLen := e.outLen; saveAcc := e.acc; saveN := e.nacc;
		e.Header(n, FALSE);
		e.Bits(0, 1); e.Bits(0, 1); e.Bits(0, 1);		(* NBLTYPES L, I, D = 1 *)
		e.Bits(0, 2); e.Bits(0, 4);						(* NPOSTFIX, NDIRECT *)
		e.Bits(0, 2);									(* режим контекста: LSB6 *)
		e.Bits(0, 1); e.Bits(0, 1);						(* NTREESL, NTREESD = 1 *)
		e.Tree(e.fL, e.lL, e.kL, 256);
		e.Tree(e.fC, e.lC, e.kC, cmdSyms);
		e.Tree(e.fD, e.lD, e.kD, 64);
		p := bs;
		FOR k := 0 TO e.nCmd - 1 DO
			ic := InsCode(e.cIns[k]); cc := CopyCode(e.cCopy[k]);
			e.Bits(e.kC[e.cSym[k]], e.lC[e.cSym[k]]);
			e.Bits(e.cIns[k] - insBase[ic], insBits[ic]);
			e.Bits(e.cCopy[k] - cpBase[cc], cpBits[cc]);
			FOR i := p TO p + e.cIns[k] - 1 DO e.Bits(e.kL[src[i] MOD 256], e.lL[src[i] MOD 256]) END;
			INC(p, e.cIns[k]);
			IF e.cDist[k] >= 0 THEN
				IF e.cSym[k] >= 128 THEN
					IF e.cDist[k] = 0 THEN e.Bits(e.kD[0], e.lD[0])
					ELSE DistCode(e.cDist[k], dc, nbits, extra); e.Bits(e.kD[dc], e.lD[dc]); e.Bits(extra, nbits) END
				END;
				INC(p, e.cCopy[k])
			END
		END;
		ASSERT(p = be, 100);
		IF (e.outLen - saveLen >= n) & ~(mutNoUncompressed IN mutations) THEN
			(* не сжалось: несжатый метаблок *)
			e.outLen := saveLen; e.acc := saveAcc; e.nacc := saveN; e.last := saveLast;
			e.Header(n, TRUE); e.Align;
			S.MOVE(S.ADR(src[bs]), S.ADR(e.out[e.outLen]), n); INC(e.outLen, n)
		END
	END Meta;

	PROCEDURE (e: Encoder) Compress* (IN src: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Сжать src[beg, beg+len) потоком brotli (окно 22 бита). Результат — out[0, outLen). *)
		VAR p, n, i: INTEGER;
	BEGIN
		e.outLen := 0; e.acc := 0; e.nacc := 0; e.last := 4;
		IF e.epoch > 7FFFFFFFH - len - 16 THEN
			FOR i := 0 TO hashN - 1 DO e.hash[i] := 0 END;
			e.epoch := 1
		END;
		e.Reserve(16);
		e.Bits(1, 1); e.Bits(lgwin - 17, 3);		(* WBITS 22 *)
		p := beg;
		WHILE p < beg + len DO
			n := beg + len - p; IF n > mbMax THEN n := mbMax END;
			e.Meta(src, beg, p, p + n);
			INC(p, n)
		END;
		e.Reserve(4);
		e.Bits(1, 1); e.Bits(1, 1);		(* ISLAST, ISLASTEMPTY *)
		e.Align;
		INC(e.epoch, len + 1)
	END Compress;

	(* --- таблицы ------------------------------------------------------------------------------------ *)

	PROCEDURE Init;
		VAR i: INTEGER;
		PROCEDURE BC (c, base, bits: INTEGER);
		BEGIN bcBase[c] := base; bcBits[c] := bits
		END BC;
		PROCEDURE IC (c, base, bits: INTEGER);
		BEGIN insBase[c] := base; insBits[c] := bits
		END IC;
		PROCEDURE CC (c, base, bits: INTEGER);
		BEGIN cpBase[c] := base; cpBits[c] := bits
		END CC;
		PROCEDURE Cell (c, ins, copy: INTEGER);
		BEGIN cellIns[c] := ins; cellCopy[c] := copy
		END Cell;
	BEGIN
		clOrder[0] := 1; clOrder[1] := 2; clOrder[2] := 3; clOrder[3] := 4; clOrder[4] := 0; clOrder[5] := 5;
		clOrder[6] := 17; clOrder[7] := 6; clOrder[8] := 16;
		FOR i := 9 TO 17 DO clOrder[i] := i - 2 END;
		FOR i := 0 TO 15 DO
			CASE i MOD 4 OF
			| 0: clLen[i] := 2; clVal[i] := 0
			| 1: clLen[i] := 2; clVal[i] := 4
			| 2: clLen[i] := 2; clVal[i] := 3
			| 3: IF i MOD 8 = 3 THEN clLen[i] := 3; clVal[i] := 2
				ELSIF i = 7 THEN clLen[i] := 4; clVal[i] := 1
				ELSE clLen[i] := 4; clVal[i] := 5 END
			END
		END;
		BC(0, 1, 2); BC(1, 5, 2); BC(2, 9, 2); BC(3, 13, 2); BC(4, 17, 3); BC(5, 25, 3); BC(6, 33, 3); BC(7, 41, 3);
		BC(8, 49, 4); BC(9, 65, 4); BC(10, 81, 4); BC(11, 97, 4); BC(12, 113, 5); BC(13, 145, 5); BC(14, 177, 5);
		BC(15, 209, 5); BC(16, 241, 6); BC(17, 305, 6); BC(18, 369, 7); BC(19, 497, 8); BC(20, 753, 9);
		BC(21, 1265, 10); BC(22, 2289, 11); BC(23, 4337, 12); BC(24, 8433, 13); BC(25, 16625, 24);
		FOR i := 0 TO 5 DO IC(i, i, 0) END;
		IC(6, 6, 1); IC(7, 8, 1); IC(8, 10, 2); IC(9, 14, 2); IC(10, 18, 3); IC(11, 26, 3); IC(12, 34, 4); IC(13, 50, 4);
		IC(14, 66, 5); IC(15, 98, 5); IC(16, 130, 6); IC(17, 194, 7); IC(18, 322, 8); IC(19, 578, 9); IC(20, 1090, 10);
		IC(21, 2114, 12); IC(22, 6210, 14); IC(23, 22594, 24);
		FOR i := 0 TO 7 DO CC(i, i + 2, 0) END;
		CC(8, 10, 1); CC(9, 12, 1); CC(10, 14, 2); CC(11, 18, 2); CC(12, 22, 3); CC(13, 30, 3); CC(14, 38, 4);
		CC(15, 54, 4); CC(16, 70, 5); CC(17, 102, 5); CC(18, 134, 6); CC(19, 198, 7); CC(20, 326, 8); CC(21, 582, 9);
		CC(22, 1094, 10); CC(23, 2118, 24);
		Cell(0, 0, 0); Cell(1, 0, 8); Cell(2, 0, 0); Cell(3, 0, 8); Cell(4, 8, 0); Cell(5, 8, 8); Cell(6, 0, 16);
		Cell(7, 16, 0); Cell(8, 8, 16); Cell(9, 16, 8); Cell(10, 16, 16)
	END Init;

BEGIN
	Init
END WebBrotli.

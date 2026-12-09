MODULE WebZstd;
(** Сжатие Zstandard (RFC 8878) для Content-Encoding: zstd. Чистый код над массивами байт, без соединений.

	Decoder — полная распаковка: кадры подряд, пропускаемые кадры, блоки raw, RLE и compressed; литералы raw, RLE,
	Хаффман (веса прямо и через FSE, 1 и 4 потока, treeless — таблица прошлого блока); последовательности с
	таблицами predefined, RLE, FSE и repeat; повторные смещения; контрольная сумма XXH64. Словари (Dictionary_ID
	не 0) не поддержаны — errHeader. Вывод растёт внутри (out), предел maxOut защищает от «бомбы»; если в кадре
	указан размер содержимого, выход выделяется сразу под него.

	Encoder — уровень «быстрый»: LZ с одной хеш-таблицей (последняя позиция на хеш 4 байт, ускорение шага на
	несжимаемых данных), литералы — Хаффман (веса прямо, если символы не старше 128; иначе raw), длины и смещения — по предопределённым таблицам FSE (RFC 8878, 3.1.1.3.2.2),
	кадр с одним сегментом, размером содержимого и XXH64. Блок, который не стал меньше, уходит как raw.

	После NewDecoder и NewEncoder (и первого роста выходного буфера) работа идёт без выделений: таблицы, литералы
	блока и хеш-таблица — поля записи. Записи не потокобезопасны: одна на нить. *)

	IMPORT S := SYSTEM, WebDeflate;

	CONST
		(** результат Decode — те же коды, что у WebDeflate *)
		ok* = WebDeflate.ok; errData* = WebDeflate.errData; errTruncated* = WebDeflate.errTruncated;
		errChecksum* = WebDeflate.errChecksum; errTooBig* = WebDeflate.errTooBig; errHeader* = WebDeflate.errHeader;

		magic = 0FD2FB528H;
		blockMax = 131072;
		maxSeq = blockMax DIV 3 + 1;
		hashBits = 16; hashN = 65536;
		maxMatch = 65536;
		maxOff = 8000000H;		(* 2^27: код смещения не больше 27 (predefined OF — 29 символов) *)

		(** порчи — только для тестов (mutations) *)
		mutNoChecksum* = 0;		(** распаковщик не сверяет XXH64 *)
		mutNoLimit* = 1;			(** распаковщик не ограничивает размер вывода *)
		mutNoRepSwap* = 2;		(** распаковщик не переставляет повторные смещения (код 2 не меняет порядок) *)
		mutNoTail* = 3;			(** упаковщик теряет литералы после последней последовательности блока *)

	TYPE
		Bytes* = WebDeflate.Bytes;

		Fse = RECORD
			sym, nb, base: ARRAY 512 OF INTEGER;
			log: INTEGER
		END;

		CTab = RECORD
			state: ARRAY 512 OF INTEGER;
			dnb, dfs: ARRAY 64 OF INTEGER;
			log: INTEGER
		END;

		Decoder* = POINTER TO RECORD
			out-: Bytes;							(** вывод: out[0, outLen) *)
			outLen-: INTEGER;
			maxOut, fStart: INTEGER;
			lit: ARRAY blockMax + 8 OF BYTE;
			nLit: INTEGER;
			huf: ARRAY 2048 OF INTEGER;		(* sym * 16 + длина *)
			hufBits: INTEGER; hufOk: BOOLEAN;
			ll, of, ml, wt: Fse;
			llOk, ofOk, mlOk: BOOLEAN;
			rep: ARRAY 3 OF INTEGER;
			norm, nxt: ARRAY 256 OF INTEGER;
			wts: ARRAY 256 OF INTEGER;
			bb, be, bp: INTEGER				(* обратный битовый поток: байты [bb, be), непрочитанных бит bp *)
		END;

		Encoder* = POINTER TO RECORD
			out-: Bytes;							(** сжатые байты: out[0, outLen) *)
			outLen-: INTEGER;
			hash: ARRAY hashN OF INTEGER;		(* позиция + epoch *)
			epoch: INTEGER;
			nSeq: INTEGER;
			sLL, sML, sOF: ARRAY maxSeq OF INTEGER;
			lit: ARRAY blockMax OF BYTE;
			nLit: INTEGER;
			rep0: INTEGER;
			acc: LONGINT; nacc: INTEGER;		(* битовый писатель *)
			freq, hlen, hcode: ARRAY 256 OF INTEGER;
			nw, par: ARRAY 512 OF INTEGER;		(* построение кода Хаффмана *)
			llT, mlT, ofT: CTab;				(* таблицы FSE блока *)
			cnt, nrm: ARRAY 64 OF INTEGER
		END;

		Parts = ARRAY 2 OF INTEGER;

	VAR
		llBase, llBits: ARRAY 36 OF INTEGER;
		mlBase, mlBits: ARRAY 53 OF INTEGER;
		llCode: ARRAY 64 OF INTEGER;
		mlCode: ARRAY 128 OF INTEGER;
		llDef: ARRAY 36 OF INTEGER;
		mlDef: ARRAY 53 OF INTEGER;
		ofDef: ARRAY 29 OF INTEGER;
		llPre, ofPre, mlPre: Fse;
		llEnc, ofEnc, mlEnc: CTab;
		P1, P2, P3, P4, P5: LONGINT;
		mutations*: SET;

	(* --- общее ----------------------------------------------------------------------------------- *)

	PROCEDURE HighBit (x: INTEGER): INTEGER;
		(* номер старшего единичного бита, x > 0 *)
		VAR n: INTEGER;
	BEGIN
		n := -1; WHILE x > 0 DO x := x DIV 2; INC(n) END;
		RETURN n
	END HighBit;

	PROCEDURE Get (IN src: ARRAY OF BYTE; base, end, q, m: INTEGER): INTEGER;
		(* биты [q, q+m) потока, что начинается в байте base (младший бит первым); за end — нули; 0 <= m <= 31 *)
		VAR p, k, sh: INTEGER; v: LONGINT;
	BEGIN
		IF m = 0 THEN RETURN 0 END;
		p := base + q DIV 8; sh := q MOD 8;
		v := 0; k := (sh + m + 7) DIV 8;
		WHILE k > 0 DO
			DEC(k);
			v := v * 256;
			IF p + k < end THEN v := v + src[p + k] MOD 256 END
		END;
		RETURN SHORT(ASH(v, -sh) MOD ASH(1, m))
	END Get;

	(* --- XXH64 ------------------------------------------------------------------------------------ *)

	PROCEDURE Mk (hi, lo: INTEGER): LONGINT;
		VAR p: Parts;
	BEGIN
		p[0] := lo; p[1] := hi; RETURN S.VAL(LONGINT, p)
	END Mk;

	PROCEDURE Xor (a, b: LONGINT): LONGINT;
		VAR pa, pb: Parts;
	BEGIN
		pa := S.VAL(Parts, a); pb := S.VAL(Parts, b);
		pa[0] := ORD(BITS(pa[0]) / BITS(pb[0])); pa[1] := ORD(BITS(pa[1]) / BITS(pb[1]));
		RETURN S.VAL(LONGINT, pa)
	END Xor;

	PROCEDURE Rotl (x: LONGINT; n: INTEGER): LONGINT;
		(* 0 < n < 32 *)
		VAR p, r: Parts;
	BEGIN
		p := S.VAL(Parts, x);
		r[1] := ORD(BITS(S.LSH(p[1], n)) + BITS(S.LSH(p[0], n - 32)));
		r[0] := ORD(BITS(S.LSH(p[0], n)) + BITS(S.LSH(p[1], n - 32)));
		RETURN S.VAL(LONGINT, r)
	END Rotl;

	PROCEDURE Shr (x: LONGINT; n: INTEGER): LONGINT;
		(* логический сдвиг вправо, 0 < n < 64 *)
		VAR p, r: Parts;
	BEGIN
		p := S.VAL(Parts, x);
		IF n >= 32 THEN r[1] := 0; r[0] := S.LSH(p[1], 32 - n)
		ELSE r[1] := S.LSH(p[1], -n); r[0] := ORD(BITS(S.LSH(p[0], -n)) + BITS(S.LSH(p[1], 32 - n))) END;
		RETURN S.VAL(LONGINT, r)
	END Shr;

	PROCEDURE Rd64 (IN b: ARRAY OF BYTE; p: INTEGER): LONGINT;
		VAR v: LONGINT;
	BEGIN
		S.MOVE(S.ADR(b[p]), S.ADR(v), 8); RETURN v
	END Rd64;

	PROCEDURE Rd32 (IN b: ARRAY OF BYTE; p: INTEGER): LONGINT;
		(* беззнаковое 32-битное *)
		VAR v: INTEGER;
	BEGIN
		S.MOVE(S.ADR(b[p]), S.ADR(v), 4); RETURN v MOD 100000000L
	END Rd32;

	PROCEDURE Round (acc, inp: LONGINT): LONGINT;
	BEGIN
		RETURN Rotl(acc + inp * P2, 31) * P1
	END Round;

	PROCEDURE Merge (acc, v: LONGINT): LONGINT;
	BEGIN
		RETURN Xor(acc, Round(0, v)) * P1 + P4
	END Merge;

	PROCEDURE XXH64* (IN b: ARRAY OF BYTE; beg, len: INTEGER): LONGINT;
		(** XXH64 с зерном 0 (контрольная сумма кадра zstd — младшие 32 бита). *)
		VAR h, v1, v2, v3, v4: LONGINT; p, e: INTEGER;
	BEGIN
		p := beg; e := beg + len;
		IF len >= 32 THEN
			v1 := P1 + P2; v2 := P2; v3 := 0; v4 := -P1;
			WHILE p <= e - 32 DO
				v1 := Round(v1, Rd64(b, p)); v2 := Round(v2, Rd64(b, p + 8));
				v3 := Round(v3, Rd64(b, p + 16)); v4 := Round(v4, Rd64(b, p + 24));
				INC(p, 32)
			END;
			h := Rotl(v1, 1) + Rotl(v2, 7) + Rotl(v3, 12) + Rotl(v4, 18);
			h := Merge(h, v1); h := Merge(h, v2); h := Merge(h, v3); h := Merge(h, v4)
		ELSE h := P5 END;
		h := h + len;
		WHILE p <= e - 8 DO
			h := Rotl(Xor(h, Round(0, Rd64(b, p))), 27) * P1 + P4; INC(p, 8)
		END;
		IF p <= e - 4 THEN
			h := Rotl(Xor(h, Rd32(b, p) * P1), 23) * P2 + P3; INC(p, 4)
		END;
		WHILE p < e DO
			h := Rotl(Xor(h, (b[p] MOD 256) * P5), 11) * P1; INC(p)
		END;
		h := Xor(h, Shr(h, 33)); h := h * P2;
		h := Xor(h, Shr(h, 29)); h := h * P3;
		h := Xor(h, Shr(h, 32));
		RETURN h
	END XXH64;

	PROCEDURE Low32 (h: LONGINT): INTEGER;
		VAR p: Parts;
	BEGIN
		p := S.VAL(Parts, h); RETURN p[0]
	END Low32;

	(* --- FSE: таблицы распаковки ----------------------------------------------------------------- *)

	PROCEDURE BuildFse (VAR t: Fse; VAR norm, nxt: ARRAY OF INTEGER; nSym, log: INTEGER): BOOLEAN;
		VAR size, high, s, i, pos, step, u, ns, nb: INTEGER;
	BEGIN
		size := ASH(1, log); high := size - 1;
		FOR s := 0 TO nSym - 1 DO
			IF norm[s] = -1 THEN t.sym[high] := s; DEC(high); nxt[s] := 1 ELSE nxt[s] := norm[s] END
		END;
		pos := 0; step := size DIV 2 + size DIV 8 + 3;
		FOR s := 0 TO nSym - 1 DO
			FOR i := 1 TO norm[s] DO
				t.sym[pos] := s;
				REPEAT pos := (pos + step) MOD size UNTIL pos <= high
			END
		END;
		IF pos # 0 THEN RETURN FALSE END;
		FOR u := 0 TO size - 1 DO
			s := t.sym[u]; ns := nxt[s]; INC(nxt[s]);
			nb := log - HighBit(ns);
			t.nb[u] := nb; t.base[u] := ASH(ns, nb) - size
		END;
		t.log := log;
		RETURN TRUE
	END BuildFse;

	PROCEDURE ReadNorm (IN src: ARRAY OF BYTE; beg, end, maxSym, maxLog: INTEGER; VAR norm: ARRAY OF INTEGER;
			OUT nSym, log, used: INTEGER): BOOLEAN;
		(* описание распределения FSE (RFC 8878, 4.1.1); used — байт *)
		VAR q, remaining, threshold, nbBits, s, max, v, low, value, count, r, k: INTEGER;
	BEGIN
		nSym := 0; used := 0;
		IF beg >= end THEN log := 0; RETURN FALSE END;
		log := Get(src, beg, end, 0, 4) + 5; q := 4;
		IF log > maxLog THEN RETURN FALSE END;
		remaining := ASH(1, log) + 1; threshold := ASH(1, log); nbBits := log + 1; s := 0;
		WHILE remaining > 1 DO
			IF s > maxSym THEN RETURN FALSE END;
			max := 2 * threshold - 1 - remaining;
			v := Get(src, beg, end, q, nbBits);
			low := v MOD threshold;
			IF low < max THEN value := low; INC(q, nbBits - 1)
			ELSE
				value := v MOD (2 * threshold);
				IF value >= threshold THEN DEC(value, max) END;
				INC(q, nbBits)
			END;
			count := value - 1;
			IF count < 0 THEN DEC(remaining) ELSE DEC(remaining, count) END;
			norm[s] := count; INC(s);
			IF count = 0 THEN
				LOOP
					r := Get(src, beg, end, q, 2); INC(q, 2);
					FOR k := 1 TO r DO
						IF s > maxSym THEN RETURN FALSE END;
						norm[s] := 0; INC(s)
					END;
					IF r # 3 THEN EXIT END
				END
			END;
			WHILE (remaining < threshold) & (nbBits > 1) DO DEC(nbBits); threshold := threshold DIV 2 END
		END;
		IF remaining # 1 THEN RETURN FALSE END;
		used := (q + 7) DIV 8;
		IF beg + used > end THEN RETURN FALSE END;
		nSym := s;
		RETURN TRUE
	END ReadNorm;

	(* --- обратный битовый поток ------------------------------------------------------------------- *)

	PROCEDURE (d: Decoder) Open (IN src: ARRAY OF BYTE; beg, end: INTEGER): BOOLEAN, NEW;
		(* поток в [beg, end): последний байт несёт метку — старший единичный бит *)
		VAR last: INTEGER;
	BEGIN
		IF end <= beg THEN RETURN FALSE END;
		last := src[end - 1] MOD 256;
		IF last = 0 THEN RETURN FALSE END;
		d.bb := beg; d.be := end; d.bp := (end - 1 - beg) * 8 + HighBit(last);
		RETURN TRUE
	END Open;

	PROCEDURE (d: Decoder) Read (IN src: ARRAY OF BYTE; n: INTEGER): INTEGER, NEW;
		(* n бит со старшей стороны непрочитанного; ниже начала — нули (bp уходит в минус: перебор) *)
		VAR p, v: INTEGER;
	BEGIN
		IF n = 0 THEN RETURN 0 END;
		p := d.bp - n; d.bp := p;
		IF p >= 0 THEN RETURN Get(src, d.bb, d.be, p, n) END;
		IF p + n <= 0 THEN RETURN 0 END;
		v := Get(src, d.bb, d.be, 0, p + n);
		RETURN ASH(v, -p)
	END Read;

	PROCEDURE (d: Decoder) Peek (IN src: ARRAY OF BYTE; n: INTEGER): INTEGER, NEW;
		VAR p, v: INTEGER;
	BEGIN
		p := d.bp - n;
		IF p >= 0 THEN RETURN Get(src, d.bb, d.be, p, n) END;
		IF p + n <= 0 THEN RETURN 0 END;
		v := Get(src, d.bb, d.be, 0, p + n);
		RETURN ASH(v, -p)
	END Peek;

	(* --- выход ------------------------------------------------------------------------------------ *)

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
		NEW(d); NEW(d.out, 4096);
		RETURN d
	END NewDecoder;

	(* --- литералы --------------------------------------------------------------------------------- *)

	PROCEDURE (d: Decoder) HufTree (IN src: ARRAY OF BYTE; p, end: INTEGER; OUT used: INTEGER): INTEGER, NEW;
		(* описание дерева Хаффмана (RFC 8878, 4.2.1); строит d.huf *)
		VAR hb, n, i, nSym, log, u, s1, s2, sum, total, rest, w, maxBits, pos, cnt, k: INTEGER;
	BEGIN
		used := 0;
		IF p >= end THEN RETURN errTruncated END;
		hb := src[p] MOD 256;
		IF hb < 128 THEN
			IF p + 1 + hb > end THEN RETURN errTruncated END;
			IF ~ReadNorm(src, p + 1, p + 1 + hb, 15, 6, d.norm, nSym, log, u) THEN RETURN errData END;
			IF ~BuildFse(d.wt, d.norm, d.nxt, nSym, log) THEN RETURN errData END;
			IF ~d.Open(src, p + 1 + u, p + 1 + hb) THEN RETURN errData END;
			s1 := d.Read(src, log); s2 := d.Read(src, log); n := 0;
			LOOP
				IF n > 253 THEN RETURN errData END;
				d.wts[n] := d.wt.sym[s1]; INC(n); s1 := d.wt.base[s1] + d.Read(src, d.wt.nb[s1]);
				IF d.bp < 0 THEN d.wts[n] := d.wt.sym[s2]; INC(n); EXIT END;
				d.wts[n] := d.wt.sym[s2]; INC(n); s2 := d.wt.base[s2] + d.Read(src, d.wt.nb[s2]);
				IF d.bp < 0 THEN d.wts[n] := d.wt.sym[s1]; INC(n); EXIT END
			END;
			used := 1 + hb
		ELSE
			n := hb - 127;
			IF p + 1 + (n + 1) DIV 2 > end THEN RETURN errTruncated END;
			FOR i := 0 TO n - 1 DO
				IF i MOD 2 = 0 THEN d.wts[i] := src[p + 1 + i DIV 2] MOD 256 DIV 16
				ELSE d.wts[i] := src[p + 1 + i DIV 2] MOD 16 END
			END;
			used := 1 + (n + 1) DIV 2
		END;
		sum := 0;
		FOR i := 0 TO n - 1 DO
			w := d.wts[i];
			IF w > 11 THEN RETURN errData END;
			IF w > 0 THEN INC(sum, ASH(1, w - 1)) END
		END;
		IF sum = 0 THEN RETURN errData END;
		maxBits := HighBit(sum) + 1; total := ASH(1, maxBits); rest := total - sum;
		IF (maxBits > 11) OR (rest = 0) OR (ASH(1, HighBit(rest)) # rest) THEN RETURN errData END;
		d.wts[n] := HighBit(rest) + 1; nSym := n + 1;
		(* таблица: по возрастанию веса, внутри — по символу; символ веса w занимает 2^(w-1) клеток *)
		pos := 0;
		FOR w := 1 TO maxBits DO
			cnt := ASH(1, w - 1);
			FOR i := 0 TO nSym - 1 DO
				IF d.wts[i] = w THEN
					FOR k := 0 TO cnt - 1 DO d.huf[pos] := i * 16 + maxBits + 1 - w; INC(pos) END
				END
			END
		END;
		IF pos # total THEN RETURN errData END;
		d.hufBits := maxBits; d.hufOk := TRUE;
		RETURN ok
	END HufTree;

	PROCEDURE (d: Decoder) HufStream (IN src: ARRAY OF BYTE; beg, end, at, n: INTEGER): INTEGER, NEW;
		VAR i, e, mb: INTEGER;
	BEGIN
		IF ~d.Open(src, beg, end) THEN RETURN errData END;
		mb := d.hufBits;
		FOR i := at TO at + n - 1 DO
			e := d.huf[d.Peek(src, mb)];
			d.lit[i] := SHORT(SHORT(e DIV 16)); DEC(d.bp, e MOD 16)
		END;
		IF d.bp # 0 THEN RETURN errData END;
		RETURN ok
	END HufStream;

	PROCEDURE (d: Decoder) Literals (IN src: ARRAY OF BYTE; p, end: INTEGER; OUT used: INTEGER): INTEGER, NEW;
		VAR b0, typ, sf, regen, comp, hl, i, res, h, s1, s2, s3, seg, q: INTEGER; v: LONGINT;
	BEGIN
		used := 0;
		IF p >= end THEN RETURN errTruncated END;
		b0 := src[p] MOD 256; typ := b0 MOD 4; sf := b0 DIV 4 MOD 4;
		IF typ < 2 THEN
			IF (sf = 0) OR (sf = 2) THEN regen := b0 DIV 8; hl := 1
			ELSIF sf = 1 THEN
				IF p + 2 > end THEN RETURN errTruncated END;
				regen := b0 DIV 16 + (src[p + 1] MOD 256) * 16; hl := 2
			ELSE
				IF p + 3 > end THEN RETURN errTruncated END;
				regen := b0 DIV 16 + (src[p + 1] MOD 256) * 16 + (src[p + 2] MOD 256) * 4096; hl := 3
			END;
			IF regen > blockMax THEN RETURN errData END;
			IF typ = 0 THEN
				IF p + hl + regen > end THEN RETURN errTruncated END;
				IF regen > 0 THEN S.MOVE(S.ADR(src[p + hl]), S.ADR(d.lit[0]), regen) END;
				used := hl + regen
			ELSE
				IF p + hl + 1 > end THEN RETURN errTruncated END;
				FOR i := 0 TO regen - 1 DO d.lit[i] := src[p + hl] END;
				used := hl + 1
			END;
			d.nLit := regen;
			RETURN ok
		END;
		IF sf < 2 THEN hl := 3 ELSE hl := sf + 2 END;
		IF p + hl > end THEN RETURN errTruncated END;
		v := 0; FOR i := hl - 1 TO 0 BY -1 DO v := v * 256 + src[p + i] MOD 256 END;
		IF sf < 2 THEN q := 10 ELSIF sf = 2 THEN q := 14 ELSE q := 18 END;
		regen := SHORT(ASH(v, -4) MOD ASH(1, q)); comp := SHORT(ASH(v, -4 - q) MOD ASH(1, q));
		IF regen > blockMax THEN RETURN errData END;
		IF p + hl + comp > end THEN RETURN errTruncated END;
		p := p + hl; end := p + comp;
		IF typ = 2 THEN
			res := d.HufTree(src, p, end, h);
			IF res # ok THEN RETURN res END;
			INC(p, h)
		ELSIF ~d.hufOk THEN RETURN errData END;
		IF sf = 0 THEN
			res := d.HufStream(src, p, end, 0, regen)
		ELSE
			IF p + 6 > end THEN RETURN errTruncated END;
			s1 := src[p] MOD 256 + (src[p + 1] MOD 256) * 256;
			s2 := src[p + 2] MOD 256 + (src[p + 3] MOD 256) * 256;
			s3 := src[p + 4] MOD 256 + (src[p + 5] MOD 256) * 256;
			INC(p, 6);
			IF p + s1 + s2 + s3 > end THEN RETURN errData END;
			seg := (regen + 3) DIV 4;
			IF regen - 3 * seg < 0 THEN RETURN errData END;
			res := d.HufStream(src, p, p + s1, 0, seg);
			IF res = ok THEN res := d.HufStream(src, p + s1, p + s1 + s2, seg, seg) END;
			IF res = ok THEN res := d.HufStream(src, p + s1 + s2, p + s1 + s2 + s3, 2 * seg, seg) END;
			IF res = ok THEN res := d.HufStream(src, p + s1 + s2 + s3, end, 3 * seg, regen - 3 * seg) END
		END;
		IF res # ok THEN RETURN res END;
		d.nLit := regen; used := hl + comp;
		RETURN ok
	END Literals;

	(* --- последовательности ----------------------------------------------------------------------- *)

	PROCEDURE (d: Decoder) Table (IN src: ARRAY OF BYTE; mode: INTEGER; VAR t: Fse; VAR valid: BOOLEAN;
			IN pre: Fse; maxSym, maxLog: INTEGER; VAR p: INTEGER; end: INTEGER): INTEGER, NEW;
		VAR nSym, log, u: INTEGER;
	BEGIN
		CASE mode OF
		| 0: t := pre; valid := TRUE
		| 1:
			IF p >= end THEN RETURN errTruncated END;
			IF src[p] MOD 256 > maxSym THEN RETURN errData END;
			t.sym[0] := src[p] MOD 256; t.nb[0] := 0; t.base[0] := 0; t.log := 0; INC(p); valid := TRUE
		| 2:
			IF ~ReadNorm(src, p, end, maxSym, maxLog, d.norm, nSym, log, u) THEN RETURN errData END;
			IF ~BuildFse(t, d.norm, d.nxt, nSym, log) THEN RETURN errData END;
			INC(p, u); valid := TRUE
		| 3: IF ~valid THEN RETURN errData END
		END;
		RETURN ok
	END Table;

	PROCEDURE (d: Decoder) Copy (IN src: ARRAY OF BYTE; ll, ml, off: INTEGER; VAR lp: INTEGER): INTEGER, NEW;
		VAR o, k: INTEGER;
	BEGIN
		IF lp + ll > d.nLit THEN RETURN errData END;
		IF ~d.Ensure(d.outLen + ll + ml) THEN RETURN errTooBig END;
		IF ll > 0 THEN S.MOVE(S.ADR(d.lit[lp]), S.ADR(d.out[d.outLen]), ll); INC(d.outLen, ll); INC(lp, ll) END;
		IF (off <= 0) OR (off > d.outLen - d.fStart) THEN RETURN errData END;
		o := d.outLen - off;
		IF off >= ml THEN S.MOVE(S.ADR(d.out[o]), S.ADR(d.out[d.outLen]), ml)
		ELSE FOR k := 0 TO ml - 1 DO d.out[d.outLen + k] := d.out[o + k] END END;
		INC(d.outLen, ml);
		RETURN ok
	END Copy;

	PROCEDURE (d: Decoder) Sequences (IN src: ARRAY OF BYTE; p, end: INTEGER): INTEGER, NEW;
		VAR nSeq, b0, modes, res, i, llS, ofS, mlS, llC, ofC, mlC, ofV, ll, ml, off, idx, lp: INTEGER;
	BEGIN
		IF p >= end THEN RETURN errTruncated END;
		b0 := src[p] MOD 256;
		IF b0 < 128 THEN nSeq := b0; INC(p)
		ELSIF b0 < 255 THEN
			IF p + 2 > end THEN RETURN errTruncated END;
			nSeq := (b0 - 128) * 256 + src[p + 1] MOD 256; INC(p, 2)
		ELSE
			IF p + 3 > end THEN RETURN errTruncated END;
			nSeq := src[p + 1] MOD 256 + (src[p + 2] MOD 256) * 256 + 7F00H; INC(p, 3)
		END;
		lp := 0;
		IF nSeq > 0 THEN
			IF p >= end THEN RETURN errTruncated END;
			modes := src[p] MOD 256; INC(p);
			IF modes MOD 4 # 0 THEN RETURN errData END;
			res := d.Table(src, modes DIV 64, d.ll, d.llOk, llPre, 35, 9, p, end);
			IF res = ok THEN res := d.Table(src, modes DIV 16 MOD 4, d.of, d.ofOk, ofPre, 31, 8, p, end) END;
			IF res = ok THEN res := d.Table(src, modes DIV 4 MOD 4, d.ml, d.mlOk, mlPre, 52, 9, p, end) END;
			IF res # ok THEN RETURN res END;
			IF ~d.Open(src, p, end) THEN RETURN errData END;
			llS := d.Read(src, d.ll.log); ofS := d.Read(src, d.of.log); mlS := d.Read(src, d.ml.log);
			FOR i := 0 TO nSeq - 1 DO
				llC := d.ll.sym[llS]; ofC := d.of.sym[ofS]; mlC := d.ml.sym[mlS];
				IF ofC > 30 THEN RETURN errData END;
				ofV := ASH(1, ofC) + d.Read(src, ofC);
				ml := mlBase[mlC] + d.Read(src, mlBits[mlC]);
				ll := llBase[llC] + d.Read(src, llBits[llC]);
				IF ofV > 3 THEN
					off := ofV - 3; d.rep[2] := d.rep[1]; d.rep[1] := d.rep[0]; d.rep[0] := off
				ELSE
					idx := ofV - 1; IF ll = 0 THEN INC(idx) END;
					IF idx = 0 THEN off := d.rep[0]
					ELSE
						IF idx = 3 THEN off := d.rep[0] - 1 ELSE off := d.rep[idx] END;
						IF ~(mutNoRepSwap IN mutations) THEN
							IF idx > 1 THEN d.rep[2] := d.rep[1] END;
							d.rep[1] := d.rep[0]; d.rep[0] := off
						END
					END
				END;
				IF i < nSeq - 1 THEN
					llS := d.ll.base[llS] + d.Read(src, d.ll.nb[llS]);
					mlS := d.ml.base[mlS] + d.Read(src, d.ml.nb[mlS]);
					ofS := d.of.base[ofS] + d.Read(src, d.of.nb[ofS])
				END;
				IF d.bp < 0 THEN RETURN errData END;
				res := d.Copy(src, ll, ml, off, lp);
				IF res # ok THEN RETURN res END
			END;
			IF d.bp # 0 THEN RETURN errData END
		ELSIF p # end THEN RETURN errData END;
		(* остаток литералов *)
		IF ~d.Ensure(d.outLen + d.nLit - lp) THEN RETURN errTooBig END;
		IF d.nLit > lp THEN S.MOVE(S.ADR(d.lit[lp]), S.ADR(d.out[d.outLen]), d.nLit - lp); INC(d.outLen, d.nLit - lp) END;
		RETURN ok
	END Sequences;

	(* --- кадр ------------------------------------------------------------------------------------- *)

	PROCEDURE (d: Decoder) Frame (IN src: ARRAY OF BYTE; VAR p: INTEGER; end: INTEGER): INTEGER, NEW;
		VAR fhd, fcsFlag, did, i, n, h, typ, bsize, res, used, chk, k: INTEGER; single, check, last: BOOLEAN; fcs: LONGINT;
	BEGIN
		IF p + 1 > end THEN RETURN errTruncated END;
		fhd := src[p] MOD 256; INC(p);
		fcsFlag := fhd DIV 64; single := ODD(fhd DIV 32); check := ODD(fhd DIV 4); did := fhd MOD 4;
		IF ODD(fhd DIV 8) THEN RETURN errHeader END;
		IF ~single THEN
			IF p + 1 > end THEN RETURN errTruncated END;
			IF src[p] MOD 256 DIV 8 > 31 - 10 THEN RETURN errHeader END;		(* окно больше 2 ГБ *)
			INC(p)
		END;
		IF did = 3 THEN n := 4 ELSE n := did END;
		IF p + n > end THEN RETURN errTruncated END;
		FOR i := 0 TO n - 1 DO IF src[p + i] # 0 THEN RETURN errHeader END END;		(* словари не поддержаны *)
		INC(p, n);
		CASE fcsFlag OF 0: IF single THEN n := 1 ELSE n := 0 END | 1: n := 2 | 2: n := 4 | 3: n := 8 END;
		IF p + n > end THEN RETURN errTruncated END;
		fcs := 0; FOR i := n - 1 TO 0 BY -1 DO fcs := fcs * 256 + src[p + i] MOD 256 END;
		IF n = 2 THEN INC(fcs, 256) END;
		INC(p, n);
		IF n > 0 THEN
			IF (fcs < 0) OR (fcs > d.maxOut - d.outLen) & ~(mutNoLimit IN mutations) THEN RETURN errTooBig END;
			IF (fcs < 7FFFFFFFH - d.outLen) & ~d.Ensure(d.outLen + SHORT(fcs)) THEN RETURN errTooBig END
		END;
		d.fStart := d.outLen;
		d.rep[0] := 1; d.rep[1] := 4; d.rep[2] := 8;
		d.hufOk := FALSE; d.llOk := FALSE; d.ofOk := FALSE; d.mlOk := FALSE;
		REPEAT
			IF p + 3 > end THEN RETURN errTruncated END;
			h := src[p] MOD 256 + (src[p + 1] MOD 256) * 256 + (src[p + 2] MOD 256) * 65536; INC(p, 3);
			last := ODD(h); typ := h DIV 2 MOD 4; bsize := h DIV 8;
			IF typ = 0 THEN
				IF p + bsize > end THEN RETURN errTruncated END;
				IF ~d.Ensure(d.outLen + bsize) THEN RETURN errTooBig END;
				IF bsize > 0 THEN S.MOVE(S.ADR(src[p]), S.ADR(d.out[d.outLen]), bsize) END;
				INC(d.outLen, bsize); INC(p, bsize)
			ELSIF typ = 1 THEN
				IF p + 1 > end THEN RETURN errTruncated END;
				IF bsize > blockMax THEN RETURN errData END;
				IF ~d.Ensure(d.outLen + bsize) THEN RETURN errTooBig END;
				FOR k := 0 TO bsize - 1 DO d.out[d.outLen + k] := src[p] END;
				INC(d.outLen, bsize); INC(p)
			ELSIF typ = 2 THEN
				IF bsize > blockMax THEN RETURN errData END;
				IF p + bsize > end THEN RETURN errTruncated END;
				res := d.Literals(src, p, p + bsize, used);
				IF res = ok THEN res := d.Sequences(src, p + used, p + bsize) END;
				IF res # ok THEN RETURN res END;
				INC(p, bsize)
			ELSE RETURN errData END
		UNTIL last;
		IF (n > 0) & (d.outLen - d.fStart # fcs) THEN RETURN errData END;
		IF check THEN
			IF p + 4 > end THEN RETURN errTruncated END;
			S.MOVE(S.ADR(src[p]), S.ADR(chk), 4); INC(p, 4);
			IF ~(mutNoChecksum IN mutations) & (Low32(XXH64(d.out^, d.fStart, d.outLen - d.fStart)) # chk) THEN
				RETURN errChecksum
			END
		END;
		RETURN ok
	END Frame;

	PROCEDURE (d: Decoder) Decode* (IN src: ARRAY OF BYTE; beg, len, maxOut: INTEGER): INTEGER, NEW;
		(** Распаковать src[beg, beg+len): кадры zstd подряд (пропускаемые кадры пропускаются). Результат —
			out[0, outLen). maxOut — наибольший размер вывода. *)
		VAR p, end, m, res, sz: INTEGER; any: BOOLEAN;
	BEGIN
		d.outLen := 0; d.maxOut := maxOut; p := beg; end := beg + len; any := FALSE;
		WHILE p < end DO
			IF p + 4 > end THEN RETURN errTruncated END;
			S.MOVE(S.ADR(src[p]), S.ADR(m), 4); INC(p, 4);
			IF m DIV 16 = 184D2A5H THEN
				IF p + 4 > end THEN RETURN errTruncated END;
				S.MOVE(S.ADR(src[p]), S.ADR(sz), 4); INC(p, 4);
				IF (sz < 0) OR (sz > end - p) THEN RETURN errTruncated END;
				INC(p, sz)
			ELSIF m = magic THEN
				res := d.Frame(src, p, end);
				IF res # ok THEN RETURN res END;
				any := TRUE
			ELSE RETURN errHeader END
		END;
		IF ~any THEN RETURN errTruncated END;
		RETURN ok
	END Decode;

	(* --- упаковщик ------------------------------------------------------------------------------- *)

	PROCEDURE BuildCTab (VAR t: CTab; IN norm: ARRAY OF INTEGER; nSym, log: INTEGER);
		VAR size, high, s, i, pos, step, u, total, mb: INTEGER; sym, cum: ARRAY 512 OF INTEGER;
	BEGIN
		size := ASH(1, log); high := size - 1;
		cum[0] := 0;
		FOR s := 0 TO nSym - 1 DO
			IF norm[s] = -1 THEN sym[high] := s; DEC(high); cum[s + 1] := cum[s] + 1
			ELSE cum[s + 1] := cum[s] + norm[s] END
		END;
		pos := 0; step := size DIV 2 + size DIV 8 + 3;
		FOR s := 0 TO nSym - 1 DO
			FOR i := 1 TO norm[s] DO
				sym[pos] := s;
				REPEAT pos := (pos + step) MOD size UNTIL pos <= high
			END
		END;
		ASSERT(pos = 0, 100);
		FOR u := 0 TO size - 1 DO s := sym[u]; t.state[cum[s]] := size + u; INC(cum[s]) END;
		total := 0;
		FOR s := 0 TO nSym - 1 DO
			IF (norm[s] = -1) OR (norm[s] = 1) THEN
				t.dnb[s] := ASH(log, 16) - size; t.dfs[s] := total - 1; INC(total)
			ELSIF norm[s] > 1 THEN
				mb := log - HighBit(norm[s] - 1);
				t.dnb[s] := ASH(mb, 16) - ASH(norm[s], mb); t.dfs[s] := total - norm[s]; INC(total, norm[s])
			END
		END;
		t.log := log
	END BuildCTab;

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

	PROCEDURE (e: Encoder) Byte (b: INTEGER), NEW;
	BEGIN
		e.out[e.outLen] := SHORT(SHORT(b MOD 256)); INC(e.outLen)
	END Byte;

	PROCEDURE (e: Encoder) Bits (v, n: INTEGER), NEW;
		(* место зарезервировано заранее *)
	BEGIN
		IF n = 0 THEN RETURN END;
		e.acc := e.acc + ASH(LONG(v) MOD ASH(1, n), e.nacc); INC(e.nacc, n);
		WHILE e.nacc >= 8 DO e.Byte(SHORT(e.acc MOD 256)); e.acc := ASH(e.acc, -8); DEC(e.nacc, 8) END
	END Bits;

	PROCEDURE (e: Encoder) Init (IN t: CTab; s: INTEGER; OUT st: INTEGER), NEW;
		VAR nbOut, val: INTEGER;
	BEGIN
		nbOut := ASH(t.dnb[s] + 32768, -16);
		val := ASH(nbOut, 16) - t.dnb[s];
		st := t.state[ASH(val, -nbOut) + t.dfs[s]]
	END Init;

	PROCEDURE (e: Encoder) Enc (IN t: CTab; s: INTEGER; VAR st: INTEGER), NEW;
		VAR nbOut: INTEGER;
	BEGIN
		nbOut := ASH(st + t.dnb[s], -16);
		e.Bits(st, nbOut);
		st := t.state[ASH(st, -nbOut) + t.dfs[s]]
	END Enc;

	PROCEDURE LLC (ll: INTEGER): INTEGER;
	BEGIN
		IF ll < 64 THEN RETURN llCode[ll] ELSE RETURN HighBit(ll) + 19 END
	END LLC;

	PROCEDURE MLC (ml: INTEGER): INTEGER;
	BEGIN
		DEC(ml, 3);
		IF ml < 128 THEN RETURN mlCode[ml] ELSE RETURN HighBit(ml) + 36 END
	END MLC;

	PROCEDURE (e: Encoder) Table (kind, maxLog: INTEGER; VAR t: CTab; IN pre: CTab): INTEGER, NEW;
		(* таблица FSE по частотам кодов блока (вид kind: 0 LL, 1 ML, 2 OF) и её описание в выходе; 0 — predefined *)
		VAR i, n, c, log, size, sum, big, last, q, max, remaining, threshold, nbBits, cnt, start: INTEGER; prev0: BOOLEAN;
	BEGIN
		n := e.nSeq;
		IF n < 32 THEN t := pre; RETURN 0 END;
		FOR i := 0 TO 63 DO e.cnt[i] := 0 END;
		FOR i := 0 TO n - 1 DO
			IF kind = 0 THEN c := LLC(e.sLL[i]) ELSIF kind = 1 THEN c := MLC(e.sML[i]) ELSE c := HighBit(e.sOF[i]) END;
			INC(e.cnt[c])
		END;
		c := 0; FOR i := 0 TO 63 DO IF e.cnt[i] > 0 THEN INC(c) END END;
		log := HighBit(n - 1) + 1; IF log > maxLog THEN log := maxLog END; IF log < 5 THEN log := 5 END;
		WHILE (ASH(1, log) < 2 * c) & (log < maxLog) DO INC(log) END;		(* у каждого кода не меньше 1 *)
		size := ASH(1, log);
		sum := 0; big := 0; last := 0;
		FOR i := 0 TO 63 DO
			IF e.cnt[i] > 0 THEN
				q := SHORT(LONG(e.cnt[i]) * size DIV n); IF q = 0 THEN q := 1 END;
				e.nrm[i] := q; INC(sum, q); last := i;
				IF q > e.nrm[big] THEN big := i END
			ELSE e.nrm[i] := 0 END
		END;
		IF sum < size THEN INC(e.nrm[big], size - sum)
		ELSE
			WHILE sum > size DO
				big := 0; FOR i := 1 TO last DO IF e.nrm[i] > e.nrm[big] THEN big := i END END;
				DEC(e.nrm[big]); DEC(sum)
			END
		END;
		BuildCTab(t, e.nrm, last + 1, log);
		(* описание распределения (RFC 8878, 4.1.1) — обратное ReadNorm *)
		e.Reserve(80);
		e.acc := 0; e.nacc := 0;
		e.Bits(log - 5, 4);
		remaining := size + 1; threshold := size; nbBits := log + 1; i := 0; prev0 := FALSE;
		WHILE (i <= last) & (remaining > 1) DO
			IF prev0 THEN
				start := i;
				WHILE e.nrm[i] = 0 DO INC(i) END;
				WHILE i >= start + 24 DO INC(start, 24); e.Bits(0FFFFH, 16) END;
				WHILE i >= start + 3 DO INC(start, 3); e.Bits(3, 2) END;
				e.Bits(i - start, 2)
			END;
			cnt := e.nrm[i]; INC(i);
			max := 2 * threshold - 1 - remaining;
			DEC(remaining, cnt);
			INC(cnt);
			IF cnt >= threshold THEN INC(cnt, max) END;
			IF cnt < max THEN e.Bits(cnt, nbBits - 1) ELSE e.Bits(cnt, nbBits) END;
			prev0 := cnt = 1;
			WHILE remaining < threshold DO DEC(nbBits); threshold := threshold DIV 2 END
		END;
		ASSERT(remaining = 1, 100);
		IF e.nacc > 0 THEN e.Byte(SHORT(e.acc MOD 256)); e.acc := 0; e.nacc := 0 END;
		RETURN 2
	END Table;

	PROCEDURE (e: Encoder) Seqs, NEW;
		(* раздел последовательностей блока: таблицы FSE по частотам (мало последовательностей — predefined) *)
		VAR n, i, sll, sml, sof, lc, mc, oc, ov, mp, mll, mof, mml: INTEGER;
	BEGIN
		n := e.nSeq;
		e.Reserve(16 + n * 12);
		IF n < 128 THEN e.Byte(n)
		ELSIF n < 7F00H THEN e.Byte(n DIV 256 + 128); e.Byte(n)
		ELSE e.Byte(255); e.Byte(n - 7F00H); e.Byte((n - 7F00H) DIV 256) END;
		IF n = 0 THEN RETURN END;
		mp := e.outLen; e.Byte(0);
		mll := e.Table(0, 9, e.llT, llEnc); mof := e.Table(2, 8, e.ofT, ofEnc); mml := e.Table(1, 9, e.mlT, mlEnc);
		e.out[mp] := SHORT(SHORT(mll * 64 + mof * 16 + mml * 4));
		e.Reserve(16 + n * 12);
		e.acc := 0; e.nacc := 0;
		i := n - 1;
		lc := LLC(e.sLL[i]); mc := MLC(e.sML[i]); ov := e.sOF[i]; oc := HighBit(ov);
		e.Init(e.mlT, mc, sml); e.Init(e.ofT, oc, sof); e.Init(e.llT, lc, sll);
		e.Bits(e.sLL[i] - llBase[lc], llBits[lc]); e.Bits(e.sML[i] - mlBase[mc], mlBits[mc]); e.Bits(ov - ASH(1, oc), oc);
		WHILE i > 0 DO
			DEC(i);
			lc := LLC(e.sLL[i]); mc := MLC(e.sML[i]); ov := e.sOF[i]; oc := HighBit(ov);
			e.Enc(e.ofT, oc, sof); e.Enc(e.mlT, mc, sml); e.Enc(e.llT, lc, sll);
			e.Bits(e.sLL[i] - llBase[lc], llBits[lc]); e.Bits(e.sML[i] - mlBase[mc], mlBits[mc]); e.Bits(ov - ASH(1, oc), oc)
		END;
		e.Bits(sml, e.mlT.log); e.Bits(sof, e.ofT.log); e.Bits(sll, e.llT.log);
		e.Bits(1, 1);
		IF e.nacc > 0 THEN e.Byte(SHORT(e.acc MOD 256)); e.acc := 0; e.nacc := 0 END
	END Seqs;

	PROCEDURE (e: Encoder) RawLits (typ: INTEGER), NEW;
		(* typ 0 — raw, 1 — RLE (один байт) *)
		VAR n: INTEGER;
	BEGIN
		n := e.nLit;
		e.Reserve(n + 3);
		IF n < 32 THEN e.Byte(n * 8 + typ)
		ELSIF n < 4096 THEN e.Byte(n * 16 + 4 + typ); e.Byte(n DIV 16)
		ELSE e.Byte(n * 16 + 12 + typ); e.Byte(n DIV 16); e.Byte(n DIV 4096) END;
		IF typ = 1 THEN e.Byte(e.lit[0])
		ELSIF n > 0 THEN S.MOVE(S.ADR(e.lit[0]), S.ADR(e.out[e.outLen]), n); INC(e.outLen, n) END
	END RawLits;

	PROCEDURE (e: Encoder) HufLens (limit: INTEGER): INTEGER, NEW;
		(* длины кода Хаффмана по e.freq, не длиннее limit (частоты делятся пополам, пока не уложится);
		   результат — наибольшая длина *)
		VAR i, k, n, a, b, maxL, l, node: INTEGER;
	BEGIN
		LOOP
			n := 0;
			FOR i := 0 TO 255 DO
				IF e.freq[i] > 0 THEN e.nw[i] := e.freq[i]; INC(n) ELSE e.nw[i] := -1 END;
				e.par[i] := -1
			END;
			node := 256;
			WHILE n > 1 DO
				a := -1; b := -1;
				FOR k := 0 TO node - 1 DO
					IF e.nw[k] >= 0 THEN
						IF (a < 0) OR (e.nw[k] < e.nw[a]) THEN b := a; a := k
						ELSIF (b < 0) OR (e.nw[k] < e.nw[b]) THEN b := k END
					END
				END;
				e.nw[node] := e.nw[a] + e.nw[b]; e.par[node] := -1;
				e.par[a] := node; e.par[b] := node; e.nw[a] := -1; e.nw[b] := -1;
				INC(node); DEC(n)
			END;
			maxL := 0;
			FOR i := 0 TO 255 DO
				IF e.freq[i] > 0 THEN
					l := 0; k := i; WHILE e.par[k] >= 0 DO k := e.par[k]; INC(l) END;
					e.hlen[i] := l; IF l > maxL THEN maxL := l END
				ELSE e.hlen[i] := 0 END
			END;
			IF maxL <= limit THEN EXIT END;
			FOR i := 0 TO 255 DO IF e.freq[i] > 0 THEN e.freq[i] := e.freq[i] DIV 2 + 1 END END
		END;
		RETURN maxL
	END HufLens;

	PROCEDURE (e: Encoder) HufStream (from, n: INTEGER), NEW;
		VAR i: INTEGER;
	BEGIN
		e.acc := 0; e.nacc := 0;
		FOR i := from + n - 1 TO from BY -1 DO e.Bits(e.hcode[e.lit[i] MOD 256], e.hlen[e.lit[i] MOD 256]) END;
		e.Bits(1, 1);
		IF e.nacc > 0 THEN e.Byte(SHORT(e.acc MOD 256)); e.acc := 0; e.nacc := 0 END
	END HufStream;

	PROCEDURE (e: Encoder) Lits, NEW;
		(* литералы: Хаффман (веса прямо — символы до 128), иначе RLE или raw *)
		VAR n, i, distinct, last, maxB, w, pos, sym, hp, hl, sf, comp, seg, jt, p0, p1, p2: INTEGER; v: LONGINT;
	BEGIN
		n := e.nLit;
		IF n < 64 THEN e.RawLits(0); RETURN END;
		FOR i := 0 TO 255 DO e.freq[i] := 0 END;
		FOR i := 0 TO n - 1 DO INC(e.freq[e.lit[i] MOD 256]) END;
		distinct := 0; last := 0;
		FOR i := 0 TO 255 DO IF e.freq[i] > 0 THEN INC(distinct); last := i END END;
		IF distinct = 1 THEN e.RawLits(1); RETURN END;
		IF last > 128 THEN e.RawLits(0); RETURN END;
		maxB := e.HufLens(11);
		(* канонические коды — как таблица распаковщика: по возрастанию веса, внутри по символу *)
		pos := 0;
		FOR w := 1 TO maxB DO
			FOR sym := 0 TO last DO
				IF (e.hlen[sym] > 0) & (maxB + 1 - e.hlen[sym] = w) THEN
					e.hcode[sym] := ASH(pos, -(w - 1)); INC(pos, ASH(1, w - 1))
				END
			END
		END;
		IF n <= 1023 THEN sf := 0; hl := 3 ELSIF n <= 16383 THEN sf := 2; hl := 4 ELSE sf := 3; hl := 5 END;
		e.Reserve(n + n DIV 4 + 300);
		hp := e.outLen; INC(e.outLen, hl);
		e.Byte(127 + last);
		FOR i := 0 TO last - 1 BY 2 DO
			IF e.hlen[i] > 0 THEN w := (maxB + 1 - e.hlen[i]) * 16 ELSE w := 0 END;
			IF (i + 1 < last) & (e.hlen[i + 1] > 0) THEN INC(w, maxB + 1 - e.hlen[i + 1]) END;
			e.Byte(w)
		END;
		IF sf = 0 THEN e.HufStream(0, n)
		ELSE
			seg := (n + 3) DIV 4;
			jt := e.outLen; INC(e.outLen, 6);
			p0 := e.outLen; e.HufStream(0, seg);
			p1 := e.outLen; e.HufStream(seg, seg);
			p2 := e.outLen; e.HufStream(2 * seg, seg);
			i := e.outLen; e.HufStream(3 * seg, n - 3 * seg);
			e.out[jt] := SHORT(SHORT((p1 - p0) MOD 256)); e.out[jt + 1] := SHORT(SHORT((p1 - p0) DIV 256));
			e.out[jt + 2] := SHORT(SHORT((p2 - p1) MOD 256)); e.out[jt + 3] := SHORT(SHORT((p2 - p1) DIV 256));
			e.out[jt + 4] := SHORT(SHORT((i - p2) MOD 256)); e.out[jt + 5] := SHORT(SHORT((i - p2) DIV 256))
		END;
		comp := e.outLen - hp - hl;
		IF comp >= n - n DIV 32 THEN e.outLen := hp; e.RawLits(0); RETURN END;
		IF sf = 0 THEN v := 2 + ASH(LONG(n), 4) + ASH(LONG(comp), 14)
		ELSIF sf = 2 THEN v := 2 + 8 + ASH(LONG(n), 4) + ASH(LONG(comp), 18)
		ELSE v := 2 + 12 + ASH(LONG(n), 4) + ASH(LONG(comp), 22) END;
		FOR i := 0 TO hl - 1 DO e.out[hp + i] := SHORT(SHORT(SHORT(v MOD 256))); v := v DIV 256 END
	END Lits;

	PROCEDURE (e: Encoder) AddLit (IN src: ARRAY OF BYTE; from, n: INTEGER), NEW;
	BEGIN
		IF n > 0 THEN S.MOVE(S.ADR(src[from]), S.ADR(e.lit[e.nLit]), n); INC(e.nLit, n) END
	END AddLit;

	PROCEDURE (e: Encoder) Block (IN src: ARRAY OF BYTE; beg, bs, be: INTEGER; last: BOOLEAN), NEW;
		(* блок src[bs, be); ссылки — не раньше beg (начало кадра) *)
		VAR i, anchor, h, cand, m, lim, hpos, bsize, v, w, lb: INTEGER;
	BEGIN
		IF last THEN lb := 1 ELSE lb := 0 END;
		e.nSeq := 0; e.nLit := 0;
		i := bs; anchor := bs; lim := be - 4;
		WHILE i < lim DO
			S.MOVE(S.ADR(src[i]), S.ADR(v), 4);
			h := ORD(BITS(v * 9E3779B1H)) DIV 65536 MOD hashN;
			cand := e.hash[h] - e.epoch; e.hash[h] := i - beg + e.epoch;
			cand := cand + beg;
			IF (cand >= beg) & (cand < i) & (i - cand <= maxOff) THEN S.MOVE(S.ADR(src[cand]), S.ADR(w), 4) ELSE w := v + 1 END;
			IF w = v THEN
				m := 4;
				WHILE (i + m < be) & (m < maxMatch) & (src[cand + m] = src[i + m]) DO INC(m) END;
				WHILE (i > anchor) & (cand > beg) & (src[i - 1] = src[cand - 1]) & (m < maxMatch) DO DEC(i); DEC(cand); INC(m) END;
				e.AddLit(src, anchor, i - anchor);
				e.sLL[e.nSeq] := i - anchor; e.sML[e.nSeq] := m;
				IF (i > anchor) & (i - cand = e.rep0) THEN e.sOF[e.nSeq] := 1
				ELSE e.sOF[e.nSeq] := i - cand + 3; e.rep0 := i - cand END;
				INC(e.nSeq);
				INC(i, m); anchor := i;
				(* позиция внутри совпадения — в таблицу, чтобы следующий повтор нашёлся *)
				IF i - 2 < lim THEN
					hpos := i - 2; S.MOVE(S.ADR(src[hpos]), S.ADR(v), 4);
					e.hash[ORD(BITS(v * 9E3779B1H)) DIV 65536 MOD hashN] := hpos - beg + e.epoch
				END
			ELSE
				INC(i, 1 + (i - anchor) DIV 128)
			END
		END;
		IF ~(mutNoTail IN mutations) THEN e.AddLit(src, anchor, be - anchor) END;
		bsize := be - bs;
		hpos := e.outLen;
		e.Reserve(3);
		INC(e.outLen, 3);
		e.Lits; e.Seqs;
		IF e.outLen - hpos - 3 >= bsize THEN
			(* не сжалось: raw *)
			e.outLen := hpos; e.Reserve(3 + bsize);
			h := bsize * 8 + lb;
			e.Byte(h); e.Byte(h DIV 256); e.Byte(h DIV 65536);
			S.MOVE(S.ADR(src[bs]), S.ADR(e.out[e.outLen]), bsize); INC(e.outLen, bsize)
		ELSE
			h := (e.outLen - hpos - 3) * 8 + 4 + lb;
			e.out[hpos] := SHORT(SHORT(h MOD 256)); e.out[hpos + 1] := SHORT(SHORT(h DIV 256 MOD 256));
			e.out[hpos + 2] := SHORT(SHORT(h DIV 65536 MOD 256))
		END
	END Block;

	PROCEDURE (e: Encoder) Compress* (IN src: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Сжать src[beg, beg+len) одним кадром zstd. Результат — out[0, outLen). *)
		VAR p, n, fcs, i: INTEGER; h: LONGINT;
	BEGIN
		e.outLen := 0; e.rep0 := 0;
		IF e.epoch > 7FFFFFFFH - len - 16 THEN
			FOR i := 0 TO hashN - 1 DO e.hash[i] := 0 END;
			e.epoch := 1
		END;
		e.Reserve(32);
		e.Byte(28H); e.Byte(0B5H); e.Byte(2FH); e.Byte(0FDH);
		(* одиночный сегмент, размер содержимого, XXH64 *)
		IF len < 256 THEN e.Byte(20H + 4); e.Byte(len)
		ELSIF len < 65536 + 256 THEN fcs := len - 256; e.Byte(60H + 4); e.Byte(fcs); e.Byte(fcs DIV 256)
		ELSE e.Byte(0A0H + 4); e.Byte(len); e.Byte(len DIV 256); e.Byte(len DIV 65536); e.Byte(len DIV 1000000H) END;
		p := beg;
		REPEAT
			n := beg + len - p; IF n > blockMax THEN n := blockMax END;
			e.Block(src, beg, p, p + n, p + n = beg + len);
			INC(p, n)
		UNTIL p >= beg + len;
		h := XXH64(src, beg, len);
		e.Reserve(4);
		i := Low32(h);
		e.Byte(i); e.Byte(i DIV 256); e.Byte(i DIV 65536); e.Byte(i DIV 1000000H);
		INC(e.epoch, len + 1)
	END Compress;

	(* --- таблицы --------------------------------------------------------------------------------- *)

	PROCEDURE Init;
		VAR i, c, nx: INTEGER; nxt: ARRAY 64 OF INTEGER; ok1: BOOLEAN;
		PROCEDURE L (c, base, bits: INTEGER);
		BEGIN llBase[c] := base; llBits[c] := bits
		END L;
		PROCEDURE M (c, base, bits: INTEGER);
		BEGIN mlBase[c] := base; mlBits[c] := bits
		END M;
		PROCEDURE Set (VAR a: ARRAY OF INTEGER; IN s: ARRAY OF SHORTCHAR);
			(* распределение строкой: «-» — вероятность -1, цифра — значение *)
			VAR k: INTEGER;
		BEGIN
			k := 0;
			WHILE s[k] # 0X DO
				IF s[k] = "-" THEN a[k] := -1 ELSE a[k] := ORD(s[k]) - 48 END;
				INC(k)
			END
		END Set;
	BEGIN
		FOR i := 0 TO 15 DO L(i, i, 0) END;
		L(16, 16, 1); L(17, 18, 1); L(18, 20, 1); L(19, 22, 1); L(20, 24, 2); L(21, 28, 2); L(22, 32, 3); L(23, 40, 3);
		L(24, 48, 4); L(25, 64, 6); L(26, 128, 7); L(27, 256, 8); L(28, 512, 9); L(29, 1024, 10); L(30, 2048, 11);
		L(31, 4096, 12); L(32, 8192, 13); L(33, 16384, 14); L(34, 32768, 15); L(35, 65536, 16);
		FOR i := 0 TO 31 DO M(i, i + 3, 0) END;
		M(32, 35, 1); M(33, 37, 1); M(34, 39, 1); M(35, 41, 1); M(36, 43, 2); M(37, 47, 2); M(38, 51, 3); M(39, 59, 3);
		M(40, 67, 4); M(41, 83, 4); M(42, 99, 5); M(43, 131, 7); M(44, 259, 8); M(45, 515, 9); M(46, 1027, 10);
		M(47, 2051, 11); M(48, 4099, 12); M(49, 8195, 13); M(50, 16387, 14); M(51, 32771, 15); M(52, 65539, 16);
		c := 0; FOR i := 0 TO 63 DO WHILE (c < 35) & (llBase[c + 1] <= i) DO INC(c) END; llCode[i] := c END;
		c := 0; FOR i := 0 TO 127 DO WHILE (c < 52) & (mlBase[c + 1] - 3 <= i) DO INC(c) END; mlCode[i] := c END;
		(* RFC 8878, 3.1.1.3.2.2 *)
		Set(llDef, "43222222222221112222222223211111----");
		Set(mlDef, "1432222221111111111111111111111111111111111111-------");
		Set(ofDef, "111111222111111111111111-----");
		(* строки длиннее массивов на 0X — проверка длины *)
		nx := 0; FOR i := 0 TO 35 DO IF llDef[i] = -1 THEN INC(nx) ELSE INC(nx, llDef[i]) END END; ASSERT(nx = 64, 100);
		nx := 0; FOR i := 0 TO 52 DO IF mlDef[i] = -1 THEN INC(nx) ELSE INC(nx, mlDef[i]) END END; ASSERT(nx = 64, 101);
		nx := 0; FOR i := 0 TO 28 DO IF ofDef[i] = -1 THEN INC(nx) ELSE INC(nx, ofDef[i]) END END; ASSERT(nx = 32, 102);
		ok1 := BuildFse(llPre, llDef, nxt, 36, 6) & BuildFse(mlPre, mlDef, nxt, 53, 6) & BuildFse(ofPre, ofDef, nxt, 29, 5);
		ASSERT(ok1, 103);
		BuildCTab(llEnc, llDef, 36, 6); BuildCTab(mlEnc, mlDef, 53, 6); BuildCTab(ofEnc, ofDef, 29, 5);
		P1 := Mk(9E3779B1H, 85EBCA87H); P2 := Mk(0C2B2AE3DH, 27D4EB4FH); P3 := Mk(165667B1H, 9E3779F9H);
		P4 := Mk(85EBCA77H, 0C2B2AE63H); P5 := Mk(27D4EB2FH, 165667C5H)
	END Init;

BEGIN
	Init
END WebZstd.

MODULE WebDeflate;
(** Сжатие deflate (RFC 1951), обёртки zlib (RFC 1950) и gzip (RFC 1952) для веб-стека: Content-Encoding
	сервера и клиента, permessage-deflate WebSocket (RFC 7692). Чистый код над массивами байт, без соединений.

	Распаковщик (Inflater) и упаковщик (Deflater) — записи со всеми рабочими массивами: после NewInflater и
	NewDeflater (и первого роста выходного буфера) работа идёт без выделений; одна запись обслуживает много
	сообщений подряд. Записи не потокобезопасны: одна на нить (сервер и клиент работают на главной нити).

	Inflater: единица работы — целая единица сжатых данных (тело ответа, сообщение WebSocket); данные могут
	кончаться на границе блока без последнего блока (после sync flush), «хвост» блока — ошибка. Выход растёт
	внутри распаковщика (out), предел maxOut защищает от «бомб». История 32 КБ предыдущей единицы остаётся
	перед новыми данными (outBeg): так работает context takeover permessage-deflate.

	Deflater: LZ77 с цепочками хэшей (уровни 1–3 жадно, 4–9 с ленивым сопоставлением, 0 — без сжатия), блоки
	stored, fixed или dynamic — по наименьшему размеру. Begin начинает поток (raw, zlib, gzip), Write кормит
	данными, Flush завершает блок и выравнивает по байту пустым stored-блоком (sync flush), Finish пишет
	последний блок и концевик. Сжатые байты — out[0, outLen); Clear забирает их, окно остаётся. *)

	IMPORT S := SYSTEM;

	CONST
		(** форматы *)
		fRaw* = 0; fZlib* = 1; fGzip* = 2;
		fAuto* = 3;		(** Inflate: zlib, если заголовок верен, иначе raw (Content-Encoding: deflate в мире бывает и тем, и другим) *)

		(** результат Inflate *)
		ok* = 0; errData* = 1; errTruncated* = 2; errChecksum* = 3; errTooBig* = 4; errHeader* = 5;

		W = 32768;			(* окно *)
		winSize = 65536;		(* буфер окна упаковщика: два окна *)
		maxDist = W - 262;
		minLook = 262;
		maxTok = 16384;
		maxRaw = 32000;		(* блок не охватывает больше сырых байт: stored-блок целиком в окне *)
		fastBits = 9;
		fastSize = 512;
		hashSize = 32768;
		eobSym = 256;
		maxSyms = 320;

		(** порчи — только для тестов (mutations) *)
		mutNoSliding* = 0;		(** упаковщик сдвигает базу окна, но не данные: ссылки при данных больше окна неверны *)
		mutNoChecksum* = 1;		(** распаковщик не сверяет CRC и длину gzip / Adler zlib *)
		mutNoLimit* = 2;			(** распаковщик не ограничивает размер вывода *)

	TYPE
		Bytes* = POINTER TO ARRAY OF BYTE;

		Huff = RECORD
			fast: ARRAY fastSize OF INTEGER;		(* sym * 16 + len для кодов не длиннее fastBits; 0 — нет *)
			count: ARRAY 16 OF INTEGER;
			symbol: ARRAY maxSyms OF INTEGER;
			n: INTEGER							(* кодов с ненулевой длиной *)
		END;

		Inflater* = POINTER TO RECORD
			out-: Bytes;							(** история и вывод: новые данные — out[outBeg, outEnd) *)
			outBeg-, outEnd-: INTEGER;
			lit, dst, cl: Huff;
			lens: ARRAY maxSyms OF INTEGER;
			bb, nb, pad, pos, end: INTEGER;
			lo: INTEGER;						(* ниже этого индекса вывода ссылки запрещены (начало потока) *)
			maxOut: INTEGER;
			final: BOOLEAN;
			msg: BOOLEAN						(* единица — сообщение WebSocket: хвост sync flush 00 00 FF FF снят отправителем *)
		END;

		Deflater* = POINTER TO RECORD
			out-: Bytes;							(** сжатые байты: out[0, outLen) *)
			outLen-: INTEGER;
			level, fmt: INTEGER;
			maxD: INTEGER;						(* наибольшее расстояние ссылки (по окну, согласованному для потока) *)
			maxLazy, nice, chain: INTEGER;
			win: ARRAY winSize + 320 OF BYTE;
			head, prev: ARRAY hashSize OF INTEGER;
			base: INTEGER;						(* абсолютный номер win[0]; старше base ссылки недействительны *)
			wend, pos, blockStart: INTEGER;
			mLen, mDist, prevLen, prevDist: INTEGER;
			avail: BOOLEAN;						(* байт win[pos-1] ждёт решения ленивого сопоставления *)
			tl, td: ARRAY maxTok OF INTEGER;		(* токен: tl — литерал (td = 0) или длина, td — расстояние *)
			ntok, extra: INTEGER;
			lf: ARRAY 286 OF INTEGER;
			df: ARRAY 30 OF INTEGER;
			ll, dl: ARRAY 288 OF INTEGER;			(* длины кодов блока *)
			lc, dc: ARRAY 288 OF INTEGER;			(* коды блока (уже развёрнуты по битам) *)
			cf: ARRAY 19 OF INTEGER;
			cll, ccc: ARRAY 19 OF INTEGER;
			rs, re: ARRAY 320 OF INTEGER;			(* RLE длин кодов: символ и дополнительное значение *)
			nrle: INTEGER;
			bb, nb: INTEGER;						(* битовый писатель *)
			crc: INTEGER;
			adler, total: LONGINT;						(* сырых байт потока (младшие 32 бита) *)
			begun, finished: BOOLEAN;
			(* рабочие массивы построения кодов *)
			sf, so, sw, sp, sd: ARRAY 640 OF INTEGER
		END;

	VAR
		crcTab: ARRAY 256 OF INTEGER;
		lenBase, lenExtra: ARRAY 29 OF INTEGER;
		distBase, distExtra: ARRAY 30 OF INTEGER;
		lenCode: ARRAY 259 OF INTEGER;			(* длина 3..258 -> код 0..28 *)
		distCodeTab: ARRAY 512 OF INTEGER;
		clOrder: ARRAY 19 OF INTEGER;
		fixedLit, fixedDist: Huff;
		fixLL: ARRAY 288 OF INTEGER;
		fixLC: ARRAY 288 OF INTEGER;
		fixDC, fixDL: ARRAY 30 OF INTEGER;
		mutations*: SET;

	(* --- контрольные суммы ------------------------------------------------------------------------ *)

	PROCEDURE Crc32* (crc: INTEGER; IN b: ARRAY OF BYTE; beg, len: INTEGER): INTEGER;
		(** CRC-32 (gzip): crc — предыдущее значение (0 для начала); возвращает новое. *)
		VAR i, c: INTEGER;
	BEGIN
		c := ORD(-BITS(crc));
		FOR i := beg TO beg + len - 1 DO
			c := ORD(BITS(crcTab[ORD(BITS(c) / BITS(b[i] MOD 256)) MOD 256]) / BITS(ASH(c, -8) MOD 1000000H))
		END;
		RETURN ORD(-BITS(c))
	END Crc32;

	PROCEDURE Adler32* (adler: LONGINT; IN b: ARRAY OF BYTE; beg, len: INTEGER): LONGINT;
		(** Adler-32 (zlib): adler — предыдущее значение (1 для начала); значение 0..2^32-1. *)
		VAR s1, s2: LONGINT; i, n: INTEGER;
	BEGIN
		s1 := adler MOD 65536; s2 := adler DIV 65536 MOD 65536;
		i := beg;
		WHILE len > 0 DO
			n := len; IF n > 3800 THEN n := 3800 END;
			DEC(len, n);
			WHILE n > 0 DO s1 := s1 + b[i] MOD 256; s2 := s2 + s1; INC(i); DEC(n) END;
			s1 := s1 MOD 65521; s2 := s2 MOD 65521
		END;
		RETURN s2 * 65536 + s1
	END Adler32;

	PROCEDURE Rev (code, len: INTEGER): INTEGER;
		VAR r, i: INTEGER;
	BEGIN
		r := 0;
		FOR i := 1 TO len DO r := r * 2 + code MOD 2; code := code DIV 2 END;
		RETURN r
	END Rev;

	PROCEDURE Is (IN v: ARRAY OF BYTE; beg, len: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, c: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < len) & (s[i] # 0X) DO
			c := v[beg + i] MOD 256; IF (c >= 65) & (c <= 90) THEN INC(c, 32) END;
			IF c # ORD(s[i]) THEN RETURN FALSE END;
			INC(i)
		END;
		RETURN (i = len) & (s[i] = 0X)
	END Is;

	PROCEDURE ContentFormat* (IN v: ARRAY OF BYTE; beg, len: INTEGER): INTEGER;
		(** Формат по значению Content-Encoding v[beg, beg+len): gzip и x-gzip — fGzip, deflate — fAuto (zlib или raw);
			-1 — тело не сжато (identity, пусто) или кодирование не поддержано (br, список кодирований и т. п.). *)
	BEGIN
		WHILE (len > 0) & ((v[beg] = 32) OR (v[beg] = 9)) DO INC(beg); DEC(len) END;
		WHILE (len > 0) & ((v[beg + len - 1] = 32) OR (v[beg + len - 1] = 9)) DO DEC(len) END;
		IF Is(v, beg, len, "gzip") OR Is(v, beg, len, "x-gzip") THEN RETURN fGzip END;
		IF Is(v, beg, len, "deflate") THEN RETURN fAuto END;
		RETURN -1
	END ContentFormat;

	(* --- таблица Хаффмана для распаковки ------------------------------------------------------------ *)

	PROCEDURE Build (VAR h: Huff; IN lens: ARRAY OF INTEGER; base, n: INTEGER): BOOLEAN;
		(* канонический код по длинам; FALSE — код переполнен или неполон (кроме единственного кода) *)
		VAR i, len, left, code, k, j, r, t, sym, step: INTEGER; offs: ARRAY 17 OF INTEGER;
	BEGIN
		FOR i := 0 TO 15 DO h.count[i] := 0 END;
		FOR i := 0 TO n - 1 DO INC(h.count[lens[base + i]]) END;
		FOR i := 0 TO fastSize - 1 DO h.fast[i] := 0 END;
		h.n := n - h.count[0];
		IF h.n = 0 THEN RETURN TRUE END;
		left := 1;
		FOR len := 1 TO 15 DO
			left := left * 2 - h.count[len];
			IF left < 0 THEN RETURN FALSE END
		END;
		offs[1] := 0;
		FOR len := 1 TO 14 DO offs[len + 1] := offs[len] + h.count[len] END;
		FOR i := 0 TO n - 1 DO
			IF lens[base + i] # 0 THEN
				h.symbol[offs[lens[base + i]]] := i; INC(offs[lens[base + i]])
			END
		END;
		IF (left > 0) & (h.n # 1) THEN RETURN FALSE END;
		code := 0; k := 0;
		FOR len := 1 TO 15 DO
			FOR j := 1 TO h.count[len] DO
				sym := h.symbol[k]; INC(k);
				IF len <= fastBits THEN
					r := Rev(code, len); step := ASH(1, len);
					t := r;
					WHILE t < fastSize DO h.fast[t] := sym * 16 + len; INC(t, step) END
				END;
				INC(code)
			END;
			code := code * 2
		END;
		RETURN TRUE
	END Build;

	(* --- распаковщик ------------------------------------------------------------------------------- *)

	PROCEDURE NewInflater* (): Inflater;
		VAR i: Inflater;
	BEGIN
		NEW(i); NEW(i.out, 4096);
		RETURN i
	END NewInflater;

	PROCEDURE (i: Inflater) Reset*, NEW;
		(** Забыть историю: следующая единица начинает новый поток. *)
	BEGIN
		i.outBeg := 0; i.outEnd := 0
	END Reset;

	PROCEDURE (i: Inflater) Ensure (need: INTEGER): BOOLEAN, NEW;
		VAR nb: Bytes; n, cap: INTEGER;
	BEGIN
		IF need <= LEN(i.out^) THEN RETURN TRUE END;
		cap := i.outBeg + i.maxOut + 258;
		IF (need > cap) & ~(2 IN mutations) THEN RETURN FALSE END;
		n := 2 * LEN(i.out^);
		WHILE n < need DO n := 2 * n END;
		IF (n > cap) & (cap >= need) THEN n := cap END;
		NEW(nb, n);
		IF i.outEnd > 0 THEN S.MOVE(S.ADR(i.out[0]), S.ADR(nb[0]), i.outEnd) END;
		i.out := nb;
		RETURN TRUE
	END Ensure;

	PROCEDURE (i: Inflater) Refill (IN src: ARRAY OF BYTE), NEW;
		(* добирает биты; за концом входа — нулевые байты (pad) *)
	BEGIN
		WHILE i.nb <= 23 DO
			IF i.pos < i.end THEN i.bb := i.bb + ASH(src[i.pos] MOD 256, i.nb); INC(i.pos)
			ELSE INC(i.pad) END;
			INC(i.nb, 8)
		END
	END Refill;

	PROCEDURE (i: Inflater) Over (): BOOLEAN, NEW;
		(* прочитано ли больше, чем было во входе *)
	BEGIN
		RETURN i.pad * 8 > i.nb
	END Over;

	PROCEDURE (i: Inflater) Bits (IN src: ARRAY OF BYTE; n: INTEGER): INTEGER, NEW;
		VAR v: INTEGER;
	BEGIN
		IF n = 0 THEN RETURN 0 END;
		IF i.nb < n THEN i.Refill(src) END;
		v := i.bb MOD ASH(1, n);
		i.bb := ASH(i.bb, -n); DEC(i.nb, n);
		RETURN v
	END Bits;

	PROCEDURE (i: Inflater) Decode (IN src: ARRAY OF BYTE; VAR h: Huff): INTEGER, NEW;
		(* символ или -1; биты уже добраны (не меньше 15) *)
		VAR e, len, code, first, index, count, b: INTEGER;
	BEGIN
		e := h.fast[i.bb MOD fastSize];
		IF e # 0 THEN
			len := e MOD 16; i.bb := ASH(i.bb, -len); DEC(i.nb, len);
			RETURN e DIV 16
		END;
		code := 0; first := 0; index := 0; b := i.bb;
		FOR len := 1 TO 15 DO
			code := code + b MOD 2; b := ASH(b, -1);
			count := h.count[len];
			IF code - count < first THEN
				i.bb := ASH(i.bb, -len); DEC(i.nb, len);
				RETURN h.symbol[index + (code - first)]
			END;
			INC(index, count); INC(first, count);
			first := first * 2; code := code * 2
		END;
		RETURN -1
	END Decode;

	PROCEDURE (i: Inflater) Codes (IN src: ARRAY OF BYTE; VAR lit, dst: Huff): INTEGER, NEW;
		(* символы блока до конца блока *)
		VAR sym, len, dist, o, k, e, lim: INTEGER;
	BEGIN
		o := i.outEnd;
		LOOP
			i.Refill(src);
			IF o + 258 > LEN(i.out^) THEN
				i.outEnd := o;
				IF ~i.Ensure(o + 258) THEN RETURN errTooBig END
			END;
			sym := i.Decode(src, lit);
			IF sym < 0 THEN i.outEnd := o; RETURN errData END;
			IF i.Over() THEN i.outEnd := o; RETURN errTruncated END;
			IF sym < 256 THEN
				i.out[o] := S.VAL(BYTE, sym); INC(o)
			ELSIF sym = eobSym THEN
				i.outEnd := o; RETURN ok
			ELSE
				DEC(sym, 257);
				IF sym >= 29 THEN i.outEnd := o; RETURN errData END;
				len := lenBase[sym];
				e := lenExtra[sym];
				IF e > 0 THEN len := len + i.bb MOD ASH(1, e); i.bb := ASH(i.bb, -e); DEC(i.nb, e) END;
				i.Refill(src);
				sym := i.Decode(src, dst);
				IF (sym < 0) OR (sym >= 30) THEN i.outEnd := o; RETURN errData END;
				i.Refill(src);
				dist := distBase[sym];
				e := distExtra[sym];
				IF e > 0 THEN dist := dist + i.bb MOD ASH(1, e); i.bb := ASH(i.bb, -e); DEC(i.nb, e) END;
				IF i.Over() THEN i.outEnd := o; RETURN errTruncated END;
				IF dist > o - i.lo THEN i.outEnd := o; RETURN errData END;
				IF dist >= len THEN
					S.MOVE(S.ADR(i.out[o - dist]), S.ADR(i.out[o]), len); INC(o, len)
				ELSE
					FOR k := 1 TO len DO i.out[o] := i.out[o - dist]; INC(o) END
				END
			END;
			IF (o - i.outBeg > i.maxOut) & ~(2 IN mutations) THEN i.outEnd := o; RETURN errTooBig END
		END
	END Codes;

	PROCEDURE (i: Inflater) Stored (IN src: ARRAY OF BYTE): INTEGER, NEW;
		VAR n, nn, back, o: INTEGER;
	BEGIN
		(* выравнивание: остаток текущего байта пропускается, целые байты буфера возвращаются входу *)
		i.bb := ASH(i.bb, -(i.nb MOD 8)); DEC(i.nb, i.nb MOD 8);
		back := i.nb DIV 8;
		IF back < i.pad THEN RETURN errTruncated END;
		DEC(i.pos, back - i.pad);
		i.bb := 0; i.nb := 0; i.pad := 0;
		IF i.msg & (i.end = i.pos) THEN RETURN ok END;		(* пустой блок: его LEN и NLEN (хвост sync flush) отправитель снял *)
		IF i.end - i.pos < 4 THEN RETURN errTruncated END;
		n := src[i.pos] MOD 256 + 256 * (src[i.pos + 1] MOD 256);
		nn := src[i.pos + 2] MOD 256 + 256 * (src[i.pos + 3] MOD 256);
		INC(i.pos, 4);
		IF n + nn # 65535 THEN RETURN errData END;
		IF i.end - i.pos < n THEN RETURN errTruncated END;
		o := i.outEnd;
		IF (o - i.outBeg + n > i.maxOut) & ~(2 IN mutations) THEN RETURN errTooBig END;
		IF ~i.Ensure(o + n) THEN RETURN errTooBig END;
		IF n > 0 THEN S.MOVE(S.ADR(src[i.pos]), S.ADR(i.out[o]), n) END;
		INC(i.pos, n); INC(i.outEnd, n);
		RETURN ok
	END Stored;

	PROCEDURE (i: Inflater) Dynamic (IN src: ARRAY OF BYTE): INTEGER, NEW;
		VAR nlen, ndist, ncode, idx, sym, rep, v, k: INTEGER;
	BEGIN
		nlen := i.Bits(src, 5) + 257; ndist := i.Bits(src, 5) + 1; ncode := i.Bits(src, 4) + 4;
		IF i.Over() THEN RETURN errTruncated END;
		IF (nlen > 286) OR (ndist > 30) THEN RETURN errData END;
		FOR idx := 0 TO 18 DO i.lens[idx] := 0 END;
		FOR idx := 0 TO ncode - 1 DO i.lens[clOrder[idx]] := i.Bits(src, 3) END;
		IF i.Over() THEN RETURN errTruncated END;
		IF ~Build(i.cl, i.lens, 0, 19) THEN RETURN errData END;
		idx := 0;
		WHILE idx < nlen + ndist DO
			i.Refill(src);
			sym := i.Decode(src, i.cl);
			IF sym < 0 THEN RETURN errData END;
			IF sym < 16 THEN i.lens[idx] := sym; INC(idx)
			ELSE
				IF sym = 16 THEN
					IF idx = 0 THEN RETURN errData END;
					v := i.lens[idx - 1]; rep := 3 + i.Bits(src, 2)
				ELSIF sym = 17 THEN v := 0; rep := 3 + i.Bits(src, 3)
				ELSE v := 0; rep := 11 + i.Bits(src, 7) END;
				IF idx + rep > nlen + ndist THEN RETURN errData END;
				FOR k := 1 TO rep DO i.lens[idx] := v; INC(idx) END
			END;
			IF i.Over() THEN RETURN errTruncated END
		END;
		IF i.lens[eobSym] = 0 THEN RETURN errData END;
		IF ~Build(i.lit, i.lens, 0, nlen) THEN RETURN errData END;
		IF ~Build(i.dst, i.lens, nlen, ndist) THEN RETURN errData END;
		RETURN i.Codes(src, i.lit, i.dst)
	END Dynamic;

	PROCEDURE (i: Inflater) Blocks (IN src: ARRAY OF BYTE; keepOpen: BOOLEAN): INTEGER, NEW;
		(* блоки до последнего; keepOpen: вход может кончиться на границе блока без последнего *)
		VAR res, t: INTEGER; final: BOOLEAN;
	BEGIN
		LOOP
			IF keepOpen & (i.pos >= i.end) & (i.nb - 8 * i.pad < 8) THEN i.final := FALSE; RETURN ok END;
			final := i.Bits(src, 1) = 1; t := i.Bits(src, 2);
			IF i.Over() THEN RETURN errTruncated END;
			IF t = 0 THEN res := i.Stored(src)
			ELSIF t = 1 THEN res := i.Codes(src, fixedLit, fixedDist)
			ELSIF t = 2 THEN res := i.Dynamic(src)
			ELSE res := errData END;
			IF res # ok THEN RETURN res END;
			IF final THEN i.final := TRUE; RETURN ok END
		END
	END Blocks;

	PROCEDURE (i: Inflater) Begin (maxOut: INTEGER), NEW;
		VAR keep: INTEGER;
	BEGIN
		keep := i.outEnd; IF keep > W THEN keep := W END;
		IF (keep > 0) & (keep < i.outEnd) THEN
			S.MOVE(S.ADR(i.out[i.outEnd - keep]), S.ADR(i.out[0]), keep)
		END;
		i.outBeg := keep; i.outEnd := keep; i.lo := 0;
		i.maxOut := maxOut;
		i.bb := 0; i.nb := 0; i.pad := 0; i.final := FALSE
	END Begin;

	PROCEDURE (i: Inflater) Inflate* (IN src: ARRAY OF BYTE; beg, len, fmt, maxOut: INTEGER): INTEGER, NEW;
		(** Распаковать src[beg, beg+len). Результат — out[outBeg, outEnd). maxOut — наибольший размер вывода. *)
		VAR res, p, flg, cmf, crc, isize, flags, xlen, n, mStart: INTEGER; adler: LONGINT;
	BEGIN
		i.Begin(maxOut);
		i.pos := beg; i.end := beg + len;
		IF fmt = fAuto THEN
			IF len >= 2 THEN
				cmf := src[beg] MOD 256; flg := src[beg + 1] MOD 256;
				IF (cmf MOD 16 = 8) & (cmf DIV 16 <= 7) & ((cmf * 256 + flg) MOD 31 = 0) & (flg DIV 32 MOD 2 = 0) THEN
					fmt := fZlib
				ELSE fmt := fRaw END
			ELSE fmt := fRaw END
		END;
		IF fmt = fRaw THEN
			res := i.Blocks(src, TRUE);
			RETURN res
		ELSIF fmt = fZlib THEN
			IF len < 2 THEN RETURN errTruncated END;
			cmf := src[beg] MOD 256; flg := src[beg + 1] MOD 256;
			IF (cmf MOD 16 # 8) OR (cmf DIV 16 > 7) OR ((cmf * 256 + flg) MOD 31 # 0) OR (flg DIV 32 MOD 2 = 1) THEN
				RETURN errHeader
			END;
			i.lo := i.outBeg;
			INC(i.pos, 2);
			res := i.Blocks(src, FALSE);
			IF res # ok THEN RETURN res END;
			(* адрес конца блока: целые непрочитанные байты вернуть входу *)
			p := i.pos - (i.nb DIV 8 - i.pad);
			IF i.pad > i.nb DIV 8 THEN RETURN errTruncated END;
			IF p + 4 > i.end THEN RETURN errTruncated END;
			IF ~(1 IN mutations) THEN
				adler := (src[p] MOD 256) * 256 + src[p + 1] MOD 256;
				adler := adler * 65536 + ((src[p + 2] MOD 256) * 256 + src[p + 3] MOD 256);
				IF Adler32(1, i.out^, i.outBeg, i.outEnd - i.outBeg) # adler THEN RETURN errChecksum END
			END;
			RETURN ok
		ELSE
			(* gzip: члены подряд *)
			LOOP
				p := i.pos;
				IF i.end - p < 18 THEN RETURN errTruncated END;
				IF (src[p] MOD 256 # 1FH) OR (src[p + 1] MOD 256 # 8BH) OR (src[p + 2] MOD 256 # 8) THEN RETURN errHeader END;
				flags := src[p + 3] MOD 256;
				IF flags DIV 32 > 0 THEN RETURN errHeader END;		(* зарезервированные биты *)
				INC(p, 10);
				IF flags DIV 4 MOD 2 = 1 THEN
					IF p + 2 > i.end THEN RETURN errTruncated END;
					xlen := src[p] MOD 256 + 256 * (src[p + 1] MOD 256); INC(p, 2 + xlen)
				END;
				IF flags DIV 8 MOD 2 = 1 THEN
					WHILE (p < i.end) & (src[p] # 0) DO INC(p) END; INC(p)
				END;
				IF flags DIV 16 MOD 2 = 1 THEN
					WHILE (p < i.end) & (src[p] # 0) DO INC(p) END; INC(p)
				END;
				IF flags DIV 2 MOD 2 = 1 THEN INC(p, 2) END;
				IF p > i.end THEN RETURN errTruncated END;
				i.pos := p; i.bb := 0; i.nb := 0; i.pad := 0;
				mStart := i.outEnd; i.lo := mStart;
				res := i.Blocks(src, FALSE);
				IF res # ok THEN RETURN res END;
				IF i.pad > i.nb DIV 8 THEN RETURN errTruncated END;
				p := i.pos - (i.nb DIV 8 - i.pad);
				i.bb := 0; i.nb := 0; i.pad := 0;
				IF p + 8 > i.end THEN RETURN errTruncated END;
				IF ~(1 IN mutations) THEN
					S.MOVE(S.ADR(src[p]), S.ADR(crc), 4);
					S.MOVE(S.ADR(src[p + 4]), S.ADR(isize), 4);
					IF Crc32(0, i.out^, mStart, i.outEnd - mStart) # crc THEN RETURN errChecksum END;
					IF i.outEnd - mStart # isize THEN RETURN errChecksum END
				END;
				i.pos := p + 8;
				(* ещё один член или нулевое заполнение до конца *)
				n := i.pos;
				WHILE (n < i.end) & (src[n] = 0) DO INC(n) END;
				IF n = i.end THEN RETURN ok END;
				IF i.end - i.pos < 10 THEN RETURN errData END
			END
		END
	END Inflate;

	PROCEDURE (i: Inflater) InflateMsg* (IN src: ARRAY OF BYTE; beg, len, maxOut: INTEGER): INTEGER, NEW;
		(** Сообщение permessage-deflate (RFC 7692, 7.2.2): raw-поток без хвоста 00 00 FF FF, последнего блока может
			не быть; история предыдущих сообщений (context takeover) остаётся, Reset её забывает. Хвост не копируется
			и массив не меняется: пустой stored-блок, чьи LEN и NLEN сняты, достраивается. *)
		VAR res: INTEGER;
	BEGIN
		i.msg := TRUE;
		res := i.Inflate(src, beg, len, fRaw, maxOut);
		i.msg := FALSE;
		RETURN res
	END InflateMsg;

	(* --- упаковщик ----------------------------------------------------------------------------------- *)

	PROCEDURE (d: Deflater) SetLevel* (level: INTEGER), NEW;
	BEGIN
		IF level < 0 THEN level := 0 ELSIF level > 9 THEN level := 9 END;
		d.level := level;
		CASE level OF
		| 0: d.maxLazy := 0; d.nice := 0; d.chain := 0
		| 1: d.maxLazy := 0; d.nice := 8; d.chain := 4
		| 2: d.maxLazy := 0; d.nice := 16; d.chain := 8
		| 3: d.maxLazy := 0; d.nice := 32; d.chain := 32
		| 4: d.maxLazy := 4; d.nice := 16; d.chain := 16
		| 5: d.maxLazy := 16; d.nice := 32; d.chain := 32
		| 6: d.maxLazy := 16; d.nice := 128; d.chain := 128
		| 7: d.maxLazy := 32; d.nice := 128; d.chain := 256
		| 8: d.maxLazy := 128; d.nice := 258; d.chain := 1024
		| 9: d.maxLazy := 258; d.nice := 258; d.chain := 4096
		END
	END SetLevel;

	PROCEDURE (d: Deflater) SetWindowBits* (bits: INTEGER), NEW;
		(** Окно потока 2^bits байт (8..15): ссылки не дальше. Для permessage-deflate (max_window_bits) до Begin. *)
	BEGIN
		IF bits >= 15 THEN d.maxD := maxDist
		ELSE
			IF bits < 8 THEN bits := 8 END;
			d.maxD := ASH(1, bits)
		END
	END SetWindowBits;

	PROCEDURE NewDeflater* (level: INTEGER): Deflater;
		(** level 0..9 (0 — без сжатия, 6 — обычный). *)
		VAR d: Deflater;
	BEGIN
		NEW(d); NEW(d.out, 16384);
		d.base := 1; d.maxD := maxDist;
		d.SetLevel(level);
		RETURN d
	END NewDeflater;

	PROCEDURE (d: Deflater) Clear*, NEW;
		(** Сжатые байты забраны: выход пуст, окно остаётся. *)
	BEGIN
		d.outLen := 0
	END Clear;

	PROCEDURE (d: Deflater) Reserve (n: INTEGER), NEW;
		VAR nb: Bytes; m: INTEGER;
	BEGIN
		IF d.outLen + n > LEN(d.out^) THEN
			m := 2 * LEN(d.out^);
			WHILE m < d.outLen + n DO m := 2 * m END;
			NEW(nb, m);
			IF d.outLen > 0 THEN S.MOVE(S.ADR(d.out[0]), S.ADR(nb[0]), d.outLen) END;
			d.out := nb
		END
	END Reserve;

	PROCEDURE (d: Deflater) PutBits (v, n: INTEGER), NEW;
		(* v < 2^n, n <= 16; место зарезервировано *)
	BEGIN
		d.bb := d.bb + ASH(v, d.nb); INC(d.nb, n);
		WHILE d.nb >= 8 DO
			d.out[d.outLen] := S.VAL(BYTE, d.bb MOD 256); INC(d.outLen);
			d.bb := ASH(d.bb, -8); DEC(d.nb, 8)
		END
	END PutBits;

	PROCEDURE (d: Deflater) Align, NEW;
	BEGIN
		IF d.nb > 0 THEN
			d.out[d.outLen] := S.VAL(BYTE, d.bb MOD 256); INC(d.outLen); d.bb := 0; d.nb := 0
		END
	END Align;

	PROCEDURE (d: Deflater) PutByte (b: INTEGER), NEW;
	BEGIN
		d.out[d.outLen] := S.VAL(BYTE, b MOD 256); INC(d.outLen)
	END PutByte;

	(* --- коды Хаффмана упаковщика --------------------------------------------------------------------- *)

	PROCEDURE (d: Deflater) BuildLens (IN freq: ARRAY OF INTEGER; n, limit: INTEGER; VAR lens: ARRAY OF INTEGER), NEW;
		(* длины кодов Хаффмана не больше limit; всегда не меньше двух кодов (полный код) *)
		VAR i, j, k, m, a, b, t, ip, jp, maxl, dummy: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO lens[i] := 0; d.sf[i] := freq[i] END;
		k := 0;
		FOR i := 0 TO n - 1 DO IF d.sf[i] > 0 THEN INC(k) END END;
		IF k = 0 THEN RETURN END;
		IF k = 1 THEN
			FOR i := 0 TO n - 1 DO
				IF d.sf[i] > 0 THEN
					IF i = 0 THEN dummy := 1 ELSE dummy := 0 END;
					lens[i] := 1; lens[dummy] := 1
				END
			END;
			RETURN
		END;
		LOOP
			(* листья по возрастанию веса (вставка) *)
			m := 0;
			FOR i := 0 TO n - 1 DO
				IF d.sf[i] > 0 THEN
					j := m;
					WHILE (j > 0) & (d.sw[j - 1] > d.sf[i]) DO d.sw[j] := d.sw[j - 1]; d.so[j] := d.so[j - 1]; DEC(j) END;
					d.sw[j] := d.sf[i]; d.so[j] := i; INC(m)
				END
			END;
			(* две очереди: листья 0..m-1, внутренние m..2m-2 *)
			ip := 0; jp := m; t := m;
			WHILE t < 2 * m - 1 DO
				IF (ip < m) & ((jp >= t) OR (d.sw[ip] <= d.sw[jp])) THEN a := ip; INC(ip)
				ELSE a := jp; INC(jp) END;
				IF (ip < m) & ((jp >= t) OR (d.sw[ip] <= d.sw[jp])) THEN b := ip; INC(ip)
				ELSE b := jp; INC(jp) END;
				d.sw[t] := d.sw[a] + d.sw[b]; d.sp[a] := t; d.sp[b] := t;
				INC(t)
			END;
			d.sd[2 * m - 2] := 0; maxl := 0;
			FOR i := 2 * m - 3 TO 0 BY -1 DO
				d.sd[i] := d.sd[d.sp[i]] + 1;
				IF (i < m) & (d.sd[i] > maxl) THEN maxl := d.sd[i] END
			END;
			IF maxl <= limit THEN EXIT END;
			FOR i := 0 TO n - 1 DO IF d.sf[i] > 0 THEN d.sf[i] := (d.sf[i] + 1) DIV 2 END END
		END;
		FOR i := 0 TO m - 1 DO lens[d.so[i]] := d.sd[i] END
	END BuildLens;

	PROCEDURE GenCodes (IN lens: ARRAY OF INTEGER; n: INTEGER; VAR codes: ARRAY OF INTEGER);
		(* канонические коды, развёрнутые для записи младшим битом вперёд *)
		VAR cnt, next: ARRAY 17 OF INTEGER; i, bits, code: INTEGER;
	BEGIN
		FOR i := 0 TO 16 DO cnt[i] := 0; next[i] := 0 END;
		FOR i := 0 TO n - 1 DO INC(cnt[lens[i]]) END;
		cnt[0] := 0; code := 0;
		FOR bits := 1 TO 15 DO code := (code + cnt[bits - 1]) * 2; next[bits] := code END;
		FOR i := 0 TO n - 1 DO
			IF lens[i] # 0 THEN codes[i] := Rev(next[lens[i]], lens[i]); INC(next[lens[i]]) ELSE codes[i] := 0 END
		END
	END GenCodes;

	PROCEDURE DistCode (dist: INTEGER): INTEGER;
	BEGIN
		IF dist <= 256 THEN RETURN distCodeTab[dist - 1] END;
		RETURN distCodeTab[256 + (dist - 1) DIV 128]
	END DistCode;

	(* --- блок ---------------------------------------------------------------------------------------------- *)

	PROCEDURE (d: Deflater) AddTok (l, dist: INTEGER), NEW;
		VAR c: INTEGER;
	BEGIN
		d.tl[d.ntok] := l; d.td[d.ntok] := dist; INC(d.ntok);
		IF dist = 0 THEN INC(d.lf[l])
		ELSE
			c := lenCode[l]; INC(d.lf[257 + c]); INC(d.extra, lenExtra[c]);
			c := DistCode(dist); INC(d.df[c]); INC(d.extra, distExtra[c])
		END
	END AddTok;

	PROCEDURE (d: Deflater) WriteTokens (IN lc, ll, dc, dl: ARRAY OF INTEGER), NEW;
		VAR k, l, dist, c, e: INTEGER;
	BEGIN
		FOR k := 0 TO d.ntok - 1 DO
			l := d.tl[k]; dist := d.td[k];
			IF dist = 0 THEN d.PutBits(lc[l], ll[l])
			ELSE
				c := lenCode[l];
				d.PutBits(lc[257 + c], ll[257 + c]);
				e := lenExtra[c];
				IF e > 0 THEN d.PutBits(l - lenBase[c], e) END;
				c := DistCode(dist);
				d.PutBits(dc[c], dl[c]);
				e := distExtra[c];
				IF e > 0 THEN d.PutBits(dist - distBase[c], e) END
			END
		END;
		d.PutBits(lc[eobSym], ll[eobSym])
	END WriteTokens;

	PROCEDURE (d: Deflater) Stored (rawBeg, rawLen: INTEGER; final: BOOLEAN), NEW;
		(* stored-блок (rawLen <= 65535); final — признак последнего *)
	BEGIN
		d.Reserve(rawLen + 16);
		IF final THEN d.PutBits(1, 1) ELSE d.PutBits(0, 1) END;
		d.PutBits(0, 2);
		d.Align;
		d.PutByte(rawLen); d.PutByte(rawLen DIV 256);
		d.PutByte(65535 - rawLen); d.PutByte((65535 - rawLen) DIV 256);
		IF rawLen > 0 THEN
			S.MOVE(S.ADR(d.win[rawBeg]), S.ADR(d.out[d.outLen]), rawLen); INC(d.outLen, rawLen)
		END
	END Stored;

	PROCEDURE (d: Deflater) Block (final: BOOLEAN), NEW;
		(* выписать накопленные токены одним блоком *)
		VAR rawEnd, rawLen, rawBeg, i, nlit, ndist, ncode, sFixed, sDyn, sStored, v, run, cur, j, t, sym: INTEGER;
	BEGIN
		rawEnd := d.pos; IF d.avail THEN DEC(rawEnd) END;
		rawBeg := d.blockStart; rawLen := rawEnd - rawBeg;
		IF d.level = 0 THEN
			IF (rawLen > 0) OR final THEN d.Stored(rawBeg, rawLen, final) END;
			d.blockStart := rawEnd;
			RETURN
		END;
		IF (d.ntok = 0) & (rawLen = 0) & ~final THEN RETURN END;
		d.Reserve(rawLen + 64);
		d.lf[eobSym] := 1;
		(* dynamic: длины, RLE, размер *)
		d.BuildLens(d.lf, 286, 15, d.ll);
		d.BuildLens(d.df, 30, 15, d.dl);
		nlit := 286; WHILE (nlit > 257) & (d.ll[nlit - 1] = 0) DO DEC(nlit) END;
		ndist := 30; WHILE (ndist > 1) & (d.dl[ndist - 1] = 0) DO DEC(ndist) END;
		(* RLE общей последовательности длин *)
		d.nrle := 0; i := 0;
		WHILE i < nlit + ndist DO
			IF i < nlit THEN cur := d.ll[i] ELSE cur := d.dl[i - nlit] END;
			run := 1; v := cur;
			WHILE (i + run < nlit + ndist) & (run < 138) & (v = cur) DO
				IF i + run < nlit THEN v := d.ll[i + run] ELSE v := d.dl[i + run - nlit] END;
				IF v = cur THEN INC(run) END
			END;
			IF cur = 0 THEN
				IF run >= 11 THEN d.rs[d.nrle] := 18; d.re[d.nrle] := run - 11; INC(d.nrle)
				ELSIF run >= 3 THEN d.rs[d.nrle] := 17; d.re[d.nrle] := run - 3; INC(d.nrle)
				ELSE FOR j := 1 TO run DO d.rs[d.nrle] := 0; d.re[d.nrle] := 0; INC(d.nrle) END END
			ELSE
				d.rs[d.nrle] := cur; d.re[d.nrle] := 0; INC(d.nrle);
				t := run - 1;
				WHILE t >= 3 DO
					j := t; IF j > 6 THEN j := 6 END;
					d.rs[d.nrle] := 16; d.re[d.nrle] := j - 3; INC(d.nrle); DEC(t, j)
				END;
				FOR j := 1 TO t DO d.rs[d.nrle] := cur; d.re[d.nrle] := 0; INC(d.nrle) END
			END;
			INC(i, run)
		END;
		FOR i := 0 TO 18 DO d.cf[i] := 0 END;
		FOR i := 0 TO d.nrle - 1 DO INC(d.cf[d.rs[i]]) END;
		d.BuildLens(d.cf, 19, 7, d.cll);
		ncode := 19; WHILE (ncode > 4) & (d.cll[clOrder[ncode - 1]] = 0) DO DEC(ncode) END;
		sDyn := 3 + 14 + 3 * ncode + d.extra;
		FOR i := 0 TO d.nrle - 1 DO
			sDyn := sDyn + d.cll[d.rs[i]];
			IF d.rs[i] = 16 THEN INC(sDyn, 2) ELSIF d.rs[i] = 17 THEN INC(sDyn, 3) ELSIF d.rs[i] = 18 THEN INC(sDyn, 7) END
		END;
		sFixed := 3 + d.extra;
		FOR i := 0 TO 285 DO
			sDyn := sDyn + d.lf[i] * d.ll[i]; sFixed := sFixed + d.lf[i] * fixLL[i]
		END;
		FOR i := 0 TO 29 DO sDyn := sDyn + d.df[i] * d.dl[i]; sFixed := sFixed + d.df[i] * 5 END;
		sStored := 3 + 7 + 32 + 8 * rawLen;		(* до 7 бит выравнивания *)
		IF (sStored <= sFixed) & (sStored <= sDyn) & (rawLen <= 65535) THEN
			d.Stored(rawBeg, rawLen, final)
		ELSIF sFixed <= sDyn THEN
			IF final THEN d.PutBits(1, 1) ELSE d.PutBits(0, 1) END;
			d.PutBits(1, 2);
			d.WriteTokens(fixLC, fixLL, fixDC, fixDL)
		ELSE
			GenCodes(d.ll, 286, d.lc); GenCodes(d.dl, 30, d.dc);
			GenCodes(d.cll, 19, d.ccc);
			IF final THEN d.PutBits(1, 1) ELSE d.PutBits(0, 1) END;
			d.PutBits(2, 2);
			d.PutBits(nlit - 257, 5); d.PutBits(ndist - 1, 5); d.PutBits(ncode - 4, 4);
			FOR i := 0 TO ncode - 1 DO d.PutBits(d.cll[clOrder[i]], 3) END;
			FOR i := 0 TO d.nrle - 1 DO
				sym := d.rs[i];
				d.PutBits(d.ccc[sym], d.cll[sym]);
				IF sym = 16 THEN d.PutBits(d.re[i], 2) ELSIF sym = 17 THEN d.PutBits(d.re[i], 3)
				ELSIF sym = 18 THEN d.PutBits(d.re[i], 7) END
			END;
			d.WriteTokens(d.lc, d.ll, d.dc, d.dl)
		END;
		d.ntok := 0; d.extra := 0;
		FOR i := 0 TO 285 DO d.lf[i] := 0 END;
		FOR i := 0 TO 29 DO d.df[i] := 0 END;
		d.blockStart := rawEnd
	END Block;

	(* --- сопоставление ------------------------------------------------------------------------------------- *)

	PROCEDURE (d: Deflater) Insert (p: INTEGER): INTEGER, NEW;
		(* строка в p попадает в цепочку; возвращает прежнюю голову (абсолютный номер, 0 — нет) *)
		VAR h, old, a: INTEGER;
	BEGIN
		h := ORD(BITS(ASH(d.win[p] MOD 256, 10)) / BITS(ASH(d.win[p + 1] MOD 256, 5)) / BITS(d.win[p + 2] MOD 256)) MOD hashSize;
		old := d.head[h]; a := d.base + p;
		d.prev[a MOD hashSize] := old; d.head[h] := a;
		RETURN old
	END Insert;

	PROCEDURE (d: Deflater) Longest (cand, cur, best, look: INTEGER; OUT dist: INTEGER): INTEGER, NEW;
		(* самое длинное совпадение со строкой в cur среди цепочки с головой cand (абсолютный номер) *)
		VAR curAbs, lim, c, len, maxL, chain, nxt: INTEGER;
	BEGIN
		maxL := look; IF maxL > 258 THEN maxL := 258 END;
		IF best >= maxL THEN RETURN best END;
		curAbs := d.base + cur;
		lim := curAbs - d.maxD; IF lim < d.base - 1 THEN lim := d.base - 1 END;
		chain := d.chain;
		LOOP
			IF cand <= lim THEN EXIT END;
			c := cand - d.base;
			IF (d.win[c + best] = d.win[cur + best]) & (d.win[c] = d.win[cur]) & (d.win[c + 1] = d.win[cur + 1]) THEN
				len := 2;
				WHILE (len < maxL) & (d.win[c + len] = d.win[cur + len]) DO INC(len) END;
				IF len > best THEN
					best := len; dist := curAbs - cand;
					IF (len >= d.nice) OR (len >= maxL) THEN EXIT END
				END
			END;
			nxt := d.prev[cand MOD hashSize];
			IF nxt >= cand THEN EXIT END;
			cand := nxt; DEC(chain);
			IF chain = 0 THEN EXIT END
		END;
		RETURN best
	END Longest;

	PROCEDURE (d: Deflater) InsertRange (from, to: INTEGER), NEW;
		(* вставить строки from..to (если хватает трёх байт) *)
		VAR p, junk: INTEGER;
	BEGIN
		p := from;
		WHILE (p <= to) & (p + 3 <= d.wend) DO junk := d.Insert(p); INC(p) END
	END InsertRange;

	PROCEDURE (d: Deflater) CheckBlock, NEW;
		VAR rawEnd: INTEGER;
	BEGIN
		rawEnd := d.pos; IF d.avail THEN DEC(rawEnd) END;
		IF (d.ntok >= maxTok) OR (rawEnd - d.blockStart >= maxRaw) THEN d.Block(FALSE) END
	END CheckBlock;

	PROCEDURE (d: Deflater) Process (final: BOOLEAN), NEW;
		VAR look, hh, ml, md, n: INTEGER;
	BEGIN
		IF d.level = 0 THEN
			d.pos := d.wend;
			IF d.pos - d.blockStart >= maxRaw THEN d.Block(FALSE) END;
			RETURN
		END;
		LOOP
			look := d.wend - d.pos;
			IF look = 0 THEN EXIT END;
			IF (look < minLook) & ~final THEN EXIT END;
			IF look >= 3 THEN hh := d.Insert(d.pos) ELSE hh := 0 END;
			IF d.maxLazy = 0 THEN
				(* жадно *)
				ml := 2;
				IF hh # 0 THEN ml := d.Longest(hh, d.pos, 2, look, md) END;
				IF ml >= 3 THEN
					d.AddTok(ml, md);
					d.InsertRange(d.pos + 1, d.pos + ml - 1);
					INC(d.pos, ml)
				ELSE
					d.AddTok(d.win[d.pos] MOD 256, 0); INC(d.pos)
				END;
				d.CheckBlock
			ELSE
				d.prevLen := d.mLen; d.prevDist := d.mDist; d.mLen := 2;
				IF (hh # 0) & (d.prevLen < d.maxLazy) THEN
					d.mLen := d.Longest(hh, d.pos, d.prevLen, look, d.mDist);
					IF (d.mLen = 3) & (d.mDist > 4096) THEN d.mLen := 2 END
				END;
				IF (d.prevLen >= 3) & (d.mLen <= d.prevLen) THEN
					d.AddTok(d.prevLen, d.prevDist);
					d.InsertRange(d.pos + 1, d.pos + d.prevLen - 2);
					INC(d.pos, d.prevLen - 1);
					d.avail := FALSE; d.mLen := 2;
					d.CheckBlock
				ELSIF d.avail THEN
					d.AddTok(d.win[d.pos - 1] MOD 256, 0);
					INC(d.pos);
					d.CheckBlock
				ELSE
					d.avail := TRUE; INC(d.pos)
				END
			END
		END;
		IF final & d.avail THEN
			d.AddTok(d.win[d.pos - 1] MOD 256, 0); d.avail := FALSE
		END;
		IF final THEN d.mLen := 2; d.prevLen := 2 END
	END Process;

	PROCEDURE (d: Deflater) Slide, NEW;
		(* окно полно: выписать блок и сдвинуть верхнюю половину вниз *)
		VAR i: INTEGER;
	BEGIN
		d.Block(FALSE);
		IF d.pos < W THEN RETURN END;
		IF ~(0 IN mutations) THEN S.MOVE(S.ADR(d.win[W]), S.ADR(d.win[0]), d.wend - W) END;
		DEC(d.wend, W); DEC(d.pos, W); DEC(d.blockStart, W);
		INC(d.base, W);
		IF d.base > 1000000000 THEN
			FOR i := 0 TO hashSize - 1 DO d.head[i] := 0; d.prev[i] := 0 END;
			d.base := 1
		END
	END Slide;

	(* --- поток --------------------------------------------------------------------------------------------- *)

	PROCEDURE (d: Deflater) Begin* (fmt: INTEGER; keep: BOOLEAN), NEW;
		(** Начать поток. keep (только raw): история окна остаётся от прошлого потока — context takeover. *)
		VAR i: INTEGER;
	BEGIN
		d.fmt := fmt; d.outLen := 0; d.bb := 0; d.nb := 0;
		d.ntok := 0; d.extra := 0;
		FOR i := 0 TO 285 DO d.lf[i] := 0 END;
		FOR i := 0 TO 29 DO d.df[i] := 0 END;
		d.avail := FALSE; d.mLen := 2; d.prevLen := 2;
		IF ~(keep & (fmt = fRaw)) THEN
			d.wend := 0; d.pos := 0;
			d.base := d.base + winSize + 1;
			IF d.base > 1000000000 THEN
				FOR i := 0 TO hashSize - 1 DO d.head[i] := 0; d.prev[i] := 0 END;
				d.base := 1
			END
		END;
		d.blockStart := d.pos;
		d.crc := 0; d.adler := 1; d.total := 0;
		d.begun := TRUE; d.finished := FALSE;
		d.Reserve(16);
		IF fmt = fZlib THEN
			d.PutByte(120);
			IF d.level <= 1 THEN d.PutByte(1) ELSIF d.level < 6 THEN d.PutByte(94)
			ELSIF d.level = 6 THEN d.PutByte(156) ELSE d.PutByte(218) END
		ELSIF fmt = fGzip THEN
			d.PutByte(31); d.PutByte(139); d.PutByte(8); d.PutByte(0);
			d.PutByte(0); d.PutByte(0); d.PutByte(0); d.PutByte(0);
			IF d.level = 9 THEN d.PutByte(2) ELSIF d.level = 1 THEN d.PutByte(4) ELSE d.PutByte(0) END;
			d.PutByte(3)
		END
	END Begin;

	PROCEDURE (d: Deflater) Write* (IN src: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Данные потока. Сжатые байты накапливаются в out. *)
		VAR n: INTEGER;
	BEGIN
		ASSERT(d.begun & ~d.finished, 20);
		IF d.fmt = fGzip THEN d.crc := Crc32(d.crc, src, beg, len)
		ELSIF d.fmt = fZlib THEN d.adler := Adler32(d.adler, src, beg, len) END;
		d.total := d.total + len;
		WHILE len > 0 DO
			IF d.wend = winSize THEN
				d.Slide
			END;
			n := winSize - d.wend; IF n > len THEN n := len END;
			S.MOVE(S.ADR(src[beg]), S.ADR(d.win[d.wend]), n);
			INC(d.wend, n); INC(beg, n); DEC(len, n);
			d.Process(FALSE)
		END
	END Write;

	PROCEDURE (d: Deflater) Flush*, NEW;
		(** sync flush: всё записанное выписано и выровнено по байту (хвост 00 00 FF FF); поток продолжается. *)
	BEGIN
		ASSERT(d.begun & ~d.finished, 20);
		d.Process(TRUE);
		d.Block(FALSE);
		d.Reserve(16);
		d.PutBits(0, 3);
		d.Align;
		d.PutByte(0); d.PutByte(0); d.PutByte(255); d.PutByte(255)
	END Flush;

	PROCEDURE (d: Deflater) Finish*, NEW;
		(** Последний блок и концевик (Adler-32 или CRC-32 и длина). *)
		VAR c: INTEGER; t: LONGINT;
	BEGIN
		ASSERT(d.begun & ~d.finished, 20);
		d.Process(TRUE);
		d.Block(TRUE);
		d.Reserve(16);
		d.Align;
		IF d.fmt = fZlib THEN
			d.PutByte(SHORT(d.adler DIV 1000000H MOD 256)); d.PutByte(SHORT(d.adler DIV 10000H MOD 256));
			d.PutByte(SHORT(d.adler DIV 256 MOD 256)); d.PutByte(SHORT(d.adler MOD 256))
		ELSIF d.fmt = fGzip THEN
			c := d.crc; t := d.total;
			d.PutByte(c); d.PutByte(ASH(c, -8)); d.PutByte(ASH(c, -16)); d.PutByte(ASH(c, -24));
			d.PutByte(SHORT(t MOD 256)); d.PutByte(SHORT(t DIV 256 MOD 256));
			d.PutByte(SHORT(t DIV 65536 MOD 256)); d.PutByte(SHORT(t DIV 1000000H MOD 256))
		END;
		d.finished := TRUE
	END Finish;

	PROCEDURE (d: Deflater) Compress* (IN src: ARRAY OF BYTE; beg, len, fmt: INTEGER), NEW;
		(** Всё сразу: Begin, Write, Finish; результат — out[0, outLen). *)
	BEGIN
		d.Begin(fmt, FALSE);
		d.Write(src, beg, len);
		d.Finish
	END Compress;

	(* --- таблицы ------------------------------------------------------------------------------------------ *)

	PROCEDURE Init;
		VAR i, j, c, n, k: INTEGER; lens: ARRAY 288 OF INTEGER; dl: ARRAY 30 OF INTEGER;
	BEGIN
		(* CRC-32 *)
		FOR i := 0 TO 255 DO
			c := i;
			FOR j := 0 TO 7 DO
				IF c MOD 2 = 1 THEN c := ORD((BITS(ASH(c, -1)) * {0..30}) / BITS(-306674912))
				ELSE c := ORD(BITS(ASH(c, -1)) * {0..30}) END
			END;
			crcTab[i] := c
		END;
		(* длины и расстояния *)
		n := 3;
		FOR i := 0 TO 27 DO
			lenBase[i] := n;
			IF i < 8 THEN lenExtra[i] := 0 ELSE lenExtra[i] := (i - 4) DIV 4 END;
			INC(n, ASH(1, lenExtra[i]))
		END;
		lenBase[28] := 258; lenExtra[28] := 0;
		FOR i := 0 TO 28 DO
			FOR j := lenBase[i] TO lenBase[i] + ASH(1, lenExtra[i]) - 1 DO
				IF j <= 258 THEN lenCode[j] := i END
			END
		END;
		lenCode[258] := 28;
		n := 1;
		FOR i := 0 TO 29 DO
			distBase[i] := n;
			IF i < 4 THEN distExtra[i] := 0 ELSE distExtra[i] := (i - 2) DIV 2 END;
			INC(n, ASH(1, distExtra[i]))
		END;
		FOR i := 0 TO 29 DO
			FOR j := distBase[i] TO distBase[i] + ASH(1, distExtra[i]) - 1 DO
				IF j <= 256 THEN distCodeTab[j - 1] := i ELSE distCodeTab[256 + (j - 1) DIV 128] := i END
			END
		END;
		clOrder[0] := 16; clOrder[1] := 17; clOrder[2] := 18; clOrder[3] := 0; clOrder[4] := 8; clOrder[5] := 7;
		clOrder[6] := 9; clOrder[7] := 6; clOrder[8] := 10; clOrder[9] := 5; clOrder[10] := 11; clOrder[11] := 4;
		clOrder[12] := 12; clOrder[13] := 3; clOrder[14] := 13; clOrder[15] := 2; clOrder[16] := 14; clOrder[17] := 1;
		clOrder[18] := 15;
		(* фиксированные коды *)
		FOR i := 0 TO 143 DO fixLL[i] := 8 END;
		FOR i := 144 TO 255 DO fixLL[i] := 9 END;
		FOR i := 256 TO 279 DO fixLL[i] := 7 END;
		FOR i := 280 TO 287 DO fixLL[i] := 8 END;
		FOR i := 0 TO 287 DO lens[i] := fixLL[i] END;
		IF Build(fixedLit, lens, 0, 288) THEN END;
		FOR i := 0 TO 29 DO dl[i] := 5 END;
		IF Build(fixedDist, dl, 0, 30) THEN END;
		GenCodes(fixLL, 288, fixLC);
		FOR i := 0 TO 29 DO fixDC[i] := Rev(i, 5); fixDL[i] := 5 END;
		mutations := {}
	END Init;

BEGIN
	Init
END WebDeflate.

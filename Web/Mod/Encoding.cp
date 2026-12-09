MODULE WebEncoding;
(** Кодирования содержимого HTTP (Content-Encoding, RFC 9110, 8.4): gzip, deflate (WebDeflate), br (WebBrotli, RFC 7932),
	zstd (WebZstd, RFC 8878) — разбор имени, выбор по Accept-Encoding, сжатие и распаковка одним интерфейсом. Нужен
	серверу (сжатие ответов, распаковка тел запросов) и клиентам (распаковка ответов, сжатие тел запросов).

	Codec держит упаковщики и распаковщики всех кодирований (создаются при первом обращении к кодированию, дальше
	работа без выделений, кроме роста выходных буферов). Не потокобезопасен: один на нить. *)

	IMPORT WebDeflate, WebZstd, WebBrotli;

	CONST
		(** кодирования *)
		none* = 0; gzip* = 1; deflate* = 2; br* = 3; zstd* = 4;
		count* = 5;
		all* = {gzip, deflate, br, zstd};

		(** результат Decode — коды WebDeflate *)
		ok* = WebDeflate.ok; errData* = WebDeflate.errData; errTooBig* = WebDeflate.errTooBig;
		errUnknown* = 10;		(** кодирование не поддержано (или цепочка кодирований) *)

	TYPE
		Bytes* = WebDeflate.Bytes;

		Codec* = POINTER TO RECORD
			out-: Bytes;					(** результат Encode/Decode: out[outBeg, outBeg+outLen) — буфер упаковщика или распаковщика *)
			outBeg-, outLen-: INTEGER;
			inf: WebDeflate.Inflater;
			def: WebDeflate.Deflater;
			zd: WebZstd.Decoder;
			ze: WebZstd.Encoder;
			bd: WebBrotli.Decoder;
			be: WebBrotli.Encoder
		END;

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

	PROCEDURE Parse* (IN v: ARRAY OF BYTE; beg, len: INTEGER): INTEGER;
		(** Кодирование по значению Content-Encoding v[beg, beg+len): none — пусто или identity; -1 — не поддержано
			(в том числе список из нескольких кодирований). *)
	BEGIN
		WHILE (len > 0) & ((v[beg] = 32) OR (v[beg] = 9)) DO INC(beg); DEC(len) END;
		WHILE (len > 0) & ((v[beg + len - 1] = 32) OR (v[beg + len - 1] = 9)) DO DEC(len) END;
		IF (len = 0) OR Is(v, beg, len, "identity") THEN RETURN none END;
		IF Is(v, beg, len, "gzip") OR Is(v, beg, len, "x-gzip") THEN RETURN gzip END;
		IF Is(v, beg, len, "deflate") THEN RETURN deflate END;
		IF Is(v, beg, len, "br") THEN RETURN br END;
		IF Is(v, beg, len, "zstd") THEN RETURN zstd END;
		RETURN -1
	END Parse;

	PROCEDURE Name* (enc: INTEGER; OUT s: ARRAY OF SHORTCHAR);
		(** Имя для Content-Encoding; для none — пусто. *)
	BEGIN
		CASE enc OF
		| gzip: s := "gzip" | deflate: s := "deflate" | br: s := "br" | zstd: s := "zstd"
		ELSE s := "" END
	END Name;

	PROCEDURE NewCodec* (): Codec;
		VAR c: Codec;
	BEGIN
		NEW(c); RETURN c
	END NewCodec;

	PROCEDURE (c: Codec) Decode* (enc: INTEGER; IN src: ARRAY OF BYTE; beg, len, maxOut: INTEGER): INTEGER, NEW;
		(** Распаковать src[beg, beg+len) кодированием enc. Результат — out[outBeg, outBeg+outLen). *)
		VAR res: INTEGER;
	BEGIN
		c.outBeg := 0; c.outLen := 0;
		CASE enc OF
		| gzip, deflate:
			IF c.inf = NIL THEN c.inf := WebDeflate.NewInflater() END;
			c.inf.Reset;
			IF enc = gzip THEN res := c.inf.Inflate(src, beg, len, WebDeflate.fGzip, maxOut)
			ELSE res := c.inf.Inflate(src, beg, len, WebDeflate.fAuto, maxOut) END;
			IF res = ok THEN c.out := c.inf.out; c.outBeg := c.inf.outBeg; c.outLen := c.inf.outEnd - c.inf.outBeg END
		| br:
			IF c.bd = NIL THEN c.bd := WebBrotli.NewDecoder() END;
			res := c.bd.Decode(src, beg, len, maxOut);
			IF res = ok THEN c.out := c.bd.out; c.outLen := c.bd.outLen END
		| zstd:
			IF c.zd = NIL THEN c.zd := WebZstd.NewDecoder() END;
			res := c.zd.Decode(src, beg, len, maxOut);
			IF res = ok THEN c.out := c.zd.out; c.outLen := c.zd.outLen END
		ELSE res := errUnknown END;
		IF (res # ok) & (res # errTooBig) & (res # errUnknown) THEN res := errData END;
		RETURN res
	END Decode;

	PROCEDURE (c: Codec) Encode* (enc, level: INTEGER; IN src: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Сжать src[beg, beg+len) кодированием enc (level 1..9 — для gzip и deflate). Результат — out[0, outLen). *)
	BEGIN
		c.outBeg := 0;
		CASE enc OF
		| gzip, deflate:
			IF c.def = NIL THEN c.def := WebDeflate.NewDeflater(level) END;
			c.def.SetLevel(level);
			IF enc = gzip THEN c.def.Compress(src, beg, len, WebDeflate.fGzip) ELSE c.def.Compress(src, beg, len, WebDeflate.fZlib) END;
			c.out := c.def.out; c.outLen := c.def.outLen
		| br:
			IF c.be = NIL THEN c.be := WebBrotli.NewEncoder() END;
			c.be.Compress(src, beg, len); c.out := c.be.out; c.outLen := c.be.outLen
		| zstd:
			IF c.ze = NIL THEN c.ze := WebZstd.NewEncoder() END;
			c.ze.Compress(src, beg, len); c.out := c.ze.out; c.outLen := c.ze.outLen
		END
	END Encode;

END WebEncoding.

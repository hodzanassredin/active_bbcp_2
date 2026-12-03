MODULE JsonWrite;
(**
	project	= "BlackBox 2.0, new module"
	organization	= "BlackBox Cross-Platform Team"
	contributors	= "BlackBox Cross-Platform Team"
	version	= "System/Rsrc/About"
	copyright	= "System/Rsrc/About"
	license	= "The 2-Clause BSD License"
	changes	= ""
	issues	= ""

**)

IMPORT SYSTEM, Files, Strings;

CONST
	maxDepth = 64;
	quote = 22X;
	backslash = 5CX;

TYPE
	Context = RECORD
		obj: BOOLEAN;
		n: INTEGER;
		expectVal: BOOLEAN
	END;

	Writer* = POINTER TO RECORD
		buf: POINTER TO ARRAY OF SHORTCHAR;
		len*: INTEGER;
		cap: INTEGER;
		top: INTEGER;
		ctx: ARRAY maxDepth OF Context;
		rootWritten: BOOLEAN;
		compact*: BOOLEAN	(* TRUE: separators "," and ":" without spaces; default FALSE keeps the original ", " ": " *)
	END;

PROCEDURE New* (OUT w: Writer);
BEGIN
	NEW(w); w.len := 0; w.cap := 1024; w.top := -1; w.rootWritten := FALSE; w.compact := FALSE;
	NEW(w.buf, w.cap)
END New;

PROCEDURE Reset* (w: Writer);
BEGIN
	w.len := 0; w.top := -1; w.rootWritten := FALSE
END Reset;

PROCEDURE Ensure (w: Writer; add: INTEGER);
	VAR ncap: INTEGER; nbuf: POINTER TO ARRAY OF SHORTCHAR; i: INTEGER;
BEGIN
	IF w.len + add > w.cap THEN
		ncap := w.cap * 2;
		WHILE ncap < w.len + add DO ncap := ncap * 2 END;
		NEW(nbuf, ncap);
		IF w.len > 0 THEN SYSTEM.MOVE(SYSTEM.ADR(w.buf[0]), SYSTEM.ADR(nbuf[0]), w.len) END;
		w.buf := nbuf; w.cap := ncap
	END
END Ensure;

PROCEDURE SChar (w: Writer; ch: SHORTCHAR);
BEGIN
	Ensure(w, 1); w.buf[w.len] := ch; INC(w.len)
END SChar;

PROCEDURE (w: Writer) Char* (ch: CHAR), NEW;
BEGIN
	SChar(w, SHORT(ch))
END Char;

PROCEDURE Chars (w: Writer; IN s: ARRAY OF CHAR);
	VAR i, n: INTEGER;
BEGIN
	n := 0; WHILE (n < LEN(s)) & (s[n] # 0X) DO INC(n) END;
	Ensure(w, n);
	FOR i := 0 TO n - 1 DO w.buf[w.len + i] := SHORT(s[i]) END;
	INC(w.len, n)
END Chars;

PROCEDURE Sep (w: Writer);
BEGIN
	IF w.compact THEN SChar(w, ",") ELSE Ensure(w, 2); w.buf[w.len] := ","; w.buf[w.len + 1] := " "; INC(w.len, 2) END
END Sep;

PROCEDURE Colon (w: Writer);
BEGIN
	IF w.compact THEN SChar(w, ":") ELSE Ensure(w, 2); w.buf[w.len] := ":"; w.buf[w.len + 1] := " "; INC(w.len, 2) END
END Colon;

PROCEDURE HexDigit (d: INTEGER): SHORTCHAR;
BEGIN
	IF d < 10 THEN RETURN SHORT(CHR(d + ORD("0"))) ELSE RETURN SHORT(CHR(d - 10 + ORD("A"))) END
END HexDigit;

(* \uXXXX at buf[len..] (room already ensured) *)
PROCEDURE Hex4 (w: Writer; x: INTEGER);
BEGIN
	w.buf[w.len] := "\"; w.buf[w.len + 1] := "u";
	w.buf[w.len + 2] := HexDigit(x DIV 1000H MOD 16); w.buf[w.len + 3] := HexDigit(x DIV 100H MOD 16);
	w.buf[w.len + 4] := HexDigit(x DIV 16 MOD 16); w.buf[w.len + 5] := HexDigit(x MOD 16);
	INC(w.len, 6)
END Hex4;

(* escape one code unit; room for 6 bytes already ensured *)
PROCEDURE Esc (w: Writer; c: INTEGER);
	VAR t: SHORTCHAR;
BEGIN
	IF (c >= 32) & (c < 128) & (c # 34) & (c # 92) THEN w.buf[w.len] := SHORT(CHR(c)); INC(w.len)
	ELSE
		t := 0X;
		IF c = 34 THEN t := '"' ELSIF c = 92 THEN t := "\" ELSIF c = 8 THEN t := "b" ELSIF c = 9 THEN t := "t"
		ELSIF c = 10 THEN t := "n" ELSIF c = 12 THEN t := "f" ELSIF c = 13 THEN t := "r" END;
		IF t # 0X THEN w.buf[w.len] := "\"; w.buf[w.len + 1] := t; INC(w.len, 2)
		ELSE Hex4(w, c)	(* control chars and non-ASCII: \uXXXX, keeps JSON ASCII-safe *)
		END
	END
END Esc;

PROCEDURE Quoted (w: Writer; IN s: ARRAY OF CHAR);
	VAR i, n: INTEGER;
BEGIN
	n := 0; WHILE (n < LEN(s)) & (s[n] # 0X) DO INC(n) END;
	Ensure(w, 6 * n + 2);
	w.buf[w.len] := '"'; INC(w.len);
	FOR i := 0 TO n - 1 DO Esc(w, ORD(s[i])) END;
	w.buf[w.len] := '"'; INC(w.len)
END Quoted;

(* the same for a byte string (ASCII or Latin-1 bytes) without widening *)
PROCEDURE QuotedS (w: Writer; IN s: ARRAY OF SHORTCHAR);
	VAR i, n: INTEGER;
BEGIN
	n := 0; WHILE (n < LEN(s)) & (s[n] # 0X) DO INC(n) END;
	Ensure(w, 6 * n + 2);
	w.buf[w.len] := '"'; INC(w.len);
	FOR i := 0 TO n - 1 DO Esc(w, ORD(s[i])) END;
	w.buf[w.len] := '"'; INC(w.len)
END QuotedS;

PROCEDURE BeforeValue (w: Writer);
BEGIN
	IF w.top >= 0 THEN
		IF w.ctx[w.top].obj THEN
			ASSERT(w.ctx[w.top].expectVal, 20); w.ctx[w.top].expectVal := FALSE
		ELSE
			IF w.ctx[w.top].n > 0 THEN Sep(w) END;
			INC(w.ctx[w.top].n)
		END
	ELSE
		ASSERT(~w.rootWritten, 21); w.rootWritten := TRUE
	END
END BeforeValue;

PROCEDURE (w: Writer) Key* (IN name: ARRAY OF CHAR), NEW;
BEGIN
	ASSERT((w.top >= 0) & w.ctx[w.top].obj & ~w.ctx[w.top].expectVal, 20);
	IF w.ctx[w.top].n > 0 THEN Sep(w) END;
	Quoted(w, name); Chars(w, ": ");
	INC(w.ctx[w.top].n); w.ctx[w.top].expectVal := TRUE
END Key;

PROCEDURE (w: Writer) BeginObj* (), NEW;
BEGIN
	BeforeValue(w); ASSERT(w.top < maxDepth - 1, 22); INC(w.top);
	w.ctx[w.top].obj := TRUE; w.ctx[w.top].n := 0; w.ctx[w.top].expectVal := FALSE;
	w.Char("{")
END BeginObj;

PROCEDURE (w: Writer) EndObj* (), NEW;
BEGIN
	ASSERT((w.top >= 0) & w.ctx[w.top].obj & ~w.ctx[w.top].expectVal, 23);
	w.Char("}"); DEC(w.top)
END EndObj;

PROCEDURE (w: Writer) BeginArr* (), NEW;
BEGIN
	BeforeValue(w); ASSERT(w.top < maxDepth - 1, 24); INC(w.top);
	w.ctx[w.top].obj := FALSE; w.ctx[w.top].n := 0; w.ctx[w.top].expectVal := FALSE;
	w.Char("[")
END BeginArr;

PROCEDURE (w: Writer) EndArr* (), NEW;
BEGIN
	ASSERT((w.top >= 0) & ~w.ctx[w.top].obj, 25);
	w.Char("]"); DEC(w.top)
END EndArr;

PROCEDURE (w: Writer) String* (IN s: ARRAY OF CHAR), NEW;
BEGIN
	BeforeValue(w); Quoted(w, s)
END String;

PROCEDURE (w: Writer) KeyS* (IN name: ARRAY OF SHORTCHAR), NEW;
BEGIN
	ASSERT((w.top >= 0) & w.ctx[w.top].obj & ~w.ctx[w.top].expectVal, 20);
	IF w.ctx[w.top].n > 0 THEN Sep(w) END;
	QuotedS(w, name); Colon(w);
	INC(w.ctx[w.top].n); w.ctx[w.top].expectVal := TRUE
END KeyS;

PROCEDURE (w: Writer) StringS* (IN s: ARRAY OF SHORTCHAR), NEW;
BEGIN
	BeforeValue(w); QuotedS(w, s)
END StringS;

PROCEDURE (w: Writer) Number* (IN s: ARRAY OF CHAR), NEW;
BEGIN
	BeforeValue(w); Chars(w, s)
END Number;

PROCEDURE (w: Writer) Long* (x: LONGINT), NEW;
	VAR t: ARRAY 24 OF SHORTCHAR; n, i: INTEGER; neg: BOOLEAN;
BEGIN
	IF x = MIN(LONGINT) THEN w.Number("-9223372036854775808"); RETURN END;
	BeforeValue(w);
	neg := x < 0; IF neg THEN x := -x END;
	n := 0;
	REPEAT t[n] := SHORT(CHR(ORD("0") + SHORT(x MOD 10))); x := x DIV 10; INC(n) UNTIL x = 0;
	Ensure(w, n + 1);
	IF neg THEN w.buf[w.len] := "-"; INC(w.len) END;
	FOR i := n - 1 TO 0 BY -1 DO w.buf[w.len] := t[i]; INC(w.len) END
END Long;

PROCEDURE (w: Writer) Int* (x: INTEGER), NEW;
BEGIN
	w.Long(x)
END Int;

PROCEDURE (w: Writer) Real* (x: REAL), NEW;
	VAR s: ARRAY 80 OF CHAR;
BEGIN
	Strings.RealToString(x, s); w.Number(s)
END Real;

PROCEDURE (w: Writer) Bool* (x: BOOLEAN), NEW;
BEGIN
	IF x THEN w.Number("true") ELSE w.Number("false") END
END Bool;

PROCEDURE (w: Writer) Null* (), NEW;
BEGIN
	w.Number("null")
END Null;

PROCEDURE (w: Writer) Save* (loc: Files.Locator; name: Files.Name): BOOLEAN , NEW;
	VAR f: Files.File; wr: Files.Writer; out: POINTER TO ARRAY OF BYTE; i, res: INTEGER;
BEGIN
	f := Files.dir.New(loc, Files.dontAsk);
	IF f = NIL THEN RETURN FALSE END;
	wr := f.NewWriter(NIL); wr.SetPos(0);
	NEW(out, w.len + 1);
	FOR i := 0 TO w.len - 1 DO out[i] := SHORT(SHORT(ORD(LONG(w.buf[i])))) END;
	out[w.len] := SHORT(SHORT(10));
	wr.WriteBytes(out^, 0, w.len + 1); f.Flush;
	f.Register(name, "", Files.dontAsk, res); f.Close;
	RETURN res = 0
END Save;

PROCEDURE (w: Writer) GetData* (OUT buf: POINTER TO ARRAY OF SHORTCHAR; OUT len: INTEGER), NEW;
BEGIN
	buf := w.buf; len := w.len
END GetData;

END JsonWrite.

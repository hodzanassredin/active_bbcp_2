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

IMPORT Files, Strings;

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
		rootWritten: BOOLEAN
	END;

PROCEDURE New* (OUT w: Writer);
BEGIN
	NEW(w); w.len := 0; w.cap := 1024; w.top := -1; w.rootWritten := FALSE;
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
		FOR i := 0 TO w.len - 1 DO nbuf[i] := w.buf[i] END;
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
	VAR i: INTEGER;
BEGIN
	i := 0;
	WHILE (i < LEN(s)) & (s[i] # 0X) DO w.Char(s[i]); INC(i) END
END Chars;

PROCEDURE Hex2 (w: Writer; x: INTEGER);
	PROCEDURE Digit (d: INTEGER);
	BEGIN
		IF d < 10 THEN w.Char(CHR(d + ORD("0"))) ELSE w.Char(CHR(d - 10 + ORD("A"))) END
	END Digit;
BEGIN
	w.Char(backslash); w.Char("u"); w.Char("0"); w.Char("0"); Digit(x DIV 16); Digit(x MOD 16)
END Hex2;

PROCEDURE Hex4 (w: Writer; x: INTEGER);
	PROCEDURE Digit (d: INTEGER);
	BEGIN
		IF d < 10 THEN w.Char(CHR(d + ORD("0"))) ELSE w.Char(CHR(d - 10 + ORD("A"))) END
	END Digit;
BEGIN
	w.Char(backslash); w.Char("u");
	Digit(x DIV 1000H MOD 16); Digit(x DIV 100H MOD 16); Digit(x DIV 16 MOD 16); Digit(x MOD 16)
END Hex4;

PROCEDURE Quoted (w: Writer; IN s: ARRAY OF CHAR);
	VAR i, c: INTEGER; ch: CHAR;
BEGIN
	w.Char(quote); i := 0;
	WHILE (i < LEN(s)) & (s[i] # 0X) DO
		ch := s[i];
		IF ch = quote THEN w.Char(backslash); w.Char(quote)
		ELSIF ch = backslash THEN w.Char(backslash); w.Char(backslash)
		ELSIF ch = 8X THEN w.Char(backslash); w.Char("b")
		ELSIF ch = 9X THEN w.Char(backslash); w.Char("t")
		ELSIF ch = 0AX THEN w.Char(backslash); w.Char("n")
		ELSIF ch = 0CX THEN w.Char(backslash); w.Char("f")
		ELSIF ch = 0DX THEN w.Char(backslash); w.Char("r")
		ELSIF ch < " " THEN c := ORD(ch); Hex2(w, c)
		ELSIF ch > 07FX THEN Hex4(w, ORD(ch)) (* non-ASCII: \uXXXX, keeps JSON ASCII-safe *)
		ELSE w.Char(ch)
		END;
		INC(i)
	END;
	w.Char(quote)
END Quoted;

PROCEDURE BeforeValue (w: Writer);
BEGIN
	IF w.top >= 0 THEN
		IF w.ctx[w.top].obj THEN
			ASSERT(w.ctx[w.top].expectVal, 20); w.ctx[w.top].expectVal := FALSE
		ELSE
			IF w.ctx[w.top].n > 0 THEN Chars(w, ", ") END;
			INC(w.ctx[w.top].n)
		END
	ELSE
		ASSERT(~w.rootWritten, 21); w.rootWritten := TRUE
	END
END BeforeValue;

PROCEDURE (w: Writer) Key* (IN name: ARRAY OF CHAR), NEW;
BEGIN
	ASSERT((w.top >= 0) & w.ctx[w.top].obj & ~w.ctx[w.top].expectVal, 20);
	IF w.ctx[w.top].n > 0 THEN Chars(w, ", ") END;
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

PROCEDURE (w: Writer) Number* (IN s: ARRAY OF CHAR), NEW;
BEGIN
	BeforeValue(w); Chars(w, s)
END Number;

PROCEDURE (w: Writer) Int* (x: INTEGER), NEW;
	VAR s: ARRAY 32 OF CHAR;
BEGIN
	Strings.IntToString(x, s); w.Number(s)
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

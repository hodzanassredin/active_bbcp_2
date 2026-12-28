MODULE JsonDom;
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

(* Minimal native CP DOM parser for JSON. Copies string values and keys into a
 * per-parse dynamic buffer owned by the root node, and allocates Node records
 * via NEW. Returns 0 on success, negative error codes otherwise. *)

IMPORT JsonBase, Strings, SYSTEM;

CONST
    obj* = 1;
    arr* = 2;
    str* = 3;
    num* = 4;
    bool* = 5;
    null* = 6;

TYPE
    StringPtr* = POINTER TO ARRAY OF SHORTCHAR;
    Node* = POINTER TO NodeDesc;
    NodeDesc* = RECORD
        typ*: INTEGER;
        key*: JsonBase.pchar;
        keyLen*: INTEGER;
        sval*: JsonBase.pchar;
        svalLen*: INTEGER;
        ival*: INTEGER;
        rval*: REAL;
        bval*: BOOLEAN;
        isInt*: BOOLEAN;
        buf: StringPtr;
        firstChild*, lastChild*, next*: Node
    END;

    Doc* = POINTER TO RECORD
        root*: Node;
        buf: StringPtr;
        free: Node;
        cap: INTEGER
    END;

VAR
    curBuf: StringPtr;
    freeNode: Node;
    curFree, curCap, err: INTEGER;

PROCEDURE Init;
BEGIN
    curBuf := NIL; freeNode := NIL; curFree := 0; curCap := 0; err := 0
END Init;

PROCEDURE NewNode(): Node;
VAR n: Node;
BEGIN
    IF freeNode # NIL THEN n := freeNode; freeNode := n.next ELSE NEW(n) END;
    n.typ := 0; n.key := NIL; n.keyLen := 0;
    n.sval := NIL; n.svalLen := 0;
    n.ival := 0; n.rval := 0; n.bval := FALSE; n.isInt := FALSE;
    n.buf := NIL;
    n.firstChild := NIL; n.lastChild := NIL; n.next := NIL;
    RETURN n
END NewNode;

PROCEDURE CopyString(base: SYSTEM.ADDRESS; start, len: INTEGER; OUT dst: JsonBase.pchar; OUT dlen: INTEGER);
BEGIN
    IF len <= 0 THEN dst := NIL; dlen := 0; RETURN END;
    IF (curBuf = NIL) OR (curFree + len + 1 > curCap) THEN err := -2; dst := NIL; dlen := 0; RETURN END;
    SYSTEM.MOVE(base + start, SYSTEM.ADR(curBuf[curFree]), len);
    dst := SYSTEM.VAL(JsonBase.pchar, SYSTEM.ADR(curBuf[curFree]));
    dlen := len;
    INC(curFree, len);
    curBuf[curFree] := 0X; INC(curFree)
END CopyString;

PROCEDURE AddChild(parent, child: Node);
BEGIN
    IF (parent = NIL) OR (child = NIL) THEN RETURN END;
    IF parent.firstChild = NIL THEN parent.firstChild := child ELSE parent.lastChild.next := child END;
    parent.lastChild := child
END AddChild;

PROCEDURE Peek(base: SYSTEM.ADDRESS; pos, len: INTEGER): SHORTCHAR;
VAR ch: SHORTCHAR;
BEGIN
    IF pos < len THEN SYSTEM.GET(base + pos, ch); RETURN ch ELSE RETURN 0X END
END Peek;

PROCEDURE SkipWs(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER);
VAR ch: SHORTCHAR;
BEGIN
    LOOP
        IF pos >= len THEN RETURN END;
        SYSTEM.GET(base + pos, ch);
        IF (ch # ' ') & (ch # 09X) & (ch # 0AX) & (ch # 0DX) THEN RETURN END;
        INC(pos)
    END
END SkipWs;

PROCEDURE HexVal (ch: SHORTCHAR): INTEGER;
BEGIN
	IF (ch >= "0") & (ch <= "9") THEN RETURN ORD(ch) - ORD("0")
	ELSIF (ch >= "a") & (ch <= "f") THEN RETURN ORD(ch) - ORD("a") + 10
	ELSIF (ch >= "A") & (ch <= "F") THEN RETURN ORD(ch) - ORD("A") + 10
	ELSE RETURN -1
	END
END HexVal;

PROCEDURE DecodeEscapes (s: JsonBase.pchar; VAR slen: INTEGER);
(* decode JSON string escapes in place (decoded <= raw, so in place is safe);
 * \uXXXX is encoded as UTF-8 bytes, keeping the string a UTF-8 byte sequence *)
	VAR i, j, v, k: INTEGER; ch: SHORTCHAR;
BEGIN
	i := 0; j := 0;
	WHILE i < slen DO
		ch := s[i];
		IF ch = "\" THEN
			INC(i);
			IF i < slen THEN
				ch := s[i]; INC(i);
				IF ch = '"' THEN s[j] := SHORT(CHR(34)); INC(j)
				ELSIF ch = "\" THEN s[j] := SHORT(CHR(92)); INC(j)
				ELSIF ch = "/" THEN s[j] := SHORT(CHR(47)); INC(j)
				ELSIF ch = "n" THEN s[j] := SHORT(CHR(10)); INC(j)
				ELSIF ch = "t" THEN s[j] := SHORT(CHR(9)); INC(j)
				ELSIF ch = "r" THEN s[j] := SHORT(CHR(13)); INC(j)
				ELSIF ch = "b" THEN s[j] := SHORT(CHR(8)); INC(j)
				ELSIF ch = "f" THEN s[j] := SHORT(CHR(12)); INC(j)
				ELSIF ch = "u" THEN
					v := 0; k := 0;
					WHILE (k < 4) & (i < slen) & (HexVal(s[i]) >= 0) DO
						v := v * 16 + HexVal(s[i]); INC(i); INC(k)
					END;
					IF k = 4 THEN
						IF v < 128 THEN
							s[j] := SHORT(CHR(v)); INC(j)
						ELSIF v < 2048 THEN
							s[j] := SHORT(CHR(192 + v DIV 64)); INC(j);
							s[j] := SHORT(CHR(128 + v MOD 64)); INC(j)
						ELSE
							s[j] := SHORT(CHR(224 + v DIV 4096)); INC(j);
							s[j] := SHORT(CHR(128 + (v DIV 64) MOD 64)); INC(j);
							s[j] := SHORT(CHR(128 + v MOD 64)); INC(j)
						END
					ELSE (* bad \u escape: keep raw *)
						s[j] := SHORT(CHR(92)); INC(j); s[j] := SHORT(CHR(117)); INC(j)
					END
				ELSE (* unknown escape: keep the char *)
					s[j] := ch; INC(j)
				END
			ELSE (* lone trailing backslash *)
				s[j] := SHORT(CHR(92)); INC(j)
			END
		ELSE
			s[j] := ch; INC(j); INC(i)
		END
	END;
	slen := j
END DecodeEscapes;

PROCEDURE ParseStringRaw(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER; OUT s: JsonBase.pchar; OUT slen: INTEGER);
VAR start: INTEGER; ch: SHORTCHAR;
BEGIN
    s := NIL; slen := 0;
    IF (pos >= len) OR (Peek(base, pos, len) # '"') THEN err := -3; RETURN END;
    INC(pos);
    start := pos;
    LOOP
        IF pos >= len THEN err := -4; RETURN END;
        SYSTEM.GET(base + pos, ch);
        IF ch = '"' THEN EXIT END;
        IF ch = '\' THEN INC(pos); IF pos < len THEN INC(pos) END ELSE INC(pos) END
    END;
    slen := pos - start;
    CopyString(base, start, slen, s, slen);
    DecodeEscapes(s, slen);
    IF pos < len THEN INC(pos) END
END ParseStringRaw;

PROCEDURE ParseString(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER): Node;
VAR n: Node;
BEGIN
    n := NewNode(); n.typ := str;
    ParseStringRaw(base, pos, len, n.sval, n.svalLen);
    RETURN n
END ParseString;

PROCEDURE ParseNumber(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER): Node;
VAR n: Node; start, slen, i, res: INTEGER; ch: SHORTCHAR; isInt: BOOLEAN; neg: BOOLEAN; s2: ARRAY 64 OF CHAR;
    v: LONGINT;
BEGIN
    n := NewNode(); n.typ := num;
    start := pos; isInt := TRUE;
    IF (pos < len) & (Peek(base, pos, len) = '-') THEN INC(pos) END;
    WHILE (pos < len) & (Peek(base, pos, len) >= '0') & (Peek(base, pos, len) <= '9') DO INC(pos) END;
    IF (pos < len) & (Peek(base, pos, len) = '.') THEN
        isInt := FALSE; INC(pos);
        WHILE (pos < len) & (Peek(base, pos, len) >= '0') & (Peek(base, pos, len) <= '9') DO INC(pos) END
    END;
    IF (pos < len) & ((Peek(base, pos, len) = 'E') OR (Peek(base, pos, len) = 'e')) THEN
        isInt := FALSE; INC(pos);
        IF (pos < len) & ((Peek(base, pos, len) = '+') OR (Peek(base, pos, len) = '-')) THEN INC(pos) END;
        WHILE (pos < len) & (Peek(base, pos, len) >= '0') & (Peek(base, pos, len) <= '9') DO INC(pos) END
    END;
    slen := pos - start;
    CopyString(base, start, slen, n.sval, n.svalLen);
    IF isInt THEN
        (* an integer literal outside INTEGER range is kept as a REAL (isInt = FALSE) instead of wrapping *)
        i := start; v := 0; neg := FALSE;
        IF (i < len) & (Peek(base, i, len) = '-') THEN neg := TRUE; INC(i) END;
        WHILE isInt & (i < start + slen) DO
            SYSTEM.GET(base + i, ch);
            v := 10 * v + ORD(ch) - ORD('0');
            IF v > LONG(MAX(INTEGER)) + 1 THEN isInt := FALSE END;
            INC(i)
        END;
        IF neg THEN v := -v END;
        IF isInt & (v > MAX(INTEGER)) THEN isInt := FALSE END;
        IF isInt THEN n.ival := SHORT(v) END
    END;
    n.isInt := isInt;
    IF ~isInt THEN
        i := 0;
        WHILE (i < slen) & (i < LEN(s2) - 1) DO
            SYSTEM.GET(base + start + i, ch);
            IF ch = 'e' THEN ch := 'E' END;	(* Strings.StringToReal accepts only upper-case E *)
            s2[i] := LONG(ch);
            INC(i)
        END;
        s2[i] := 0X;
        Strings.StringToReal(s2, n.rval, res);
        IF res # 0 THEN err := -5 END
    END;
    RETURN n
END ParseNumber;

PROCEDURE ParseBool(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER): Node;
VAR n: Node;
BEGIN
    n := NewNode(); n.typ := bool;
    IF (pos < len) & (Peek(base, pos, len) = 't') THEN n.bval := TRUE; INC(pos, 4)
    ELSIF (pos < len) & (Peek(base, pos, len) = 'f') THEN n.bval := FALSE; INC(pos, 5)
    ELSE err := -6
    END;
    RETURN n
END ParseBool;

PROCEDURE ParseNull(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER): Node;
VAR n: Node;
BEGIN
    n := NewNode(); n.typ := null;
    IF (pos + 4 <= len) & (Peek(base, pos, len) = 'n') THEN INC(pos, 4)
    ELSE err := -7
    END;
    RETURN n
END ParseNull;

PROCEDURE^ ParseObject(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER): Node;
PROCEDURE^ ParseArray(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER): Node;

PROCEDURE ParseValue(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER; parent: Node; key: JsonBase.pchar; keyLen: INTEGER): Node;
VAR n: Node; ch: SHORTCHAR;
BEGIN
    SkipWs(base, pos, len);
    IF pos >= len THEN err := -8; RETURN NIL END;
    SYSTEM.GET(base + pos, ch);
    IF ch = '{' THEN n := ParseObject(base, pos, len)
    ELSIF ch = '[' THEN n := ParseArray(base, pos, len)
    ELSIF ch = '"' THEN n := ParseString(base, pos, len)
    ELSIF ch = 't' THEN n := ParseBool(base, pos, len)
    ELSIF ch = 'f' THEN n := ParseBool(base, pos, len)
    ELSIF ch = 'n' THEN n := ParseNull(base, pos, len)
    ELSE n := ParseNumber(base, pos, len)
    END;
    IF n # NIL THEN
        n.key := key; n.keyLen := keyLen;
        IF parent # NIL THEN AddChild(parent, n) END
    END;
    RETURN n
END ParseValue;

PROCEDURE ParseObject(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER): Node;
VAR n: Node; key: JsonBase.pchar; keyLen: INTEGER;
BEGIN
    n := NewNode(); n.typ := obj;
    IF (pos >= len) OR (Peek(base, pos, len) # '{') THEN err := -9; RETURN n END;
    INC(pos);
    SkipWs(base, pos, len);
    IF (pos < len) & (Peek(base, pos, len) = '}') THEN INC(pos); RETURN n END;
    LOOP
        SkipWs(base, pos, len);
        ParseStringRaw(base, pos, len, key, keyLen);
        IF err # 0 THEN RETURN n END;
        SkipWs(base, pos, len);
        IF (pos >= len) OR (Peek(base, pos, len) # ':') THEN err := -10; RETURN n END;
        INC(pos);
        IF ParseValue(base, pos, len, n, key, keyLen) = NIL THEN RETURN n END;
        SkipWs(base, pos, len);
        IF (pos < len) & (Peek(base, pos, len) = ',') THEN INC(pos)
        ELSIF (pos < len) & (Peek(base, pos, len) = '}') THEN INC(pos); RETURN n
        ELSE err := -11; RETURN n
        END
    END
END ParseObject;

PROCEDURE ParseArray(base: SYSTEM.ADDRESS; VAR pos, len: INTEGER): Node;
VAR n: Node;
BEGIN
    n := NewNode(); n.typ := arr;
    IF (pos >= len) OR (Peek(base, pos, len) # '[') THEN err := -12; RETURN n END;
    INC(pos);
    SkipWs(base, pos, len);
    IF (pos < len) & (Peek(base, pos, len) = ']') THEN INC(pos); RETURN n END;
    LOOP
        IF ParseValue(base, pos, len, n, NIL, 0) = NIL THEN RETURN n END;
        SkipWs(base, pos, len);
        IF (pos < len) & (Peek(base, pos, len) = ',') THEN INC(pos)
        ELSIF (pos < len) & (Peek(base, pos, len) = ']') THEN INC(pos); RETURN n
        ELSE err := -13; RETURN n
        END
    END
END ParseArray;

PROCEDURE Parse*(base: SYSTEM.ADDRESS; len: INTEGER; OUT root: Node): INTEGER;
VAR pos, cap: INTEGER;
BEGIN
    Init; root := NIL;
    IF (base = 0) OR (len <= 0) THEN RETURN -1 END;
    IF len > (MAX(INTEGER) - 16) DIV 2 THEN RETURN -15 END;
    cap := len * 2 + 16;
    NEW(curBuf, cap);
    IF curBuf = NIL THEN RETURN -16 END;
    curCap := cap; curFree := 0;
    pos := 0;
    root := ParseValue(base, pos, len, NIL, NIL, 0);
    IF err # 0 THEN RETURN err END;
    SkipWs(base, pos, len);
    IF pos # len THEN RETURN -14 END;
    IF root # NIL THEN root.buf := curBuf END;
    RETURN 0
END Parse;

(* Reusable parse document. Parsing into the same Doc reuses its string buffer
 * when capacity is sufficient, recycles the previous tree into a free list, and
 * invalidates that previous tree. *)
PROCEDURE NewDoc* (OUT d: Doc);
BEGIN
    NEW(d); d.root := NIL; d.buf := NIL; d.free := NIL; d.cap := 0
END NewDoc;

PROCEDURE Recycle (root: Node);
VAR st, n, c, s: Node;
BEGIN
    st := NIL; n := root;
    WHILE n # NIL DO s := n.next; n.next := st; st := n; n := s END;
    WHILE st # NIL DO
        n := st; st := n.next;
        c := n.firstChild;
        WHILE c # NIL DO s := c.next; c.next := st; st := c; c := s END;
        n.key := NIL; n.keyLen := 0; n.sval := NIL; n.svalLen := 0;
        n.buf := NIL; n.firstChild := NIL; n.lastChild := NIL;
        n.next := freeNode; freeNode := n
    END
END Recycle;

PROCEDURE ParseInto* (d: Doc; base: SYSTEM.ADDRESS; len: INTEGER; OUT root: Node): INTEGER;
VAR pos, need: INTEGER;
BEGIN
    root := NIL;
    IF (d = NIL) OR (base = 0) OR (len <= 0) THEN RETURN -1 END;
    IF len > (MAX(INTEGER) - 16) DIV 2 THEN RETURN -15 END;
    need := len * 2 + 16;
    IF (d.buf = NIL) OR (d.cap < need) THEN
        NEW(d.buf, need);
        IF d.buf = NIL THEN d.cap := 0; RETURN -16 END;
        d.cap := need
    END;
    IF d.root # NIL THEN
        freeNode := NIL; Recycle(d.root); d.free := freeNode; d.root := NIL
    END;
    freeNode := d.free;
    curBuf := d.buf; curCap := d.cap; curFree := 0; err := 0;
    pos := 0;
    root := ParseValue(base, pos, len, NIL, NIL, 0);
    d.free := freeNode;
    IF err # 0 THEN d.root := root; RETURN err END;
    SkipWs(base, pos, len);
    IF pos # len THEN d.root := root; RETURN -14 END;
    IF root # NIL THEN root.buf := d.buf END;
    d.root := root;
    RETURN 0
END ParseInto;

PROCEDURE Lookup*(root: Node; IN name: ARRAY OF SHORTCHAR): Node;
VAR n: Node; i, k: INTEGER; match: BOOLEAN; nch: SHORTCHAR;
BEGIN
    IF (root = NIL) OR (root.typ # obj) THEN RETURN NIL END;
    k := 0; WHILE (k < LEN(name)) & (name[k] # 0X) DO INC(k) END;
    n := root.firstChild;
    WHILE n # NIL DO
        IF n.keyLen = k THEN
            match := TRUE;
            FOR i := 0 TO k - 1 DO
                SYSTEM.GET(SYSTEM.VAL(SYSTEM.ADDRESS, n.key) + i, nch);
                IF nch # name[i] THEN match := FALSE END
            END;
            IF match THEN RETURN n END
        END;
        n := n.next
    END;
    RETURN NIL
END Lookup;

PROCEDURE GetString*(n: Node; OUT s: JsonBase.pchar; OUT slen: INTEGER): BOOLEAN;
BEGIN
    IF (n = NIL) OR (n.typ # str) THEN RETURN FALSE END;
    s := n.sval; slen := n.svalLen; RETURN TRUE
END GetString;

PROCEDURE GetInt*(n: Node; OUT v: INTEGER): BOOLEAN;
(* Number value as INTEGER. A non-integer value is rounded down (ENTIER). Returns FALSE and v = 0 when n is
   not a number or its value does not fit into INTEGER (e.g. 1E20); use GetReal for such values. *)
BEGIN
    v := 0;
    IF (n = NIL) OR (n.typ # num) THEN RETURN FALSE END;
    IF n.isInt THEN v := n.ival
    ELSIF (n.rval >= MIN(INTEGER)) & (n.rval < MAX(INTEGER) + 1.0) THEN v := SHORT(ENTIER(n.rval))
    ELSE RETURN FALSE
    END;
    RETURN TRUE
END GetInt;

PROCEDURE GetReal*(n: Node; OUT v: REAL): BOOLEAN;
BEGIN
    IF (n = NIL) OR (n.typ # num) THEN RETURN FALSE END;
    IF n.isInt THEN v := n.ival ELSE v := n.rval END;
    RETURN TRUE
END GetReal;

PROCEDURE GetBool*(n: Node; OUT v: BOOLEAN): BOOLEAN;
BEGIN
    IF (n = NIL) OR (n.typ # bool) THEN RETURN FALSE END;
    v := n.bval; RETURN TRUE
END GetBool;

PROCEDURE DecodeString*(src: JsonBase.pchar; slen: INTEGER; OUT dst: ARRAY OF CHAR; OUT ok: BOOLEAN);
VAR i, j: INTEGER; ch, esc: SHORTCHAR;
BEGIN
    ok := FALSE;
    IF (src = NIL) OR (slen <= 0) THEN dst[0] := 0X; ok := TRUE; RETURN END;
    i := 0; j := 0;
    WHILE (i < slen) & (j < LEN(dst) - 1) DO
        SYSTEM.GET(SYSTEM.VAL(SYSTEM.ADDRESS, src) + i, ch); INC(i);
        IF ch = '\' THEN
            IF i >= slen THEN RETURN END;
            SYSTEM.GET(SYSTEM.VAL(SYSTEM.ADDRESS, src) + i, esc); INC(i);
            IF esc = '"' THEN dst[j] := LONG('"')
            ELSIF esc = '\' THEN dst[j] := LONG('\')
            ELSIF esc = '/' THEN dst[j] := LONG('/')
            ELSIF esc = 'b' THEN dst[j] := LONG(08X)
            ELSIF esc = 'f' THEN dst[j] := LONG(0CX)
            ELSIF esc = 'n' THEN dst[j] := LONG(0AX)
            ELSIF esc = 'r' THEN dst[j] := LONG(0DX)
            ELSIF esc = 't' THEN dst[j] := LONG(09X)
            ELSE dst[j] := LONG(esc)
            END;
            INC(j)
        ELSE
            dst[j] := LONG(ch); INC(j)
        END
    END;
    dst[j] := 0X;
    ok := TRUE
END DecodeString;

PROCEDURE CountNodes*(n: Node): INTEGER;
VAR c: Node; cnt: INTEGER;
BEGIN
    IF n = NIL THEN RETURN 0 END;
    cnt := 1;
    c := n.firstChild;
    WHILE c # NIL DO cnt := cnt + CountNodes(c); c := c.next END;
    RETURN cnt
END CountNodes;

BEGIN
    Init
END JsonDom.

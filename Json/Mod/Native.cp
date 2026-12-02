MODULE JsonNative;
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

(* Fast native Component Pascal JSON validator.
 * Simple byte-by-byte scanner with unsafe SYSTEM access.
 *)

IMPORT SYSTEM, JsonBase;

CONST
    ok* = 0;
    parseError* = -1;
    incomplete* = -2;
    depthError* = -3;
    MaxDepth = 512;

TYPE
    Scanner* = RECORD
        base*, len*, pos*, depth*, error*: INTEGER
    END;
    UserRec* = JsonBase.UserRec;

PROCEDURE (VAR s: Scanner) Init* (base: INTEGER; len: INTEGER), NEW;
BEGIN
    s.base := base; s.len := len; s.pos := 0; s.depth := 0; s.error := ok
END Init;

PROCEDURE GetCh (VAR s: Scanner; OUT ch: SHORTCHAR): BOOLEAN;
BEGIN
    IF s.pos >= s.len THEN ch := 0X; RETURN FALSE END;
    SYSTEM.GET(s.base + s.pos, ch); RETURN TRUE
END GetCh;

PROCEDURE SkipWs (VAR s: Scanner);
VAR ch: SHORTCHAR;
BEGIN
    LOOP
        IF s.pos >= s.len THEN EXIT END;
        SYSTEM.GET(s.base + s.pos, ch);
        IF (ch # ' ') & (ch # 09X) & (ch # 0AX) & (ch # 0DX) THEN EXIT END;
        INC(s.pos)
    END
END SkipWs;

PROCEDURE^ (VAR s: Scanner) ParseValue (): INTEGER, NEW;

PROCEDURE (VAR s: Scanner) ParseString (): INTEGER, NEW;
VAR ch: SHORTCHAR;
BEGIN
    IF ~GetCh(s, ch) OR (ch # '"') THEN RETURN parseError END;
    INC(s.pos);
    LOOP
        IF s.pos >= s.len THEN RETURN incomplete END;
        SYSTEM.GET(s.base + s.pos, ch);
        INC(s.pos);
        IF ch = '"' THEN RETURN ok END;
        IF ch = '\' THEN
            IF s.pos >= s.len THEN RETURN incomplete END;
            SYSTEM.GET(s.base + s.pos, ch); INC(s.pos)
        ELSIF ORD(ch) < 32 THEN RETURN parseError
        END
    END
END ParseString;

PROCEDURE (VAR s: Scanner) ParseNumber (): INTEGER, NEW;
VAR ch: SHORTCHAR;
BEGIN
    IF ~GetCh(s, ch) THEN RETURN incomplete END;
    IF ch = '-' THEN
        INC(s.pos);
        IF ~GetCh(s, ch) THEN RETURN incomplete END
    END;
    IF (ch < '0') OR (ch > '9') THEN RETURN parseError END;
    IF ch = '0' THEN INC(s.pos) ELSE
        LOOP
            IF s.pos >= s.len THEN EXIT END;
            SYSTEM.GET(s.base + s.pos, ch);
            IF (ch < '0') OR (ch > '9') THEN EXIT END;
            INC(s.pos)
        END
    END;
    IF s.pos < s.len THEN
        SYSTEM.GET(s.base + s.pos, ch);
        IF ch = '.' THEN
            INC(s.pos);
            IF ~GetCh(s, ch) OR (ch < '0') OR (ch > '9') THEN RETURN parseError END;
            INC(s.pos);
            LOOP
                IF s.pos >= s.len THEN EXIT END;
                SYSTEM.GET(s.base + s.pos, ch);
                IF (ch < '0') OR (ch > '9') THEN EXIT END;
                INC(s.pos)
            END
        END
    END;
    IF s.pos < s.len THEN
        SYSTEM.GET(s.base + s.pos, ch);
        IF (ch = 'e') OR (ch = 'E') THEN
            INC(s.pos);
            IF s.pos < s.len THEN
                SYSTEM.GET(s.base + s.pos, ch);
                IF (ch = '+') OR (ch = '-') THEN INC(s.pos) END
            END;
            IF ~GetCh(s, ch) OR (ch < '0') OR (ch > '9') THEN RETURN parseError END;
            INC(s.pos);
            LOOP
                IF s.pos >= s.len THEN EXIT END;
                SYSTEM.GET(s.base + s.pos, ch);
                IF (ch < '0') OR (ch > '9') THEN EXIT END;
                INC(s.pos)
            END
        END
    END;
    RETURN ok
END ParseNumber;

PROCEDURE (VAR s: Scanner) ParseArray (): INTEGER, NEW;
VAR ch: SHORTCHAR;
BEGIN
    IF s.depth >= MaxDepth THEN RETURN depthError END;
    INC(s.depth);
    IF ~GetCh(s, ch) OR (ch # '[') THEN DEC(s.depth); RETURN parseError END;
    INC(s.pos); SkipWs(s);
    IF s.pos < s.len THEN
        SYSTEM.GET(s.base + s.pos, ch);
        IF ch # ']' THEN
            LOOP
                IF s.ParseValue() # ok THEN DEC(s.depth); RETURN parseError END;
                SkipWs(s);
                IF s.pos >= s.len THEN DEC(s.depth); RETURN incomplete END;
                SYSTEM.GET(s.base + s.pos, ch);
                IF ch = ']' THEN INC(s.pos); DEC(s.depth); RETURN ok END;
                IF ch # ',' THEN DEC(s.depth); RETURN parseError END;
                INC(s.pos); SkipWs(s)
            END
        END
    END;
    INC(s.pos); DEC(s.depth); RETURN ok
END ParseArray;

PROCEDURE (VAR s: Scanner) ParseObject (): INTEGER, NEW;
VAR ch: SHORTCHAR;
BEGIN
    IF s.depth >= MaxDepth THEN RETURN depthError END;
    INC(s.depth);
    IF ~GetCh(s, ch) OR (ch # '{') THEN DEC(s.depth); RETURN parseError END;
    INC(s.pos); SkipWs(s);
    IF s.pos < s.len THEN
        SYSTEM.GET(s.base + s.pos, ch);
        IF ch # '}' THEN
            LOOP
                IF s.ParseString() # ok THEN DEC(s.depth); RETURN parseError END;
                SkipWs(s);
                IF s.pos >= s.len THEN DEC(s.depth); RETURN incomplete END;
                SYSTEM.GET(s.base + s.pos, ch);
                IF ch # ':' THEN DEC(s.depth); RETURN parseError END;
                INC(s.pos); SkipWs(s);
                IF s.ParseValue() # ok THEN DEC(s.depth); RETURN parseError END;
                SkipWs(s);
                IF s.pos >= s.len THEN DEC(s.depth); RETURN incomplete END;
                SYSTEM.GET(s.base + s.pos, ch);
                IF ch = '}' THEN INC(s.pos); DEC(s.depth); RETURN ok END;
                IF ch # ',' THEN DEC(s.depth); RETURN parseError END;
                INC(s.pos); SkipWs(s)
            END
        END
    END;
    INC(s.pos); DEC(s.depth); RETURN ok
END ParseObject;

PROCEDURE (VAR s: Scanner) ParseValue (): INTEGER, NEW;
VAR ch: SHORTCHAR;
BEGIN
    SkipWs(s);
    IF ~GetCh(s, ch) THEN RETURN incomplete END;
    IF ch = '{' THEN RETURN s.ParseObject() END;
    IF ch = '[' THEN RETURN s.ParseArray() END;
    IF ch = '"' THEN RETURN s.ParseString() END;
    IF ch = 't' THEN
        IF s.pos + 4 <= s.len THEN
            SYSTEM.GET(s.base + s.pos + 1, ch);
            IF ch = 'r' THEN
                SYSTEM.GET(s.base + s.pos + 2, ch);
                IF ch = 'u' THEN
                    SYSTEM.GET(s.base + s.pos + 3, ch);
                    IF ch = 'e' THEN INC(s.pos, 4); RETURN ok END
                END
            END
        END;
        RETURN parseError
    END;
    IF ch = 'f' THEN
        IF s.pos + 5 <= s.len THEN
            SYSTEM.GET(s.base + s.pos + 1, ch);
            IF ch = 'a' THEN
                SYSTEM.GET(s.base + s.pos + 2, ch);
                IF ch = 'l' THEN
                    SYSTEM.GET(s.base + s.pos + 3, ch);
                    IF ch = 's' THEN
                        SYSTEM.GET(s.base + s.pos + 4, ch);
                        IF ch = 'e' THEN INC(s.pos, 5); RETURN ok END
                    END
                END
            END
        END;
        RETURN parseError
    END;
    IF ch = 'n' THEN
        IF s.pos + 4 <= s.len THEN
            SYSTEM.GET(s.base + s.pos + 1, ch);
            IF ch = 'u' THEN
                SYSTEM.GET(s.base + s.pos + 2, ch);
                IF ch = 'l' THEN
                    SYSTEM.GET(s.base + s.pos + 3, ch);
                    IF ch = 'l' THEN INC(s.pos, 4); RETURN ok END
                    END
                END
            END;
        RETURN parseError
    END;
    IF (ch = '-') OR ((ch >= '0') & (ch <= '9')) THEN RETURN s.ParseNumber() END;
    RETURN parseError
END ParseValue;

PROCEDURE (VAR s: Scanner) Parse* (): INTEGER, NEW;
BEGIN
    SkipWs(s);
    IF s.pos >= s.len THEN s.error := incomplete; RETURN incomplete END;
    s.error := s.ParseValue();
    IF s.error = ok THEN
        SkipWs(s);
        IF s.pos # s.len THEN s.error := parseError; RETURN parseError END
    END;
    RETURN s.error
END Parse;

PROCEDURE ValidateBuffer* (base: INTEGER; len: INTEGER): INTEGER;
VAR s: Scanner;
BEGIN
    s.Init(base, len); RETURN s.Parse()
END ValidateBuffer;

(* ===== extraction helpers for large.json layout ===== *)

(* Skip a JSON string value. s.pos must be at the opening quote. *)
PROCEDURE (VAR s: Scanner) SkipString (): INTEGER, NEW;
VAR ch: SHORTCHAR;
BEGIN
    IF s.pos >= s.len THEN RETURN incomplete END;
    SYSTEM.GET(s.base + s.pos, ch); IF ch # '"' THEN RETURN parseError END;
    INC(s.pos);
    LOOP
        IF s.pos >= s.len THEN RETURN incomplete END;
        SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
        IF ch = '"' THEN RETURN ok END;
        IF ch = '\' THEN
            IF s.pos >= s.len THEN RETURN incomplete END;
            SYSTEM.GET(s.base + s.pos, ch); INC(s.pos)
        ELSIF ORD(ch) < 32 THEN RETURN parseError
        END
    END
END SkipString;

(* Parse a string value and return its content start and length. *)
PROCEDURE (VAR s: Scanner) ReadString (OUT start, outLen: INTEGER): INTEGER, NEW;
VAR ch: SHORTCHAR;
BEGIN
    start := -1; outLen := 0;
    IF s.pos >= s.len THEN RETURN incomplete END;
    SYSTEM.GET(s.base + s.pos, ch); IF ch # '"' THEN RETURN parseError END;
    INC(s.pos); start := s.pos;
    LOOP
        IF s.pos >= s.len THEN RETURN incomplete END;
        SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
        IF ch = '"' THEN outLen := s.pos - 1 - start; RETURN ok END;
        IF ch = '\' THEN
            IF s.pos >= s.len THEN RETURN incomplete END;
            SYSTEM.GET(s.base + s.pos, ch); INC(s.pos)
        ELSIF ORD(ch) < 32 THEN RETURN parseError
        END
    END
END ReadString;

(* Parse the integer part of a JSON number (with optional sign). *)
PROCEDURE (VAR s: Scanner) ReadInt (OUT val: INTEGER): INTEGER, NEW;
VAR ch: SHORTCHAR; neg: BOOLEAN; v: INTEGER; cont: BOOLEAN;
BEGIN
    neg := FALSE; v := 0;
    IF s.pos < s.len THEN
        SYSTEM.GET(s.base + s.pos, ch);
        IF ch = '-' THEN neg := TRUE; INC(s.pos) END
    END;
    IF s.pos >= s.len THEN RETURN incomplete END;
    SYSTEM.GET(s.base + s.pos, ch);
    IF (ch < '0') OR (ch > '9') THEN RETURN parseError END;
    cont := TRUE;
    WHILE cont DO
        v := v * 10 + (ORD(ch) - ORD('0'));
        INC(s.pos);
        cont := s.pos < s.len;
        IF cont THEN SYSTEM.GET(s.base + s.pos, ch); cont := (ch >= '0') & (ch <= '9') END
    END;
    IF neg THEN v := -v END;
    val := v;
    (* skip fractional part *)
    IF s.pos < s.len THEN SYSTEM.GET(s.base + s.pos, ch) ELSE RETURN ok END;
    IF ch = '.' THEN
        INC(s.pos);
        cont := s.pos < s.len;
        IF cont THEN SYSTEM.GET(s.base + s.pos, ch); cont := (ch >= '0') & (ch <= '9') END;
        WHILE cont DO
            INC(s.pos);
            cont := s.pos < s.len;
            IF cont THEN SYSTEM.GET(s.base + s.pos, ch); cont := (ch >= '0') & (ch <= '9') END
        END
    END;
    IF s.pos < s.len THEN SYSTEM.GET(s.base + s.pos, ch) ELSE RETURN ok END;
    IF (ch = 'e') OR (ch = 'E') THEN
        INC(s.pos);
        IF s.pos < s.len THEN
            SYSTEM.GET(s.base + s.pos, ch);
            IF (ch = '+') OR (ch = '-') THEN INC(s.pos) END
        END;
        cont := s.pos < s.len;
        IF cont THEN SYSTEM.GET(s.base + s.pos, ch); cont := (ch >= '0') & (ch <= '9') END;
        WHILE cont DO
            INC(s.pos);
            cont := s.pos < s.len;
            IF cont THEN SYSTEM.GET(s.base + s.pos, ch); cont := (ch >= '0') & (ch <= '9') END
        END
    END;
    RETURN ok
END ReadInt;

(* Generic skip of a JSON value. *)
PROCEDURE (VAR s: Scanner) SkipValue (): INTEGER, NEW;
VAR ch: SHORTCHAR; res: INTEGER;
BEGIN
    SkipWs(s);
    IF s.pos >= s.len THEN RETURN incomplete END;
    SYSTEM.GET(s.base + s.pos, ch);
    IF ch = '"' THEN RETURN s.SkipString() END;
    IF ch = '{' THEN
        INC(s.pos); SkipWs(s);
        IF s.pos < s.len THEN SYSTEM.GET(s.base + s.pos, ch) ELSE RETURN incomplete END;
        IF ch = '}' THEN INC(s.pos); RETURN ok END;
        LOOP
            res := s.SkipString(); IF res # ok THEN RETURN res END;
            SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
            SYSTEM.GET(s.base + s.pos, ch); IF ch # ':' THEN RETURN parseError END;
            INC(s.pos); SkipWs(s);
            res := s.SkipValue(); IF res # ok THEN RETURN res END;
            SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
            SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
            IF ch = '}' THEN RETURN ok END;
            IF ch # ',' THEN RETURN parseError END;
            SkipWs(s)
        END
    END;
    IF ch = '[' THEN
        INC(s.pos); SkipWs(s);
        IF s.pos < s.len THEN SYSTEM.GET(s.base + s.pos, ch) ELSE RETURN incomplete END;
        IF ch = ']' THEN INC(s.pos); RETURN ok END;
        LOOP
            res := s.SkipValue(); IF res # ok THEN RETURN res END;
            SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
            SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
            IF ch = ']' THEN RETURN ok END;
            IF ch # ',' THEN RETURN parseError END;
            SkipWs(s)
        END
    END;
    IF ch = 't' THEN
        IF s.pos + 4 <= s.len THEN INC(s.pos, 4); RETURN ok END;
        RETURN parseError
    END;
    IF ch = 'f' THEN
        IF s.pos + 5 <= s.len THEN INC(s.pos, 5); RETURN ok END;
        RETURN parseError
    END;
    IF ch = 'n' THEN
        IF s.pos + 4 <= s.len THEN INC(s.pos, 4); RETURN ok END;
        RETURN parseError
    END;
    IF (ch = '-') OR ((ch >= '0') & (ch <= '9')) THEN RETURN s.ParseNumber() END;
    RETURN parseError
END SkipValue;

PROCEDURE EqAt (base, pos: INTEGER; ch: SHORTCHAR): BOOLEAN;
VAR c: SHORTCHAR;
BEGIN
    SYSTEM.GET(base + pos, c); RETURN c = ch
END EqAt;

(* Extract user records from the large.json layout:
 *   {"users":[{"id":...,"name":"...",...,"score":123.45},...]}
 * recAdr is the address of an array of UserRec.
 * Returns count of records, or negative error code.
 *)
PROCEDURE ExtractUsers* (base: INTEGER; len: INTEGER; recAdr: INTEGER; maxRec: INTEGER): INTEGER;
TYPE RecArr = POINTER TO ARRAY [untagged] OF UserRec;
VAR s: Scanner; ch: SHORTCHAR; res, keyStart, keyLen, nameStart, nameLen, score, n: INTEGER;
    p: RecArr;
BEGIN
    s.Init(base, len); n := 0;
    p := SYSTEM.VAL(RecArr, recAdr);

    SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
    SYSTEM.GET(s.base + s.pos, ch); IF ch # '{' THEN RETURN parseError END;
    INC(s.pos); SkipWs(s);
    IF s.pos >= s.len THEN RETURN incomplete END;
    SYSTEM.GET(s.base + s.pos, ch); IF ch = '}' THEN RETURN parseError END;

    LOOP
        IF ch # '"' THEN RETURN parseError END;
        res := s.ReadString(keyStart, keyLen); IF res # ok THEN RETURN res END;
        SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
        SYSTEM.GET(s.base + s.pos, ch); IF ch # ':' THEN RETURN parseError END;
        INC(s.pos); SkipWs(s);

        IF (keyLen = 5) &
           EqAt(s.base, keyStart, 'u') & EqAt(s.base, keyStart + 1, 's') &
           EqAt(s.base, keyStart + 2, 'e') & EqAt(s.base, keyStart + 3, 'r') &
           EqAt(s.base, keyStart + 4, 's') THEN
            IF s.pos >= s.len THEN RETURN incomplete END;
            SYSTEM.GET(s.base + s.pos, ch); IF ch # '[' THEN RETURN parseError END;
            INC(s.pos); SkipWs(s);
            IF s.pos >= s.len THEN RETURN incomplete END;
            SYSTEM.GET(s.base + s.pos, ch); IF ch = ']' THEN RETURN 0 END;

            LOOP
                IF ch # '{' THEN RETURN parseError END;
                INC(s.pos); SkipWs(s);
                IF s.pos >= s.len THEN RETURN incomplete END;
                SYSTEM.GET(s.base + s.pos, ch); IF ch = '}' THEN
                    INC(s.pos)
                ELSE
                    nameStart := -1; nameLen := 0; score := 0;
                    LOOP
                        IF ch # '"' THEN RETURN parseError END;
                        res := s.ReadString(keyStart, keyLen); IF res # ok THEN RETURN res END;
                        SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
                        SYSTEM.GET(s.base + s.pos, ch); IF ch # ':' THEN RETURN parseError END;
                        INC(s.pos); SkipWs(s);

                        IF (keyLen = 4) &
                           EqAt(s.base, keyStart, 'n') & EqAt(s.base, keyStart + 1, 'a') &
                           EqAt(s.base, keyStart + 2, 'm') & EqAt(s.base, keyStart + 3, 'e') THEN
                            res := s.ReadString(nameStart, nameLen); IF res # ok THEN RETURN res END
                        ELSIF (keyLen = 5) &
                           EqAt(s.base, keyStart, 's') & EqAt(s.base, keyStart + 1, 'c') &
                           EqAt(s.base, keyStart + 2, 'o') & EqAt(s.base, keyStart + 3, 'r') &
                           EqAt(s.base, keyStart + 4, 'e') THEN
                            res := s.ReadInt(score); IF res # ok THEN RETURN res END
                        ELSE
                            res := s.SkipValue(); IF res # ok THEN RETURN res END
                        END;
                        SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
                        SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
                        IF ch = '}' THEN INC(n);
                            IF n <= maxRec THEN
                                p[n-1].name := SYSTEM.VAL(JsonBase.pchar, s.base + nameStart);
                                p[n-1].nameLen := nameLen;
                                p[n-1].score := score
                            END;
                            EXIT
                        ELSIF ch # ',' THEN RETURN parseError
                        ELSE
                            SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
                            SYSTEM.GET(s.base + s.pos, ch)
                        END
                    END
                END;

                SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
                SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
                IF ch = ']' THEN RETURN n END;
                IF ch # ',' THEN RETURN parseError END;
                SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
                SYSTEM.GET(s.base + s.pos, ch)
            END
        ELSE
            res := s.SkipValue(); IF res # ok THEN RETURN res END
        END;

        SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
        SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
        IF ch = '}' THEN RETURN parseError END;
        IF ch # ',' THEN RETURN parseError END;
        SkipWs(s); IF s.pos >= s.len THEN RETURN incomplete END;
        SYSTEM.GET(s.base + s.pos, ch)
    END
END ExtractUsers;

PROCEDURE SumScores* (base: INTEGER; len: INTEGER): INTEGER;
VAR s: Scanner; ch: SHORTCHAR; res, keyStart, keyLen, score, sum, n: INTEGER;
BEGIN
    s.Init(base, len); sum := 0; n := 0;
    SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
    SYSTEM.GET(s.base + s.pos, ch); IF ch # '{' THEN RETURN parseError END;
    INC(s.pos); SkipWs(s);
    IF s.pos >= s.len THEN RETURN parseError END;
    SYSTEM.GET(s.base + s.pos, ch); IF ch = '}' THEN RETURN parseError END;

    LOOP
        IF ch # '"' THEN RETURN parseError END;
        res := s.ReadString(keyStart, keyLen); IF res # ok THEN RETURN res END;
        SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
        SYSTEM.GET(s.base + s.pos, ch); IF ch # ':' THEN RETURN parseError END;
        INC(s.pos); SkipWs(s);

        IF (keyLen = 5) &
           EqAt(s.base, keyStart, 'u') & EqAt(s.base, keyStart + 1, 's') &
           EqAt(s.base, keyStart + 2, 'e') & EqAt(s.base, keyStart + 3, 'r') &
           EqAt(s.base, keyStart + 4, 's') THEN
            IF s.pos >= s.len THEN RETURN parseError END;
            SYSTEM.GET(s.base + s.pos, ch); IF ch # '[' THEN RETURN parseError END;
            INC(s.pos); SkipWs(s);
            IF s.pos >= s.len THEN RETURN parseError END;
            SYSTEM.GET(s.base + s.pos, ch); IF ch = ']' THEN RETURN 0 END;

            LOOP
                IF ch # '{' THEN RETURN parseError END;
                INC(s.pos); SkipWs(s);
                IF s.pos >= s.len THEN RETURN parseError END;
                SYSTEM.GET(s.base + s.pos, ch); IF ch = '}' THEN
                    INC(s.pos)
                ELSE
                    score := 0;
                    LOOP
                        IF ch # '"' THEN RETURN parseError END;
                        res := s.ReadString(keyStart, keyLen); IF res # ok THEN RETURN res END;
                        SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
                        SYSTEM.GET(s.base + s.pos, ch); IF ch # ':' THEN RETURN parseError END;
                        INC(s.pos); SkipWs(s);

                        IF (keyLen = 5) &
                           EqAt(s.base, keyStart, 's') & EqAt(s.base, keyStart + 1, 'c') &
                           EqAt(s.base, keyStart + 2, 'o') & EqAt(s.base, keyStart + 3, 'r') &
                           EqAt(s.base, keyStart + 4, 'e') THEN
                            res := s.ReadInt(score); IF res # ok THEN RETURN res END
                        ELSE
                            res := s.SkipValue(); IF res # ok THEN RETURN res END
                        END;
                        SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
                        SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
                        IF ch = '}' THEN INC(sum, score); INC(n); EXIT
                        ELSIF ch # ',' THEN RETURN parseError
                        ELSE
                            SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
                            SYSTEM.GET(s.base + s.pos, ch)
                        END
                    END
                END;

                SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
                SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
                IF ch = ']' THEN RETURN sum END;
                IF ch # ',' THEN RETURN parseError END;
                SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
                SYSTEM.GET(s.base + s.pos, ch)
            END
        ELSE
            res := s.SkipValue(); IF res # ok THEN RETURN res END
        END;

        SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
        SYSTEM.GET(s.base + s.pos, ch); INC(s.pos);
        IF ch = '}' THEN RETURN parseError END;
        IF ch # ',' THEN RETURN parseError END;
        SkipWs(s); IF s.pos >= s.len THEN RETURN parseError END;
        SYSTEM.GET(s.base + s.pos, ch)
    END
END SumScores;

END JsonNative.

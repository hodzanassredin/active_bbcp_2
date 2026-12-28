MODULE DevCPS;
(**
	project	= "BlackBox"
	organization	= "www.oberon.ch"
	contributors	= "Oberon microsystems"
	version	= "System/Rsrc/About"
	copyright	= "System/Rsrc/About"
	license	= "Docu/BB-License"
	references	= "https://doi.org/10.3929/ethz-a-000945227"
	changes	= ""
	issues	= ""

**)

	IMPORT SYSTEM, Strings, Utf, DevCPM, DevCPT;
	
	CONST
		MaxIdLen = LEN(DevCPT.Name);
	
	(* name, str, numtyp, intval, realval, realval are implicit results of Get *)

	VAR
		name*: DevCPT.Name;
		str*: DevCPT.String;
		lstr*: POINTER TO ARRAY OF CHAR;
		numtyp*: SHORTINT; (* 1 = char, 2 = integer, 4 = real, 5 = int64, 6 = real32, 7 = real64 *)
		intval*: INTEGER;	(* integer value or string length (incl. 0X) *)
		realval*: REAL;


	CONST
		(* numtyp values *)
		char = 1; integer = 2; real = 4; int64 = 5; real32 = 6; real64 = 7;

		(* symbol values *)
		null* = 0; times* = 1; slash* = 2; div* = 3; mod* = 4;
		and* = 5; plus* = 6; minus* = 7; or* = 8; eql* = 9;
		neq* = 10; lss* = 11; leq* = 12; gtr* = 13; geq* = 14;
		in* = 15; is* = 16; arrow* = 17; dollar* = 18; period* = 19;
		comma* = 20; colon* = 21; upto* = 22; rparen* = 23; rbrak* = 24;
		rbrace* = 25; of* = 26; then* = 27; do* = 28; to* = 29;
		by* = 30; not* = 33;
		lparen* = 40; lbrak* = 41; lbrace* = 42; becomes* = 44;
		number* = 45; nil* = 46; string* = 47; ident* = 48; semicolon* = 49;
		bar* = 50; end* = 51; else* = 52; elsif* = 53; until* = 54;
		if* = 55; case* = 56; while* = 57; repeat* = 58; for* = 59;
		loop* = 60; with* = 61; exit* = 62; return* = 63; array* = 64;
		record* = 65; pointer* = 66; begin* = 67; const* = 68; type* = 69;
		var* = 70; out* = 71; procedure* = 72; close* = 73; import* = 74;
		module* = 75; eof* = 76;

		MaxDig = 800;	(* significant digits of a decimal real kept exactly; a tie needs up to 767 *)
		BigLen = 300;	(* limbs of Big, base 10000H *)

	TYPE
		Big = RECORD	(* natural number, little endian limbs 0..0FFFFH, len = 0 for zero *)
			len: INTEGER;
			d: ARRAY BigLen OF INTEGER
		END;


	VAR
		ch: CHAR;     (*current character*)
		checkKeyword*: PROCEDURE (IN name: ARRAY OF CHAR; VAR sym: BYTE);

	PROCEDURE err(n: SHORTINT);
	BEGIN DevCPM.err(n)
	END err;
	
	PROCEDURE Str(VAR sym: BYTE);
		VAR i: INTEGER; och: CHAR; lch: CHAR; long: BOOLEAN;
			s: ARRAY 256 OF CHAR; t: POINTER TO ARRAY OF CHAR;
	BEGIN i := 0; och := ch; long := FALSE;
		LOOP DevCPM.Get(lch);
			IF lch = och THEN EXIT END ;
			IF (lch < " ") & (lch # 9X) THEN err(3); EXIT END;
			IF lch > 0FFX THEN long := TRUE END;
			IF i < LEN(s) - 1 THEN s[i] := lch
			ELSIF i = LEN(s) - 1 THEN s[i] := 0X; NEW(lstr, 2 * LEN(s)); lstr^ := s$; lstr[i] := lch
			ELSIF i < LEN(lstr^) - 1 THEN lstr[i] := lch
			ELSE t := lstr; t[i] := 0X; NEW(lstr, 2 * LEN(t^)); lstr^ := t^$; lstr[i] := lch
			END;
			INC(i)
		END ;
		IF i = 1 THEN sym := number; numtyp := 1; intval := ORD(s[0])
		ELSE
			sym := string; numtyp := 0; intval := i + 1; NEW(str, intval);
			IF long THEN
				IF i < LEN(s) THEN s[i] := 0X; NEW(lstr, intval); lstr^ := s$
				ELSE lstr[i] := 0X
				END;
				str^ := SHORT(lstr$)
			ELSE
				IF i < LEN(s) THEN s[i] := 0X; str^ := SHORT(s$);
				ELSE lstr[i] := 0X; str^ := SHORT(lstr$)
				END;
				lstr := NIL
			END
		END;
		DevCPM.Get(ch)
	END Str;
	
	PROCEDURE StdKeywords* (VAR sym: BYTE);
	BEGIN
    CASE name[0] OF
    | "A": 
          IF name = "ARRAY" THEN sym := array 
          END
    | "B": 
          IF name = "BEGIN" THEN sym := begin
          ELSIF name = "BY" THEN sym := by
          END
    | "C": 
          IF name = "CASE" THEN sym := case
          ELSIF name = "CONST" THEN sym := const
          ELSIF name = "CLOSE" THEN sym := close
          END
    | "D": 
          IF name = "DO" THEN sym := do
          ELSIF name = "DIV" THEN sym := div
          END
    | "E": 
          IF name = "END" THEN sym := end
          ELSIF name = "ELSE" THEN sym := else
          ELSIF name = "ELSIF" THEN sym := elsif
          ELSIF name = "EXIT" THEN sym := exit
          END
    | "F": IF name = "FOR" THEN sym := for END
    | "I": 
          IF name = "IF" THEN sym := if
          ELSIF name = "IN" THEN sym := in
          ELSIF name = "IS" THEN sym := is
          ELSIF name = "IMPORT" THEN sym := import
          END
    | "L": 
          IF name = "LOOP" THEN sym := loop 
          END
    | "M": 
          IF name = "MOD" THEN sym := mod
          ELSIF name = "MODULE" THEN sym := module
          END
    | "N": IF name = "NIL" THEN sym := nil END
    | "O": 
          IF name = "OR" THEN sym := or
          ELSIF name = "OF" THEN sym := of
          ELSIF name = "OUT" THEN sym := out
          END
    | "P": 
          IF name = "PROCEDURE" THEN sym := procedure
          ELSIF name = "POINTER" THEN sym := pointer
          END
    | "R": 
          IF name = "RECORD" THEN sym := record
          ELSIF name = "REPEAT" THEN sym := repeat
          ELSIF name = "RETURN" THEN sym := return
          END
    | "T": 
          IF name = "THEN" THEN sym := then
          ELSIF name = "TO" THEN sym := to
          ELSIF name = "TYPE" THEN sym := type
          END
    | "U": IF name = "UNTIL" THEN sym := until END
    | "V": IF name = "VAR" THEN sym := var END
    | "W": 
          IF name = "WHILE" THEN sym := while
          ELSIF name = "WITH" THEN sym := with
          END
		ELSE 
		END;
	END StdKeywords;

	PROCEDURE Identifier(VAR sym: BYTE);
		VAR i, res: INTEGER; n: ARRAY MaxIdLen OF CHAR;
	BEGIN i := 0;
		REPEAT
			n[i] := ch; INC(i); DevCPM.Get(ch)
		UNTIL ~Strings.IsIdent(ch) OR (i = MaxIdLen);
		IF i = MaxIdLen THEN err(240); DEC(i) END ;
		n[i] := 0X; Utf.StringToUtf8(n, name, res); sym := ident;
		IF res = 1 (*truncated*) THEN 
			err(240) 
		ELSIF checkKeyword # NIL THEN 
			checkKeyword(n, sym)
		ELSE
			StdKeywords(sym)
		END
	END Identifier;

	PROCEDURE BigMulAdd (VAR x: Big; m, a: INTEGER);	(* x := x * m + a, 0 <= m, a <= 10000H *)
		VAR i, t: INTEGER;
	BEGIN
		i := 0;
		WHILE i < x.len DO t := x.d[i] * m + a; x.d[i] := t MOD 10000H; a := t DIV 10000H; INC(i) END;
		WHILE a # 0 DO x.d[x.len] := a MOD 10000H; a := a DIV 10000H; INC(x.len) END
	END BigMulAdd;

	PROCEDURE BigShl (VAR x: Big; s: INTEGER);	(* x := x * 2^s, s >= 0 *)
		VAR i, w, b, c, t: INTEGER;
	BEGIN
		IF x.len > 0 THEN
			w := s DIV 16; b := s MOD 16;
			IF w > 0 THEN
				i := x.len - 1; WHILE i >= 0 DO x.d[i + w] := x.d[i]; DEC(i) END;
				i := 0; WHILE i < w DO x.d[i] := 0; INC(i) END;
				INC(x.len, w)
			END;
			IF b > 0 THEN
				c := 0; i := 0;
				WHILE i < x.len DO t := ASH(x.d[i], b) + c; x.d[i] := t MOD 10000H; c := t DIV 10000H; INC(i) END;
				IF c # 0 THEN x.d[x.len] := c; INC(x.len) END
			END
		END
	END BigShl;

	PROCEDURE BigBits (VAR x: Big): INTEGER;	(* number of significant bits *)
		VAR n, t: INTEGER;
	BEGIN
		IF x.len = 0 THEN RETURN 0 END;
		n := (x.len - 1) * 16; t := x.d[x.len - 1];
		WHILE t # 0 DO INC(n); t := t DIV 2 END;
		RETURN n
	END BigBits;

	PROCEDURE BigCmp (VAR x, y: Big): INTEGER;
		VAR i: INTEGER;
	BEGIN
		IF x.len # y.len THEN RETURN x.len - y.len END;
		i := x.len - 1;
		WHILE (i >= 0) & (x.d[i] = y.d[i]) DO DEC(i) END;
		IF i < 0 THEN RETURN 0 ELSE RETURN x.d[i] - y.d[i] END
	END BigCmp;

	PROCEDURE BigSub (VAR x, y: Big);	(* x := x - y, x >= y *)
		VAR i, t, c: INTEGER;
	BEGIN
		c := 0; i := 0;
		WHILE i < x.len DO
			t := x.d[i] - c; IF i < y.len THEN t := t - y.d[i] END;
			IF t < 0 THEN INC(t, 10000H); c := 1 ELSE c := 0 END;
			x.d[i] := t; INC(i)
		END;
		WHILE (x.len > 0) & (x.d[x.len - 1] = 0) DO DEC(x.len) END
	END BigSub;

	PROCEDURE Decimal (IN dig: ARRAY OF CHAR; n, e: INTEGER; VAR x: REAL; VAR ok: BOOLEAN);
	(* x := nearest binary64 to dig[0..n-1] * 10^e (round half to even), dig[0] # "0" if n > 0;
		ok = FALSE if x overflows *)
		VAR num, den: Big; i, sh, bl, lsb, drop: INTEGER; q, mant, half, r, bits: LONGINT; sticky: BOOLEAN;
	BEGIN
		x := 0; ok := TRUE;
		IF n = 0 THEN RETURN END;
		IF e + n - 1 > 308 THEN ok := FALSE; RETURN END;	(* x >= 10^309 *)
		IF e + n < -330 THEN RETURN END;	(* x < 10^-330, below half the least subnormal *)
		num.len := 0; i := 0;
		WHILE i < n DO BigMulAdd(num, 10, ORD(dig[i]) - ORD("0")); INC(i) END;
		den.len := 0; BigMulAdd(den, 1, 1);
		WHILE e > 0 DO BigMulAdd(num, 10, 0); DEC(e) END;
		WHILE e < 0 DO BigMulAdd(den, 10, 0); INC(e) END;
		(* q := num * 2^sh DIV den in [2^54, 2^56) *)
		sh := 55 - (BigBits(num) - BigBits(den));
		IF sh > 0 THEN BigShl(num, sh) ELSE BigShl(den, -sh) END;
		BigShl(den, 56); q := 0; i := 0;
		WHILE i <= 56 DO
			q := q * 2;
			IF BigCmp(num, den) >= 0 THEN BigSub(num, den); INC(q) END;
			BigShl(num, 1); INC(i)
		END;
		sticky := num.len # 0;
		bl := 0; r := q; WHILE r # 0 DO INC(bl); r := r DIV 2 END;
		lsb := bl - 1 - sh - 52; IF lsb < -1074 THEN lsb := -1074 END;	(* exponent of the last mantissa bit *)
		drop := lsb + sh;	(* low bits of q to drop, >= 2 *)
		IF drop > 58 THEN mant := 0
		ELSE
			half := 1; i := 1; WHILE i < drop DO half := half * 2; INC(i) END;
			mant := q DIV (2 * half); r := q MOD (2 * half);
			IF (r > half) OR (r = half) & (sticky OR ODD(mant)) THEN INC(mant) END
		END;
		IF mant = 20000000000000L THEN mant := 10000000000000L; INC(lsb) END;	(* 2^53 -> 2^52 *)
		IF mant >= 10000000000000L THEN	(* normal *)
			IF lsb + 1075 >= 2047 THEN ok := FALSE; RETURN END;
			bits := (lsb + 1075) * 10000000000000L + (mant - 10000000000000L)
		ELSE bits := mant	(* subnormal, lsb = -1074 *)
		END;
		x := SYSTEM.VAL(REAL, bits)
	END Decimal;

	PROCEDURE Number;
		VAR i, j, m, n, d, e, a: INTEGER; tch: CHAR; neg, ok, more: BOOLEAN; r: SHORTREAL;
			dig: ARRAY MaxDig + 1 OF CHAR; arr: ARRAY 2 OF INTEGER;

		PROCEDURE Ord(ch: CHAR; hex: BOOLEAN): INTEGER;
		BEGIN (* ("0" <= ch) & (ch <= "9") OR ("A" <= ch) & (ch <= "F") *)
			IF ch <= "9" THEN RETURN ORD(ch) - ORD("0")
			ELSIF hex THEN RETURN ORD(ch) - ORD("A") + 10
			ELSE err(2); RETURN 0
			END
		END Ord;
		
	BEGIN (* ("0" <= ch) & (ch <= "9") *)
		i := 0; m := 0; n := 0; d := 0; more := FALSE;
		LOOP (* read mantissa *)
			IF ("0" <= ch) & (ch <= "9") OR (d = 0) & ("A" <= ch) & (ch <= "F") THEN
				IF (m > 0) OR (ch # "0") THEN (* ignore leading zeros *)
					IF n < MaxDig THEN dig[n] := ch; INC(n) ELSIF ch # "0" THEN more := TRUE END;
					INC(m)
				END;
				DevCPM.Get(ch); INC(i)
			ELSIF ch = "." THEN DevCPM.Get(ch);
				IF ch = "." THEN (* ellipsis *) ch := 7FX; EXIT
				ELSIF d = 0 THEN (* i > 0 *) d := i
				ELSE err(2)
				END
			ELSE EXIT
			END
		END; (* 0 <= n <= m <= i, 0 <= d <= i *)
		IF d = 0 THEN (* integer *) realval := 0; numtyp := integer;
			IF n = m THEN intval := 0; i := 0;
				IF ch = "X" THEN (* character *) DevCPM.Get(ch); numtyp := char;
					IF n <= 4 THEN
						WHILE i < n DO intval := intval*10H + Ord(dig[i], TRUE); INC(i) END
					ELSE err(203)
					END
				ELSIF (ch = "H") OR (ch = "S") THEN	(* hex 32bit *)
					tch := ch; DevCPM.Get(ch);
					IF (ch = "L") & (DevCPM.oberon IN DevCPM.options) THEN	(* old syntax: hex 64bit *)
						DevCPM.searchpos := DevCPM.curpos - 2; DevCPM.Get(ch);
						IF n <= 16 THEN
							IF (n = 16) & (dig[0] > "7") THEN realval := -1 END;
							WHILE (i < n) & (i < 10) DO realval := realval * 10H + Ord(dig[i], TRUE); INC(i) END;
							WHILE i < n DO realval := realval * 10H; intval := intval * 10H + Ord(dig[i], TRUE); INC(i) END;
							numtyp := int64
						ELSE err(203)
						END
					ELSIF n <= 8 THEN
						IF (n = 8) & (dig[0] > "7") THEN (* prevent overflow *) intval := -1 END;
						WHILE i < n DO intval := intval*10H + Ord(dig[i], TRUE); INC(i) END;
						IF tch = "S" THEN	(* 32 bit hex float *)
							r := SYSTEM.VAL(SHORTREAL, intval);
							realval := r; intval := 0; numtyp := real32
						END
					ELSE err(203)
					END
				ELSIF ch = "L" THEN	(* hex 64bit *)
					DevCPM.searchpos := DevCPM.curpos - 1; DevCPM.Get(ch);
					IF n <= 16 THEN
						IF (n = 16) & (dig[0] > "7") THEN realval := -1 END;
						WHILE (i < n) & (i < 10) DO realval := realval * 10H + Ord(dig[i], TRUE); INC(i) END;
						WHILE i < n DO realval := realval * 10H; intval := intval * 10H + Ord(dig[i], TRUE); INC(i) END;
						numtyp := int64
					ELSE err(203)
					END
				ELSIF ch = "R" THEN	(* hex float 64bit *)
					DevCPM.searchpos := DevCPM.curpos - 1; DevCPM.Get(ch);
					IF n <= 16 THEN
						a := 0; IF (n = 16) & (dig[0] > "7") THEN (* prevent overflow *) a := -1 END;
						WHILE i < n-8 DO a := a*10H + Ord(dig[i], TRUE); INC(i) END;
						IF DevCPM.LEHost THEN arr[1] := a ELSE arr[0] := a END;
						a := 0; IF (n >= 8) & (dig[i] > "7") THEN (* prevent overflow *) a := -1 END;
						WHILE i < n DO a := a*10H + Ord(dig[i], TRUE); INC(i) END;
						IF DevCPM.LEHost THEN arr[0] := a ELSE arr[1] := a END;
						realval := SYSTEM.VAL(REAL, arr);
						intval := 0; numtyp := real64
					ELSE err(203)
					END
				ELSE	(* decimal *) 
					WHILE i < n DO d := Ord(dig[i], FALSE); INC(i);
						a := (MAX(INTEGER) - d) DIV 10;
						IF intval > a THEN
							a := (intval - a + 65535) DIV 65536 * 65536;
							realval := realval + a; intval := intval - a
						END;
						realval := realval * 10; intval := intval * 10 + d
					END;
					IF realval = 0 THEN numtyp := integer
					ELSIF intval < 9223372036854775808.0E0 - realval THEN numtyp := int64	(* 2^63 *)
					ELSE intval := 0; err(203)
					END
				END
			ELSE err(203)
			END
		ELSE (* fraction *)
			e := 0; j := 0;
			WHILE j < n DO a := Ord(dig[j], FALSE); INC(j) END;
			IF (ch = "E") OR (ch = "D") & (DevCPM.oberon IN DevCPM.options) THEN
				DevCPM.searchpos := DevCPM.curpos - 1; DevCPM.Get(ch); neg := FALSE;
				IF ch = "-" THEN neg := TRUE; DevCPM.Get(ch)
				ELSIF ch = "+" THEN DevCPM.Get(ch)
				END;
				IF ("0" <= ch) & (ch <= "9") THEN
					REPEAT a := Ord(ch, FALSE); DevCPM.Get(ch);
						IF e <= (MAX(SHORTINT) - a) DIV 10 THEN e := SHORT(e*10 + a)
						ELSE err(203)
						END
					UNTIL (ch < "0") OR ("9" < ch);
					IF neg THEN e := -e END
				ELSE err(2)
				END
			END;
			DEC(e, i-d-m+n); (* value = dig[0..n-1] * 10^e, digits beyond n dropped *)
			IF more THEN dig[n] := "1"; INC(n); DEC(e) END;	(* nonzero dropped digits: a final 1 keeps the rounding *)
			Decimal(dig, n, e, realval, ok);
			IF ~ok THEN realval := 0; err(203) END;
			numtyp := real
		END
	END Number;

	PROCEDURE Get*(VAR sym: BYTE);
		VAR s: BYTE; old: INTEGER;

		PROCEDURE Comment;	(* do not read after end of file *)
		BEGIN DevCPM.Get(ch);
			LOOP
				LOOP
					WHILE ch = "(" DO DevCPM.Get(ch);
						IF ch = "*" THEN Comment END
					END ;
					IF ch = "*" THEN DevCPM.Get(ch); EXIT END ;
					IF ch = DevCPM.Eot THEN EXIT END ;
					DevCPM.Get(ch)
				END ;
				IF ch = ")" THEN DevCPM.Get(ch); EXIT END ;
				IF ch = DevCPM.Eot THEN err(5); EXIT END
			END
		END Comment;

	BEGIN
		DevCPM.errpos := DevCPM.curpos-1;
		WHILE (ch <= " ") OR (ch = 0A0X) DO (*ignore control characters*)
			IF ch = DevCPM.Eot THEN sym := eof; RETURN
			ELSE DevCPM.Get(ch)
			END
		END ;
		DevCPM.startpos := DevCPM.curpos - 1;
		CASE ch OF   (* ch > " " *)
			| 22X, 27X  : Str(s)
			| "#"  : s := neq; DevCPM.Get(ch)
			| "&"  : s :=  and; DevCPM.Get(ch)
			| "("  : DevCPM.Get(ch);
					 IF ch = "*" THEN Comment; old := DevCPM.errpos; Get(s); DevCPM.errpos := old; 
					 ELSE s := lparen
					 END
			| ")"  : s := rparen; DevCPM.Get(ch)
			| "*"  : s :=  times; DevCPM.Get(ch)
			| "+"  : s :=  plus; DevCPM.Get(ch)
			| ","  : s := comma; DevCPM.Get(ch)
			| "-"  : s :=  minus; DevCPM.Get(ch)
			| "."  : DevCPM.Get(ch);
							 IF ch = "." THEN DevCPM.Get(ch); s := upto ELSE s := period END
			| "/"  : s := slash;  DevCPM.Get(ch)
			| "0".."9": Number; s := number
			| ":"  : DevCPM.Get(ch);
							 IF ch = "=" THEN DevCPM.Get(ch); s := becomes ELSE s := colon END
			| ";"  : s := semicolon; DevCPM.Get(ch)
			| "<"  : DevCPM.Get(ch);
							 IF ch = "=" THEN DevCPM.Get(ch); s := leq ELSE s := lss END
			| "="  : s :=  eql; DevCPM.Get(ch)
			| ">"  : DevCPM.Get(ch);
							 IF ch = "=" THEN DevCPM.Get(ch); s := geq ELSE s := gtr END
			| "A".."Z", "a".."z", "_": Identifier(s)
			| "["  : s := lbrak; DevCPM.Get(ch)
			| "]"  : s := rbrak; DevCPM.Get(ch)
			| "^"  : s := arrow; DevCPM.Get(ch)
			| "$"  : s := dollar; DevCPM.Get(ch)
			| "{"  : s := lbrace; DevCPM.Get(ch);
			| "|"  : s := bar; DevCPM.Get(ch)
			| "}"  : s := rbrace; DevCPM.Get(ch)
			| "~"  : s := not; DevCPM.Get(ch)
			| 7FX  : s := upto; DevCPM.Get(ch)
		ELSE
			IF Strings.IsIdent(ch) THEN Identifier(s) ELSE s :=  null; DevCPM.Get(ch) END
		END ;
		sym := s
	END Get;

	PROCEDURE Init*;
	BEGIN
		ch := " "
	END Init;

END DevCPS.
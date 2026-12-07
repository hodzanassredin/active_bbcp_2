MODULE Web_devQuicWire;
(** Тесты WebQuicWire: целые переменной длины (примеры RFC 9000, A.1), границы длины, отказ на обрыве; множества
	отрезков против модели «массив флагов» на детерминированной последовательности операций. *)

	IMPORT S := SYSTEM, W := WebQuicWire, UnitAssert;

	CONST span = 300;

	VAR seed: LONGINT;

	PROCEDURE Rt (v: LONGINT; len: INTEGER);
		VAR b: ARRAY 16 OF BYTE; pos, pos2: INTEGER; got: LONGINT; ok: BOOLEAN;
	BEGIN
		pos := 0; W.PutVar(b, pos, v);
		UnitAssert.EqualInt(len, pos, "длина записи");
		UnitAssert.EqualInt(len, W.VarLen(v), "VarLen");
		pos2 := 0; ok := W.GetVar(b, pos2, pos, got);
		UnitAssert.True(ok & (got = v) & (pos2 = pos), "круг");
		IF len > 1 THEN
			pos2 := 0; ok := W.GetVar(b, pos2, pos - 1, got);
			UnitAssert.True(~ok & (pos2 = 0), "обрыв отвергнут, позиция цела")
		END
	END Rt;

	PROCEDURE TestVarints*;
		VAR b: ARRAY 16 OF BYTE; pos: INTEGER; v: LONGINT; ok: BOOLEAN;
	BEGIN
		Rt(0, 1); Rt(37, 1); Rt(63, 1); Rt(64, 2); Rt(15293, 2); Rt(16383, 2); Rt(16384, 4); Rt(494878333, 4);
		Rt(1073741823, 4); Rt(1073741824, 8); Rt(151288809941952652, 8); Rt(W.maxVar, 8);
		(* 0x9d7f3e7d, 0x7bbd, 0x25 и 0x4025 из RFC 9000, A.1 *)
		b[0] := S.VAL(BYTE, 9DH); b[1] := 7FH; b[2] := 3EH; b[3] := 7DH; pos := 0;
		ok := W.GetVar(b, pos, 4, v); UnitAssert.True(ok & (v = 494878333), "0x9d7f3e7d");
		b[0] := 7BH; b[1] := S.VAL(BYTE, 0BDH); pos := 0;
		ok := W.GetVar(b, pos, 2, v); UnitAssert.True(ok & (v = 15293), "0x7bbd");
		b[0] := 40H; b[1] := 25H; pos := 0;
		ok := W.GetVar(b, pos, 2, v); UnitAssert.True(ok & (v = 37), "0x4025: неминимальная запись допустима");
		b[0] := S.VAL(BYTE, 0C2H); b[1] := 19H; b[2] := 7CH; b[3] := 5EH; b[4] := S.VAL(BYTE, 0FFH); b[5] := 14H;
		b[6] := S.VAL(BYTE, 0E8H); b[7] := S.VAL(BYTE, 8CH); pos := 0;
		ok := W.GetVar(b, pos, 8, v); UnitAssert.True(ok & (v = 151288809941952652), "0xc2197c5eff14e88c");
		pos := 0; ok := W.GetVar(b, pos, 0, v); UnitAssert.True(~ok, "пусто")
	END TestVarints;

	PROCEDURE Rnd (n: INTEGER): INTEGER;
	BEGIN
		seed := (seed * 1103515245 + 12345) MOD 2147483648;
		RETURN SHORT((seed DIV 65536) MOD n)
	END Rnd;

	PROCEDURE TestRangesModel*;
		(* 20000 случайных Add/Remove/DropBelow против массива флагов; после каждой — совпадение Contains, CoveredTo,
		   Min, Max, несливаемость отрезков *)
		VAR r: W.Ranges; m: ARRAY span OF BOOLEAN; i, k, a, b, op, x: INTEGER; ok: BOOLEAN; y: LONGINT; lo, hi: INTEGER;
	BEGIN
		seed := 7; r := W.NewRanges();
		FOR i := 0 TO span - 1 DO m[i] := FALSE END;
		ok := TRUE;
		FOR k := 1 TO 20000 DO
			op := Rnd(10); a := Rnd(span); b := a + Rnd(12);
			IF b >= span THEN b := span - 1 END;
			IF op < 6 THEN
				r.Add(a, b); FOR i := a TO b DO m[i] := TRUE END
			ELSIF op < 9 THEN
				r.Remove(a, b); FOR i := a TO b DO m[i] := FALSE END
			ELSE
				r.DropBelow(a); FOR i := 0 TO a - 1 DO m[i] := FALSE END
			END;
			FOR i := 0 TO span - 1 DO IF r.Contains(i) # m[i] THEN ok := FALSE END END;
			x := Rnd(span); y := r.CoveredTo(x);
			IF m[x] THEN
				i := x; WHILE (i + 1 < span) & m[i + 1] DO INC(i) END;
				IF y # i THEN ok := FALSE END
			ELSIF y # x - 1 THEN ok := FALSE END;
			lo := -1; hi := -1;
			FOR i := 0 TO span - 1 DO IF m[i] THEN IF lo < 0 THEN lo := i END; hi := i END END;
			IF (r.Min() # lo) OR (r.Max() # hi) THEN ok := FALSE END;
			FOR i := 1 TO r.n - 1 DO IF r.Lo(i) <= r.Hi(i - 1) + 1 THEN ok := FALSE END END;
			IF ~ok THEN UnitAssert.Fail("модель разошлась"); RETURN END
		END;
		UnitAssert.True(ok, "множества отрезков совпали с моделью");
		r.Trim(2); UnitAssert.True(r.n <= 2, "Trim")
	END TestRangesModel;

BEGIN
END Web_devQuicWire.

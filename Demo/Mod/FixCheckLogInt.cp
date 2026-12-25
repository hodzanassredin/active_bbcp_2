MODULE DemoFixCheckLogInt;
(** Проверка: CheckLog.IntToString (закрытая; её вызывает CheckLog.Int). IF x < 0 THEN x := -x оставляет
	MIN(LONGINT) отрицательным, цикл x DIV 10 (округление вниз) не доходит до 0 и пишет за конец b — трап.
	Процедура закрытая, поэтому здесь её копия из Check/Mod/Log.cp. До правки — трап на MIN(LONGINT);
	после — "ok" и верные строки для MIN, MIN+1, -10, 7, MAX. *)

	IMPORT Log;

	CONST max = 25;

	TYPE Buffer = ARRAY max OF CHAR;

	VAR fails: INTEGER;

	(* копия CheckLog.IntToString *)
	PROCEDURE IntToString (x: LONGINT; OUT a: Buffer);
		VAR b: Buffer; i, j: INTEGER; y: LONGINT;
	BEGIN a[0] := ' '; i := 0;
		IF x < 0 THEN	(* without -x: MIN(LONGINT) has no positive pair; the lowest digit goes first *)
			a[1] := '-'; j := 2; y := x MOD 10; x := x DIV 10;
			IF y # 0 THEN y := 10 - y; INC(x) END;
			b[0] := SHORT(CHR(y + ORD('0'))); i := 1; x := -x
		ELSE j := 1
		END;
		WHILE x # 0 DO y := x MOD 10; b[i] := SHORT(CHR(y + ORD('0'))); x := x DIV 10; INC(i) END;
		DEC(i); WHILE (i >= 0) & (j < max) DO a[j] := b[i]; INC(j); DEC(i) END;
		ASSERT(j < max, 20);
		a[j] := 0X;
	END IntToString;

	PROCEDURE Check (x: LONGINT; IN want: ARRAY OF CHAR);
		VAR s: Buffer;
	BEGIN
		IntToString(x, s);
		Log.String(s);
		IF s = want THEN Log.String("  ok") ELSE Log.String("  FAILED, want "); Log.String(want); INC(fails) END;
		Log.Ln
	END Check;

	PROCEDURE Do*;
	BEGIN
		fails := 0;
		Check(MIN(LONGINT), " -9223372036854775808");
		Check(MIN(LONGINT) + 1, " -9223372036854775807");
		Check(-10, " -10");
		Check(7, " 7");
		Check(MAX(LONGINT), " 9223372036854775807");
		IF fails = 0 THEN Log.String("ok") ELSE Log.String("FAILED") END; Log.Ln
	END Do;

END DemoFixCheckLogInt.

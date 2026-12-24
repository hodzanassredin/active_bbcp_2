MODULE DemoFixSqlLong;
(** Проверка А19: SqlDB.LongToString (закрытая; ей AddItem переводит Dialog.Currency в текст запроса).
	IF x < 0 THEN x := -x оставляет MIN(LONGINT) отрицательным, цикл x DIV 10 не доходит до 0 и пишет за конец
	d: ARRAY 24 — трап 135. Процедура закрытая, поэтому здесь её копия из Sql/Mod/DB.cp.
	До правки (старое тело) — трап 135 на MIN(LONGINT); после — "ok" и верные строки для MIN, MIN+1, -10, -17, 0, MAX
	при scale 0 и 4. *)

	IMPORT Log;

	VAR fails: INTEGER;

	(* копия SqlDB.LongToString *)
	PROCEDURE LongToString (x: LONGINT; scale: INTEGER; OUT s: ARRAY OF CHAR);
		VAR d: ARRAY 24 OF CHAR; i, j: INTEGER; y: LONGINT;
	BEGIN
		i := 0; j := 0;
		IF x < 0 THEN	(* without -x: MIN(LONGINT) has no positive pair; the lowest digit goes first *)
			s[0] := "-"; i := 1; y := x MOD 10; x := x DIV 10;
			IF y # 0 THEN y := 10 - y; INC(x) END;
			d[0] := CHR(y + ORD("0")); j := 1; x := -x
		END;
		WHILE (x # 0) OR (j = 0) DO d[j] := CHR(x MOD 10 + ORD("0")); INC(j); x := x DIV 10 END;
		WHILE j <= scale DO d[j] := "0"; INC(j) END;
		WHILE j > scale DO DEC(j); s[i] := d[j]; INC(i) END;
		IF j > 0 THEN s[i] := "."; INC(i) END;
		WHILE j > 0 DO DEC(j); s[i] := d[j]; INC(i) END;
		s[i] := 0X
	END LongToString;

	PROCEDURE Check (x: LONGINT; scale: INTEGER; IN want: ARRAY OF CHAR);
		VAR s: ARRAY 64 OF CHAR;
	BEGIN
		LongToString(x, scale, s);
		Log.String(s);
		IF s = want THEN Log.String("  ok") ELSE Log.String("  FAILED, want "); Log.String(want); INC(fails) END;
		Log.Ln
	END Check;

	PROCEDURE Do*;
	BEGIN
		fails := 0;
		Check(MIN(LONGINT), 0, "-9223372036854775808");
		Check(MIN(LONGINT), 4, "-922337203685477.5808");
		Check(MIN(LONGINT) + 1, 4, "-922337203685477.5807");
		Check(-10, 0, "-10");
		Check(-17, 4, "-0.0017");
		Check(0, 0, "0");
		Check(0, 4, "0.0000");
		Check(MAX(LONGINT), 4, "922337203685477.5807");
		IF fails = 0 THEN Log.String("ok") ELSE Log.String("FAILED") END; Log.Ln
	END Do;

END DemoFixSqlLong.

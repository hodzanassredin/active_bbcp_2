MODULE DemoFixOpenArr;
(** Проверка: длины двумерного открытого параметра (amd64).
	Ожидается "LEN(a) = 3, LEN(a, 1) = 5, a[2, 4] = 24, tail = 77". *)

IMPORT Log;

PROCEDURE Show (IN a: ARRAY OF ARRAY OF INTEGER; tail: INTEGER);
BEGIN
	Log.String("LEN(a) = "); Log.Int(LEN(a));
	Log.String(", LEN(a, 1) = "); Log.Int(LEN(a, 1));
	Log.String(", tail = "); Log.Int(tail); Log.Ln;
	Log.String("a[2, 4] = "); Log.Int(a[2, 4]); Log.Ln	(* на исходном генераторе — трап 135 *)
END Show;

PROCEDURE Do*;
	VAR m: ARRAY 3, 5 OF INTEGER; i, j: INTEGER;
BEGIN
	FOR i := 0 TO 2 DO
		FOR j := 0 TO 4 DO m[i, j] := i * 10 + j END
	END;
	Show(m, 77)
END Do;

END DemoFixOpenArr.

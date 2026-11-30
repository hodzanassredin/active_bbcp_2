MODULE DemoFixPtrInit;
(** Проверка: локальный указатель равен NIL при входе в процедуру (amd64).
	Dirty пачкает стек ненулевым образцом, затем One с единственным
	локальным указателем читает его. Ожидается "p = NIL: ok". *)

IMPORT Log;

TYPE
	PInt = POINTER TO RECORD v: INTEGER END;

PROCEDURE Dirty;
	VAR a: ARRAY 512 OF LONGINT; i: INTEGER;
BEGIN
	FOR i := 0 TO LEN(a) - 1 DO a[i] := 1234567890123456 + i END
END Dirty;

PROCEDURE One (): BOOLEAN;
	VAR p: PInt;
BEGIN
	RETURN p = NIL
END One;

PROCEDURE OneAmong (): BOOLEAN;
	VAR a: INTEGER; p: PInt; b: LONGINT;
BEGIN
	a := 1; b := 2;
	RETURN (p = NIL) & (a = 1) & (b = 2)
END OneAmong;

PROCEDURE Report (IN name: ARRAY OF CHAR; ok: BOOLEAN);
BEGIN
	Log.String(name);
	IF ok THEN Log.String(": ok") ELSE Log.String(": FAILED, pointer is not NIL") END;
	Log.Ln
END Report;

PROCEDURE Do*;
	VAR ok: BOOLEAN;
BEGIN
	Dirty; ok := One(); Report("one pointer, p = NIL", ok);
	Dirty; ok := OneAmong(); Report("pointer among scalars, p = NIL", ok)
END Do;

END DemoFixPtrInit.

MODULE DemoFixCCallVar;
(** Проверка: вызов процедурной переменной [ccall], адрес которой берётся
	из элемента массива по переменному индексу (amd64). Ожидается
	"= 7: ok" в каждой строке; на снимке — трап 203 по адресу 4. *)

IMPORT Log, S := SYSTEM;

TYPE
	H3 = PROCEDURE [ccall] (a: INTEGER; b, c: S.ADDRESS);
	F2 = PROCEDURE [ccall] (a, b: INTEGER): INTEGER;
	Slot = RECORD [untagged] h: H3; pad: ARRAY 128 OF BYTE; f: F2 END;

VAR
	slots: ARRAY 4 OF Slot;
	hs: ARRAY 4 OF H3;
	got: INTEGER;

PROCEDURE [ccall] Handler (a: INTEGER; b, c: S.ADDRESS);
BEGIN
	got := a + SHORT(b) + SHORT(c)
END Handler;

PROCEDURE [ccall] Func (a, b: INTEGER): INTEGER;
BEGIN
	RETURN a + b
END Func;

PROCEDURE FromRecords (k: INTEGER);
BEGIN
	slots[k].h(1, 2, 4)
END FromRecords;

PROCEDURE [ccall] FromRecordsInCCall (k: INTEGER);
BEGIN
	slots[k].h(1, 2, 4)
END FromRecordsInCCall;

PROCEDURE FromArray (k: INTEGER);
BEGIN
	hs[k](1, 2, 4)
END FromArray;

PROCEDURE Result (k: INTEGER): INTEGER;
BEGIN
	RETURN slots[k].f(3, 4)
END Result;

PROCEDURE Report (IN name: ARRAY OF CHAR; v: INTEGER);
BEGIN
	Log.String(name); Log.String(" = "); Log.Int(v);
	IF v = 7 THEN Log.String(": ok") ELSE Log.String(": FAILED") END;
	Log.Ln
END Report;

PROCEDURE Do*;
	VAR k: INTEGER;
BEGIN
	FOR k := 0 TO LEN(slots) - 1 DO slots[k].h := Handler; slots[k].f := Func; hs[k] := Handler END;
	got := 0; FromArray(2); Report("hs[k](1, 2, 4)", got);
	got := 0; FromRecords(2); Report("slots[k].h(1, 2, 4)", got);
	got := 0; FromRecordsInCCall(2); Report("slots[k].h(1, 2, 4) in [ccall]", got);
	Report("slots[k].f(3, 4)", Result(2))
END Do;

END DemoFixCCallVar.

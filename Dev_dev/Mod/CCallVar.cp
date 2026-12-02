MODULE Dev_devCCallVar;
(** Тест А10: вызов процедурной переменной [ccall], адрес которой берётся
	из элемента массива по переменному индексу.

	На amd64 SysVPreCall грузит аргументы в rdi, rsi, rdx, rcx, r8, r9.
	Прежний генератор вычислял адрес переменной в регистр до этого и
	вызывал её по затёртому регистру: трап 203 по адресу, равному
	аргументу. Правка держит адрес в r11. На i386 тест проходит и до
	правки. *)

	IMPORT S := SYSTEM, UnitAssert;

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

	PROCEDURE SetupModule*;
		VAR k: INTEGER;
	BEGIN
		FOR k := 0 TO LEN(slots) - 1 DO
			slots[k].h := Handler; slots[k].f := Func; hs[k] := Handler
		END
	END SetupModule;

	PROCEDURE TestArray*;
	BEGIN
		got := 0; FromArray(2); UnitAssert.EqualInt(7, got, "hs[k](1, 2, 4)")
	END TestArray;

	PROCEDURE TestRecords*;
	BEGIN
		got := 0; FromRecords(2); UnitAssert.EqualInt(7, got, "slots[k].h(1, 2, 4)")
	END TestRecords;

	PROCEDURE TestInCCall*;
	BEGIN
		got := 0; FromRecordsInCCall(2); UnitAssert.EqualInt(7, got, "slots[k].h в [ccall]")
	END TestInCCall;

	PROCEDURE TestResult*;
	BEGIN
		UnitAssert.EqualInt(7, Result(2), "slots[k].f(3, 4)")
	END TestResult;

END Dev_devCCallVar.

MODULE System_devThreadRegBench;
(** Цена ThreadReg на горячем пути NEW (ADR 0085): при включённой проверке нити (Kernel.SetThreadCheck) каждый NEW
	читает регистр нити. Замер: NEW малой записи, строка BENCH; тест проверяет только, что объекты живы. *)

	IMPORT Kernel, Console, Strings, UnitAssert, System_devClock;

	CONST n = 3000000;

	TYPE Rec = POINTER TO RECORD a, b: INTEGER END;

	PROCEDURE Loop (): LONGINT;
		VAR i: INTEGER; r, keep: Rec; t0: LONGINT;
	BEGIN
		t0 := System_devClock.now();
		FOR i := 1 TO n DO NEW(r); r.a := i; IF i = 1 THEN keep := r END END;
		UnitAssert.True(keep # NIL, "keep");
		RETURN System_devClock.now() - t0
	END Loop;

	PROCEDURE TestSlowNewWithThreadCheck*;
		VAR k: INTEGER; ns, best: LONGINT; s: ARRAY 32 OF CHAR;
	BEGIN
		Kernel.SetThreadCheck(TRUE);
		best := MAX(LONGINT);
		FOR k := 1 TO 5 DO ns := Loop(); IF ns < best THEN best := ns END END;
		Kernel.SetThreadCheck(FALSE);
		Console.WriteStr("BENCH new-threadcheck ops="); Strings.IntToString(n, s); Console.WriteStr(s);
		Strings.IntToString(best DIV n, s); Console.WriteStr(" nsPerOp="); Console.WriteStr(s); Console.WriteLn
	END TestSlowNewWithThreadCheck;

END System_devThreadRegBench.

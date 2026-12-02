MODULE System_devTryTrap;
(** Трап внутри Kernel.Try в консоли (FIXES.md, А3). В консоли зритель трапов не установлен;
	исходное ядро завершало процесс с кодом 1 на любом трапе. Трап внутри Try не фатален:
	тело прерывается, trapCount растёт, управление возвращается после Try. На исходном ядре
	тест убивает процесс: прогон Unit не печатает итог — провал. *)

	IMPORT SYSTEM, Kernel, UnitAssert;

	VAR bodyRan: BOOLEAN;

	PROCEDURE Crash (a, b, c: SYSTEM.ADDRESS);
		TYPE R = RECORD x: INTEGER END;
		VAR p: POINTER TO R;
	BEGIN
		bodyRan := TRUE;
		p := NIL; p.x := 1	(* SIGSEGV, трап 2 *)
	END Crash;

	PROCEDURE Halt (a, b, c: SYSTEM.ADDRESS);
	BEGIN
		bodyRan := TRUE;
		HALT(42)
	END Halt;

	PROCEDURE TestProcTrapInTry*;
		VAR n0: INTEGER;
	BEGIN
		bodyRan := FALSE; n0 := Kernel.trapCount;
		Kernel.Try(SYSTEM.VAL(Kernel.TryHandler, SYSTEM.ADR(Crash)), 0, 0, 0);
		UnitAssert.True(bodyRan, "Try did not run its body");
		UnitAssert.True(Kernel.trapCount > n0, "Try did not catch the trap")
	END TestProcTrapInTry;

	PROCEDURE TestProcHaltInTry*;
		VAR n0: INTEGER;
	BEGIN
		bodyRan := FALSE; n0 := Kernel.trapCount;
		Kernel.Try(SYSTEM.VAL(Kernel.TryHandler, SYSTEM.ADR(Halt)), 0, 0, 0);
		UnitAssert.True(bodyRan, "Try did not run its body");
		UnitAssert.True(Kernel.trapCount > n0, "Try did not catch HALT")
	END TestProcHaltInTry;

END System_devTryTrap.

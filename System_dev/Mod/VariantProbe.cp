MODULE System_devVariantProbe;
(** Проба механизма вариантов ядра (ADR 0070, tools/test-kernel-variants.sh).

	Этот файл — вариант std. Одноимённые файлы лежат в System_dev/ModActive
	(i386) и System_dev/Mod64Active (amd64) и подменяют его только при сборке
	с ядром active: DevLibrarian идёт по цепочке каталогов "Mod64Active:Mod64"
	(i386: "ModActive:Mod"), затем Mod. Ядро не затрагивается — это
	безобидный модуль с одной командой. *)

	IMPORT Console;

	CONST variant* = "std";

	PROCEDURE Show*;
	BEGIN
		Console.WriteStr("variant: " + variant); Console.WriteLn
	END Show;

END System_devVariantProbe.

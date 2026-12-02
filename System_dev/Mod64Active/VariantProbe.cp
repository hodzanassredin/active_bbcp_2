MODULE System_devVariantProbe;
(** Проба механизма вариантов ядра (ADR 0070, tools/test-kernel-variants.sh).

	Этот файл — вариант active (amd64): подменяет System_dev/Mod/VariantProbe.cp
	только при сборке с ядром active, у std его нет. *)

	IMPORT Console;

	CONST variant* = "active";

	PROCEDURE Show*;
	BEGIN
		Console.WriteStr("variant: " + variant); Console.WriteLn
	END Show;

END System_devVariantProbe.

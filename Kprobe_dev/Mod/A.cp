MODULE Kprobe_devA;
(** Проба правила заслонения (ADR 0070, tools/test-kernel-variants.sh): общий
	модуль подсистемы; на ядре active его заслоняет Kprobe_dev/ModActive/A.cp. *)

	IMPORT Console;

	PROCEDURE Show*;
	BEGIN
		Console.WriteStr("Kprobe_devA: std"); Console.WriteLn
	END Show;

END Kprobe_devA.

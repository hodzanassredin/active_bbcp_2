MODULE Kprobe_devA;
(** Проба правила заслонения (ADR 0070, tools/test-kernel-variants.sh): общий
	модуль подсистемы, версия для active: заслоняет Kprobe_dev/Mod/A.cp только на ядре active. *)

	IMPORT Console;

	PROCEDURE Show*;
	BEGIN
		Console.WriteStr("Kprobe_devA: active"); Console.WriteLn
	END Show;

END Kprobe_devA.

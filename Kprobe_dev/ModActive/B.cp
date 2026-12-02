MODULE Kprobe_devB;
(** Проба правила заслонения (ADR 0070): модуль только для active — в Kprobe_dev/Mod
	его нет, std его не видит; подсистема собирается обходом Mod плюс ModActive. *)

	IMPORT Console, Kprobe_devA;

	PROCEDURE Show*;
	BEGIN
		Console.WriteStr("Kprobe_devB: only active, with "); Kprobe_devA.Show
	END Show;

END Kprobe_devB.

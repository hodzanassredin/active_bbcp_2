MODULE Dev_devSelect;
(** Отбор файлов подсистемы при @sel (ADR 0070, «Разрезы»): DevCompiler64.Selected
	(в мире amd64 DevCompiler — заглушка; тот же код в Dev/Mod/Compiler.cp собирает
	бутстрап). Имя без «__» берётся при любом sel; имя <Модуль>__<суффикс> —
	только если суффикс равен sel целиком, а не начинается с него. Красный на старом
	правиле (префикс): «Foo__LinActive» при @Lin отбирался, «Foo__Win» при @Lin нет. *)

	IMPORT DevCompiler64, UnitAssert;

	PROCEDURE Check (IN name, sel: ARRAY OF CHAR; want: BOOLEAN; IN m: ARRAY OF CHAR);
		VAR a: BOOLEAN;
	BEGIN
		a := DevCompiler64.Selected(name, sel);
		UnitAssert.True(a = want, m)
	END Check;

	PROCEDURE TestExactSuffix*;
	BEGIN
		Check("Chmod__Lin", "Lin", TRUE, "суффикс равен sel");
		Check("Chmod__Win", "Lin", FALSE, "чужая платформа");
		Check("Chmod__LinActive", "Lin", FALSE, "суффикс только начинается с sel");
		Check("Chmod__Lin", "LinActive", FALSE, "sel длиннее суффикса");
		Check("Chmod__Lin", "Li", FALSE, "sel — начало суффикса");
		Check("AsyncWork__WinActive", "Win", FALSE, "Win не берёт WinActive")
	END TestExactSuffix;

	PROCEDURE TestPlain*;
	BEGIN
		Check("Kernel", "Lin", TRUE, "имя без __ берётся при sel");
		Check("Kernel", "", TRUE, "пустой sel");
		Check("Chmod__Win", "", TRUE, "пустой sel берёт всё");
		Check("Pa__rt__Lin", "Lin", FALSE, "суффикс — всё после первого __")
	END TestPlain;

END Dev_devSelect.

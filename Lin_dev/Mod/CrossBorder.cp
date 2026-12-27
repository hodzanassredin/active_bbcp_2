MODULE Lin_devCrossBorder;
(** Ядро x86-64 резервирует страницы по обе стороны адреса 80000000H (ReserveCrossBorder,
	FIXES.md, А26). Было: crossBorder = 80000000H — INTEGER (-2^31), подсказка mmap
	0FFFFFFFF80000000H вне пространства пользователя, резерва не было. Отображение
	проверяется mprotect(PROT_NONE): на неотображённой странице -1 (ENOMEM), резервную
	(PROT_NONE) не меняет. *)

	IMPORT LinLibc, UnitAssert;

	PROCEDURE Mapped (a: LinLibc.PtrVoid; n: LinLibc.size_t): BOOLEAN;
	BEGIN
		RETURN LinLibc.mprotect(a, n, LinLibc.PROT_NONE) = 0
	END Mapped;

	PROCEDURE TestReserved*;
		VAR a: LinLibc.PtrVoid; n: LinLibc.size_t;
	BEGIN
		IF SIZE(LinLibc.PtrVoid) = 8 THEN
			n := LinLibc.sysconf(LinLibc._SC_PAGESIZE);
			a := 40000000H; a := a + a;	(* 80000000H положительным адресом *)
			UnitAssert.True(Mapped(a - n, n), "page below 80000000H is not reserved");
			UnitAssert.True(Mapped(a, n), "page at 80000000H is not reserved")
		END
	END TestReserved;

END Lin_devCrossBorder.

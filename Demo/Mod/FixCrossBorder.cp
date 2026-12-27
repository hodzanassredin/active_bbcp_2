MODULE DemoFixCrossBorder;
(** Проверка (x86-64): ядро резервирует страницы по обе стороны адреса 80000000H
	(LinKernel.ReserveCrossBorder). Константа crossBorder = 80000000H имела тип INTEGER,
	то есть -2^31, и подсказка mmap становилась 0FFFFFFFF80000000H — вне пространства
	пользователя; страница бралась в другом месте и снималась, резерва не было.
	Есть ли отображение, узнаём через mprotect(PROT_NONE): на неотображённой странице
	он возвращает -1 (ENOMEM), а резервную страницу (PROT_NONE) не меняет.
	Ожидается "ok"; в мире i386 резерва нет — "ok (i386: no reserve)". *)

IMPORT SYSTEM, LinLibc, Log;

PROCEDURE Mapped (a: LinLibc.PtrVoid; n: LinLibc.size_t): BOOLEAN;
BEGIN
	RETURN LinLibc.mprotect(a, n, LinLibc.PROT_NONE) = 0
END Mapped;

PROCEDURE Do*;
	VAR a: LinLibc.PtrVoid; n: LinLibc.size_t; lo, hi: BOOLEAN;
BEGIN
	IF SIZE(LinLibc.PtrVoid) = 4 THEN Log.String("ok (i386: no reserve)")
	ELSE
		n := LinLibc.sysconf(LinLibc._SC_PAGESIZE);
		a := 40000000H; a := a + a;	(* 80000000H как положительный адрес *)
		lo := Mapped(a - n, n); hi := Mapped(a, n);
		IF lo & hi THEN Log.String("cross border reserved: ok")
		ELSE
			Log.String("FAILED: no reserve at 80000000H: below ");
			IF lo THEN Log.String("mapped") ELSE Log.String("free") END;
			Log.String(", above ");
			IF hi THEN Log.String("mapped") ELSE Log.String("free") END
		END
	END;
	Log.Ln
END Do;

END DemoFixCrossBorder.

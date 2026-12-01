MODULE DemoFixPushInt;
(** Проверка: 4-байтное поле записи, переданное параметром по значению,
	читается ровно 4 байта (amd64). Запись лежит в последних 8 байтах
	страницы, за которой памяти нет. Ожидается "= 7: ok"; на снимке —
	трап 203: push m64 читает 4 байта за концом страницы. *)

IMPORT Log, S := SYSTEM, Libc := LinLibc;

TYPE
	Pair = RECORD [untagged] a, b: INTEGER END;
	PPair = POINTER [untagged] TO Pair;

PROCEDURE Sum (x, y: INTEGER): INTEGER;
BEGIN
	RETURN x + y
END Sum;

PROCEDURE Do*;
	CONST page = 4096;
	VAR base: Libc.PtrVoid; p: PPair; res, v: INTEGER;
BEGIN
	base := Libc.mmap(0, 2 * page, Libc.PROT_READ + Libc.PROT_WRITE,
		Libc.MAP_PRIVATE + Libc.MAP_ANON, -1, 0);
	res := Libc.munmap(base + page, page);	(* за первой страницей памяти нет *)
	p := S.VAL(PPair, base + page - 8);
	p.a := 3; p.b := 4;
	v := Sum(p.a, p.b);
	Log.String("Sum(p.a, p.b) at the page end = "); Log.Int(v);
	IF v = 7 THEN Log.String(": ok") ELSE Log.String(": FAILED") END;
	Log.Ln;
	res := Libc.munmap(base, page)
END Do;

END DemoFixPushInt.

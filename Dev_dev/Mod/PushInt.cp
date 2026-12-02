MODULE Dev_devPushInt;
(** Тест А9: 4-байтное значение из памяти кладётся на стек чтением ровно
	4 байт (amd64: mov r11d, m32; push r11, а не push m64).

	Запись лежит в последних 8 байтах отображённой страницы, за которой
	памяти нет. Её поля INTEGER, SET и SHORTREAL передаются параметрами по
	значению. Прежний генератор читал 8 байт и получал трап 203 по адресу
	следующей страницы. На i386 тест проходит и до правки. *)

	IMPORT S := SYSTEM, Libc := LinLibc, UnitAssert;

	CONST page = 4096;

	TYPE
		Pair = RECORD [untagged] a, b: INTEGER END;
		PPair = POINTER [untagged] TO Pair;
		SetPair = RECORD [untagged] a, b: SET END;
		PSetPair = POINTER [untagged] TO SetPair;
		RealPair = RECORD [untagged] a, b: SHORTREAL END;
		PRealPair = POINTER [untagged] TO RealPair;

	VAR base: Libc.PtrVoid;

	PROCEDURE Sum (x, y: INTEGER): INTEGER;
	BEGIN RETURN x + y
	END Sum;

	PROCEDURE Union (x, y: SET): SET;
	BEGIN RETURN x + y
	END Union;

	PROCEDURE RSum (x, y: SHORTREAL): SHORTREAL;
	BEGIN RETURN x + y
	END RSum;

	PROCEDURE SetupModule*;
		VAR res: INTEGER;
	BEGIN
		base := Libc.mmap(0, 2 * page, Libc.PROT_READ + Libc.PROT_WRITE,
			Libc.MAP_PRIVATE + Libc.MAP_ANON, -1, 0);
		res := Libc.munmap(base + page, page)	(* за первой страницей памяти нет *)
	END SetupModule;

	PROCEDURE TeardownModule*;
		VAR res: INTEGER;
	BEGIN
		res := Libc.munmap(base, page)
	END TeardownModule;

	PROCEDURE TestInteger*;
		VAR p: PPair;
	BEGIN
		p := S.VAL(PPair, base + page - 8);
		p.a := 3; p.b := 4;
		UnitAssert.EqualInt(7, Sum(p.a, p.b), "INTEGER в конце страницы")
	END TestInteger;

	PROCEDURE TestSet*;
		VAR p: PSetPair;
	BEGIN
		p := S.VAL(PSetPair, base + page - 8);
		p.a := {0}; p.b := {31};
		UnitAssert.True(Union(p.a, p.b) = {0, 31}, "SET в конце страницы")
	END TestSet;

	PROCEDURE TestWiden*;
	(* не push: расширение поля INTEGER в LONGINT и DEC LONGINT на поле *)
		VAR p: PPair; l: LONGINT;
	BEGIN
		p := S.VAL(PPair, base + page - 8);
		p.a := 3; p.b := -4;
		l := 10; l := l + p.b; DEC(l, p.b); DEC(l, p.b);
		UnitAssert.EqualInt(14, SHORT(l), "LONGINT и поле INTEGER в конце страницы");
		l := p.b;
		UnitAssert.True(l = -4, "LONGINT := поле INTEGER в конце страницы")
	END TestWiden;

	PROCEDURE TestShortReal*;
		VAR p: PRealPair;
	BEGIN
		p := S.VAL(PRealPair, base + page - 8);
		p.a := 1.5; p.b := 2.5;
		UnitAssert.True(RSum(p.a, p.b) = 4.0, "SHORTREAL в конце страницы")
	END TestShortReal;

END Dev_devPushInt.

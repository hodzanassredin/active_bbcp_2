MODULE Dev_devPushReal;
(** Тест Б12 (упрочнение А9): 8-байтное вещественное значение из памяти, переданное по значению,
	доходит целиком (amd64). После А9 GenPush кладёт 4-байтные значения из памяти через
	mov r11d, m32; push r11; у REAL Size[Real64] = -8, и выбор по Size, а не по ABS(Size), увёл бы
	REAL в 4-байтную ветку. Источники: глобальная переменная, поле записи, куча, элемент массива,
	локальная; приёмники: параметр-значение процедуры Oberon и процедуры [ccall] (9-й и 10-й REAL —
	на стеке, вариадическая snprintf), LONGINT-параметр [ccall] через SYSTEM.VAL(LONGINT, r).
	Сейчас таких push нет, тест — сторож на будущее; на i386 проходит всегда. *)

	IMPORT S := SYSTEM, Dl := LinDl, UnitAssert;

	TYPE
		Rec = RECORD i: INTEGER; x: REAL END;
		Snp10 = PROCEDURE [ccall] (buf: S.ADDRESS; n: INTEGER; fmt: S.ADDRESS;
			a, b, c, d, e, f, g, h, i, j: REAL): INTEGER;
		SnpL = PROCEDURE [ccall] (buf: S.ADDRESS; n: INTEGER; fmt: S.ADDRESS; a: LONGINT): INTEGER;

	VAR g: REAL; r: Rec; arr: ARRAY 10 OF REAL; gs: SHORTREAL; libc: Dl.HANDLE;

	PROCEDURE Sym (lib: Dl.HANDLE; IN name: ARRAY OF SHORTCHAR): Dl.HANDLE;
		VAR s: ARRAY 64 OF SHORTCHAR;
	BEGIN
		s := name$;
		RETURN Dl.dlsym(lib, S.VAL(Dl.PtrSTR, S.ADR(s)))
	END Sym;

	PROCEDURE Id (x: REAL): REAL;
	BEGIN RETURN x
	END Id;

	PROCEDURE IdS (x: SHORTREAL): SHORTREAL;
	BEGIN RETURN x
	END IdS;

	PROCEDURE IdL (x: LONGINT): LONGINT;
	BEGIN RETURN x
	END IdL;

	PROCEDURE SetupModule*;
		VAR k: INTEGER;
	BEGIN
		libc := Dl.dlopen(S.VAL(Dl.PtrSTR, S.ADR("libc.so.6")), Dl.RTLD_NOW);
		g := 1.0E300 / 3; r.x := 0.1; gs := 1.5;
		FOR k := 0 TO 9 DO arr[k] := k + 0.1 END
	END SetupModule;

	PROCEDURE TestOberon*;
		VAR k: INTEGER; l: REAL; p: POINTER TO Rec;
	BEGIN
		NEW(p); p.x := 0.1; p.x := p.x * 3; l := 2.0 / 3;
		UnitAssert.True(Id(g) = g, "REAL: глобальная");
		UnitAssert.True(Id(r.x) = r.x, "REAL: поле записи");
		UnitAssert.True(Id(p.x) = p.x, "REAL: куча");
		k := 9; UnitAssert.True(Id(arr[k]) = arr[9], "REAL: элемент массива");
		UnitAssert.True(Id(l) = l, "REAL: локальная");
		UnitAssert.True(IdS(gs) = 1.5, "SHORTREAL: глобальная");
		UnitAssert.True(S.VAL(REAL, IdL(S.VAL(LONGINT, g))) = g, "LONGINT := S.VAL(LONGINT, g)")
	END TestOberon;

	PROCEDURE TestCCall*;
		VAR snp10: Snp10; snpL: SnpL; buf: ARRAY 200 OF SHORTCHAR; fmt: ARRAY 80 OF SHORTCHAR;
			n, k: INTEGER; p: POINTER TO Rec;
	BEGIN
		UnitAssert.True(libc # 0, "libc.so.6");
		snp10 := S.VAL(Snp10, Sym(libc, "snprintf")); snpL := S.VAL(SnpL, Sym(libc, "snprintf"));
		NEW(p); p.x := 0.1; p.x := p.x * 3;
		fmt := "%.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g";
		n := snp10(S.ADR(buf), LEN(buf), S.ADR(fmt), arr[0], arr[1], arr[2], arr[3], arr[4],
			arr[5], arr[6], arr[7], r.x, p.x);
		FOR k := 0 TO LEN(buf$) - 1 DO IF buf[k] = "," THEN buf[k] := "." END END;	(* локаль *)
		UnitAssert.EqualStr("0.10000000000000001 1.1000000000000001 2.1000000000000001 3.1000000000000001 4.0999999999999996 5.0999999999999996 6.0999999999999996 7.0999999999999996 0.10000000000000001 0.30000000000000004",
			LONG(buf$), "snprintf: 10 REAL из памяти (9-й и 10-й на стеке)");
		fmt := "%lx";
		n := snpL(S.ADR(buf), LEN(buf), S.ADR(fmt), S.VAL(LONGINT, r.x));
		UnitAssert.EqualStr("3fb999999999999a", LONG(buf$), "[ccall] LONGINT := S.VAL(LONGINT, r.x)")
	END TestCCall;

END Dev_devPushReal.

MODULE Dev_devCFloat;
(** Тест А11: вещественные аргументы процедур [ccall] (amd64, System V).

	SHORTREAL уходит в xmm-регистр (movss), а не в целый; REAL и SHORTREAL
	вперемешку с целыми; больше восьми вещественных (хвост на стек);
	вариадическая функция (AL = число xmm-регистров). Библиотеки libm и libc,
	своих C-модулей не нужно. На компиляторе до правки на amd64 проверки
	с SHORTREAL и snprintf красные; на i386 тест проходит и до правки. *)

	IMPORT S := SYSTEM, Dl := LinDl, UnitAssert;

	TYPE
		F1 = PROCEDURE [ccall] (x: SHORTREAL): SHORTREAL;
		F2 = PROCEDURE [ccall] (x, y: SHORTREAL): SHORTREAL;
		F3 = PROCEDURE [ccall] (x, y, z: SHORTREAL): SHORTREAL;
		FI = PROCEDURE [ccall] (x: SHORTREAL; n: INTEGER): SHORTREAL;
		IF1 = PROCEDURE [ccall] (n: INTEGER; x: SHORTREAL): SHORTREAL;
		D2 = PROCEDURE [ccall] (x, y: REAL): REAL;
		DI = PROCEDURE [ccall] (x: REAL; n: INTEGER): REAL;
		Snp10 = PROCEDURE [ccall] (buf: S.ADDRESS; n: INTEGER; fmt: S.ADDRESS;
			a, b, c, d, e, f, g, h, i, j: REAL): INTEGER;
		SnpMix = PROCEDURE [ccall] (buf: S.ADDRESS; n: INTEGER; fmt: S.ADDRESS;
			a: INTEGER; x: REAL; b: INTEGER): INTEGER;

	VAR libm, libc: Dl.HANDLE;

	PROCEDURE Sym (lib: Dl.HANDLE; IN name: ARRAY OF SHORTCHAR): Dl.HANDLE;
		VAR s: ARRAY 64 OF SHORTCHAR;
	BEGIN
		s := name$;
		RETURN Dl.dlsym(lib, S.VAL(Dl.PtrSTR, S.ADR(s)))
	END Sym;

	PROCEDURE Open (IN name: ARRAY OF SHORTCHAR): Dl.HANDLE;
		VAR s: ARRAY 32 OF SHORTCHAR;
	BEGIN
		s := name$;
		RETURN Dl.dlopen(S.VAL(Dl.PtrSTR, S.ADR(s)), Dl.RTLD_NOW)
	END Open;

	PROCEDURE SetupModule*;
	BEGIN
		libm := Open("libm.so.6"); libc := Open("libc.so.6")
	END SetupModule;

	PROCEDURE TestShortReal1*;
		VAR sqrtf, fabsf: F1; a: SHORTREAL;
	BEGIN
		sqrtf := S.VAL(F1, Sym(libm, "sqrtf")); fabsf := S.VAL(F1, Sym(libm, "fabsf"));
		a := 2.25;
		UnitAssert.EqualReal(1.5, sqrtf(a), 1.0E-4, "sqrtf(2.25)");
		UnitAssert.EqualReal(3.5, fabsf(-3.5), 1.0E-4, "fabsf(-3.5)")
	END TestShortReal1;

	PROCEDURE TestShortReal2*;
		VAR fmaxf: F2; b: SHORTREAL;
	BEGIN
		fmaxf := S.VAL(F2, Sym(libm, "fmaxf")); b := 7.25;
		UnitAssert.EqualReal(7.25, fmaxf(2.5, b), 1.0E-4, "fmaxf(2.5, 7.25)");
		UnitAssert.EqualReal(7.25, fmaxf(b, 2.5), 1.0E-4, "fmaxf(7.25, 2.5): порядок")
	END TestShortReal2;

	PROCEDURE TestShortReal3*;
		VAR fmaf: F3; a, b: SHORTREAL;
	BEGIN
		fmaf := S.VAL(F3, Sym(libm, "fmaf")); a := 2.25; b := 7.25;
		UnitAssert.EqualReal(10, fmaf(2, 3, 4), 1.0E-4, "fmaf(2, 3, 4)");
		UnitAssert.EqualReal(16.8125, fmaf(a, b, 0.5), 1.0E-4, "fmaf(a, b, 0.5)")
	END TestShortReal3;

	PROCEDURE TestMixedInt*;
		VAR ldexpf: FI; jnf: IF1; pow: D2; ldexp: DI;
	BEGIN
		ldexpf := S.VAL(FI, Sym(libm, "ldexpf")); jnf := S.VAL(IF1, Sym(libm, "jnf"));
		pow := S.VAL(D2, Sym(libm, "pow")); ldexp := S.VAL(DI, Sym(libm, "ldexp"));
		UnitAssert.EqualReal(12, ldexpf(1.5, 3), 1.0E-4, "ldexpf(1.5, 3)");
		UnitAssert.EqualReal(0.7651977, jnf(0, 1.0), 1.0E-4, "jnf(0, 1.0)");
		UnitAssert.EqualReal(0.5767248, jnf(1, 2.0), 1.0E-4, "jnf(1, 2.0)");
		UnitAssert.EqualReal(1024, pow(2, 10), 1.0E-4, "pow(2, 10): REAL, контроль");
		UnitAssert.EqualReal(12, ldexp(1.5, 3), 1.0E-4, "ldexp(1.5, 3): REAL, контроль")
	END TestMixedInt;

	PROCEDURE TestVariadic*;
		VAR snp10: Snp10; snpMix: SnpMix; buf: ARRAY 160 OF SHORTCHAR; fmt: ARRAY 80 OF SHORTCHAR; n: INTEGER;
	BEGIN
		snp10 := S.VAL(Snp10, Sym(libc, "snprintf")); snpMix := S.VAL(SnpMix, Sym(libc, "snprintf"));
		fmt := "%.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f";
		n := snp10(S.ADR(buf), LEN(buf), S.ADR(fmt), 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
		UnitAssert.EqualStr("1 2 3 4 5 6 7 8 9 10", LONG(buf$), "snprintf: 10 REAL, 8 в xmm и 2 на стеке");
		fmt := "%d %.0f %d";
		n := snpMix(S.ADR(buf), LEN(buf), S.ADR(fmt), 7, 3, 9);
		UnitAssert.EqualStr("7 3 9", LONG(buf$), "snprintf: AL = 1")
	END TestVariadic;

END Dev_devCFloat.

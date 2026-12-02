MODULE Dev_devCFloatWin;
(** Тест А12: вещественные аргументы и результат процедур [ms64] (Windows x64, Microsoft x64 calling
	convention): float и double в xmm0..xmm3 по номеру позиции (не по порядку среди вещественных),
	целые — в rcx, rdx, r8, r9; аргументы после четвёртого — на стек; у вариадической _snprintf
	вещественное дублируется в целый регистр; результат float/double — xmm0. Библиотеки — ucrtbase.dll и
	msvcrt.dll, своих C-модулей не нужно. Парный к Dev_devCFloat (System V, Linux). Идёт только под wine:
	tools/test-win64.sh. На компиляторе до правки модуль не компилируется (ошибка 200 в Ms64PreCall). *)

	IMPORT S := SYSTEM, UnitAssert, U := Dev_devCFloatWinUcrt, C := Dev_devCFloatWinCrt;

	CONST eps = 1.0E-4;

	PROCEDURE Close (want, got: REAL; IN m: ARRAY OF CHAR);
	BEGIN
		UnitAssert.EqualReal(want, got, eps * (1 + ABS(want)), m)
	END Close;

	PROCEDURE TestShortRealArgs*;
		VAR a, b: SHORTREAL;
	BEGIN
		a := 2.25; b := 7.25;
		Close(1.5, U.sqrtf(a), "sqrtf(2.25): SHORTREAL -> SHORTREAL");
		Close(1.4142135, U.powf(2, 0.5), "powf(2, 0.5): xmm0, xmm1");
		Close(0.25, U.powf(0.5, 2), "powf(0.5, 2): order");
		Close(7.25, U.fmaxf(2.5, b), "fmaxf(2.5, 7.25)");
		Close(7.25, U.fmaxf(b, 2.5), "fmaxf(7.25, 2.5)");
		Close(10, U.fmaf(2, 3, 4), "fmaf(2, 3, 4): three SHORTREAL, xmm0..2");
		Close(16.8125, U.fmaf(a, b, 0.5), "fmaf(a, b, 0.5)")
	END TestShortRealArgs;

	PROCEDURE TestMixedIntReal*;
	BEGIN
		Close(12, U.scalbnf(1.5, 3), "scalbnf(1.5, 3): SHORTREAL xmm0, INTEGER edx");
		Close(0.5767248, U._jn(1, 2.0), "_jn(1, 2.0): INTEGER ecx, REAL xmm1");
		Close(0.7651977, U._jn(0, 1.0), "_jn(0, 1.0)");
		Close(12, U.ldexp(1.5, 3), "ldexp(1.5, 3): REAL xmm0, INTEGER edx")
	END TestMixedIntReal;

	PROCEDURE TestRealArgs*;
	BEGIN
		Close(1024, U.pow(2, 10), "pow(2, 10): REAL, REAL");
		Close(10, U.fma(2, 3, 4), "fma(2, 3, 4): three REAL")
	END TestRealArgs;

	PROCEDURE TestOutParam*;
		VAR e: INTEGER;
	BEGIN
		Close(0.75, C.frexpf(12, e), "frexpf(12, e): SHORTREAL xmm0, address rdx");
		UnitAssert.EqualInt(4, e, "frexpf exponent")
	END TestOutParam;

	PROCEDURE TestVariadic*;
		VAR buf: ARRAY 160 OF SHORTCHAR; fmt: ARRAY 80 OF SHORTCHAR; n: INTEGER;
	BEGIN
		fmt := "%.1f";
		n := C.Snp1(S.ADR(buf), LEN(buf), S.ADR(fmt), 1.5);
		UnitAssert.True(buf = "1.5", "_snprintf(%.1f): REAL at position 3 (xmm3 and r9)");
		fmt := "%.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f";
		n := C.Snp10(S.ADR(buf), LEN(buf), S.ADR(fmt), 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
		UnitAssert.True(buf = "1 2 3 4 5 6 7 8 9 10", "_snprintf, 10 REAL (first in xmm3, the rest on the stack)");
		fmt := "%d %.1f %d %.1f";
		n := C.SnpMix(S.ADR(buf), LEN(buf), S.ADR(fmt), 7, 3.5, 9, 0.5);
		UnitAssert.True(buf = "7 3.5 9 0.5", "_snprintf(%d %.1f %d %.1f): integers and REAL mixed")
	END TestVariadic;

END Dev_devCFloatWin.

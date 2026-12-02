MODULE DemoFixCFloat;
(** Проверка: вещественные аргументы и результат процедур [ccall] (amd64, System V ABI):
	SHORTREAL уходит в xmm-регистр (movss), а не в целый; REAL и SHORTREAL вперемешку с целыми;
	больше 8 вещественных (хвост на стек); вариадические функции (AL = число xmm-регистров);
	результат SHORTREAL из xmm0. Библиотека — libm и libc, своих C-модулей не нужно.
	Ожидается "ok" в каждой строке. На компиляторе до правки (FIXES.md, А11) на amd64 SHORTREAL-строки
	дают FAILED (аргумент не в xmm0/xmm1), строки с snprintf — FAILED (AL = 0). i386 — ok и до правки. *)

IMPORT Log, S := SYSTEM, Dl := LinDl;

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
	SnpMix = PROCEDURE [ccall] (buf: S.ADDRESS; n: INTEGER; fmt: S.ADDRESS; a: INTEGER; x: REAL; b: INTEGER): INTEGER;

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

PROCEDURE Check (IN name: ARRAY OF CHAR; got, want: REAL);
BEGIN
	Log.String(name); Log.String(" = "); Log.Real(got);
	IF ABS(got - want) < 1.0E-4 * (1 + ABS(want)) THEN Log.String(": ok") ELSE Log.String(": FAILED, want "); Log.Real(want) END;
	Log.Ln
END Check;

PROCEDURE CheckStr (IN name: ARRAY OF CHAR; IN got, want: ARRAY OF SHORTCHAR);
BEGIN
	Log.String(name); Log.String(' = "'); Log.String(LONG(got$)); Log.String('"');
	IF got = want THEN Log.String(": ok") ELSE Log.String(": FAILED, want "); Log.String(LONG(want$)) END;
	Log.Ln
END CheckStr;

PROCEDURE Do*;
	VAR sqrtf, fabsf: F1; fmaxf: F2; fmaf: F3; ldexpf: FI; jnf: IF1; pow: D2; ldexp: DI;
		snp10: Snp10; snpMix: SnpMix; buf: ARRAY 160 OF SHORTCHAR; fmt: ARRAY 80 OF SHORTCHAR; n: INTEGER;
		a, b: SHORTREAL;
BEGIN
	libm := Open("libm.so.6"); libc := Open("libc.so.6");
	sqrtf := S.VAL(F1, Sym(libm, "sqrtf")); fabsf := S.VAL(F1, Sym(libm, "fabsf"));
	fmaxf := S.VAL(F2, Sym(libm, "fmaxf")); fmaf := S.VAL(F3, Sym(libm, "fmaf"));
	ldexpf := S.VAL(FI, Sym(libm, "ldexpf")); jnf := S.VAL(IF1, Sym(libm, "jnf"));
	pow := S.VAL(D2, Sym(libm, "pow")); ldexp := S.VAL(DI, Sym(libm, "ldexp"));
	snp10 := S.VAL(Snp10, Sym(libc, "snprintf")); snpMix := S.VAL(SnpMix, Sym(libc, "snprintf"));
	a := 2.25; b := 7.25;
	Check("sqrtf(2.25): SHORTREAL -> SHORTREAL", sqrtf(a), 1.5);
	Check("fabsf(-3.5)", fabsf(-3.5), 3.5);
	Check("fmaxf(2.5, 7.25)", fmaxf(2.5, b), 7.25);
	Check("fmaxf(7.25, 2.5) (порядок)", fmaxf(b, 2.5), 7.25);
	Check("fmaf(2, 3, 4): три SHORTREAL", fmaf(2, 3, 4), 10);
	Check("fmaf(a, b, 0.5)", fmaf(a, b, 0.5), 16.8125);
	Check("ldexpf(1.5, 3): SHORTREAL, INTEGER", ldexpf(1.5, 3), 12);
	Check("jnf(0, 1.0): INTEGER, SHORTREAL", jnf(0, 1.0), 0.7651977);
	Check("jnf(1, 2.0)", jnf(1, 2.0), 0.5767248);
	Check("pow(2, 10): REAL, REAL (контроль)", pow(2, 10), 1024);
	Check("ldexp(1.5, 3): REAL, INTEGER (контроль)", ldexp(1.5, 3), 12);
	fmt := "%.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f";
	n := snp10(S.ADR(buf), LEN(buf), S.ADR(fmt), 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
	CheckStr("snprintf, 10 REAL (8 в xmm, 2 на стеке), AL = 8", buf, "1 2 3 4 5 6 7 8 9 10");
	fmt := "%d %.0f %d";
	n := snpMix(S.ADR(buf), LEN(buf), S.ADR(fmt), 7, 3, 9);
	CheckStr("snprintf(%d %.0f %d), AL = 1", buf, "7 3 9")
END Do;

END DemoFixCFloat.
